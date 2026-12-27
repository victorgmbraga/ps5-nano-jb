#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "browser_close_test_stubs.h"
#include "browser_close.h"
#include "proc_find.h"

typedef struct {
    unsigned int size;
    uint32_t userId;
} TestUriParam;

static struct kinfo_proc fake_procs[4];
static size_t fake_proc_count = 0;

static int load_module_calls = 0;
static int load_module_ret = 42;
static int fail_ex_path_only = 0;
static char last_module_path[256];

static int user_init_calls = 0;
static int fg_user_rc = 0;
static int fg_user_value = 0x10000001;
static int initial_user_rc = 0;
static int initial_user_value = 0x20000002;

static int ui_init_calls = 0;
static int ui_launch_calls = 0;
static int ui_launch_ret = 0;
static char last_uri[256];
static TestUriParam last_param;
static unsigned int sleep_calls = 0;
static unsigned int sleep_total_ms = 0;
static int clear_browser_after_sleeps = -1;
static int sysctl_fail_enomem_count = 0;
static int sysctl_always_fail_errno = 0;
static int sysctl_data_calls = 0;

void wkal_test_sleep_ms(unsigned int ms) {
    sleep_calls++;
    sleep_total_ms += ms;
    if (clear_browser_after_sleeps >= 0 &&
        (int)sleep_calls >= clear_browser_after_sleeps) {
        fake_proc_count = 1; /* keep only SceRedisServer */
    }
}

static int fake_shell_ui_init(void) {
    ui_init_calls++;
    return 0;
}

static int fake_shell_ui_launch_uri(const char *uri, TestUriParam *param) {
    ui_launch_calls++;
    snprintf(last_uri, sizeof(last_uri), "%s", uri ? uri : "");
    if (param)
        last_param = *param;
    return ui_launch_ret;
}

int sysctl(int *mib, unsigned int miblen, void *oldp, size_t *oldlenp,
           const void *newp, size_t newlen) {
    (void)newp;
    (void)newlen;
    assert(miblen == 4);
    assert(mib[0] == CTL_KERN && mib[1] == KERN_PROC && mib[2] == KERN_PROC_PROC);
    size_t needed = fake_proc_count * sizeof(struct kinfo_proc);
    if (sysctl_always_fail_errno != 0) {
        errno = sysctl_always_fail_errno;
        return -1;
    }
    if (oldp == NULL) {
        *oldlenp = needed;
        return 0;
    }
    sysctl_data_calls++;
    if (sysctl_fail_enomem_count > 0) {
        sysctl_fail_enomem_count--;
        errno = ENOMEM;
        return -1;
    }
    if (*oldlenp < needed) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(oldp, fake_procs, needed);
    *oldlenp = needed;
    return 0;
}

int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                             uint32_t flags, const void *pOpt, int *pRes) {
    (void)args;
    (void)argp;
    (void)flags;
    (void)pOpt;
    (void)pRes;
    load_module_calls++;
    snprintf(last_module_path, sizeof(last_module_path), "%s", path ? path : "");
    if (fail_ex_path_only && path &&
        strcmp(path, "/system_ex/common_ex/lib/libSceShellUIUtil.sprx") == 0) {
        return -1;
    }
    return load_module_ret;
}

intptr_t kernel_dynlib_dlsym(int pid, uint32_t handle, const char *sym) {
    assert(pid == -1);
    assert(handle == (uint32_t)load_module_ret);
    if (strcmp(sym, "sceShellUIUtilInitialize") == 0)
        return (intptr_t)&fake_shell_ui_init;
    if (strcmp(sym, "sceShellUIUtilLaunchByUri") == 0)
        return (intptr_t)&fake_shell_ui_launch_uri;
    return 0;
}

int sceUserServiceInitialize(const void *params) {
    (void)params;
    user_init_calls++;
    return 0;
}

int sceUserServiceGetForegroundUser(int *userId) {
    *userId = fg_user_value;
    return fg_user_rc;
}

int sceUserServiceGetInitialUser(int *userId) {
    *userId = initial_user_value;
    return initial_user_rc;
}

static void reset_state(void) {
    memset(fake_procs, 0, sizeof(fake_procs));
    fake_proc_count = 0;
    load_module_calls = 0;
    load_module_ret = 42;
    fail_ex_path_only = 0;
    last_module_path[0] = '\0';
    user_init_calls = 0;
    fg_user_rc = 0;
    fg_user_value = 0x10000001;
    initial_user_rc = 0;
    initial_user_value = 0x20000002;
    ui_init_calls = 0;
    ui_launch_calls = 0;
    ui_launch_ret = 0;
    last_uri[0] = '\0';
    memset(&last_param, 0, sizeof(last_param));
    sleep_calls = 0;
    sleep_total_ms = 0;
    clear_browser_after_sleeps = -1;
    sysctl_fail_enomem_count = 0;
    sysctl_always_fail_errno = 0;
    sysctl_data_calls = 0;
}

static void add_proc_ex(int structsize, pid_t pid, const char *comm, const char *tdname) {
    struct kinfo_proc *ki = &fake_procs[fake_proc_count++];
    ki->ki_structsize = structsize;
    ki->ki_pid = pid;
    snprintf(ki->ki_comm, sizeof(ki->ki_comm), "%s", comm ? comm : "");
    snprintf(ki->ki_tdname, sizeof(ki->ki_tdname), "%s", tdname ? tdname : "");
}

static void add_proc(int structsize, const char *comm) {
    add_proc_ex(structsize, (pid_t)(1000 + fake_proc_count), comm, comm);
}

int main(void) {
    /* 1. Browser not running: no-op, returns 0 without loading ShellUIUtil. */
    reset_state();
    add_proc((int)sizeof(struct kinfo_proc), "SceRedisServer");
    assert(wkal_close_browser() == 0);
    assert(load_module_calls == 0);
    assert(ui_launch_calls == 0);

    /* 2. Browser running with foreground user: navigates to home screen. */
    reset_state();
    add_proc((int)sizeof(struct kinfo_proc), "SceRedisServer");
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(user_init_calls == 1);
    assert(load_module_calls == 1);
    assert(strcmp(last_module_path, "/system_ex/common_ex/lib/libSceShellUIUtil.sprx") == 0);
    assert(ui_init_calls == 1);
    assert(ui_launch_calls == 1);
    assert(strcmp(last_uri, "pshomeui:navigateToHome?bootCondition=psButton") == 0);
    assert(last_param.size == sizeof(TestUriParam));
    assert(last_param.userId == 0x10000001u);

    /* 3. Foreground user 0 or -1 falls back to initial user; MSB-set IDs stay valid. */
    reset_state();
    fg_user_value = 0;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 1);
    assert(last_param.userId == 0x20000002u);

    reset_state();
    fg_user_value = -1;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 1);
    assert(last_param.userId == 0x20000002u);

    reset_state();
    fg_user_rc = -1;
    fg_user_value = 0x77777777;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 1);
    assert(last_param.userId == 0x20000002u);

    reset_state();
    fg_user_rc = -1;
    initial_user_rc = -1;
    initial_user_value = 0x77777777;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 1);
    assert(last_param.userId == 0u);

    reset_state();
    fg_user_value = (int)0x80000001u;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 1);
    assert(last_param.userId == 0x80000001u);

    /* 4. Module load failure tries both /system_ex and /system fallback then returns -1. */
    reset_state();
    load_module_ret = -1;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == -1);
    assert(load_module_calls == 2);
    assert(strcmp(last_module_path, "/system/common/lib/libSceShellUIUtil.sprx") == 0);
    assert(ui_launch_calls == 0);

    /* 4b. Fallback to /system/common/lib/libSceShellUIUtil.sprx succeeds when /system_ex fails. */
    reset_state();
    fail_ex_path_only = 1;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(load_module_calls == 2);
    assert(strcmp(last_module_path, "/system/common/lib/libSceShellUIUtil.sprx") == 0);
    assert(ui_launch_calls == 1);

    /* 5. Corrupt zero-size kinfo_proc stops safely instead of looping. */
    reset_state();
    add_proc(0, "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 0);

    /* 6. wkal_wait_browser_closed returns immediately when browser is absent. */
    reset_state();
    add_proc((int)sizeof(struct kinfo_proc), "SceRedisServer");
    assert(wkal_browser_is_running() == 0);
    assert(wkal_wait_browser_closed(1000u) == 1);
    assert(sleep_calls == 0);

    /* 7. wkal_wait_browser_closed polls until SceNKWebProcess exits. */
    reset_state();
    add_proc((int)sizeof(struct kinfo_proc), "SceRedisServer");
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    clear_browser_after_sleeps = 3;
    assert(wkal_browser_is_running() == 1);
    assert(wkal_wait_browser_closed(1000u) == 1);
    assert(sleep_calls == 3);
    assert(sleep_total_ms == 300u);

    /* 8. wkal_wait_browser_closed times out cleanly if browser stays alive. */
    reset_state();
    add_proc((int)sizeof(struct kinfo_proc), "SceRedisServer");
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_wait_browser_closed(350u) == 0);
    assert(sleep_total_ms == 350u);

    /* 9. Transient ENOMEM from sysctl retries cleanly instead of false negative. */
    reset_state();
    add_proc((int)sizeof(struct kinfo_proc), "SceRedisServer");
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    sysctl_fail_enomem_count = 2;
    assert(wkal_browser_is_running() == 1);
    assert(sysctl_data_calls == 3);

    /* 10. Persistent sysctl failure returns -1 and does NOT trick wait into
     *     believing the browser already exited. */
    reset_state();
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    sysctl_always_fail_errno = EIO;
    assert(wkal_browser_is_running() == -1);
    assert(wkal_wait_browser_closed(200u) == 0);
    assert(sleep_total_ms == 200u);

    /* 11. Shared wkal_find_pid matches ki_comm or ki_tdname, skips self,
     *     retries ENOMEM, and distinguishes absent (0) from error (-1). */
    reset_state();
    add_proc_ex((int)sizeof(struct kinfo_proc), getpid(), "elfldr.elf", "elfldr.elf");
    assert(wkal_find_pid("elfldr.elf") == 0);

    add_proc_ex((int)sizeof(struct kinfo_proc), 777, "SceSpZeroConf", "elfldr.elf");
    sysctl_fail_enomem_count = 1;
    assert(wkal_find_pid("elfldr.elf") == 777);
    assert(wkal_find_pid("SceSpZeroConf") == 777);
    assert(wkal_find_pid("missing.elf") == 0);

    sysctl_always_fail_errno = EIO;
    assert(wkal_find_pid("elfldr.elf") == -1);

    return 0;
}
