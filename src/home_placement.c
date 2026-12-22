// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * PS5 homescreen placement helper (displayLocation + sortPriority).
 *
 * Updates only the active shortcut's Title ID rows in /system_data/priv/mms/app.db
 * and /system_data/priv/mms/appinfo.db so a profile can:
 *   - live in the Games tab (displayLocation = 138, concepticoninfo = 1162) even
 *     when upgrading in place from an older Media-tab installation, and
 *   - stay pinned at the first game slot via sortPriority < 100 (e.g. 50) without
 *     touching lastAccessTime, SQLite triggers, or the 5-item Keep in Home quota.
 */
#include "home_placement.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WKAL_HOME_PLACEMENT_NO_SQLITE
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sqlite3.h"
#endif

#define WKAL_HP_APP_DB_PATH     "/system_data/priv/mms/app.db"
#define WKAL_HP_APPINFO_DB_PATH "/system_data/priv/mms/appinfo.db"
#define WKAL_HP_HOME_PRIV_DIR   "/system_data/priv/home"
#define WKAL_HP_BUSY_TIMEOUT_MS 10000
#define WKAL_HP_MAX_USERS       32

int wkal_hp_validate_title_id(const char *title_id) {
    if (!title_id) {
        return 0;
    }
    for (int i = 0; i < 9; i++) {
        unsigned char c = (unsigned char)title_id[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            return 0;
        }
    }
    return title_id[9] == '\0';
}

int wkal_hp_concept_disp_location(int disp_location) {
    if (disp_location <= 0) {
        return 0;
    }
    /* Match PS5 Sce.Vsh.Accessor.Db bitfield:
     *   bit 1 (0x002): DISPLAYINFO_SPACE_GAME  -> bit 10 (0x400): TABFILTER_GAME
     *   bit 2 (0x004): DISPLAYINFO_SPACE_MEDIA -> bit 11 (0x800): TABFILTER_APP
     * Examples: 138 (0x8A) -> 1162 (0x48A), 188 (0xBC) -> 2236 (0x8BC). */
    int base = disp_location & ~0xC00;
    if ((base & 0x002) && !(base & 0x004)) {
        return base | 0x400;
    }
    if ((base & 0x004) && !(base & 0x002)) {
        return base | 0x800;
    }
    if ((base & 0x006) == 0x006) {
        return base | 0xC00;
    }
    return disp_location;
}

int wkal_hp_is_safe_table_suffix(const char *suffix) {
    if (!suffix || suffix[0] == '\0') {
        return 0;
    }
    size_t len = 0;
    for (const char *p = suffix; *p; p++, len++) {
        if (*p < '0' || *p > '9') {
            return 0;
        }
    }
    return len >= 1 && len <= 20;
}

char *wkal_hp_patch_field_list_int(const char *json, const char *key, int new_val) {
    if (!json || !key || !key[0]) {
        return NULL;
    }
    size_t key_len = strlen(key);
    if (key_len > 64) {
        return NULL;
    }

    char needle[96];
    int nlen = snprintf(needle, sizeof(needle), "\"key\":\"%s\"", key);
    if (nlen <= 0 || (size_t)nlen >= sizeof(needle)) {
        return NULL;
    }

    const char *hit = strstr(json, needle);
    if (!hit) {
        /* Also tolerate optional whitespace after colon: "key": "<key>" */
        const char *scan = json;
        while ((scan = strstr(scan, "\"key\"")) != NULL) {
            const char *p = scan + 5;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != ':') { scan += 5; continue; }
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '"' && strncmp(p + 1, key, key_len) == 0 && p[1 + key_len] == '"') {
                hit = scan;
                break;
            }
            scan += 5;
        }
        if (!hit) {
            return NULL;
        }
    }

    /* Bound the enclosing JSON object { ... } inside field_list. */
    const char *obj_start = hit;
    while (obj_start > json && *obj_start != '{') {
        obj_start--;
    }
    if (*obj_start != '{') {
        return NULL;
    }
    const char *obj_end = strchr(hit, '}');
    if (!obj_end) {
        return NULL;
    }

    const char *data_key = strstr(obj_start, "\"data\"");
    if (!data_key || data_key >= obj_end) {
        return NULL;
    }
    const char *p = data_key + 6;
    while (p < obj_end && (*p == ' ' || *p == '\t')) {
        p++;
    }
    if (p >= obj_end || *p != ':') {
        return NULL;
    }
    p++;
    while (p < obj_end && (*p == ' ' || *p == '\t')) {
        p++;
    }

    const char *val_start = p;
    if (p < obj_end && *p == '-') {
        p++;
    }
    const char *digits_start = p;
    while (p < obj_end && *p >= '0' && *p <= '9') {
        p++;
    }
    if (p == digits_start) {
        return NULL;
    }
    const char *val_end = p;

    char num_buf[32];
    int num_len = snprintf(num_buf, sizeof(num_buf), "%d", new_val);
    if (num_len <= 0 || (size_t)num_len >= sizeof(num_buf)) {
        return NULL;
    }

    size_t prefix_len = (size_t)(val_start - json);
    size_t suffix_len = strlen(val_end);
    char *out = malloc(prefix_len + (size_t)num_len + suffix_len + 1);
    if (!out) {
        return NULL;
    }
    memcpy(out, json, prefix_len);
    memcpy(out + prefix_len, num_buf, (size_t)num_len);
    memcpy(out + prefix_len + (size_t)num_len, val_end, suffix_len + 1);
    return out;
}

#ifndef WKAL_HOME_PLACEMENT_NO_SQLITE

static int hp_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (err) {
        sqlite3_free(err);
    }
    return (rc == SQLITE_OK) ? 0 : -1;
}

static int hp_query_content_row(sqlite3 *app_db, const char *title_id,
                                int *out_disp, int *out_sort,
                                char *out_cid, size_t cid_sz,
                                char **out_hub_uri) {
    sqlite3_stmt *st = NULL;
    const char *sql =
        "SELECT dispLocation, sortPriority, localConceptId, pprHubAppUri "
        "FROM tbl_contentinfo WHERE titleId = ?;";
    if (sqlite3_prepare_v2(app_db, sql, -1, &st, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
    int found = 0;
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = 1;
        *out_disp = sqlite3_column_int(st, 0);
        *out_sort = sqlite3_column_int(st, 1);
        const char *cid = (const char *)sqlite3_column_text(st, 2);
        if (cid && cid[0]) {
            snprintf(out_cid, cid_sz, "%s", cid);
        } else {
            snprintf(out_cid, cid_sz, "cid:local:%s", title_id);
        }
        if (out_hub_uri) {
            const char *hub = (const char *)sqlite3_column_text(st, 3);
            *out_hub_uri = hub ? strdup(hub) : NULL;
        }
    }
    sqlite3_finalize(st);
    return found ? 0 : 1;
}

static int hp_collect_user_suffixes(sqlite3 *app_db, char uids[WKAL_HP_MAX_USERS][32]) {
    sqlite3_stmt *st = NULL;
    const char *sql =
        "SELECT name FROM sqlite_master "
        "WHERE type='table' AND name LIKE 'tbl_iconinfo_%' AND name NOT LIKE '%_bak';";
    if (sqlite3_prepare_v2(app_db, sql, -1, &st, NULL) != SQLITE_OK) {
        return 0;
    }
    int count = 0;
    while (sqlite3_step(st) == SQLITE_ROW && count < WKAL_HP_MAX_USERS) {
        const char *name = (const char *)sqlite3_column_text(st, 0);
        if (!name || strncmp(name, "tbl_iconinfo_", 13) != 0) {
            continue;
        }
        const char *suffix = name + 13;
        if (!wkal_hp_is_safe_table_suffix(suffix)) {
            continue;
        }
        snprintf(uids[count++], 32, "%s", suffix);
    }
    sqlite3_finalize(st);
    return count;
}

static int hp_query_kv_int(sqlite3 *db, const char *sql, const char *id,
                           const char *key, int *out_val) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(st, 1, id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, key, -1, SQLITE_STATIC);
    int found = 0;
    if (sqlite3_step(st) == SQLITE_ROW) {
        *out_val = sqlite3_column_int(st, 0);
        found = 1;
    }
    sqlite3_finalize(st);
    return found ? 0 : 1;
}

static int hp_check_needs_update(sqlite3 *app_db, sqlite3 *info_db,
                                 char uids[WKAL_HP_MAX_USERS][32], int n_uids,
                                 const char *title_id, const char *cid,
                                 int cur_disp, int cur_sort,
                                 int disp_location, int concept_disp,
                                 int sort_priority) {
    if (disp_location > 0 && cur_disp != disp_location) {
        return 1;
    }
    if (sort_priority > 0 && cur_sort != sort_priority) {
        return 1;
    }

    /* Check tbl_conceptmetadata */
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(app_db,
            "SELECT dispLocation, sortPriority FROM tbl_conceptmetadata WHERE localConceptId = ?;",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, cid, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            if (disp_location > 0 && sqlite3_column_int(st, 0) != disp_location) {
                sqlite3_finalize(st);
                return 1;
            }
            if (sort_priority > 0 && sqlite3_column_int(st, 1) != sort_priority) {
                sqlite3_finalize(st);
                return 1;
            }
        }
        sqlite3_finalize(st);
    }

    /* Check per-user icon & concepticon tables for dispLocation */
    if (disp_location > 0) {
        for (int i = 0; i < n_uids; i++) {
            char *q = sqlite3_mprintf(
                "SELECT dispLocation FROM tbl_iconinfo_%s WHERE titleId = ?;", uids[i]);
            if (q && sqlite3_prepare_v2(app_db, q, -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
                if (sqlite3_step(st) == SQLITE_ROW &&
                    sqlite3_column_int(st, 0) != disp_location) {
                    sqlite3_finalize(st);
                    sqlite3_free(q);
                    return 1;
                }
                sqlite3_finalize(st);
            }
            sqlite3_free(q);

            q = sqlite3_mprintf(
                "SELECT dispLocation FROM tbl_concepticoninfo_%s WHERE primaryTitleId = ? OR localConceptId = ?;",
                uids[i]);
            if (q && sqlite3_prepare_v2(app_db, q, -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
                sqlite3_bind_text(st, 2, cid, -1, SQLITE_STATIC);
                if (sqlite3_step(st) == SQLITE_ROW &&
                    sqlite3_column_int(st, 0) != concept_disp) {
                    sqlite3_finalize(st);
                    sqlite3_free(q);
                    return 1;
                }
                sqlite3_finalize(st);
            }
            sqlite3_free(q);
        }
    }

    /* Check appinfo.db keys */
    if (info_db) {
        int val = 0;
        if (disp_location > 0) {
            if (hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_appinfo WHERE titleId = ? AND key = ?;",
                    title_id, "DISPLAYLOCATION", &val) == 0 && val != disp_location) {
                return 1;
            }
            if (hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_conceptinfo WHERE local_concept_id = ? AND key = ?;",
                    cid, "display_location", &val) == 0 && val != disp_location) {
                return 1;
            }
        }
        if (sort_priority > 0) {
            if (hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_appinfo WHERE titleId = ? AND key = ?;",
                    title_id, "_sort_priority", &val) == 0 && val != sort_priority) {
                return 1;
            }
            if (hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_conceptinfo WHERE local_concept_id = ? AND key = ?;",
                    cid, "sort_priority", &val) == 0 && val != sort_priority) {
                return 1;
            }
        }
    }

    return 0;
}

int wkal_home_placement_apply_paths(const char *app_db_path,
                                    const char *appinfo_db_path,
                                    const char *title_id,
                                    int disp_location,
                                    int sort_priority) {
    if (!app_db_path || !wkal_hp_validate_title_id(title_id)) {
        return WKAL_HP_ERR_INVALID;
    }
    if (disp_location < 0 || disp_location > 65535 ||
        sort_priority < 0 || sort_priority > 999) {
        return WKAL_HP_ERR_INVALID;
    }
    if (disp_location == 0 && sort_priority == 0) {
        return WKAL_HP_UNCHANGED;
    }

    sqlite3 *app_db = NULL;
    sqlite3 *info_db = NULL;
    char *hub_uri = NULL;
    char *cjson = NULL;
    char *patched_cjson = NULL;
    int rc = WKAL_HP_ERR_DB;

    if (sqlite3_open_v2(app_db_path, &app_db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        goto out;
    }
    sqlite3_busy_timeout(app_db, WKAL_HP_BUSY_TIMEOUT_MS);
    hp_exec(app_db, "PRAGMA temp_store=MEMORY;");

    if (appinfo_db_path && appinfo_db_path[0]) {
        if (sqlite3_open_v2(appinfo_db_path, &info_db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK) {
            sqlite3_busy_timeout(info_db, WKAL_HP_BUSY_TIMEOUT_MS);
            hp_exec(info_db, "PRAGMA temp_store=MEMORY;");
        } else {
            if (info_db) {
                sqlite3_close(info_db);
                info_db = NULL;
            }
        }
    }

    /* Wait briefly if SceAppInstUtil just registered the title. */
    int cur_disp = 0, cur_sort = 0;
    char cid[64] = {0};
    int found = 0;
    for (int attempt = 0; attempt < 8; attempt++) {
        free(hub_uri);
        hub_uri = NULL;
        int qrc = hp_query_content_row(app_db, title_id, &cur_disp, &cur_sort,
                                       cid, sizeof(cid), &hub_uri);
        if (qrc == 0) {
            found = 1;
            break;
        }
        if (qrc < 0) {
            goto out;
        }
        usleep(250000);
    }
    if (!found) {
        rc = WKAL_HP_ERR_NOT_FOUND;
        goto out;
    }

    char uids[WKAL_HP_MAX_USERS][32];
    int n_uids = hp_collect_user_suffixes(app_db, uids);
    int concept_disp = wkal_hp_concept_disp_location(disp_location);

    if (!hp_check_needs_update(app_db, info_db, uids, n_uids, title_id, cid,
                               cur_disp, cur_sort, disp_location, concept_disp,
                               sort_priority)) {
        rc = WKAL_HP_UNCHANGED;
        goto out;
    }

    /* Determine whether a Media->Games upgrade also needs hubAppUri updated. */
    char desired_hub[96] = {0};
    int update_hub = 0;
    if (disp_location > 0 && (disp_location & 0x002) && !(disp_location & 0x004) &&
        hub_uri && strncmp(hub_uri, "psmediahub:", 11) == 0) {
        snprintf(desired_hub, sizeof(desired_hub), "pshome:gamehub?titleId=%s", title_id);
        update_hub = 1;
    }

    /* Read and patch ConceptInfoJson if present. */
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(app_db,
            "SELECT ConceptInfoJson FROM tbl_conceptmetadata WHERE localConceptId = ?;",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, cid, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            const char *s = (const char *)sqlite3_column_text(st, 0);
            if (s) {
                cjson = strdup(s);
            }
        }
        sqlite3_finalize(st);
    }
    if (cjson) {
        char *cur = cjson;
        char *tmp = NULL;
        if (disp_location > 0) {
            tmp = wkal_hp_patch_field_list_int(cur, "display_location", disp_location);
            if (tmp) {
                if (cur != cjson) free(cur);
                cur = tmp;
            }
        }
        if (sort_priority > 0) {
            tmp = wkal_hp_patch_field_list_int(cur, "sort_priority", sort_priority);
            if (tmp) {
                if (cur != cjson) free(cur);
                cur = tmp;
            }
        }
        if (cur != cjson) {
            patched_cjson = cur;
        }
    }

    /* 1. Atomic transaction on app.db */
    if (hp_exec(app_db, "BEGIN IMMEDIATE;") != 0) {
        goto out;
    }

    if (disp_location > 0) {
        char *q = sqlite3_mprintf(
            "UPDATE tbl_contentinfo SET dispLocation = %d, "
            "AppInfoJson = CASE WHEN json_valid(AppInfoJson) "
            "THEN json_set(AppInfoJson, '$.DISPLAYLOCATION', %d) ELSE AppInfoJson END "
            "WHERE titleId = %Q;",
            disp_location, disp_location, title_id);
        int r = q ? hp_exec(app_db, q) : -1;
        sqlite3_free(q);
        if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }

        if (update_hub) {
            q = sqlite3_mprintf(
                "UPDATE tbl_contentinfo SET pprHubAppUri = %Q, "
                "AppInfoJson = CASE WHEN json_valid(AppInfoJson) "
                "THEN json_set(AppInfoJson, '$.HUBAPP_URI', %Q) ELSE AppInfoJson END "
                "WHERE titleId = %Q;",
                desired_hub, desired_hub, title_id);
            r = q ? hp_exec(app_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
        }

        q = sqlite3_mprintf(
            "UPDATE tbl_conceptmetadata SET dispLocation = %d WHERE localConceptId = %Q;",
            disp_location, cid);
        r = q ? hp_exec(app_db, q) : -1;
        sqlite3_free(q);
        if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }

        for (int i = 0; i < n_uids; i++) {
            q = sqlite3_mprintf(
                "UPDATE tbl_iconinfo_%s SET dispLocation = %d, visible = 1 WHERE titleId = %Q;"
                "UPDATE tbl_concepticoninfo_%s SET dispLocation = %d, validFlag = 1 "
                "WHERE primaryTitleId = %Q OR localConceptId = %Q;",
                uids[i], disp_location, title_id,
                uids[i], concept_disp, title_id, cid);
            r = q ? hp_exec(app_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }

            if (update_hub) {
                q = sqlite3_mprintf(
                    "UPDATE tbl_iconinfo_%s SET hubAppUri = %Q WHERE titleId = %Q;"
                    "UPDATE tbl_concepticoninfo_%s SET hubAppUri = %Q "
                    "WHERE primaryTitleId = %Q OR localConceptId = %Q;",
                    uids[i], desired_hub, title_id,
                    uids[i], desired_hub, title_id, cid);
                r = q ? hp_exec(app_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
            }
        }
    }

    if (sort_priority > 0) {
        char *q = sqlite3_mprintf(
            "UPDATE tbl_contentinfo SET sortPriority = %d, "
            "AppInfoJson = CASE WHEN json_valid(AppInfoJson) "
            "THEN json_set(AppInfoJson, '$._sort_priority', %d) ELSE AppInfoJson END "
            "WHERE titleId = %Q;",
            sort_priority, sort_priority, title_id);
        int r = q ? hp_exec(app_db, q) : -1;
        sqlite3_free(q);
        if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }

        q = sqlite3_mprintf(
            "UPDATE tbl_conceptmetadata SET sortPriority = %d WHERE localConceptId = %Q;",
            sort_priority, cid);
        r = q ? hp_exec(app_db, q) : -1;
        sqlite3_free(q);
        if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
    }

    if (patched_cjson) {
        char *q = sqlite3_mprintf(
            "UPDATE tbl_conceptmetadata SET ConceptInfoJson = %Q WHERE localConceptId = %Q;",
            patched_cjson, cid);
        int r = q ? hp_exec(app_db, q) : -1;
        sqlite3_free(q);
        if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
    }

    if (hp_exec(app_db, "COMMIT;") != 0) {
        hp_exec(app_db, "ROLLBACK;");
        goto out;
    }

    /* 2. Atomic transaction on appinfo.db (if present) */
    if (info_db) {
        if (hp_exec(info_db, "BEGIN IMMEDIATE;") != 0) {
            goto out;
        }
        if (disp_location > 0) {
            char *q = sqlite3_mprintf(
                "UPDATE tbl_appinfo SET val = %d WHERE titleId = %Q AND key = 'DISPLAYLOCATION';"
                "UPDATE tbl_conceptinfo SET val = %d WHERE local_concept_id = %Q AND key = 'display_location';",
                disp_location, title_id, disp_location, cid);
            int r = q ? hp_exec(info_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }

            if (update_hub) {
                q = sqlite3_mprintf(
                    "UPDATE tbl_appinfo SET val = %Q WHERE titleId = %Q AND key = 'HUBAPP_URI';"
                    "UPDATE tbl_conceptinfo SET val = %Q WHERE local_concept_id = %Q AND key = 'hubapp_uri';",
                    desired_hub, title_id, desired_hub, cid);
                r = q ? hp_exec(info_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
            }
        }
        if (sort_priority > 0) {
            char *q = sqlite3_mprintf(
                "UPDATE tbl_appinfo SET val = %d WHERE titleId = %Q AND key = '_sort_priority';"
                "UPDATE tbl_conceptinfo SET val = %d WHERE local_concept_id = %Q AND key = 'sort_priority';",
                sort_priority, title_id, sort_priority, cid);
            int r = q ? hp_exec(info_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
        }
        if (hp_exec(info_db, "COMMIT;") != 0) {
            hp_exec(info_db, "ROLLBACK;");
            goto out;
        }
    }

    rc = WKAL_HP_APPLIED;

out:
    free(hub_uri);
    free(cjson);
    free(patched_cjson);
    if (info_db) {
        sqlite3_close(info_db);
    }
    if (app_db) {
        sqlite3_close(app_db);
    }
    return rc;
}

static void hp_clear_asi_query_cache(const char *home_priv_dir) {
    if (!home_priv_dir || !home_priv_dir[0]) {
        return;
    }
    DIR *d = opendir(home_priv_dir);
    if (!d) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        /* PS5 home profile directories are hex user IDs (e.g. 179a0cd8). */
        int safe = 1;
        size_t nlen = 0;
        for (const char *p = de->d_name; *p; p++, nlen++) {
            if (!isxdigit((unsigned char)*p)) {
                safe = 0;
                break;
            }
        }
        if (!safe || nlen == 0 || nlen > 16) {
            continue;
        }
        char db_path[256];
        int n = snprintf(db_path, sizeof(db_path),
                         "%s/%s/nobackup/rnps/NPXS40002/asi_sqlite.db",
                         home_priv_dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(db_path)) {
            continue;
        }
        struct stat st;
        if (stat(db_path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        sqlite3 *asi = NULL;
        if (sqlite3_open_v2(db_path, &asi, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK) {
            sqlite3_busy_timeout(asi, WKAL_HP_BUSY_TIMEOUT_MS);
            hp_exec(asi, "PRAGMA temp_store=MEMORY;");
            if (hp_exec(asi, "BEGIN IMMEDIATE;") == 0) {
                if (hp_exec(asi,
                        "DELETE FROM table_key_value WHERE key LIKE '%rnps-home-ui:query-cache:%';") == 0) {
                    if (hp_exec(asi, "COMMIT;") != 0) {
                        hp_exec(asi, "ROLLBACK;");
                    }
                } else {
                    hp_exec(asi, "ROLLBACK;");
                }
            }
        }
        if (asi) {
            sqlite3_close(asi);
        }
    }
    closedir(d);
}

int wkal_home_placement_apply(const char *title_id,
                              int disp_location,
                              int sort_priority) {
    int rc = wkal_home_placement_apply_paths(WKAL_HP_APP_DB_PATH,
                                             WKAL_HP_APPINFO_DB_PATH,
                                             title_id,
                                             disp_location,
                                             sort_priority);
    if (rc == WKAL_HP_APPLIED) {
        /* Drop any stale NPXS40002 fast-boot experience list so the very next
         * boot picks up the updated tab and sortPriority immediately. */
        hp_clear_asi_query_cache(WKAL_HP_HOME_PRIV_DIR);
    }
    return rc;
}

#endif /* !WKAL_HOME_PLACEMENT_NO_SQLITE */
