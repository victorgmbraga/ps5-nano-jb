/*
 * Cleanly close the PS5 WebKit browser (SceNKWebProcess) by navigating back to
 * the PS5 home screen via libSceShellUIUtil.sprx.
 *
 * Killing SceNKWebProcess directly with SIGKILL causes an OS error dialog and
 * page reload; requesting pshomeui:navigateToHome lets the OS tear down the
 * browser cleanly (same mechanism used by ps5-unified-autoloader / etaHEN).
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef WKAL_BROWSER_CLOSE_HOST_TEST
#include "browser_close_test_stubs.h"
#else
#include <ps5/kernel.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <unistd.h>

extern int sceKernelLoadStartModule(const char *path, size_t args,
                                    const void *argp, uint32_t flags,
                                    const void *pOpt, int *pRes);
extern int sceUserServiceInitialize(const void *params);
extern int sceUserServiceGetForegroundUser(int *userId);
extern int sceUserServiceGetInitialUser(int *userId);
#endif

#include "browser_close.h"

#define WKAL_BROWSER_PROCESS "SceNKWebProcess"
#define WKAL_SHELL_UI_UTIL_PRX_EX "/system_ex/common_ex/lib/libSceShellUIUtil.sprx"
#define WKAL_SHELL_UI_UTIL_PRX_SYS "/system/common/lib/libSceShellUIUtil.sprx"
#define WKAL_HOME_URI "pshomeui:navigateToHome?bootCondition=psButton"

typedef struct {
    unsigned int size;
    uint32_t userId;
} SceShellUIUtilLaunchByUriParam;

typedef int (*shell_ui_init_fn)(void);
typedef int (*shell_ui_launch_uri_fn)(const char *, SceShellUIUtilLaunchByUriParam *);

#define WKAL_BROWSER_SYSCTL_MAX_CAP (32u * 1024u * 1024u)

static uint8_t *browser_sysctl_procs(size_t *out_sz) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    *out_sz = 0;

    size_t cap = 0;
    for (int attempt = 0; attempt < 6; attempt++) {
        if (cap == 0) {
            size_t probe = 0;
            if (sysctl(mib, 4, NULL, &probe, NULL, 0) != 0 || probe == 0) {
                if (errno == EINTR)
                    continue;
                return NULL;
            }
            if (probe > WKAL_BROWSER_SYSCTL_MAX_CAP)
                return NULL;
            size_t extra = (probe / 2u) + 65536u;
            cap = (extra > WKAL_BROWSER_SYSCTL_MAX_CAP - probe)
                      ? WKAL_BROWSER_SYSCTL_MAX_CAP
                      : (probe + extra);
        }

        uint8_t *buf = malloc(cap);
        if (!buf)
            return NULL;

        size_t got = cap;
        if (sysctl(mib, 4, buf, &got, NULL, 0) == 0) {
            *out_sz = got;
            return buf;
        }

        int err = errno;
        free(buf);
        if (err == ENOMEM) {
            if (cap >= WKAL_BROWSER_SYSCTL_MAX_CAP)
                return NULL;
            size_t bump = (cap / 2u) + 65536u;
            cap = (bump > WKAL_BROWSER_SYSCTL_MAX_CAP - cap)
                      ? WKAL_BROWSER_SYSCTL_MAX_CAP
                      : (cap + bump);
            continue;
        }
        if (err == EINTR)
            continue;
        return NULL;
    }

    return NULL;
}

int wkal_browser_is_running(void) {
    size_t buf_size = 0;
    uint8_t *buf = browser_sysctl_procs(&buf_size);
    if (!buf)
        return -1;

    int running = 0;
    uint8_t *ptr = buf;
    uint8_t *end = buf + buf_size;

    while ((size_t)(end - ptr) >= sizeof(struct kinfo_proc)) {
        struct kinfo_proc *ki = (struct kinfo_proc *)ptr;
        if (ki->ki_structsize < (int)sizeof(struct kinfo_proc) ||
            (size_t)ki->ki_structsize > (size_t)(end - ptr)) {
            break;
        }
        if (strncmp(ki->ki_comm, WKAL_BROWSER_PROCESS, sizeof(ki->ki_comm)) == 0) {
            running = 1;
            break;
        }
        ptr += ki->ki_structsize;
    }

    free(buf);
    return running;
}

int wkal_close_browser(void) {
    if (wkal_browser_is_running() == 0)
        return 0;

    int user_prio = 256;
    (void)sceUserServiceInitialize(&user_prio);

    static const char *const k_prx_paths[] = {
        WKAL_SHELL_UI_UTIL_PRX_EX,
        WKAL_SHELL_UI_UTIL_PRX_SYS,
    };
    int mod = -1;
    for (size_t i = 0; i < sizeof(k_prx_paths) / sizeof(k_prx_paths[0]); i++) {
        mod = sceKernelLoadStartModule(k_prx_paths[i], 0, NULL, 0, NULL, NULL);
        if (mod >= 0)
            break;
    }
    if (mod < 0)
        return -1;

    intptr_t init_addr = kernel_dynlib_dlsym(-1, (uint32_t)mod, "sceShellUIUtilInitialize");
    intptr_t launch_addr = kernel_dynlib_dlsym(-1, (uint32_t)mod, "sceShellUIUtilLaunchByUri");
    if (!init_addr || !launch_addr)
        return -1;

    shell_ui_init_fn p_init = (shell_ui_init_fn)init_addr;
    shell_ui_launch_uri_fn p_launch = (shell_ui_launch_uri_fn)launch_addr;

    SceShellUIUtilLaunchByUriParam param;
    memset(&param, 0, sizeof(param));
    param.size = sizeof(param);

    (void)p_init();

    (void)sceUserServiceGetForegroundUser((int *)&param.userId);
    if (param.userId == 0 || param.userId == (uint32_t)-1) {
        (void)sceUserServiceGetInitialUser((int *)&param.userId);
    }

    return p_launch(WKAL_HOME_URI, &param) == 0 ? 0 : -1;
}

int wkal_wait_browser_closed(unsigned int timeout_ms) {
    unsigned int elapsed = 0;

    while (wkal_browser_is_running() != 0) {
        if (elapsed >= timeout_ms)
            return 0;
        unsigned int step = timeout_ms - elapsed;
        if (step > 100u)
            step = 100u;
#ifdef WKAL_BROWSER_CLOSE_HOST_TEST
        wkal_test_sleep_ms(step);
#else
        usleep((useconds_t)step * 1000u);
#endif
        elapsed += step;
    }

    return 1;
}
