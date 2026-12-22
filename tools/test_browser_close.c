#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "browser_close_test_stubs.h"
#include "browser_close.h"

typedef struct {
    unsigned int size;
    uint32_t userId;
} TestUriParam;

static struct kinfo_proc fake_procs[4];
static size_t fake_proc_count = 0;

static int load_module_calls = 0;
static int load_module_ret = 42;
static char last_module_path[256];

static int user_init_calls = 0;
static int fg_user_value = 0x10000001;
static int initial_user_value = 0x20000002;

static int ui_init_calls = 0;
static int ui_launch_calls = 0;
static int ui_launch_ret = 0;
static char last_uri[256];
static TestUriParam last_param;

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
    if (oldp == NULL) {
        *oldlenp = needed;
        return 0;
    }
    if (*oldlenp < needed)
        return -1;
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
    return 0;
}

int sceUserServiceGetInitialUser(int *userId) {
    *userId = initial_user_value;
    return 0;
}

static void reset_state(void) {
    memset(fake_procs, 0, sizeof(fake_procs));
    fake_proc_count = 0;
    load_module_calls = 0;
    load_module_ret = 42;
    last_module_path[0] = '\0';
    user_init_calls = 0;
    fg_user_value = 0x10000001;
    initial_user_value = 0x20000002;
    ui_init_calls = 0;
    ui_launch_calls = 0;
    ui_launch_ret = 0;
    last_uri[0] = '\0';
    memset(&last_param, 0, sizeof(last_param));
}

static void add_proc(int structsize, const char *comm) {
    struct kinfo_proc *ki = &fake_procs[fake_proc_count++];
    ki->ki_structsize = structsize;
    snprintf(ki->ki_comm, sizeof(ki->ki_comm), "%s", comm);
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

    /* 3. Foreground user 0 falls back to initial user. */
    reset_state();
    fg_user_value = 0;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 1);
    assert(last_param.userId == 0x20000002u);

    /* 4. Module load failure propagates -1. */
    reset_state();
    load_module_ret = -1;
    add_proc((int)sizeof(struct kinfo_proc), "SceNKWebProcess");
    assert(wkal_close_browser() == -1);
    assert(ui_launch_calls == 0);

    /* 5. Corrupt zero-size kinfo_proc stops safely instead of looping. */
    reset_state();
    add_proc(0, "SceNKWebProcess");
    assert(wkal_close_browser() == 0);
    assert(ui_launch_calls == 0);

    return 0;
}
