#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "installer_support.h"
#include "webkit_cleaner.h"
#include "webkit_cleaner_origin.h"

static int fg_user_rc = 0;
static int fg_user_uid = 42; /* 0x0000002a */
static int init_user_rc = -1;
static int init_user_uid = 0;

void installer_log(const char *fmt, ...) {
    (void)fmt;
}

int sceUserServiceGetForegroundUser(int *uid) {
    *uid = fg_user_uid;
    return fg_user_rc;
}

int sceUserServiceGetInitialUser(int *uid) {
    *uid = init_user_uid;
    return init_user_rc;
}

static void mkpath(char *out, size_t size, const char *root, const char *rel) {
    int len = snprintf(out, size, "%s%s", root, rel);
    assert(len > 0 && (size_t)len < size);
}

static int path_exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

static int path_is_symlink(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

static void assert_file_content(const char *path, const char *expected) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    char buf[128];
    size_t n = fread(buf, 1, sizeof(buf), f);
    assert(fclose(f) == 0);
    assert(n == strlen(expected));
    assert(memcmp(buf, expected, n) == 0);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *root = argv[1];

    char shell_2a[1024];
    char ext_18185[1024];
    char ext_18191[1024];
    char cookies_2a[1024];
    char obs_2a[1024];
    char keep_2b[1024];

    mkpath(shell_2a, sizeof(shell_2a), root, "/user/home/0000002a/webkit/shell");
    mkpath(ext_18185, sizeof(ext_18185), root, "/user/home/0000002a/webkit/shell/appcache/ext_18185.bin");
    mkpath(ext_18191, sizeof(ext_18191), root, "/user/home/0000002a/webkit/shell/appcache/ext_18191.bin");
    mkpath(cookies_2a, sizeof(cookies_2a), root, "/user/home/0000002a/webkit/shell/NKCookie.jar.db");
    mkpath(obs_2a, sizeof(obs_2a), root, "/user/home/0000002a/webkit/shell/resourceloadstatistics/observations.db");
    mkpath(keep_2b, sizeof(keep_2b), root, "/user/home/0000002b/keep");

    /* 1. Invalid arguments and over-long shell paths are rejected. */
    assert(installer_clear_origin_appcache(NULL, 18185) == -1);
    assert(installer_clear_origin_appcache("", 18185) == -1);
    assert(installer_clear_origin_appcache(shell_2a, 0) == -1);
    assert(installer_clear_origin_appcache(shell_2a, -5) == -1);
    assert(installer_clear_origin_appcache(shell_2a, 65536) == -1);
    {
        char huge[1100];
        memset(huge, 'a', sizeof(huge) - 1);
        huge[0] = '/';
        huge[sizeof(huge) - 1] = '\0';
        assert(installer_clear_origin_appcache(huge, 18185) == -1);
    }

    /* 2. Foreground user lookup errors fail cleanly when initial user also fails,
     *    and fall back to GetInitialUser when foreground user is unavailable. */
    fg_user_rc = -1;
    init_user_rc = -1;
    init_user_uid = 0;
    assert(installer_clear_webkit_data() == -1);
    fg_user_rc = 0;
    fg_user_uid = 0;
    assert(installer_clear_webkit_data() == -1);
    fg_user_uid = -1; /* SCE_USER_SERVICE_USER_ID_INVALID */
    assert(installer_clear_webkit_data() == -1);
    /* Valid PS5 user ID with MSB set (negative signed int, e.g. 0x8000002a):
     * must be accepted (returns 0 when directory does not exist, not -1). */
    fg_user_uid = (int)0x8000002aU;
    assert(installer_clear_webkit_data() == 0);
    fg_user_uid = 42;
    assert(path_exists(ext_18185));

    /* 3. Prefix safety: port 1818 must NOT delete port 18182/18185/18191. */
    assert(installer_clear_origin_appcache(shell_2a, 1818) == 0);
    assert(path_exists(ext_18185));
    assert(path_exists(ext_18191));

    /* 4. End-to-end installer_clear_webkit_data() (WKALI_PORT=18185) via
     *    GetInitialUser fallback when GetForegroundUser fails:
     *    deletes ONLY 18185 (including ext_18185.bin and sub/nested_18185.bin),
     *    preserving 18182, 18191 (ext_18191.bin), cookies, resource-load stats,
     *    and user 2b. */
    char nested_18185[1024];
    mkpath(nested_18185, sizeof(nested_18185), root,
           "/user/home/0000002a/webkit/shell/appcache/sub/nested_18185.bin");
    assert(path_exists(nested_18185));

    fg_user_rc = -1;
    fg_user_uid = 0;
    init_user_rc = 0;
    init_user_uid = 42;
    assert(installer_clear_webkit_data() == 0);
    fg_user_rc = 0;
    fg_user_uid = 42;
    assert(!path_exists(ext_18185));
    assert(!path_exists(nested_18185));
    assert_file_content(ext_18191, "keep-18191");
    assert_file_content(cookies_2a, "cookies-keep");
    assert_file_content(obs_2a, "rls-keep");
    assert_file_content(keep_2b, "other user");

    /* 5. Unsafe DeletedCacheResources paths (../ traversal, symlinked file,
     *    symlinked intermediate directory, and active ApplicationCache.db)
     *    must be refused without touching targets. */
    {
        char shell_unsafe[1024];
        char outside[1024];
        char outside_dir_target[1024];
        char evil_link[1024];
        char unsafe_db[1024];
        mkpath(shell_unsafe, sizeof(shell_unsafe), root, "/unsafe-shell");
        mkpath(outside, sizeof(outside), root, "/unsafe-shell/outside.txt");
        mkpath(outside_dir_target, sizeof(outside_dir_target), root,
               "/unsafe-shell/outside-dir/target.bin");
        mkpath(evil_link, sizeof(evil_link), root, "/unsafe-shell/appcache/evil_link.bin");
        mkpath(unsafe_db, sizeof(unsafe_db), root, "/unsafe-shell/appcache/ApplicationCache.db");

        assert(installer_clear_origin_appcache(shell_unsafe, 18185) == -1);
        assert_file_content(outside, "do-not-delete");
        assert_file_content(outside_dir_target, "do-not-delete-via-dir-symlink");
        assert(path_is_symlink(evil_link));
        /* ApplicationCache.db itself must never be unlinked via DeletedCacheResources. */
        assert(path_exists(unsafe_db));
    }

    /* 6. Symlinks at shell, appcache, or ApplicationCache.db are refused. */
    {
        char sym_shell[1024];
        mkpath(sym_shell, sizeof(sym_shell), root, "/sym-shell");
        assert(symlink(shell_2a, sym_shell) == 0);
        assert(installer_clear_origin_appcache(sym_shell, 18182) == -1);

        char dir_sym_ac[1024];
        char ac_link[1024];
        char target_ac[1024];
        mkpath(dir_sym_ac, sizeof(dir_sym_ac), root, "/dir-sym-ac");
        mkpath(ac_link, sizeof(ac_link), root, "/dir-sym-ac/appcache");
        mkpath(target_ac, sizeof(target_ac), root, "/user/home/0000002a/webkit/shell/appcache");
        assert(mkdir(dir_sym_ac, 0755) == 0);
        assert(symlink(target_ac, ac_link) == 0);
        assert(installer_clear_origin_appcache(dir_sym_ac, 18182) == -1);

        char dir_sym_db[1024];
        char dir_sym_db_ac[1024];
        char db_link[1024];
        char real_db[1024];
        mkpath(dir_sym_db, sizeof(dir_sym_db), root, "/dir-sym-db");
        mkpath(dir_sym_db_ac, sizeof(dir_sym_db_ac), root, "/dir-sym-db/appcache");
        mkpath(db_link, sizeof(db_link), root, "/dir-sym-db/appcache/ApplicationCache.db");
        mkpath(real_db, sizeof(real_db), root, "/user/home/0000002a/webkit/shell/appcache/ApplicationCache.db");
        assert(mkdir(dir_sym_db, 0755) == 0);
        assert(mkdir(dir_sym_db_ac, 0755) == 0);
        assert(symlink(real_db, db_link) == 0);
        assert(installer_clear_origin_appcache(dir_sym_db, 18182) == -1);
    }

    /* 7. Corrupt ApplicationCache.db removes ONLY ApplicationCache.db{,-wal,-shm,-journal},
     *    preserving cookies and other sibling data. */
    {
        char shell_corrupt[1024];
        char db_c[1024], wal_c[1024], shm_c[1024], jrn_c[1024], cookie_c[1024];
        mkpath(shell_corrupt, sizeof(shell_corrupt), root, "/corrupt-shell");
        mkpath(db_c, sizeof(db_c), root, "/corrupt-shell/appcache/ApplicationCache.db");
        mkpath(wal_c, sizeof(wal_c), root, "/corrupt-shell/appcache/ApplicationCache.db-wal");
        mkpath(shm_c, sizeof(shm_c), root, "/corrupt-shell/appcache/ApplicationCache.db-shm");
        mkpath(jrn_c, sizeof(jrn_c), root, "/corrupt-shell/appcache/ApplicationCache.db-journal");
        mkpath(cookie_c, sizeof(cookie_c), root, "/corrupt-shell/NKCookie.jar.db");

        assert(installer_clear_origin_appcache(shell_corrupt, 18185) == 0);
        assert(!path_exists(db_c));
        assert(!path_exists(wal_c));
        assert(!path_exists(shm_c));
        assert(!path_exists(jrn_c));
        assert_file_content(cookie_c, "cookies-survive-corrupt");
    }

    /* 8. Non-corrupt write error (read-only DB) must return -1 and NEVER wipe DB. */
    if (geteuid() != 0) {
        char shell_ro[1024];
        char db_ro[1024];
        mkpath(shell_ro, sizeof(shell_ro), root, "/ro-shell");
        mkpath(db_ro, sizeof(db_ro), root, "/ro-shell/appcache/ApplicationCache.db");

        assert(installer_clear_origin_appcache(shell_ro, 18185) == -1);
        assert(path_exists(db_ro));
    }

    /* 9. Missing directories, missing DB, 0-byte DB, and empty-schema DB are no-ops. */
    {
        char missing[1024];
        mkpath(missing, sizeof(missing), root, "/does-not-exist");
        assert(installer_clear_origin_appcache(missing, 18185) == 0);

        char empty_dir[1024];
        char empty_ac[1024];
        char zero_db[1024];
        mkpath(empty_dir, sizeof(empty_dir), root, "/zero-shell");
        mkpath(empty_ac, sizeof(empty_ac), root, "/zero-shell/appcache");
        mkpath(zero_db, sizeof(zero_db), root, "/zero-shell/appcache/ApplicationCache.db");
        assert(mkdir(empty_dir, 0755) == 0);
        assert(installer_clear_origin_appcache(empty_dir, 18185) == 0);
        assert(mkdir(empty_ac, 0755) == 0);
        assert(installer_clear_origin_appcache(empty_dir, 18185) == 0);
        FILE *f = fopen(zero_db, "wb");
        assert(f != NULL && fclose(f) == 0);
        assert(installer_clear_origin_appcache(empty_dir, 18185) == 0);

        char empty_tables[1024];
        mkpath(empty_tables, sizeof(empty_tables), root, "/empty-tables-shell");
        assert(installer_clear_origin_appcache(empty_tables, 18185) == 0);
    }

    puts("surgical webkit cleaner tests passed");
    return 0;
}
