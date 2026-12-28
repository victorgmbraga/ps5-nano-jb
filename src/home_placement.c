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
#include <errno.h>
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

static int hp_find_field_list_object(const char *json, const char *key,
                                     const char **out_obj_start,
                                     const char **out_obj_end) {
    if (!json || !key || !key[0]) {
        return 0;
    }
    size_t key_len = strlen(key);
    if (key_len > 64) {
        return 0;
    }

    char needle[96];
    int nlen = snprintf(needle, sizeof(needle), "\"key\":\"%s\"", key);
    if (nlen <= 0 || (size_t)nlen >= sizeof(needle)) {
        return 0;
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
            return 0;
        }
    }

    /* Bound the enclosing JSON object { ... } inside field_list, ignoring
     * braces inside quoted strings. */
    const char *obj_start = NULL;
    int in_str = 0;
    for (const char *q = json; q < hit; q++) {
        if (in_str) {
            if (*q == '\\' && q + 1 < hit) {
                q++;
            } else if (*q == '"') {
                in_str = 0;
            }
        } else if (*q == '"') {
            in_str = 1;
        } else if (*q == '{') {
            obj_start = q;
        }
    }
    if (!obj_start) {
        return 0;
    }
    const char *obj_end = NULL;
    in_str = 0;
    for (const char *q = obj_start + 1; *q; q++) {
        if (in_str) {
            if (*q == '\\' && q[1]) {
                q++;
            } else if (*q == '"') {
                in_str = 0;
            }
        } else if (*q == '"') {
            in_str = 1;
        } else if (*q == '}') {
            obj_end = q;
            break;
        }
    }
    if (!obj_end || obj_end <= hit) {
        return 0;
    }
    *out_obj_start = obj_start;
    *out_obj_end = obj_end;
    return 1;
}

static char *hp_patch_int_member_in_obj(const char *json,
                                        const char *obj_start,
                                        const char *obj_end,
                                        const char *member_quoted,
                                        int new_val) {
    const char *mkey = strstr(obj_start, member_quoted);
    if (!mkey || mkey >= obj_end) {
        return NULL;
    }
    const char *p = mkey + strlen(member_quoted);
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

char *wkal_hp_patch_field_list_int(const char *json, const char *key, int new_val) {
    const char *obj_start = NULL;
    const char *obj_end = NULL;
    if (!hp_find_field_list_object(json, key, &obj_start, &obj_end)) {
        return NULL;
    }
    return hp_patch_int_member_in_obj(json, obj_start, obj_end, "\"data\"", new_val);
}

char *wkal_hp_patch_field_list_str(const char *json, const char *key, const char *new_val) {
    if (!new_val) {
        return NULL;
    }
    size_t new_len = 0;
    for (const char *s = new_val; *s; s++, new_len++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20u || c == '"' || c == '\\') {
            return NULL;
        }
    }
    const char *obj_start = NULL;
    const char *obj_end = NULL;
    if (!hp_find_field_list_object(json, key, &obj_start, &obj_end)) {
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
    if (p >= obj_end || *p != '"') {
        return NULL;
    }
    const char *val_start = p + 1;
    const char *q = val_start;
    while (q < obj_end && *q != '"') {
        if (*q == '\\' && q + 1 < obj_end) {
            q += 2;
        } else {
            q++;
        }
    }
    if (q >= obj_end || *q != '"') {
        return NULL;
    }
    const char *val_end = q;

    size_t prefix_len = (size_t)(val_start - json);
    size_t suffix_len = strlen(val_end);
    char *out = malloc(prefix_len + new_len + suffix_len + 1);
    if (!out) {
        return NULL;
    }
    memcpy(out, json, prefix_len);
    memcpy(out + prefix_len, new_val, new_len);
    memcpy(out + prefix_len + new_len, val_end, suffix_len + 1);

    /* Keep field_list's "size" metadata synchronized with the new string length. */
    const char *new_obj_start = NULL;
    const char *new_obj_end = NULL;
    if (hp_find_field_list_object(out, key, &new_obj_start, &new_obj_end)) {
        char *sized = hp_patch_int_member_in_obj(
            out, new_obj_start, new_obj_end, "\"size\"", (int)new_len);
        if (sized) {
            free(out);
            out = sized;
        }
    }
    return out;
}

#ifndef WKAL_HOME_PLACEMENT_NO_SQLITE

static int hp_ascii_strcasecmp(const char *a, const char *b) {
    if (!a || !b) {
        return -1;
    }
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) {
            return ca - cb;
        }
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static int hp_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (err) {
        sqlite3_free(err);
    }
    return (rc == SQLITE_OK) ? 0 : -1;
}

static int hp_table_exists(sqlite3 *db, const char *table_name) {
    sqlite3_stmt *st = NULL;
    if (!db || !table_name || !table_name[0]) {
        return 0;
    }
    if (sqlite3_prepare_v2(
            db,
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name = ? LIMIT 1;",
            -1, &st, NULL) != SQLITE_OK) {
        return 0;
    }
    sqlite3_bind_text(st, 1, table_name, -1, SQLITE_STATIC);
    int exists = (sqlite3_step(st) == SQLITE_ROW);
    sqlite3_finalize(st);
    return exists;
}

static int hp_column_exists(sqlite3 *db, const char *table_name,
                            const char *col_name) {
    if (!db || !table_name || !table_name[0] || !col_name || !col_name[0]) {
        return 0;
    }
    char *q = sqlite3_mprintf("PRAGMA table_info(\"%w\");", table_name);
    if (!q) {
        return 0;
    }
    sqlite3_stmt *st = NULL;
    int exists = 0;
    if (sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *name = (const char *)sqlite3_column_text(st, 1);
            if (name && hp_ascii_strcasecmp(name, col_name) == 0) {
                exists = 1;
                break;
            }
        }
        sqlite3_finalize(st);
    }
    sqlite3_free(q);
    return exists;
}

struct hp_app_schema {
    int has_content_tbl;
    int has_content_disp;
    int has_content_sort;
    int has_content_cid;
    int has_content_hub;
    int has_content_json;

    int has_concept_tbl;
    int has_concept_disp;
    int has_concept_sort;
    int has_concept_json;
};

struct hp_user_schema {
    char uid[32];
    int icon_has_disp;
    int icon_has_visible;
    int icon_has_ems_deleted;
    int icon_has_hub;

    int has_cicon_tbl;
    int cicon_has_disp;
    int cicon_has_valid;
    int cicon_has_hub;
    int cicon_has_primary_tid;
    int cicon_has_cid;
};

struct hp_info_schema {
    int has_appinfo_tbl;
    int has_conceptinfo_tbl;
};

static void hp_probe_app_schema(sqlite3 *app_db, struct hp_app_schema *sc) {
    memset(sc, 0, sizeof(*sc));
    if (hp_table_exists(app_db, "tbl_contentinfo") &&
        hp_column_exists(app_db, "tbl_contentinfo", "titleId")) {
        sc->has_content_tbl  = 1;
        sc->has_content_disp = hp_column_exists(app_db, "tbl_contentinfo", "dispLocation");
        sc->has_content_sort = hp_column_exists(app_db, "tbl_contentinfo", "sortPriority");
        sc->has_content_cid  = hp_column_exists(app_db, "tbl_contentinfo", "localConceptId");
        sc->has_content_hub  = hp_column_exists(app_db, "tbl_contentinfo", "pprHubAppUri");
        sc->has_content_json = hp_column_exists(app_db, "tbl_contentinfo", "AppInfoJson");
    }
    if (hp_table_exists(app_db, "tbl_conceptmetadata") &&
        hp_column_exists(app_db, "tbl_conceptmetadata", "localConceptId")) {
        sc->has_concept_tbl  = 1;
        sc->has_concept_disp = hp_column_exists(app_db, "tbl_conceptmetadata", "dispLocation");
        sc->has_concept_sort = hp_column_exists(app_db, "tbl_conceptmetadata", "sortPriority");
        sc->has_concept_json = hp_column_exists(app_db, "tbl_conceptmetadata", "ConceptInfoJson");
    }
}

static void hp_probe_info_schema(sqlite3 *info_db, struct hp_info_schema *sc) {
    memset(sc, 0, sizeof(*sc));
    if (!info_db) {
        return;
    }
    if (hp_table_exists(info_db, "tbl_appinfo") &&
        hp_column_exists(info_db, "tbl_appinfo", "titleId") &&
        hp_column_exists(info_db, "tbl_appinfo", "key") &&
        hp_column_exists(info_db, "tbl_appinfo", "val")) {
        sc->has_appinfo_tbl = 1;
    }
    if (hp_table_exists(info_db, "tbl_conceptinfo") &&
        hp_column_exists(info_db, "tbl_conceptinfo", "local_concept_id") &&
        hp_column_exists(info_db, "tbl_conceptinfo", "key") &&
        hp_column_exists(info_db, "tbl_conceptinfo", "val")) {
        sc->has_conceptinfo_tbl = 1;
    }
}

static int hp_query_content_row(sqlite3 *app_db, const struct hp_app_schema *sc,
                                const char *title_id,
                                int *out_disp, int *out_sort,
                                char *out_cid, size_t cid_sz,
                                char **out_hub_uri) {
    sqlite3_stmt *st = NULL;
    char sql[256];
    int n = snprintf(
        sql, sizeof(sql),
        "SELECT %s, %s, %s, %s FROM tbl_contentinfo WHERE titleId = ?;",
        sc->has_content_disp ? "dispLocation" : "0",
        sc->has_content_sort ? "sortPriority" : "0",
        sc->has_content_cid ? "localConceptId" : "''",
        sc->has_content_hub ? "pprHubAppUri" : "NULL");
    if (n <= 0 || (size_t)n >= sizeof(sql)) {
        return -1;
    }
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

static int hp_collect_user_schemas(sqlite3 *app_db,
                                   struct hp_user_schema users[WKAL_HP_MAX_USERS]) {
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
        struct hp_user_schema *u = &users[count];
        memset(u, 0, sizeof(*u));
        snprintf(u->uid, sizeof(u->uid), "%s", suffix);
        if (!hp_column_exists(app_db, name, "titleId")) {
            continue;
        }
        u->icon_has_disp        = hp_column_exists(app_db, name, "dispLocation");
        u->icon_has_visible     = hp_column_exists(app_db, name, "visible");
        u->icon_has_ems_deleted = hp_column_exists(app_db, name, "emsDeletedFlag");
        u->icon_has_hub         = hp_column_exists(app_db, name, "hubAppUri");

        char cicon_tbl[64];
        snprintf(cicon_tbl, sizeof(cicon_tbl), "tbl_concepticoninfo_%.20s", suffix);
        if (hp_table_exists(app_db, cicon_tbl)) {
            u->cicon_has_primary_tid = hp_column_exists(app_db, cicon_tbl, "primaryTitleId");
            u->cicon_has_cid         = hp_column_exists(app_db, cicon_tbl, "localConceptId");
            if (u->cicon_has_primary_tid || u->cicon_has_cid) {
                u->has_cicon_tbl   = 1;
                u->cicon_has_disp  = hp_column_exists(app_db, cicon_tbl, "dispLocation");
                u->cicon_has_valid = hp_column_exists(app_db, cicon_tbl, "validFlag");
                u->cicon_has_hub   = hp_column_exists(app_db, cicon_tbl, "hubAppUri");
            }
        }
        count++;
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
                                 const struct hp_app_schema *app_sc,
                                 const struct hp_info_schema *info_sc,
                                 const struct hp_user_schema users[WKAL_HP_MAX_USERS],
                                 int n_uids,
                                 const char *title_id, const char *cid,
                                 const char *hub_uri,
                                 int cur_disp, int cur_sort,
                                 int disp_location, int concept_disp,
                                 int sort_priority) {
    if (disp_location > 0 && app_sc->has_content_disp && cur_disp != disp_location) {
        return 1;
    }
    if (sort_priority > 0 && app_sc->has_content_sort && cur_sort != sort_priority) {
        return 1;
    }
    if (disp_location > 0 && (disp_location & 0x002) && !(disp_location & 0x004) &&
        hub_uri && strncmp(hub_uri, "psmediahub:", 11) == 0) {
        return 1;
    }

    /* Check tbl_conceptmetadata (only columns present in this firmware's schema) */
    if (app_sc->has_concept_tbl &&
        ((disp_location > 0 && app_sc->has_concept_disp) ||
         (sort_priority > 0 && app_sc->has_concept_sort))) {
        char q[160];
        snprintf(q, sizeof(q),
                 "SELECT %s, %s FROM tbl_conceptmetadata WHERE localConceptId = ?;",
                 app_sc->has_concept_disp ? "dispLocation" : "0",
                 app_sc->has_concept_sort ? "sortPriority" : "0");
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(app_db, q, -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, cid, -1, SQLITE_STATIC);
            if (sqlite3_step(st) == SQLITE_ROW) {
                if (disp_location > 0 && app_sc->has_concept_disp &&
                    sqlite3_column_int(st, 0) != disp_location) {
                    sqlite3_finalize(st);
                    return 1;
                }
                if (sort_priority > 0 && app_sc->has_concept_sort &&
                    sqlite3_column_int(st, 1) != sort_priority) {
                    sqlite3_finalize(st);
                    return 1;
                }
            }
            sqlite3_finalize(st);
        }
    }

    /* Check per-user icon & concepticon tables for dispLocation & visibility */
    if (disp_location > 0) {
        for (int i = 0; i < n_uids; i++) {
            const struct hp_user_schema *u = &users[i];
            sqlite3_stmt *st = NULL;
            if (u->icon_has_disp) {
                char *q = sqlite3_mprintf(
                    "SELECT dispLocation, %s, %s FROM tbl_iconinfo_%s WHERE titleId = ?;",
                    u->icon_has_visible ? "visible" : "1",
                    u->icon_has_ems_deleted ? "emsDeletedFlag" : "0",
                    u->uid);
                if (q && sqlite3_prepare_v2(app_db, q, -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
                    if (sqlite3_step(st) == SQLITE_ROW &&
                        (sqlite3_column_int(st, 0) != disp_location ||
                         (u->icon_has_visible && sqlite3_column_int(st, 1) != 1) ||
                         (u->icon_has_ems_deleted && sqlite3_column_int(st, 2) != 0))) {
                        sqlite3_finalize(st);
                        sqlite3_free(q);
                        return 1;
                    }
                    sqlite3_finalize(st);
                }
                sqlite3_free(q);
            }

            if (u->has_cicon_tbl && u->cicon_has_disp) {
                char *q = NULL;
                const char *vcol = u->cicon_has_valid ? "validFlag" : "1";
                if (u->cicon_has_primary_tid && u->cicon_has_cid) {
                    q = sqlite3_mprintf(
                        "SELECT dispLocation, %s FROM tbl_concepticoninfo_%s "
                        "WHERE primaryTitleId = ? OR localConceptId = ?;",
                        vcol, u->uid);
                } else if (u->cicon_has_primary_tid) {
                    q = sqlite3_mprintf(
                        "SELECT dispLocation, %s FROM tbl_concepticoninfo_%s "
                        "WHERE primaryTitleId = ?;",
                        vcol, u->uid);
                } else {
                    q = sqlite3_mprintf(
                        "SELECT dispLocation, %s FROM tbl_concepticoninfo_%s "
                        "WHERE localConceptId = ?;",
                        vcol, u->uid);
                }
                if (q && sqlite3_prepare_v2(app_db, q, -1, &st, NULL) == SQLITE_OK) {
                    if (u->cicon_has_primary_tid && u->cicon_has_cid) {
                        sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
                        sqlite3_bind_text(st, 2, cid, -1, SQLITE_STATIC);
                    } else if (u->cicon_has_primary_tid) {
                        sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
                    } else {
                        sqlite3_bind_text(st, 1, cid, -1, SQLITE_STATIC);
                    }
                    if (sqlite3_step(st) == SQLITE_ROW &&
                        (sqlite3_column_int(st, 0) != concept_disp ||
                         (u->cicon_has_valid && sqlite3_column_int(st, 1) != 1))) {
                        sqlite3_finalize(st);
                        sqlite3_free(q);
                        return 1;
                    }
                    sqlite3_finalize(st);
                }
                sqlite3_free(q);
            }
        }
    }

    /* Check appinfo.db keys */
    if (info_db) {
        int val = 0;
        if (disp_location > 0) {
            if (info_sc->has_appinfo_tbl &&
                hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_appinfo WHERE titleId = ? AND key = ?;",
                    title_id, "DISPLAYLOCATION", &val) == 0 && val != disp_location) {
                return 1;
            }
            if (info_sc->has_conceptinfo_tbl &&
                hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_conceptinfo WHERE local_concept_id = ? AND key = ?;",
                    cid, "display_location", &val) == 0 && val != disp_location) {
                return 1;
            }
        }
        if (sort_priority > 0) {
            if (info_sc->has_appinfo_tbl &&
                hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_appinfo WHERE titleId = ? AND key = ?;",
                    title_id, "_sort_priority", &val) == 0 && val != sort_priority) {
                return 1;
            }
            if (info_sc->has_conceptinfo_tbl &&
                hp_query_kv_int(info_db,
                    "SELECT val FROM tbl_conceptinfo WHERE local_concept_id = ? AND key = ?;",
                    cid, "sort_priority", &val) == 0 && val != sort_priority) {
                return 1;
            }
        }
    }

    return 0;
}

static char *hp_format_cicon_where(const struct hp_user_schema *u,
                                   const char *title_id, const char *cid) {
    if (u->cicon_has_primary_tid && u->cicon_has_cid) {
        return sqlite3_mprintf("primaryTitleId = %Q OR localConceptId = %Q",
                               title_id, cid);
    }
    if (u->cicon_has_primary_tid) {
        return sqlite3_mprintf("primaryTitleId = %Q", title_id);
    }
    return sqlite3_mprintf("localConceptId = %Q", cid);
}

static char *hp_patch_field_list_bundle(const char *json,
                                        int disp_location,
                                        int sort_priority,
                                        const char *desired_hub) {
    if (!json || strstr(json, "\"field_list\"") == NULL) {
        return NULL;
    }
    char *cur = (char *)json;
    char *tmp = NULL;
    if (disp_location > 0) {
        tmp = wkal_hp_patch_field_list_int(cur, "display_location", disp_location);
        if (!tmp) {
            tmp = wkal_hp_patch_field_list_int(cur, "DISPLAYLOCATION", disp_location);
        }
        if (tmp) {
            if (cur != json) free(cur);
            cur = tmp;
        }
    }
    if (sort_priority > 0) {
        tmp = wkal_hp_patch_field_list_int(cur, "sort_priority", sort_priority);
        if (!tmp) {
            tmp = wkal_hp_patch_field_list_int(cur, "_sort_priority", sort_priority);
        }
        if (tmp) {
            if (cur != json) free(cur);
            cur = tmp;
        }
    }
    if (desired_hub && desired_hub[0]) {
        tmp = wkal_hp_patch_field_list_str(cur, "hubapp_uri", desired_hub);
        if (!tmp) {
            tmp = wkal_hp_patch_field_list_str(cur, "HUBAPP_URI", desired_hub);
        }
        if (tmp) {
            if (cur != json) free(cur);
            cur = tmp;
        }
    }
    return (cur != json) ? cur : NULL;
}

static int hp_apply_paths_ex(const char *app_db_path,
                             const char *appinfo_db_path,
                             const char *title_id,
                             int disp_location,
                             int sort_priority,
                             int *out_app_db_committed) {
    if (out_app_db_committed) {
        *out_app_db_committed = 0;
    }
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
    char *ajson = NULL;
    char *patched_ajson = NULL;
    char *cjson = NULL;
    char *patched_cjson = NULL;
    int rc = WKAL_HP_ERR_DB;

    struct stat app_st;
    if (lstat(app_db_path, &app_st) != 0 || !S_ISREG(app_st.st_mode)) {
        goto out;
    }

    if (sqlite3_open_v2(app_db_path, &app_db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK ||
        sqlite3_db_readonly(app_db, "main") != 0) {
        goto out;
    }
    sqlite3_busy_timeout(app_db, WKAL_HP_BUSY_TIMEOUT_MS);
    hp_exec(app_db, "PRAGMA temp_store=MEMORY;");

    struct hp_app_schema app_sc;
    hp_probe_app_schema(app_db, &app_sc);
    int can_disp = (disp_location > 0 && app_sc.has_content_disp);
    int can_sort = (sort_priority > 0 && app_sc.has_content_sort);
    if (!app_sc.has_content_tbl || (!can_disp && !can_sort)) {
        goto out;
    }

    if (appinfo_db_path && appinfo_db_path[0]) {
        struct stat info_st;
        if (lstat(appinfo_db_path, &info_st) == 0) {
            if (!S_ISREG(info_st.st_mode) ||
                sqlite3_open_v2(appinfo_db_path, &info_db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK ||
                sqlite3_db_readonly(info_db, "main") != 0) {
                goto out;
            }
            sqlite3_busy_timeout(info_db, WKAL_HP_BUSY_TIMEOUT_MS);
            hp_exec(info_db, "PRAGMA temp_store=MEMORY;");
        } else if (errno != ENOENT) {
            goto out;
        }
    }
    struct hp_info_schema info_sc;
    hp_probe_info_schema(info_db, &info_sc);

    /* Wait briefly if SceAppInstUtil just registered the title. */
    int cur_disp = 0, cur_sort = 0;
    char cid[64] = {0};
    int found = 0;
    for (int attempt = 0; attempt < 8; attempt++) {
        free(hub_uri);
        hub_uri = NULL;
        int qrc = hp_query_content_row(app_db, &app_sc, title_id,
                                       &cur_disp, &cur_sort,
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

    struct hp_user_schema users[WKAL_HP_MAX_USERS];
    int n_uids = hp_collect_user_schemas(app_db, users);
    int concept_disp = wkal_hp_concept_disp_location(disp_location);

    if (!hp_check_needs_update(app_db, info_db, &app_sc, &info_sc,
                               users, n_uids, title_id, cid, hub_uri,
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

    /* Read and detect schema of AppInfoJson (legacy FW 5.xx-10.xx field_list
     * vs modern FW 11.xx-13.60 flat JSON) and ConceptInfoJson. */
    int app_json_is_fl = 0;
    if (app_sc.has_content_json) {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(app_db,
                "SELECT AppInfoJson FROM tbl_contentinfo WHERE titleId = ?;",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
            if (sqlite3_step(st) == SQLITE_ROW) {
                const char *s = (const char *)sqlite3_column_text(st, 0);
                if (s) {
                    ajson = strdup(s);
                }
            }
            sqlite3_finalize(st);
        }
        if (ajson && strstr(ajson, "\"field_list\"") != NULL) {
            app_json_is_fl = 1;
            patched_ajson = hp_patch_field_list_bundle(
                ajson, disp_location, sort_priority,
                update_hub ? desired_hub : NULL);
        }
    }

    int concept_json_is_fl = 0;
    if (app_sc.has_concept_tbl && app_sc.has_concept_json) {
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
        if (cjson && strstr(cjson, "\"field_list\"") != NULL) {
            concept_json_is_fl = 1;
            patched_cjson = hp_patch_field_list_bundle(
                cjson, disp_location, sort_priority,
                update_hub ? desired_hub : NULL);
        }
    }

    /* 1. Atomic transaction on app.db */
    if (hp_exec(app_db, "BEGIN IMMEDIATE;") != 0) {
        goto out;
    }

    if (disp_location > 0) {
        if (app_sc.has_content_disp) {
            char *q = (app_sc.has_content_json && !app_json_is_fl)
                ? sqlite3_mprintf(
                    "UPDATE tbl_contentinfo SET dispLocation = %d, "
                    "AppInfoJson = CASE WHEN json_valid(AppInfoJson) "
                    "AND instr(AppInfoJson, '\"field_list\"') = 0 "
                    "THEN json_set(AppInfoJson, '$.DISPLAYLOCATION', %d) ELSE AppInfoJson END "
                    "WHERE titleId = %Q;",
                    disp_location, disp_location, title_id)
                : sqlite3_mprintf(
                    "UPDATE tbl_contentinfo SET dispLocation = %d WHERE titleId = %Q;",
                    disp_location, title_id);
            int r = q ? hp_exec(app_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
        }

        if (update_hub && app_sc.has_content_hub) {
            char *q = (app_sc.has_content_json && !app_json_is_fl)
                ? sqlite3_mprintf(
                    "UPDATE tbl_contentinfo SET pprHubAppUri = %Q, "
                    "AppInfoJson = CASE WHEN json_valid(AppInfoJson) "
                    "AND instr(AppInfoJson, '\"field_list\"') = 0 "
                    "THEN json_set(AppInfoJson, '$.HUBAPP_URI', %Q) ELSE AppInfoJson END "
                    "WHERE titleId = %Q;",
                    desired_hub, desired_hub, title_id)
                : sqlite3_mprintf(
                    "UPDATE tbl_contentinfo SET pprHubAppUri = %Q WHERE titleId = %Q;",
                    desired_hub, title_id);
            int r = q ? hp_exec(app_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
        }

        if (app_sc.has_concept_tbl && app_sc.has_concept_disp) {
            char *q = (app_sc.has_concept_json && !concept_json_is_fl && cjson && cjson[0] &&
                       strcmp(cjson, "{}") != 0)
                ? sqlite3_mprintf(
                    "UPDATE tbl_conceptmetadata SET dispLocation = %d, "
                    "ConceptInfoJson = CASE WHEN json_valid(ConceptInfoJson) "
                    "AND instr(ConceptInfoJson, '\"field_list\"') = 0 "
                    "THEN json_set(ConceptInfoJson, '$.display_location', %d) ELSE ConceptInfoJson END "
                    "WHERE localConceptId = %Q;",
                    disp_location, disp_location, cid)
                : sqlite3_mprintf(
                    "UPDATE tbl_conceptmetadata SET dispLocation = %d WHERE localConceptId = %Q;",
                    disp_location, cid);
            int r = q ? hp_exec(app_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
        }

        for (int i = 0; i < n_uids; i++) {
            const struct hp_user_schema *u = &users[i];
            if (u->icon_has_disp) {
                char *q = NULL;
                if (u->icon_has_visible && u->icon_has_ems_deleted) {
                    q = sqlite3_mprintf(
                        "UPDATE tbl_iconinfo_%s SET dispLocation = %d, visible = 1, emsDeletedFlag = 0 WHERE titleId = %Q;",
                        u->uid, disp_location, title_id);
                } else if (u->icon_has_visible) {
                    q = sqlite3_mprintf(
                        "UPDATE tbl_iconinfo_%s SET dispLocation = %d, visible = 1 WHERE titleId = %Q;",
                        u->uid, disp_location, title_id);
                } else {
                    q = sqlite3_mprintf(
                        "UPDATE tbl_iconinfo_%s SET dispLocation = %d WHERE titleId = %Q;",
                        u->uid, disp_location, title_id);
                }
                int r = q ? hp_exec(app_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
            }

            if (u->has_cicon_tbl && u->cicon_has_disp) {
                char *where = hp_format_cicon_where(u, title_id, cid);
                char *q = NULL;
                if (where) {
                    q = u->cicon_has_valid
                        ? sqlite3_mprintf(
                            "UPDATE tbl_concepticoninfo_%s SET dispLocation = %d, validFlag = 1 WHERE %s;",
                            u->uid, concept_disp, where)
                        : sqlite3_mprintf(
                            "UPDATE tbl_concepticoninfo_%s SET dispLocation = %d WHERE %s;",
                            u->uid, concept_disp, where);
                    sqlite3_free(where);
                }
                int r = q ? hp_exec(app_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
            }

            if (update_hub) {
                if (u->icon_has_hub) {
                    char *q = sqlite3_mprintf(
                        "UPDATE tbl_iconinfo_%s SET hubAppUri = %Q WHERE titleId = %Q;",
                        u->uid, desired_hub, title_id);
                    int r = q ? hp_exec(app_db, q) : -1;
                    sqlite3_free(q);
                    if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
                }
                if (u->has_cicon_tbl && u->cicon_has_hub) {
                    char *where = hp_format_cicon_where(u, title_id, cid);
                    char *q = where
                        ? sqlite3_mprintf(
                            "UPDATE tbl_concepticoninfo_%s SET hubAppUri = %Q WHERE %s;",
                            u->uid, desired_hub, where)
                        : NULL;
                    sqlite3_free(where);
                    int r = q ? hp_exec(app_db, q) : -1;
                    sqlite3_free(q);
                    if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
                }
            }
        }
    }

    if (sort_priority > 0) {
        if (app_sc.has_content_sort) {
            char *q = (app_sc.has_content_json && !app_json_is_fl)
                ? sqlite3_mprintf(
                    "UPDATE tbl_contentinfo SET sortPriority = %d, "
                    "AppInfoJson = CASE WHEN json_valid(AppInfoJson) "
                    "AND instr(AppInfoJson, '\"field_list\"') = 0 "
                    "THEN json_set(AppInfoJson, '$._sort_priority', %d) ELSE AppInfoJson END "
                    "WHERE titleId = %Q;",
                    sort_priority, sort_priority, title_id)
                : sqlite3_mprintf(
                    "UPDATE tbl_contentinfo SET sortPriority = %d WHERE titleId = %Q;",
                    sort_priority, title_id);
            int r = q ? hp_exec(app_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
        }

        if (app_sc.has_concept_tbl && app_sc.has_concept_sort) {
            char *q = (app_sc.has_concept_json && !concept_json_is_fl && cjson && cjson[0] &&
                       strcmp(cjson, "{}") != 0)
                ? sqlite3_mprintf(
                    "UPDATE tbl_conceptmetadata SET sortPriority = %d, "
                    "ConceptInfoJson = CASE WHEN json_valid(ConceptInfoJson) "
                    "AND instr(ConceptInfoJson, '\"field_list\"') = 0 "
                    "THEN json_set(ConceptInfoJson, '$.sort_priority', %d) ELSE ConceptInfoJson END "
                    "WHERE localConceptId = %Q;",
                    sort_priority, sort_priority, cid)
                : sqlite3_mprintf(
                    "UPDATE tbl_conceptmetadata SET sortPriority = %d WHERE localConceptId = %Q;",
                    sort_priority, cid);
            int r = q ? hp_exec(app_db, q) : -1;
            sqlite3_free(q);
            if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
        }
    }

    if (patched_ajson && app_sc.has_content_json) {
        char *q = sqlite3_mprintf(
            "UPDATE tbl_contentinfo SET AppInfoJson = %Q WHERE titleId = %Q;",
            patched_ajson, title_id);
        int r = q ? hp_exec(app_db, q) : -1;
        sqlite3_free(q);
        if (r != 0) { hp_exec(app_db, "ROLLBACK;"); goto out; }
    }

    if (patched_cjson && app_sc.has_concept_tbl && app_sc.has_concept_json) {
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
    {
        int wal_log = 0, wal_ckpt = 0;
        (void)sqlite3_wal_checkpoint_v2(app_db, NULL, SQLITE_CHECKPOINT_PASSIVE,
                                        &wal_log, &wal_ckpt);
    }
    if (out_app_db_committed) {
        *out_app_db_committed = 1;
    }

    /* 2. Atomic transaction on appinfo.db (only tables present in this firmware) */
    if (info_db && (info_sc.has_appinfo_tbl || info_sc.has_conceptinfo_tbl)) {
        if (hp_exec(info_db, "BEGIN IMMEDIATE;") != 0) {
            goto out;
        }
        if (disp_location > 0) {
            if (info_sc.has_appinfo_tbl) {
                char *q = sqlite3_mprintf(
                    "UPDATE tbl_appinfo SET val = %d WHERE titleId = %Q AND key = 'DISPLAYLOCATION';",
                    disp_location, title_id);
                int r = q ? hp_exec(info_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
            }
            if (info_sc.has_conceptinfo_tbl) {
                char *q = sqlite3_mprintf(
                    "UPDATE tbl_conceptinfo SET val = %d WHERE local_concept_id = %Q AND key = 'display_location';",
                    disp_location, cid);
                int r = q ? hp_exec(info_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
            }

            if (update_hub) {
                if (info_sc.has_appinfo_tbl) {
                    char *q = sqlite3_mprintf(
                        "UPDATE tbl_appinfo SET val = %Q WHERE titleId = %Q AND key = 'HUBAPP_URI';",
                        desired_hub, title_id);
                    int r = q ? hp_exec(info_db, q) : -1;
                    sqlite3_free(q);
                    if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
                }
                if (info_sc.has_conceptinfo_tbl) {
                    char *q = sqlite3_mprintf(
                        "UPDATE tbl_conceptinfo SET val = %Q WHERE local_concept_id = %Q AND key = 'hubapp_uri';",
                        desired_hub, cid);
                    int r = q ? hp_exec(info_db, q) : -1;
                    sqlite3_free(q);
                    if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
                }
            }
        }
        if (sort_priority > 0) {
            if (info_sc.has_appinfo_tbl) {
                char *q = sqlite3_mprintf(
                    "UPDATE tbl_appinfo SET val = %d WHERE titleId = %Q AND key = '_sort_priority';",
                    sort_priority, title_id);
                int r = q ? hp_exec(info_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
            }
            if (info_sc.has_conceptinfo_tbl) {
                char *q = sqlite3_mprintf(
                    "UPDATE tbl_conceptinfo SET val = %d WHERE local_concept_id = %Q AND key = 'sort_priority';",
                    sort_priority, cid);
                int r = q ? hp_exec(info_db, q) : -1;
                sqlite3_free(q);
                if (r != 0) { hp_exec(info_db, "ROLLBACK;"); goto out; }
            }
        }
        if (hp_exec(info_db, "COMMIT;") != 0) {
            hp_exec(info_db, "ROLLBACK;");
            goto out;
        }
        {
            int wal_log = 0, wal_ckpt = 0;
            (void)sqlite3_wal_checkpoint_v2(info_db, NULL, SQLITE_CHECKPOINT_PASSIVE,
                                            &wal_log, &wal_ckpt);
        }
    }

    rc = WKAL_HP_APPLIED;

out:
    free(hub_uri);
    free(ajson);
    free(patched_ajson);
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

void wkal_home_clear_query_cache_dir(const char *home_priv_dir) {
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
        char user_dir[256];
        int nd = snprintf(user_dir, sizeof(user_dir), "%s/%s",
                          home_priv_dir, de->d_name);
        if (nd <= 0 || (size_t)nd >= sizeof(user_dir)) {
            continue;
        }
        struct stat st;
        if (lstat(user_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
            continue;
        }
        char db_path[256];
        int n = snprintf(db_path, sizeof(db_path),
                         "%s/nobackup/rnps/NPXS40002/asi_sqlite.db",
                         user_dir);
        if (n <= 0 || (size_t)n >= sizeof(db_path)) {
            continue;
        }
        if (lstat(db_path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        uid_t saved_euid = geteuid();
        int switched_euid = 0;
        if (saved_euid == 0 && st.st_uid != 0 && seteuid(st.st_uid) == 0) {
            switched_euid = 1;
        }
        sqlite3 *asi = NULL;
        if (sqlite3_open_v2(db_path, &asi, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK &&
            sqlite3_db_readonly(asi, "main") == 0) {
            sqlite3_busy_timeout(asi, WKAL_HP_BUSY_TIMEOUT_MS);
            hp_exec(asi, "PRAGMA temp_store=MEMORY;");
            if (hp_table_exists(asi, "table_key_value") &&
                hp_exec(asi, "BEGIN IMMEDIATE;") == 0) {
                if (hp_exec(asi,
                        "DELETE FROM table_key_value WHERE key LIKE '%rnps-home-ui:query-cache:%';") == 0) {
                    if (hp_exec(asi, "COMMIT;") != 0) {
                        hp_exec(asi, "ROLLBACK;");
                    }
                } else {
                    hp_exec(asi, "ROLLBACK;");
                }
            }
            int wal_log = 0, wal_ckpt = 0;
            if (sqlite3_wal_checkpoint_v2(asi, NULL, SQLITE_CHECKPOINT_TRUNCATE,
                                          &wal_log, &wal_ckpt) != SQLITE_OK) {
                (void)sqlite3_wal_checkpoint_v2(asi, NULL, SQLITE_CHECKPOINT_PASSIVE,
                                                &wal_log, &wal_ckpt);
            }
        }
        if (asi) {
            sqlite3_close(asi);
        }
        if (switched_euid) {
            if (seteuid(saved_euid) != 0) {
                /* Best-effort EUID restore */
            }
        }
    }
    closedir(d);
}

void wkal_home_clear_query_cache(void) {
    wkal_home_clear_query_cache_dir(WKAL_HP_HOME_PRIV_DIR);
}

int wkal_home_placement_apply_paths(const char *app_db_path,
                                    const char *appinfo_db_path,
                                    const char *title_id,
                                    int disp_location,
                                    int sort_priority) {
    return hp_apply_paths_ex(app_db_path, appinfo_db_path, title_id,
                             disp_location, sort_priority, NULL);
}

int wkal_home_placement_apply(const char *title_id,
                              int disp_location,
                              int sort_priority) {
    int app_db_committed = 0;
    int rc = hp_apply_paths_ex(WKAL_HP_APP_DB_PATH,
                               WKAL_HP_APPINFO_DB_PATH,
                               title_id,
                               disp_location,
                               sort_priority,
                               &app_db_committed);
    if (rc == WKAL_HP_APPLIED || app_db_committed) {
        /* Drop any stale NPXS40002 fast-boot experience list whenever app.db
         * was modified so the next boot or reload picks up the updated placement. */
        wkal_home_clear_query_cache();
    }
    return rc;
}

#endif /* !WKAL_HOME_PLACEMENT_NO_SQLITE */
