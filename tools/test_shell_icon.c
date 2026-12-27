// SPDX-License-Identifier: GPL-3.0-or-later
/* Host unit tests for src/shell_icon_sync.c. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "shell_icon_sync.h"

static int g_register_calls = 0;
static char g_last_tid[32] = "";
static char g_last_dir[256] = "";
static int g_register_updates_meta = 0;
static char g_meta_icon_path[512] = "";
static const uint8_t *g_new_icon = NULL;
static size_t g_new_icon_size = 0;

static void write_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(data, 1, len, f) == len);
    assert(fclose(f) == 0);
}

static void assert_file_equals(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    uint8_t buf[128];
    assert(len <= sizeof(buf));
    size_t got = fread(buf, 1, sizeof(buf), f);
    assert(fclose(f) == 0);
    assert(got == len);
    assert(memcmp(buf, data, len) == 0);
}

static int fake_register(const char *title_id, const char *apps_dir) {
    g_register_calls++;
    snprintf(g_last_tid, sizeof(g_last_tid), "%s", title_id);
    snprintf(g_last_dir, sizeof(g_last_dir), "%s", apps_dir);
    if (g_register_updates_meta && g_meta_icon_path[0] != '\0') {
        write_file(g_meta_icon_path, g_new_icon, g_new_icon_size);
    }
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *root = argv[1];

    const uint8_t old_icon[] = "OLD-WIZARD-HAT-PNG";
    const uint8_t new_icon[] = "NEW-NANO-STYLE-PNG-512";
    g_new_icon = new_icon;
    g_new_icon_size = sizeof(new_icon);

    char apps[384], meta[384], data_dir[384], notify_icon[448];
    char app_dir[448], sce_sys[480], param_path[512], icon_path[512], meta_dir[448];
    snprintf(apps, sizeof(apps), "%s/app", root);
    snprintf(meta, sizeof(meta), "%s/appmeta", root);
    snprintf(data_dir, sizeof(data_dir), "%s/shadowmount", root);
    snprintf(notify_icon, sizeof(notify_icon), "%s/smp_icon.png", data_dir);
    snprintf(app_dir, sizeof(app_dir), "%s/FAKE10101", apps);
    snprintf(sce_sys, sizeof(sce_sys), "%s/sce_sys", app_dir);
    snprintf(param_path, sizeof(param_path), "%s/param.json", sce_sys);
    snprintf(icon_path, sizeof(icon_path), "%s/icon0.png", sce_sys);
    snprintf(meta_dir, sizeof(meta_dir), "%s/FAKE10101", meta);
    snprintf(g_meta_icon_path, sizeof(g_meta_icon_path), "%s/icon0.png", meta_dir);

    assert(mkdir(apps, 0755) == 0);
    assert(mkdir(meta, 0755) == 0);
    assert(mkdir(data_dir, 0755) == 0);

    /* 1. Fresh console: FAKE10101 and smp_icon.png do not exist -> unchanged no-op. */
    int rc = wkal_shell_icon_sync_at(apps, meta, "FAKE10101", notify_icon,
                                     new_icon, sizeof(new_icon), fake_register);
    assert(rc == WKAL_SHELL_ICON_UNCHANGED);
    assert(g_register_calls == 0);

    struct stat st;
    assert(stat(app_dir, &st) != 0);
    assert(stat(notify_icon, &st) != 0);

    /* 2. Existing install: old icon in app, appmeta, and smp_icon.png.
     *    register_fn does NOT update appmeta (simulating 0x80990002) -> fallback syncs appmeta too. */
    assert(mkdir(app_dir, 0755) == 0);
    assert(mkdir(sce_sys, 0755) == 0);
    assert(mkdir(meta_dir, 0755) == 0);
    write_file(param_path, "{\"titleId\":\"FAKE10101\"}", 23);
    write_file(icon_path, old_icon, sizeof(old_icon));
    write_file(g_meta_icon_path, old_icon, sizeof(old_icon));
    write_file(notify_icon, old_icon, sizeof(old_icon));

    g_register_updates_meta = 0;
    rc = wkal_shell_icon_sync_at(apps, meta, "FAKE10101", notify_icon,
                                 new_icon, sizeof(new_icon), fake_register);
    assert(rc == WKAL_SHELL_ICON_UPDATED);
    assert(g_register_calls == 1);
    assert(strcmp(g_last_tid, "FAKE10101") == 0);
    assert_file_equals(icon_path, new_icon, sizeof(new_icon));
    assert_file_equals(g_meta_icon_path, new_icon, sizeof(new_icon));
    assert_file_equals(notify_icon, new_icon, sizeof(new_icon));

    /* 3. Idempotent re-run: everything already matches -> unchanged, no re-register. */
    rc = wkal_shell_icon_sync_at(apps, meta, "FAKE10101", notify_icon,
                                 new_icon, sizeof(new_icon), fake_register);
    assert(rc == WKAL_SHELL_ICON_UNCHANGED);
    assert(g_register_calls == 1);

    /* 4. Stale appmeta only (e.g. previous install updated app/ but not appmeta/) -> syncs again. */
    write_file(g_meta_icon_path, old_icon, sizeof(old_icon));
    g_register_updates_meta = 1;
    rc = wkal_shell_icon_sync_at(apps, meta, "FAKE10101", notify_icon,
                                 new_icon, sizeof(new_icon), fake_register);
    assert(rc == WKAL_SHELL_ICON_UPDATED);
    assert(g_register_calls == 2);
    assert_file_equals(g_meta_icon_path, new_icon, sizeof(new_icon));

    /* 5. Symlink at notify_icon_path must be rejected without modifying target. */
    char target_file[512];
    snprintf(target_file, sizeof(target_file), "%s/symlink_target.txt", data_dir);
    write_file(target_file, "KEEP-ME", 7);
    assert(unlink(notify_icon) == 0);
    assert(symlink(target_file, notify_icon) == 0);
    rc = wkal_shell_icon_sync_at(apps, meta, "FAKE10101", notify_icon,
                                 new_icon, sizeof(new_icon), fake_register);
    assert(rc == WKAL_SHELL_ICON_FAILED);
    assert_file_equals(target_file, "KEEP-ME", 7);
    assert(unlink(notify_icon) == 0);
    write_file(notify_icon, new_icon, sizeof(new_icon));

    /* 6. Invalid arguments, traversal/NPXS title IDs, and overlong paths fail safely. */
    assert(wkal_shell_icon_sync_at(apps, meta, "BAD", notify_icon,
                                   new_icon, sizeof(new_icon), fake_register) == WKAL_SHELL_ICON_FAILED);
    assert(wkal_shell_icon_sync_at(apps, meta, "../etc/..", notify_icon,
                                   new_icon, sizeof(new_icon), fake_register) == WKAL_SHELL_ICON_FAILED);
    assert(wkal_shell_icon_sync_at(apps, meta, "NPXS40001", notify_icon,
                                   new_icon, sizeof(new_icon), fake_register) == WKAL_SHELL_ICON_FAILED);
    assert(wkal_shell_icon_sync_at(apps, meta, "FAKE10101", notify_icon,
                                   NULL, 0, fake_register) == WKAL_SHELL_ICON_FAILED);
    char huge_root[400];
    memset(huge_root, 'a', sizeof(huge_root) - 1);
    huge_root[sizeof(huge_root) - 1] = '\0';
    assert(wkal_shell_icon_sync_at(huge_root, meta, "FAKE10101", notify_icon,
                                   new_icon, sizeof(new_icon), fake_register) == WKAL_SHELL_ICON_FAILED);

    return 0;
}
