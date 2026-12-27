// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * PS5 homescreen placement helper (displayLocation + sortPriority).
 *
 * Keeps shortcut displayLocation and sortPriority synchronized across
 * /system_data/priv/mms/app.db and /system_data/priv/mms/appinfo.db for the
 * active profile's Title ID only.
 */
#pragma once

#include <stddef.h>

enum wkal_hp_result {
    WKAL_HP_APPLIED = 0,
    WKAL_HP_UNCHANGED = 1,
    WKAL_HP_ERR_INVALID = -1,
    WKAL_HP_ERR_DB = -2,
    WKAL_HP_ERR_NOT_FOUND = -3,
};

/* Pure helpers (host-testable without SQLite). */
int wkal_hp_validate_title_id(const char *title_id);
int wkal_hp_concept_disp_location(int disp_location);
int wkal_hp_is_safe_table_suffix(const char *suffix);
char *wkal_hp_patch_field_list_int(const char *json, const char *key, int new_val);
char *wkal_hp_patch_field_list_str(const char *json, const char *key, const char *new_val);

#ifndef WKAL_HOME_PLACEMENT_NO_SQLITE
/* Apply placement against arbitrary DB paths (used by host tests). */
int wkal_home_placement_apply_paths(const char *app_db_path,
                                    const char *appinfo_db_path,
                                    const char *title_id,
                                    int disp_location,
                                    int sort_priority);

/* Apply placement against the PS5 MMS databases. */
int wkal_home_placement_apply(const char *title_id,
                              int disp_location,
                              int sort_priority);

/* Clear NPXS40002's fast-boot AsyncStorage query cache under a home root dir
 * (e.g. /system_data/priv/home) so an in-place HomeUI reload reads app.db. */
void wkal_home_clear_query_cache_dir(const char *home_priv_dir);
void wkal_home_clear_query_cache(void);
#endif
