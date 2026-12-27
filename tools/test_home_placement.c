/* Host unit tests for src/home_placement.c.
 *
 * When compiled with -DWKAL_HOME_PLACEMENT_NO_SQLITE, tests the pure helpers
 * (Title ID validation, dispLocation concept bitfield mapping, table suffix
 * sanitization, and ConceptInfoJson field_list integer patching).
 *
 * When compiled with SQLite enabled (linking build/deps/sqlite/sqlite3.c or
 * host libsqlite3), additionally exercises wkal_home_placement_apply_paths()
 * end-to-end against temporary PS5-schema app.db / appinfo.db files passed on
 * the command line: argv[1]=app.db, argv[2]=appinfo.db.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home_placement.h"

static void test_pure_helpers(void) {
    assert(wkal_hp_validate_title_id("WKKS00001") == 1);
    assert(wkal_hp_validate_title_id("PPSA21564") == 1);
    assert(wkal_hp_validate_title_id(NULL) == 0);
    assert(wkal_hp_validate_title_id("") == 0);
    assert(wkal_hp_validate_title_id("WKKS0001") == 0);
    assert(wkal_hp_validate_title_id("WKKS000010") == 0);
    assert(wkal_hp_validate_title_id("wkks00001") == 0);
    assert(wkal_hp_validate_title_id("WKKS0000'") == 0);

    assert(wkal_hp_concept_disp_location(0) == 0);
    assert(wkal_hp_concept_disp_location(138) == 1162);  /* Games */
    assert(wkal_hp_concept_disp_location(1162) == 1162); /* Idempotent Games */
    assert(wkal_hp_concept_disp_location(188) == 2236);  /* Media */
    assert(wkal_hp_concept_disp_location(2236) == 2236); /* Idempotent Media */
    assert(wkal_hp_concept_disp_location(142) == (142 | 0xC00)); /* Both */

    assert(wkal_hp_is_safe_table_suffix("0395971800") == 1);
    assert(wkal_hp_is_safe_table_suffix("0") == 1);
    assert(wkal_hp_is_safe_table_suffix("") == 0);
    assert(wkal_hp_is_safe_table_suffix(NULL) == 0);
    assert(wkal_hp_is_safe_table_suffix("0395971800;DROP") == 0);
    assert(wkal_hp_is_safe_table_suffix("0395971800_bak") == 0);
    assert(wkal_hp_is_safe_table_suffix("123456789012345678901") == 0);

    /* Real FW 11.60 ConceptInfoJson shape */
    const char *cjson =
        "{\"field_list\":["
        "{\"data\":2,\"key\":\"content_type\",\"size\":8,\"type\":0},"
        "{\"data\":\"http://127.0.0.1:18182/app/index.html\",\"key\":\"deeplink_uri\",\"size\":37,\"type\":2},"
        "{\"data\":188,\"key\":\"display_location\",\"size\":8,\"type\":0},"
        "{\"data\":\"psmediahub:main?titleId=WKKS00001\",\"key\":\"hubapp_uri\",\"size\":33,\"type\":2},"
        "{\"data\":100,\"key\":\"sort_priority\",\"size\":8,\"type\":0}"
        "]}";

    char *p1 = wkal_hp_patch_field_list_int(cjson, "display_location", 138);
    assert(p1 != NULL);
    assert(strstr(p1, "{\"data\":138,\"key\":\"display_location\"") != NULL);
    assert(strstr(p1, "{\"data\":100,\"key\":\"sort_priority\"") != NULL);
    assert(strstr(p1, "\"deeplink_uri\"") != NULL);

    char *p2 = wkal_hp_patch_field_list_int(p1, "sort_priority", 50);
    assert(p2 != NULL);
    assert(strstr(p2, "{\"data\":138,\"key\":\"display_location\"") != NULL);
    assert(strstr(p2, "{\"data\":50,\"key\":\"sort_priority\"") != NULL);
    assert(strstr(p2, "{\"data\":2,\"key\":\"content_type\"") != NULL);

    /* Missing key or non-numeric data returns NULL cleanly */
    assert(wkal_hp_patch_field_list_int(cjson, "missing_key", 50) == NULL);
    assert(wkal_hp_patch_field_list_int(cjson, "deeplink_uri", 50) == NULL);

    /* Whitespace tolerance */
    const char *spaced = "{\"field_list\":[{\"data\" : 100, \"key\" : \"sort_priority\"}]}";
    char *p3 = wkal_hp_patch_field_list_int(spaced, "sort_priority", 50);
    assert(p3 != NULL);
    assert(strstr(p3, "\"data\" : 50, \"key\" : \"sort_priority\"") != NULL);

    /* String patching updates both "data" and "size" inside field_list */
    char *p4 = wkal_hp_patch_field_list_str(cjson, "hubapp_uri", "pshome:gamehub?titleId=WKKS00001");
    assert(p4 != NULL);
    assert(strstr(p4, "{\"data\":\"pshome:gamehub?titleId=WKKS00001\",\"key\":\"hubapp_uri\",\"size\":32,\"type\":2}") != NULL);
    /* Reject JSON-breaking quotes/backslashes or integer fields */
    assert(wkal_hp_patch_field_list_str(cjson, "hubapp_uri", "bad\"quote") == NULL);
    assert(wkal_hp_patch_field_list_str(cjson, "hubapp_uri", "bad\\slash") == NULL);
    assert(wkal_hp_patch_field_list_str(cjson, "display_location", "138") == NULL);
    assert(wkal_hp_patch_field_list_str(cjson, "missing_key", "ok") == NULL);

    /* String patching handles braces inside quoted values and updates size */
    const char *braced =
        "{\"field_list\":["
        "{\"data\":\"psmediahub:main?x={a}b\",\"key\":\"hubapp_uri\",\"size\":21,\"type\":2}"
        "]}";
    char *p5 = wkal_hp_patch_field_list_str(braced, "hubapp_uri", "pshome:gamehub?titleId=WKKS00001");
    assert(p5 != NULL);
    assert(strstr(p5, "{\"data\":\"pshome:gamehub?titleId=WKKS00001\",\"key\":\"hubapp_uri\",\"size\":32,\"type\":2}") != NULL);

    free(p1);
    free(p2);
    free(p3);
    free(p4);
    free(p5);
}

int main(int argc, char **argv) {
    test_pure_helpers();

#ifndef WKAL_HOME_PLACEMENT_NO_SQLITE
    if (argc == 3 && strcmp(argv[1], "--clear-cache") == 0) {
        wkal_home_clear_query_cache_dir(argv[2]);
        printf("home_placement query cache clear test passed.\n");
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "--expect-db-err") == 0) {
        int rc = wkal_home_placement_apply_paths(argv[2], argv[3], "WKKS00001", 138, 50);
        assert(rc == WKAL_HP_ERR_DB);
        printf("home_placement sqlite error-path test passed.\n");
        return 0;
    }
    if (argc == 3) {
        const char *app_db = argv[1];
        const char *info_db = argv[2];

        /* Invalid arguments */
        assert(wkal_home_placement_apply_paths(app_db, info_db, "bad", 138, 50) == WKAL_HP_ERR_INVALID);
        assert(wkal_home_placement_apply_paths(app_db, info_db, "WKKS00001", 138, 1000) == WKAL_HP_ERR_INVALID);
        assert(wkal_home_placement_apply_paths(app_db, info_db, "WKKS00001", 0, 0) == WKAL_HP_UNCHANGED);

        /* First apply upgrades WKKS00001 from Media (188/2236, sort=100) to Games (138/1162, sort=50) */
        int rc1 = wkal_home_placement_apply_paths(app_db, info_db, "WKKS00001", 138, 50);
        assert(rc1 == WKAL_HP_APPLIED);

        /* Second apply is a pure read-only no-op */
        int rc2 = wkal_home_placement_apply_paths(app_db, info_db, "WKKS00001", 138, 50);
        assert(rc2 == WKAL_HP_UNCHANGED);

        printf("home_placement sqlite end-to-end tests passed.\n");
    }
#else
    (void)argc;
    (void)argv;
#endif

    printf("home_placement host unit tests passed.\n");
    return 0;
}
