#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
/* Synchronize a bundled payload's homescreen and notification icon (e.g.
 * ShadowMount+'s FAKE10101 tile and /user/data/shadowmount/smp_icon.png) when
 * upgrading an existing console installation. */

#include <stddef.h>
#include <stdint.h>

enum {
    WKAL_SHELL_ICON_FAILED    = -1,
    WKAL_SHELL_ICON_UNCHANGED = 0,
    WKAL_SHELL_ICON_UPDATED   = 1,
};

typedef int (*wkal_shell_icon_register_fn)(const char *title_id, const char *apps_dir);

int wkal_shell_icon_sync_at(const char *apps_root,
                            const char *appmeta_root,
                            const char *title_id,
                            const char *notify_icon_path,
                            const uint8_t *icon_data,
                            size_t icon_size,
                            wkal_shell_icon_register_fn register_fn);

#ifndef WKAL_SHELL_ICON_HOST_TEST
int wkal_shell_icon_sync(void);
#endif
