/* Host unit tests for src/companion_install.c */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "companion_install.h"

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    size_t len = strlen(content);
    assert(fwrite(content, 1, len, f) == len);
    assert(fclose(f) == 0);
}

static void mk_app_dir(const char *apps_root, const char *tid, char *scesys_out, size_t cap) {
    char app_dir[320];
    int n1 = snprintf(app_dir, sizeof(app_dir), "%s/%s", apps_root, tid);
    assert(n1 > 0 && (size_t)n1 < sizeof(app_dir));
    (void)mkdir(app_dir, 0755);
    int n2 = snprintf(scesys_out, cap, "%s/sce_sys", app_dir);
    assert(n2 > 0 && (size_t)n2 < cap);
    (void)mkdir(scesys_out, 0755);
}

static void test_version_parsing(void) {
    assert(wkal_companion_parse_version_num("v1") == 1);
    assert(wkal_companion_parse_version_num("V2") == 2);
    assert(wkal_companion_parse_version_num("16") == 16);
    assert(wkal_companion_parse_version_num("3-dev-abc1234") == 3);
    assert(wkal_companion_parse_version_num("2-dirty-20261223") == 2);
    assert(wkal_companion_parse_version_num("") == 0);
    assert(wkal_companion_parse_version_num(NULL) == 0);
    assert(wkal_companion_parse_version_num("legacy") == 0);
    assert(wkal_companion_parse_version_num("v") == 0);
    assert(wkal_companion_parse_version_num("13abc") == 0);
    assert(wkal_companion_parse_version_num("v1.2") == 0);
    assert(wkal_companion_parse_version_num("999999999999") == 0);
}

static void test_should_install_policy(const char *tmpdir) {
    char apps_root[256];
    char scesys[512];
    char param[640];
    char meta[640];

    snprintf(apps_root, sizeof(apps_root), "%s/apps", tmpdir);
    assert(mkdir(apps_root, 0755) == 0);

    /* 1. Not installed -> must install. */
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 1);

    /* 2. Installed without nano_meta.txt (legacy) -> must install. */
    mk_app_dir(apps_root, "WKMG00001", scesys, sizeof(scesys));
    snprintf(param, sizeof(param), "%s/param.json", scesys);
    snprintf(meta, sizeof(meta), "%s/nano_meta.txt", scesys);
    write_file(param, "{\"titleId\":\"WKMG00001\",\"titleName\":\"Nano Manager\"}");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 1);

    /* 3. Legacy Nano Manager from ps5-nano-loader (v16 > v2 numerically!) ->
     * must STILL migrate because profile & repo differ. */
    write_file(meta,
               "profile=nano-manager\nversion=16\ntitle_id=WKMG00001\n"
               "app_name=Nano Manager\nrepo=victorgmbraga/ps5-nano-loader\n");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 1);

    /* 4. Older Nano Store (v1 < bundled v2) -> must upgrade. */
    write_file(meta,
               "profile=nano-store\nversion=1\ntitle_id=WKMG00001\n"
               "app_name=Nano Store\nrepo=victorgmbraga/ps5-nano-store\n");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 1);

    /* 5. Same version Nano Store (v2 == bundled v2) -> skip. */
    write_file(meta,
               "profile=nano-store\nversion=2\ntitle_id=WKMG00001\n"
               "app_name=Nano Store\nrepo=victorgmbraga/ps5-nano-store\n");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);

    /* 6. Newer Nano Store (v5 > bundled v2) -> MUST skip (never downgrade!). */
    write_file(meta,
               "profile=nano-store\nversion=5\ntitle_id=WKMG00001\n"
               "app_name=Nano Store\nrepo=victorgmbraga/ps5-nano-store\n");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);

    /* 7. Invalid or over-long arguments -> return 0 safely. */
    assert(wkal_companion_should_install(
               NULL, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);
    assert(wkal_companion_should_install(
               apps_root, "BAD", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);
    {
        char huge_root[400];
        memset(huge_root, 'a', sizeof(huge_root) - 1);
        huge_root[0] = '/';
        huge_root[sizeof(huge_root) - 1] = '\0';
        assert(wkal_companion_should_install(
                   huge_root, "WKMG00001", "nano-store",
                   "victorgmbraga/ps5-nano-store", "v2") == 0);
    }

    /* 8. Post-install verification rejects stale/legacy upgrades and empty param.json. */
    assert(wkal_companion_verify_installed(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 1);
    assert(wkal_companion_verify_installed(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v5") == 1);
    assert(wkal_companion_verify_installed(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v6") == 0);

    /* Stale v1 metadata with pre-existing param.json must fail verification. */
    write_file(meta,
               "profile=nano-store\nversion=1\ntitle_id=WKMG00001\n"
               "app_name=Nano Store\nrepo=victorgmbraga/ps5-nano-store\n");
    assert(wkal_companion_verify_installed(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);

    /* 0-byte param.json must trigger repair (should_install == 1) and fail verification. */
    write_file(meta,
               "profile=nano-store\nversion=2\ntitle_id=WKMG00001\n"
               "app_name=Nano Store\nrepo=victorgmbraga/ps5-nano-store\n");
    write_file(param, "");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 1);
    assert(wkal_companion_verify_installed(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);
    /* Traversal/non-alphanumeric 9-char and Sony system NPXS* title IDs must be rejected. */
    assert(wkal_companion_should_install(
               apps_root, "../etc/..", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);
    assert(wkal_companion_should_install(
               apps_root, "NPXS40001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);
    assert(wkal_companion_verify_installed(
               apps_root, "NPXS40001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v2") == 0);

    /* 9. Pre-release/dev/dirty build at same numeric version must upgrade to
     *    clean stable release (e.g. 9-pre-1 / 9-dev-abc -> v9), while a stable
     *    release must NOT downgrade to a prerelease of the same number. */
    write_file(param, "{\"titleId\":\"WKMG00001\",\"titleName\":\"Nano Store\"}");
    write_file(meta,
               "profile=nano-store\nversion=9-pre-1\ntitle_id=WKMG00001\n"
               "app_name=Nano Store\nrepo=victorgmbraga/ps5-nano-store\n");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v9") == 1);
    assert(wkal_companion_verify_installed(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v9") == 0);
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v9-pre-1") == 0);
    assert(wkal_companion_verify_installed(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v9-pre-1") == 1);

    write_file(meta,
               "profile=nano-store\nversion=9\ntitle_id=WKMG00001\n"
               "app_name=Nano Store\nrepo=victorgmbraga/ps5-nano-store\n");
    assert(wkal_companion_should_install(
               apps_root, "WKMG00001", "nano-store",
               "victorgmbraga/ps5-nano-store", "v9-pre-1") == 0);

    /* 10. Boundary-length apps_root (288..290 bytes, where param_path fits in
     *     320 bytes but meta_path overflows) must NEVER falsely verify as 1. */
    {
        char border_root[300];
        memset(border_root, 'a', 289);
        border_root[0] = '/';
        border_root[289] = '\0';
        assert(wkal_companion_should_install(
                   border_root, "WKMG00001", "nano-store",
                   "victorgmbraga/ps5-nano-store", "v2") == 0);
        assert(wkal_companion_verify_installed(
                   border_root, "WKMG00001", "nano-store",
                   "victorgmbraga/ps5-nano-store", "v2") == 0);
    }
}

int main(int argc, char **argv) {
    assert(argc == 2);
    test_version_parsing();
    test_should_install_policy(argv[1]);
    printf("companion_install host unit tests passed.\n");
    return 0;
}
