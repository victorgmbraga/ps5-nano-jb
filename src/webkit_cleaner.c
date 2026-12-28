/*
 * Surgical per-origin WebKit AppCache cleaner.
 *
 * The upstream installer helper in ps5-webkit-remote-loader recursively
 * deletes all contents of /user/home/<uid>/webkit/shell/, which wipes every
 * other installed WebKit shortcut's offline AppCache whenever a single
 * installer triggers self-heal.
 *
 * This implementation opens <shell>/appcache/ApplicationCache.db via SQLite
 * and deletes ONLY the rows belonging to the active installer's loopback port
 * (WKALI_PORT), letting WebKit's built-in cascade triggers clean up dependent
 * CacheEntries / CacheResources / CacheResourceData rows while preserving all
 * other origins, cookies (NKCookie.jar.db), and resource-load statistics.
 *
 * Hardening guarantees:
 *   - Uses lstat() on every path component and refuses to follow symlinks.
 *   - Rejects over-long paths without silent truncation.
 *   - Never wipes ApplicationCache.db on transient lock/I/O errors.
 *   - Only removes ApplicationCache.db{,-wal,-shm} if SQLite reports genuine
 *     file corruption (SQLITE_CORRUPT / SQLITE_NOTADB).
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "installer_config.h"
#include "installer_support.h"
#include "sqlite3.h"
#include "webkit_cleaner.h"
#include "webkit_cleaner_origin.h"

#ifndef WKAL_USER_HOME_BASE
#define WKAL_USER_HOME_BASE "/user/home"
#endif

#define WKAL_CLEANER_MAX_PATH 1024
#define WKAL_CLEANER_BUSY_TIMEOUT_MS 5000

static int is_corrupt_rc(int rc) {
    return rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB;
}

static int join_path(char *out, size_t out_size, const char *dir,
                     const char *name) {
    int len = snprintf(out, out_size, "%s/%s", dir, name);
    if (len < 0 || (size_t)len >= out_size) {
        installer_log(INSTALLER_LOG_PREFIX " Path too long: %s/%s\n", dir, name);
        return -1;
    }
    return 0;
}

/* Accept a safe relative path under appcache/ (flat filename or nested relative
 * components without leading/trailing/empty segments, dot-dirs, backslashes, or
 * the active ApplicationCache SQLite database files themselves). */
static int is_safe_rel_cache_path(const char *rel) {
    if (!rel || rel[0] == '\0' || rel[0] == '/')
        return 0;
    if (strcmp(rel, "ApplicationCache.db") == 0 ||
        strcmp(rel, "ApplicationCache.db-wal") == 0 ||
        strcmp(rel, "ApplicationCache.db-shm") == 0 ||
        strcmp(rel, "ApplicationCache.db-journal") == 0)
        return 0;
    const char *p = rel;
    while (*p) {
        const char *seg_start = p;
        while (*p && *p != '/') {
            if (*p == '\\')
                return 0;
            p++;
        }
        size_t seg_len = (size_t)(p - seg_start);
        if (seg_len == 0)
            return 0;
        if ((seg_len == 1 && seg_start[0] == '.') ||
            (seg_len == 2 && seg_start[0] == '.' && seg_start[1] == '.'))
            return 0;
        if (*p == '/') {
            p++;
            if (*p == '\0')
                return 0;
        }
    }
    return 1;
}

static int unlink_regular_file_if_present(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (errno == ENOENT)
            return 0;
        installer_log(INSTALLER_LOG_PREFIX " Cannot inspect %s (errno=%d)\n",
                      path, errno);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        installer_log(INSTALLER_LOG_PREFIX
                      " Refusing to unlink non-regular file %s\n",
                      path);
        return -1;
    }
    if (unlink(path) != 0 && errno != ENOENT) {
        installer_log(INSTALLER_LOG_PREFIX " Failed to unlink %s (errno=%d)\n",
                      path, errno);
        return -1;
    }
    return 0;
}

/* Verify every intermediate directory component is a real directory (not a
 * symlink) before unlinking the final regular file. */
static int unlink_rel_regular_file_if_present(const char *base_dir,
                                              const char *rel) {
    if (!is_safe_rel_cache_path(rel))
        return -1;

    char cur[WKAL_CLEANER_MAX_PATH];
    size_t base_len = strlen(base_dir);
    if (base_len == 0 || base_len >= sizeof(cur))
        return -1;
    memcpy(cur, base_dir, base_len + 1);

    const char *p = rel;
    while (*p) {
        const char *slash = strchr(p, '/');
        if (!slash) {
            char final_path[WKAL_CLEANER_MAX_PATH];
            if (join_path(final_path, sizeof(final_path), cur, p) != 0)
                return -1;
            return unlink_regular_file_if_present(final_path);
        }

        size_t seg_len = (size_t)(slash - p);
        size_t cur_len = strlen(cur);
        if (cur_len + 1u + seg_len >= sizeof(cur)) {
            installer_log(INSTALLER_LOG_PREFIX " Path too long under %s\n",
                          base_dir);
            return -1;
        }
        cur[cur_len] = '/';
        memcpy(cur + cur_len + 1u, p, seg_len);
        cur[cur_len + 1u + seg_len] = '\0';

        struct stat st;
        if (lstat(cur, &st) != 0) {
            if (errno == ENOENT)
                return 0;
            installer_log(INSTALLER_LOG_PREFIX " Cannot inspect %s (errno=%d)\n",
                          cur, errno);
            return -1;
        }
        if (!S_ISDIR(st.st_mode)) {
            installer_log(INSTALLER_LOG_PREFIX
                          " Refusing to traverse non-directory %s\n",
                          cur);
            return -1;
        }
        p = slash + 1;
    }
    return -1;
}

static int remove_corrupt_appcache_db(const char *appcache_dir) {
    static const char *const k_files[] = {
        "ApplicationCache.db",
        "ApplicationCache.db-wal",
        "ApplicationCache.db-shm",
        "ApplicationCache.db-journal",
    };
    int ret = 0;

    for (size_t i = 0; i < sizeof(k_files) / sizeof(k_files[0]); i++) {
        char path[WKAL_CLEANER_MAX_PATH];
        if (join_path(path, sizeof(path), appcache_dir, k_files[i]) != 0) {
            ret = -1;
            continue;
        }
        if (unlink_regular_file_if_present(path) != 0)
            ret = -1;
    }
    return ret;
}

static int table_exists(sqlite3 *db, const char *name, int *out_rc) {
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(
        db,
        "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1 LIMIT 1;",
        -1, &st, NULL);
    if (rc != SQLITE_OK) {
        *out_rc = rc;
        return -1;
    }
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc == SQLITE_ROW) {
        *out_rc = SQLITE_OK;
        return 1;
    }
    if (rc == SQLITE_DONE) {
        *out_rc = SQLITE_OK;
        return 0;
    }
    *out_rc = rc;
    return -1;
}

static int run_delete_4(sqlite3 *db, const char *sql,
                        const char *p1, const char *p2,
                        const char *p3, const char *p4) {
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
    if (rc != SQLITE_OK)
        return rc;
    sqlite3_bind_text(st, 1, p1, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, p2, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, p3, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, p4, -1, SQLITE_STATIC);
    rc = sqlite3_step(st);
    int fin_rc = sqlite3_finalize(st);
    if (rc == SQLITE_DONE)
        return fin_rc;
    return rc;
}

static int run_delete_2(sqlite3 *db, const char *sql,
                        const char *p1, const char *p2) {
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
    if (rc != SQLITE_OK)
        return rc;
    sqlite3_bind_text(st, 1, p1, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, p2, -1, SQLITE_STATIC);
    rc = sqlite3_step(st);
    int fin_rc = sqlite3_finalize(st);
    if (rc == SQLITE_DONE)
        return fin_rc;
    return rc;
}

/*
 * Unlink any flat resource files queued into DeletedCacheResources by WebKit's
 * CacheResourceDataDeleted trigger, then remove only the rows whose backing
 * files were safely removed (or already absent).
 */
static int cleanup_deleted_resources(sqlite3 *db, const char *appcache_dir,
                                     int *out_sqlite_rc) {
    *out_sqlite_rc = SQLITE_OK;

    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(
        db, "SELECT id, path FROM DeletedCacheResources;", -1, &st, NULL);
    if (rc != SQLITE_OK) {
        *out_sqlite_rc = rc;
        return -1;
    }

    sqlite3_int64 *done_ids = NULL;
    size_t done_count = 0;
    size_t done_cap = 0;
    int had_file_err = 0;
    int alloc_err = 0;

    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        sqlite3_int64 row_id = sqlite3_column_int64(st, 0);
        const char *rel = (const char *)sqlite3_column_text(st, 1);

        int safe_to_clear_row = 0;
        if (!rel || rel[0] == '\0') {
            safe_to_clear_row = 1;
        } else if (!is_safe_rel_cache_path(rel)) {
            installer_log(INSTALLER_LOG_PREFIX
                          " Refusing unsafe DeletedCacheResources path: %s\n",
                          rel);
            had_file_err = 1;
        } else if (unlink_rel_regular_file_if_present(appcache_dir, rel) == 0) {
            safe_to_clear_row = 1;
        } else {
            had_file_err = 1;
        }

        if (safe_to_clear_row) {
            if (done_count == done_cap) {
                if (done_cap > SIZE_MAX / 2u / sizeof(*done_ids)) {
                    alloc_err = 1;
                    break;
                }
                size_t ncap = done_cap ? done_cap * 2u : 16u;
                sqlite3_int64 *nb = (sqlite3_int64 *)realloc(
                    done_ids, ncap * sizeof(*done_ids));
                if (!nb) {
                    alloc_err = 1;
                    break;
                }
                done_ids = nb;
                done_cap = ncap;
            }
            done_ids[done_count++] = row_id;
        }
    }

    int fin_rc = sqlite3_finalize(st);
    if (alloc_err) {
        free(done_ids);
        *out_sqlite_rc = SQLITE_NOMEM;
        return -1;
    }
    if (rc != SQLITE_DONE) {
        free(done_ids);
        *out_sqlite_rc = rc;
        return -1;
    }
    if (fin_rc != SQLITE_OK) {
        free(done_ids);
        *out_sqlite_rc = fin_rc;
        return -1;
    }

    if (done_count > 0) {
        rc = sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
        if (rc != SQLITE_OK) {
            free(done_ids);
            *out_sqlite_rc = rc;
            return -1;
        }

        sqlite3_stmt *del = NULL;
        rc = sqlite3_prepare_v2(
            db, "DELETE FROM DeletedCacheResources WHERE id = ?1;",
            -1, &del, NULL);
        if (rc != SQLITE_OK) {
            (void)sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
            free(done_ids);
            *out_sqlite_rc = rc;
            return -1;
        }

        for (size_t i = 0; i < done_count; i++) {
            sqlite3_reset(del);
            sqlite3_bind_int64(del, 1, done_ids[i]);
            rc = sqlite3_step(del);
            if (rc != SQLITE_DONE) {
                break;
            }
        }
        int del_fin = sqlite3_finalize(del);
        if (rc != SQLITE_DONE || del_fin != SQLITE_OK) {
            (void)sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
            free(done_ids);
            *out_sqlite_rc = (rc != SQLITE_DONE) ? rc : del_fin;
            return -1;
        }

        rc = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
        if (rc != SQLITE_OK) {
            (void)sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
            free(done_ids);
            *out_sqlite_rc = rc;
            return -1;
        }
    }

    free(done_ids);
    return had_file_err ? -1 : 0;
}

int installer_clear_origin_appcache(const char *shell_path, int port) {
    if (!shell_path || shell_path[0] == '\0' || port <= 0 || port > 65535) {
        installer_log(INSTALLER_LOG_PREFIX
                      " Invalid AppCache cleaner arguments (port=%d)\n",
                      port);
        return -1;
    }

    if (strlen(shell_path) >= WKAL_CLEANER_MAX_PATH) {
        installer_log(INSTALLER_LOG_PREFIX " WebKit shell path too long\n");
        return -1;
    }

    struct stat st;
    if (lstat(shell_path, &st) != 0) {
        if (errno == ENOENT) {
            installer_log(INSTALLER_LOG_PREFIX
                          " No webkit/shell directory at %s, nothing to clear\n",
                          shell_path);
            return 0;
        }
        installer_log(INSTALLER_LOG_PREFIX " Cannot inspect %s (errno=%d)\n",
                      shell_path, errno);
        return -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        installer_log(INSTALLER_LOG_PREFIX
                      " %s is not a directory; refusing to follow it\n",
                      shell_path);
        return -1;
    }

    char appcache_dir[WKAL_CLEANER_MAX_PATH];
    if (join_path(appcache_dir, sizeof(appcache_dir), shell_path, "appcache") != 0)
        return -1;

    if (lstat(appcache_dir, &st) != 0) {
        if (errno == ENOENT) {
            installer_log(INSTALLER_LOG_PREFIX
                          " No appcache directory at %s, nothing to clear\n",
                          appcache_dir);
            return 0;
        }
        installer_log(INSTALLER_LOG_PREFIX " Cannot inspect %s (errno=%d)\n",
                      appcache_dir, errno);
        return -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        installer_log(INSTALLER_LOG_PREFIX
                      " %s is not a directory; refusing to follow it\n",
                      appcache_dir);
        return -1;
    }

    char db_path[WKAL_CLEANER_MAX_PATH];
    if (join_path(db_path, sizeof(db_path), appcache_dir, "ApplicationCache.db") != 0)
        return -1;

    if (lstat(db_path, &st) != 0) {
        if (errno == ENOENT) {
            installer_log(INSTALLER_LOG_PREFIX
                          " No ApplicationCache.db at %s, nothing to clear\n",
                          db_path);
            return 0;
        }
        installer_log(INSTALLER_LOG_PREFIX " Cannot inspect %s (errno=%d)\n",
                      db_path, errno);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        installer_log(INSTALLER_LOG_PREFIX
                      " %s is not a regular file; refusing to open it\n",
                      db_path);
        return -1;
    }
    if (st.st_size == 0) {
        installer_log(INSTALLER_LOG_PREFIX
                      " Empty ApplicationCache.db, nothing to clear\n");
        return 0;
    }

    uid_t saved_euid = geteuid();
    int switched_euid = 0;
    if (saved_euid == 0 && st.st_uid != 0) {
        if (seteuid(st.st_uid) == 0) {
            switched_euid = 1;
        }
    }

    int final_ret = -1;
    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READWRITE, NULL);
    if (rc != SQLITE_OK) {
        if (db)
            sqlite3_close(db);
        if (is_corrupt_rc(rc)) {
            installer_log(INSTALLER_LOG_PREFIX
                          " ApplicationCache.db corrupt on open (rc=%d); removing DB files only\n",
                          rc);
            final_ret = remove_corrupt_appcache_db(appcache_dir);
            goto out_euid;
        }
        installer_log(INSTALLER_LOG_PREFIX
                      " Failed to open ApplicationCache.db (rc=%d)\n",
                      rc);
        goto out_euid;
    }

    if (sqlite3_db_readonly(db, "main") != 0) {
        installer_log(INSTALLER_LOG_PREFIX
                      " ApplicationCache.db opened read-only; refusing to proceed\n");
        sqlite3_close(db);
        goto out_euid;
    }

    sqlite3_busy_timeout(db, WKAL_CLEANER_BUSY_TIMEOUT_MS);
    (void)sqlite3_exec(db, "PRAGMA temp_store=MEMORY;", NULL, NULL, NULL);

    char origin_ip[64];
    char origin_lh[64];
    char url_ip[96];
    char url_lh[96];
    snprintf(origin_ip, sizeof(origin_ip), "http_127.0.0.1_%d", port);
    snprintf(origin_lh, sizeof(origin_lh), "http_localhost_%d", port);
    snprintf(url_ip, sizeof(url_ip), "http://127.0.0.1:%d/%%", port);
    snprintf(url_lh, sizeof(url_lh), "http://localhost:%d/%%", port);

    int in_tx = 0;
    int corrupt = 0;
    int had_deleted_table = 0;

    rc = sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        corrupt = is_corrupt_rc(rc);
        goto fail_db;
    }
    in_tx = 1;

    int sql_rc = SQLITE_OK;
    int has_groups = table_exists(db, "CacheGroups", &sql_rc);
    if (has_groups < 0) { rc = sql_rc; corrupt = is_corrupt_rc(rc); goto fail_db; }

    int has_caches = table_exists(db, "Caches", &sql_rc);
    if (has_caches < 0) { rc = sql_rc; corrupt = is_corrupt_rc(rc); goto fail_db; }

    int has_origins = table_exists(db, "Origins", &sql_rc);
    if (has_origins < 0) { rc = sql_rc; corrupt = is_corrupt_rc(rc); goto fail_db; }

    had_deleted_table = table_exists(db, "DeletedCacheResources", &sql_rc);
    if (had_deleted_table < 0) { rc = sql_rc; corrupt = is_corrupt_rc(rc); goto fail_db; }

    if (!has_groups && !has_caches && !has_origins) {
        (void)sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
        sqlite3_close(db);
        installer_log(INSTALLER_LOG_PREFIX
                      " ApplicationCache.db has no AppCache tables yet\n");
        final_ret = 0;
        goto out_euid;
    }

    if (has_caches && has_groups) {
        rc = run_delete_4(
            db,
            "DELETE FROM Caches WHERE cacheGroup IN ("
            "  SELECT id FROM CacheGroups"
            "  WHERE origin IN (?1, ?2)"
            "     OR manifestURL LIKE ?3"
            "     OR manifestURL LIKE ?4"
            ");",
            origin_ip, origin_lh, url_ip, url_lh);
        if (rc != SQLITE_OK) { corrupt = is_corrupt_rc(rc); goto fail_db; }
    }

    if (has_groups) {
        rc = run_delete_4(
            db,
            "DELETE FROM CacheGroups"
            " WHERE origin IN (?1, ?2)"
            "    OR manifestURL LIKE ?3"
            "    OR manifestURL LIKE ?4;",
            origin_ip, origin_lh, url_ip, url_lh);
        if (rc != SQLITE_OK) { corrupt = is_corrupt_rc(rc); goto fail_db; }
    }

    if (has_origins) {
        rc = run_delete_2(
            db,
            "DELETE FROM Origins WHERE origin IN (?1, ?2);",
            origin_ip, origin_lh);
        if (rc != SQLITE_OK) { corrupt = is_corrupt_rc(rc); goto fail_db; }
    }

    rc = sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        corrupt = is_corrupt_rc(rc);
        goto fail_db;
    }
    in_tx = 0;

    int cleanup_err = 0;
    if (had_deleted_table) {
        int del_sql_rc = SQLITE_OK;
        if (cleanup_deleted_resources(db, appcache_dir, &del_sql_rc) != 0) {
            if (is_corrupt_rc(del_sql_rc)) {
                rc = del_sql_rc;
                corrupt = 1;
                goto fail_db;
            }
            cleanup_err = 1;
        }
    }

    /* Best-effort WAL checkpoint; non-fatal if another process holds a reader. */
    int wal_log = 0, wal_ckpt = 0;
    if (sqlite3_wal_checkpoint_v2(db, NULL, SQLITE_CHECKPOINT_TRUNCATE,
                                  &wal_log, &wal_ckpt) != SQLITE_OK) {
        (void)sqlite3_wal_checkpoint_v2(db, NULL, SQLITE_CHECKPOINT_PASSIVE,
                                        &wal_log, &wal_ckpt);
    }

    sqlite3_close(db);

    if (cleanup_err) {
        installer_log(INSTALLER_LOG_PREFIX
                      " Cleared AppCache rows for port %d with file cleanup warnings\n",
                      port);
        final_ret = -1;
        goto out_euid;
    }

    installer_log(INSTALLER_LOG_PREFIX
                  " Surgically cleared AppCache origin for port %d\n",
                  port);
    final_ret = 0;
    goto out_euid;

fail_db:
    if (in_tx)
        (void)sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    sqlite3_close(db);

    if (corrupt) {
        installer_log(INSTALLER_LOG_PREFIX
                      " ApplicationCache.db corrupt (rc=%d); removing DB files only\n",
                      rc);
        final_ret = remove_corrupt_appcache_db(appcache_dir);
        goto out_euid;
    }

    installer_log(INSTALLER_LOG_PREFIX
                  " Failed to clear AppCache origin for port %d (sqlite rc=%d)\n",
                  port, rc);
    final_ret = -1;

out_euid:
    if (switched_euid && seteuid(saved_euid) != 0) {
        installer_log(INSTALLER_LOG_PREFIX " Failed to restore EUID (errno=%d)\n", errno);
    }
    return final_ret;
}

int installer_clear_webkit_data(void) {
    /* Only the active signed-in user's origin cache is cleared. Fall back to
     * GetInitialUser when GetForegroundUser is unavailable outside ShellUI. */
    extern int sceUserServiceGetForegroundUser(int *);
    extern int sceUserServiceGetInitialUser(int *);
    int user_id = -1;
    /* PS5 SceUserServiceUserId is a 32-bit ID where only 0 and -1
     * (SCE_USER_SERVICE_USER_ID_INVALID) are invalid; valid IDs may have bit 31
     * set (negative as signed int). */
    if (sceUserServiceGetForegroundUser(&user_id) != 0 ||
        user_id == 0 || user_id == -1) {
        user_id = -1;
        if (sceUserServiceGetInitialUser(&user_id) != 0 ||
            user_id == 0 || user_id == -1) {
            installer_log(INSTALLER_LOG_PREFIX " Cannot determine current user\n");
            return -1;
        }
    }

    char shell_path[WKAL_CLEANER_MAX_PATH];
    int len = snprintf(shell_path, sizeof(shell_path),
                       "%s/%08x/webkit/shell", WKAL_USER_HOME_BASE,
                       (unsigned int)user_id);
    if (len < 0 || (size_t)len >= sizeof(shell_path)) {
        installer_log(INSTALLER_LOG_PREFIX " WebKit shell path too long\n");
        return -1;
    }

    return installer_clear_origin_appcache(shell_path, WKALI_PORT);
}
