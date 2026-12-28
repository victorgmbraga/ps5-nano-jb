// SPDX-License-Identifier: GPL-3.0-or-later
/* Synchronize a bundled payload's homescreen/notification icon on upgrade.
 *
 * Fresh installs receive the patched icon directly from the staged payload ELF
 * (tools/patch_elf_icon.py). Existing consoles where FAKE10101 or smp_icon.png
 * already exist on disk are skipped by ShadowMount+'s own first-run check, so
 * this helper updates the on-disk icon0.png, re-registers the title via
 * SceAppInstUtil, ensures /user/appmeta/<title_id>/icon0.png matches, and
 * refreshes the notification icon if present.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "shell_icon_sync.h"

static int valid_title_id(const char *tid) {
    if (!tid)
        return 0;
    for (int i = 0; i < 9; i++) {
        unsigned char c = (unsigned char)tid[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return 0;
    }
    if (tid[9] != '\0')
        return 0;
    if (strncmp(tid, "NPXS", 4) == 0)
        return 0;
    return 1;
}

static int file_differs(const char *path, const uint8_t *expected, size_t size) {
    int open_flags = O_RDONLY;
#ifdef O_NOFOLLOW
    open_flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int fd = open(path, open_flags);
    if (fd < 0)
        return 1;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size != (uint64_t)size) {
        close(fd);
        return 1;
    }

    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return 1;
    }

    uint8_t *buf = (uint8_t *)malloc(size);
    if (!buf) {
        fclose(f);
        return 1;
    }

    size_t got = fread(buf, 1, size, f);
    int io_err = ferror(f);
    fclose(f);
    if (io_err || got != size) {
        free(buf);
        return 1;
    }

    int diff = memcmp(buf, expected, size) != 0;
    free(buf);
    return diff;
}

static int write_bytes(const char *path, const uint8_t *data, size_t size) {
    struct stat st;
    if (lstat(path, &st) == 0 && !S_ISREG(st.st_mode))
        return -1; /* Refuse to overwrite symlinks or non-regular files */

    char tmp_path[384];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp_path))
        return -1;
    if (lstat(tmp_path, &st) == 0 && !S_ISREG(st.st_mode))
        return -1;

    int open_flags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_NOFOLLOW
    open_flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int fd = open(tmp_path, open_flags, 0644);
    if (fd < 0)
        return -1;

    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        (void)unlink(tmp_path);
        return -1;
    }
    size_t written = fwrite(data, 1, size, f);
    int io_err = ferror(f);
    if (!io_err && written == size && fflush(f) != 0)
        io_err = 1;
    if (!io_err && written == size &&
        fsync(fileno(f)) != 0 &&
        errno != EINVAL && errno != ENOTSUP && errno != EROFS)
        io_err = 1;
    if (fclose(f) != 0 || io_err || written != size) {
        (void)unlink(tmp_path);
        return -1;
    }
    if (rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        return -1;
    }
    return 0;
}

static int dir_exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int wkal_shell_icon_sync_at(const char *apps_root,
                            const char *appmeta_root,
                            const char *title_id,
                            const char *notify_icon_path,
                            const uint8_t *icon_data,
                            size_t icon_size,
                            wkal_shell_icon_register_fn register_fn) {
    if (!apps_root || !valid_title_id(title_id) ||
        !icon_data || icon_size == 0) {
        return WKAL_SHELL_ICON_FAILED;
    }

    int updated = 0;
    int had_error = 0;

    char param_path[320];
    char icon_path[320];
    char apps_dir_slash[256];
    int n_param = snprintf(param_path, sizeof(param_path), "%s/%s/sce_sys/param.json",
                           apps_root, title_id);
    int n_icon = snprintf(icon_path, sizeof(icon_path), "%s/%s/sce_sys/icon0.png",
                          apps_root, title_id);
    int n_apps = snprintf(apps_dir_slash, sizeof(apps_dir_slash), "%s/", apps_root);
    if (n_param <= 0 || (size_t)n_param >= sizeof(param_path) ||
        n_icon <= 0 || (size_t)n_icon >= sizeof(icon_path) ||
        n_apps <= 0 || (size_t)n_apps >= sizeof(apps_dir_slash)) {
        return WKAL_SHELL_ICON_FAILED;
    }

    struct stat st;
    if (lstat(param_path, &st) == 0 && S_ISREG(st.st_mode)) {
        char meta_dir[320] = "";
        char meta_icon_path[320] = "";
        int has_meta_dir = 0;
        if (appmeta_root && appmeta_root[0] != '\0') {
            int n_mdir = snprintf(meta_dir, sizeof(meta_dir), "%s/%s",
                                  appmeta_root, title_id);
            int n_micon = snprintf(meta_icon_path, sizeof(meta_icon_path),
                                   "%s/%s/icon0.png", appmeta_root, title_id);
            if (n_mdir <= 0 || (size_t)n_mdir >= sizeof(meta_dir) ||
                n_micon <= 0 || (size_t)n_micon >= sizeof(meta_icon_path)) {
                return WKAL_SHELL_ICON_FAILED;
            }
            has_meta_dir = dir_exists(meta_dir);
        }

        int app_needs_sync = file_differs(icon_path, icon_data, icon_size);
        int meta_needs_sync = has_meta_dir &&
                              file_differs(meta_icon_path, icon_data, icon_size);

        if (app_needs_sync || meta_needs_sync) {
            if (app_needs_sync && write_bytes(icon_path, icon_data, icon_size) != 0) {
                had_error = 1;
            } else {
                updated = 1;
                if (register_fn) {
                    (void)register_fn(title_id, apps_dir_slash);
                }
                if (has_meta_dir && file_differs(meta_icon_path, icon_data, icon_size)) {
                    if (write_bytes(meta_icon_path, icon_data, icon_size) != 0) {
                        had_error = 1;
                    }
                }
            }
        }
    }

    if (notify_icon_path && notify_icon_path[0] != '\0') {
        if (lstat(notify_icon_path, &st) == 0) {
            if (!S_ISREG(st.st_mode)) {
                had_error = 1;
            } else if (file_differs(notify_icon_path, icon_data, icon_size)) {
                if (write_bytes(notify_icon_path, icon_data, icon_size) != 0) {
                    had_error = 1;
                } else {
                    updated = 1;
                }
            }
        }
    }

    if (had_error)
        return WKAL_SHELL_ICON_FAILED;
    return updated ? WKAL_SHELL_ICON_UPDATED : WKAL_SHELL_ICON_UNCHANGED;
}

#ifndef WKAL_SHELL_ICON_HOST_TEST

#include <ps5/kernel.h>

#include "installer_support.h"
#include "wkali.h"

#if WKAL_HAS_SHELL_ICON

#define WKAL_INCASSET(name, file)                                              \
    __asm__(".section .rodata\n"                                               \
            ".global " #name "\n"                                              \
            ".global " #name "_end\n"                                          \
            ".global " #name "_size\n"                                         \
            ".align 16\n" #name ":\n"                                          \
            ".incbin \"" file "\"\n" #name "_end:\n"                           \
            ".balign 8\n" #name "_size:\n"                                     \
            ".quad " #name "_end - " #name "\n"                                \
            ".previous\n");                                                    \
    extern const uint8_t name[];                                               \
    extern const size_t name##_size;

WKAL_INCASSET(wkal_shell_icon0_png, WKAL_SHELL_ICON_PNG);

int sceAppInstUtilInitialize(void);
int sceAppInstUtilTerminate(void);
int sceAppInstUtilAppInstallAll(void *);

static int ps5_register_title_dir(const char *title_id, const char *apps_dir) {
    int err = sceAppInstUtilInitialize();
    if (err != 0) {
        installer_log("[WKALI] shell_icon_sync: sceAppInstUtilInitialize failed: 0x%08X\n",
                      (unsigned)err);
        return err;
    }

    int (*install_title_dir)(const char *, const char *, void *) = NULL;
    uint32_t handle = 0;
    if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle)) {
        install_title_dir =
            (void *)kernel_dynlib_resolve(-1, handle, "Wudg3Xe3heE");
    }

    if (install_title_dir) {
        err = install_title_dir(title_id, apps_dir, 0);
    } else {
        err = sceAppInstUtilAppInstallAll(0);
    }

    sceAppInstUtilTerminate();
    if (err != 0 && (unsigned)err != 0x80990002u) {
        installer_log("[WKALI] shell_icon_sync: AppInstallTitleDir(%s) returned 0x%08X\n",
                      title_id, (unsigned)err);
    }
    return err;
}

int wkal_shell_icon_sync(void) {
    return wkal_shell_icon_sync_at("/user/app",
                                   "/user/appmeta",
                                   WKAL_SHELL_ICON_TITLE_ID,
                                   WKAL_SHELL_ICON_NOTIFY_PATH,
                                   wkal_shell_icon0_png,
                                   wkal_shell_icon0_png_size,
                                   ps5_register_title_dir);
}

#else

int wkal_shell_icon_sync(void) {
    return WKAL_SHELL_ICON_UNCHANGED;
}

#endif /* WKAL_HAS_SHELL_ICON */

#endif /* WKAL_SHELL_ICON_HOST_TEST */
