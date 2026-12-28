#!/usr/bin/env python3
"""Offline host unit tests for src/home_placement.c."""

import json
import os
import sqlite3
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SQLITE_DIR = os.path.join(REPO, "build", "deps", "sqlite")
SQLITE_C = os.path.join(SQLITE_DIR, "sqlite3.c")
SQLITE_H = os.path.join(SQLITE_DIR, "sqlite3.h")


def create_fixture_dbs(app_db_path, info_db_path):
    """Build minimal PS5 FW 11.60 app.db and appinfo.db fixtures."""
    con = sqlite3.connect(app_db_path)
    con.executescript(
        """
        CREATE TABLE tbl_contentinfo (
            titleId TEXT PRIMARY KEY,
            titleName TEXT,
            categoryType INT,
            dispLocation INT,
            sortPriority INT,
            localConceptId TEXT,
            pprHubAppUri TEXT,
            AppInfoJson TEXT
        );
        CREATE TABLE tbl_conceptmetadata (
            localConceptId TEXT PRIMARY KEY,
            dispLocation INT,
            sortPriority INT,
            ConceptInfoJson TEXT
        );
        CREATE TABLE tbl_iconinfo_0395971800 (
            titleId TEXT PRIMARY KEY,
            dispLocation INT,
            visible INT,
            pinnedStatus INT,
            lastAccessIndex INT,
            deeplinkUri TEXT,
            hubAppUri TEXT,
            localConceptId TEXT
        );
        CREATE TABLE tbl_concepticoninfo_0395971800 (
            localConceptId TEXT PRIMARY KEY,
            primaryTitleId TEXT,
            dispLocation INT,
            validFlag INT,
            lastAccessIndex INT,
            deeplinkUri TEXT,
            hubAppUri TEXT
        );
        """
    )

    wkks_app_json = json.dumps(
        {
            "CATEGORY_TYPE": 65536,
            "DEEPLINK_URI": "http://127.0.0.1:18182/app/index.html",
            "DISPLAYLOCATION": 188,
            "HUBAPP_URI": "psmediahub:main?titleId=WKKS00001",
            "_sort_priority": 100,
        },
        separators=(",", ":"),
    )
    wkks_concept_json = json.dumps(
        {
            "field_list": [
                {"data": 2, "key": "content_type", "size": 8, "type": 0},
                {
                    "data": "http://127.0.0.1:18182/app/index.html",
                    "key": "deeplink_uri",
                    "size": 37,
                    "type": 2,
                },
                {"data": 188, "key": "display_location", "size": 8, "type": 0},
                {
                    "data": "psmediahub:main?titleId=WKKS00001",
                    "key": "hubapp_uri",
                    "size": 33,
                    "type": 2,
                },
                {"data": 100, "key": "sort_priority", "size": 8, "type": 0},
            ]
        },
        separators=(",", ":"),
    )

    con.executemany(
        "INSERT INTO tbl_contentinfo VALUES (?,?,?,?,?,?,?,?)",
        [
            ("NPXS40047", "PlayStation Store", 67108864, 146, 6, "cid:local:NPXS40047", "pshome:gamestore", "{}"),
            ("PPSA21564", "ASTRO BOT", 0, 138, 100, "cid:scp:000000000098a0fc", "pshome:gamehub?titleId=PPSA21564", '{"_sort_priority":100}'),
            ("WKKS00001", "kstuff-ng", 65536, 188, 100, "cid:local:WKKS00001", "psmediahub:main?titleId=WKKS00001", wkks_app_json),
        ],
    )
    con.executemany(
        "INSERT INTO tbl_conceptmetadata VALUES (?,?,?,?)",
        [
            ("cid:local:NPXS40047", 146, 6, "{}"),
            ("cid:scp:000000000098a0fc", 138, 100, "{}"),
            ("cid:local:WKKS00001", 188, 100, wkks_concept_json),
        ],
    )
    con.executemany(
        "INSERT INTO tbl_iconinfo_0395971800 VALUES (?,?,?,?,?,?,?,?)",
        [
            ("NPXS40047", 146, 1, None, 2, "", "pshome:gamestore", "cid:local:NPXS40047"),
            ("PPSA21564", 138, 1, None, 1585, "psgm:play?id=PPSA21564", "pshome:gamehub?titleId=PPSA21564", "cid:scp:000000000098a0fc"),
            ("WKKS00001", 188, 1, None, 1000, "http://127.0.0.1:18182/app/index.html", "psmediahub:main?titleId=WKKS00001", "cid:local:WKKS00001"),
        ],
    )
    con.executemany(
        "INSERT INTO tbl_concepticoninfo_0395971800 VALUES (?,?,?,?,?,?,?)",
        [
            ("cid:local:NPXS40047", "NPXS40047", 146, 1, 2, "", "pshome:gamestore"),
            ("cid:scp:000000000098a0fc", "PPSA21564", 1162, 1, 1585, "psgm:play?id=PPSA21564", "pshome:gamehub?titleId=PPSA21564"),
            ("cid:local:WKKS00001", "WKKS00001", 2236, 1, 1000, "http://127.0.0.1:18182/app/index.html", "psmediahub:main?titleId=WKKS00001"),
        ],
    )
    con.commit()
    con.close()

    con2 = sqlite3.connect(info_db_path)
    con2.executescript(
        """
        CREATE TABLE tbl_appinfo (titleId TEXT, key TEXT, val);
        CREATE TABLE tbl_conceptinfo (local_concept_id TEXT, key TEXT, val);
        """
    )
    con2.executemany(
        "INSERT INTO tbl_appinfo VALUES (?,?,?)",
        [
            ("WKKS00001", "CATEGORY_TYPE", 65536),
            ("WKKS00001", "DISPLAYLOCATION", 188),
            ("WKKS00001", "HUBAPP_URI", "psmediahub:main?titleId=WKKS00001"),
            ("WKKS00001", "_sort_priority", 100),
            ("PPSA21564", "DISPLAYLOCATION", 138),
            ("PPSA21564", "_sort_priority", 100),
        ],
    )
    con2.executemany(
        "INSERT INTO tbl_conceptinfo VALUES (?,?,?)",
        [
            ("cid:local:WKKS00001", "display_location", 188),
            ("cid:local:WKKS00001", "hubapp_uri", "psmediahub:main?titleId=WKKS00001"),
            ("cid:local:WKKS00001", "sort_priority", 100),
            ("cid:scp:000000000098a0fc", "sort_priority", 100),
        ],
    )
    con2.commit()
    con2.close()


def verify_fixture_dbs(app_db_path, info_db_path):
    con = sqlite3.connect(app_db_path)
    row = con.execute(
        "SELECT categoryType, dispLocation, sortPriority, pprHubAppUri, AppInfoJson "
        "FROM tbl_contentinfo WHERE titleId='WKKS00001'"
    ).fetchone()
    assert row[:4] == (65536, 138, 50, "pshome:gamehub?titleId=WKKS00001"), row[:4]
    aj = json.loads(row[4])
    assert aj["CATEGORY_TYPE"] == 65536
    assert aj["DISPLAYLOCATION"] == 138
    assert aj["_sort_priority"] == 50
    assert aj["HUBAPP_URI"] == "pshome:gamehub?titleId=WKKS00001"
    assert aj["DEEPLINK_URI"] == "http://127.0.0.1:18182/app/index.html"

    cm = con.execute(
        "SELECT dispLocation, sortPriority, ConceptInfoJson "
        "FROM tbl_conceptmetadata WHERE localConceptId='cid:local:WKKS00001'"
    ).fetchone()
    assert cm[:2] == (138, 50), cm[:2]
    cj = json.loads(cm[2])
    fields = {f["key"]: f["data"] for f in cj["field_list"]}
    sizes = {f["key"]: f["size"] for f in cj["field_list"]}
    assert fields["display_location"] == 138
    assert fields["sort_priority"] == 50
    assert fields["hubapp_uri"] == "pshome:gamehub?titleId=WKKS00001"
    assert sizes["hubapp_uri"] == len("pshome:gamehub?titleId=WKKS00001")

    ic = con.execute(
        "SELECT dispLocation, visible, hubAppUri FROM tbl_iconinfo_0395971800 WHERE titleId='WKKS00001'"
    ).fetchone()
    assert ic == (138, 1, "pshome:gamehub?titleId=WKKS00001"), ic

    ci = con.execute(
        "SELECT dispLocation, validFlag, hubAppUri FROM tbl_concepticoninfo_0395971800 WHERE primaryTitleId='WKKS00001'"
    ).fetchone()
    assert ci == (1162, 1, "pshome:gamehub?titleId=WKKS00001"), ci

    # Verify exact HomeUI Games bar ordering (sortPriority beats newer lastAccessIndex)
    order = [
        r[0]
        for r in con.execute(
            "SELECT icon.titleId FROM tbl_iconinfo_0395971800 AS icon "
            "LEFT OUTER JOIN tbl_contentinfo AS content USING (titleId) "
            "WHERE icon.visible=1 AND (icon.dispLocation & 2)<>0 AND (icon.dispLocation & 128)<>0 "
            "ORDER BY content.sortPriority ASC, icon.lastAccessIndex DESC"
        )
    ]
    assert order == ["NPXS40047", "WKKS00001", "PPSA21564"], f"unexpected order: {order}"

    # Verify unrelated titles were never modified
    ppsa = con.execute(
        "SELECT dispLocation, sortPriority FROM tbl_contentinfo WHERE titleId='PPSA21564'"
    ).fetchone()
    assert ppsa == (138, 100), ppsa
    con.close()

    con2 = sqlite3.connect(info_db_path)
    kv_app = dict(con2.execute("SELECT key, val FROM tbl_appinfo WHERE titleId='WKKS00001'"))
    assert kv_app["CATEGORY_TYPE"] == 65536
    assert kv_app["DISPLAYLOCATION"] == 138
    assert kv_app["_sort_priority"] == 50
    assert kv_app["HUBAPP_URI"] == "pshome:gamehub?titleId=WKKS00001"

    kv_con = dict(con2.execute("SELECT key, val FROM tbl_conceptinfo WHERE local_concept_id='cid:local:WKKS00001'"))
    assert kv_con["display_location"] == 138
    assert kv_con["sort_priority"] == 50
    assert kv_con["hubapp_uri"] == "pshome:gamehub?titleId=WKKS00001"

    ppsa_sp = con2.execute(
        "SELECT val FROM tbl_appinfo WHERE titleId='PPSA21564' AND key='_sort_priority'"
    ).fetchone()[0]
    assert ppsa_sp == 100
    con2.close()


def create_fw5_to_10_fixture_dbs(app_db_path, info_db_path):
    """Build FW 5.00-10.xx fixture where AppInfoJson uses legacy field_list array
    (uppercase keys), tbl_iconinfo has emsDeletedFlag, and ConceptInfoJson uses
    flat JSON."""
    con = sqlite3.connect(app_db_path)
    con.executescript(
        """
        CREATE TABLE tbl_contentinfo (
            titleId TEXT PRIMARY KEY,
            titleName TEXT,
            dispLocation INT,
            sortPriority INT,
            localConceptId TEXT,
            pprHubAppUri TEXT,
            AppInfoJson TEXT
        );
        CREATE TABLE tbl_conceptmetadata (
            localConceptId TEXT PRIMARY KEY,
            dispLocation INT,
            sortPriority INT,
            ConceptInfoJson TEXT
        );
        CREATE TABLE tbl_iconinfo_0395971800 (
            titleId TEXT PRIMARY KEY,
            dispLocation INT,
            visible INT,
            emsDeletedFlag INT,
            hubAppUri TEXT
        );
        CREATE TABLE tbl_concepticoninfo_0395971800 (
            localConceptId TEXT PRIMARY KEY,
            primaryTitleId TEXT,
            dispLocation INT,
            validFlag INT,
            hubAppUri TEXT
        );
        """
    )
    fl_app_json = json.dumps(
        {
            "field_list": [
                {"data": 188, "key": "DISPLAYLOCATION", "size": 8, "type": 0},
                {"data": 100, "key": "_sort_priority", "size": 8, "type": 0},
                {
                    "data": "psmediahub:main?titleId=WKKS00001",
                    "key": "HUBAPP_URI",
                    "size": 33,
                    "type": 2,
                },
            ]
        },
        separators=(",", ":"),
    )
    flat_concept_json = json.dumps(
        {"display_location": 188, "sort_priority": 100},
        separators=(",", ":"),
    )
    con.execute(
        "INSERT INTO tbl_contentinfo VALUES (?,?,?,?,?,?,?)",
        (
            "WKKS00001",
            "Nano JB",
            188,
            100,
            "cid:local:WKKS00001",
            "psmediahub:main?titleId=WKKS00001",
            fl_app_json,
        ),
    )
    con.execute(
        "INSERT INTO tbl_conceptmetadata VALUES (?,?,?,?)",
        ("cid:local:WKKS00001", 188, 100, flat_concept_json),
    )
    con.execute(
        "INSERT INTO tbl_iconinfo_0395971800 VALUES (?,?,?,?,?)",
        ("WKKS00001", 188, 0, 1, "psmediahub:main?titleId=WKKS00001"),
    )
    con.execute(
        "INSERT INTO tbl_concepticoninfo_0395971800 VALUES (?,?,?,?,?)",
        ("cid:local:WKKS00001", "WKKS00001", 2236, 0, "psmediahub:main?titleId=WKKS00001"),
    )
    con.commit()
    con.close()

    con2 = sqlite3.connect(info_db_path)
    con2.executescript(
        """
        CREATE TABLE tbl_appinfo (titleId TEXT, key TEXT, val);
        CREATE TABLE tbl_conceptinfo (local_concept_id TEXT, key TEXT, val);
        """
    )
    con2.executemany(
        "INSERT INTO tbl_appinfo VALUES (?,?,?)",
        [
            ("WKKS00001", "DISPLAYLOCATION", 188),
            ("WKKS00001", "_sort_priority", 100),
            ("WKKS00001", "HUBAPP_URI", "psmediahub:main?titleId=WKKS00001"),
        ],
    )
    con2.executemany(
        "INSERT INTO tbl_conceptinfo VALUES (?,?,?)",
        [
            ("cid:local:WKKS00001", "display_location", 188),
            ("cid:local:WKKS00001", "sort_priority", 100),
            ("cid:local:WKKS00001", "hubapp_uri", "psmediahub:main?titleId=WKKS00001"),
        ],
    )
    con2.commit()
    con2.close()


def verify_fw5_to_10_fixture_dbs(app_db_path, info_db_path):
    con = sqlite3.connect(app_db_path)
    row = con.execute(
        "SELECT dispLocation, sortPriority, pprHubAppUri, AppInfoJson "
        "FROM tbl_contentinfo WHERE titleId='WKKS00001'"
    ).fetchone()
    assert row[:3] == (138, 50, "pshome:gamehub?titleId=WKKS00001"), row[:3]
    aj = json.loads(row[3])
    # Must preserve field_list structure without injecting stray top-level flat keys
    assert set(aj.keys()) == {"field_list"}, aj.keys()
    fl = {f["key"]: f["data"] for f in aj["field_list"]}
    fl_sz = {f["key"]: f["size"] for f in aj["field_list"]}
    assert fl["DISPLAYLOCATION"] == 138
    assert fl["_sort_priority"] == 50
    assert fl["HUBAPP_URI"] == "pshome:gamehub?titleId=WKKS00001"
    assert fl_sz["HUBAPP_URI"] == len("pshome:gamehub?titleId=WKKS00001")

    cm = con.execute(
        "SELECT dispLocation, sortPriority, ConceptInfoJson "
        "FROM tbl_conceptmetadata WHERE localConceptId='cid:local:WKKS00001'"
    ).fetchone()
    assert cm[:2] == (138, 50), cm[:2]
    cj = json.loads(cm[2])
    assert cj == {"display_location": 138, "sort_priority": 50}, cj

    ic = con.execute(
        "SELECT dispLocation, visible, emsDeletedFlag, hubAppUri "
        "FROM tbl_iconinfo_0395971800 WHERE titleId='WKKS00001'"
    ).fetchone()
    assert ic == (138, 1, 0, "pshome:gamehub?titleId=WKKS00001"), ic
    con.close()

    con2 = sqlite3.connect(info_db_path)
    kv = dict(con2.execute("SELECT key, val FROM tbl_appinfo WHERE titleId='WKKS00001'"))
    assert kv["DISPLAYLOCATION"] == 138
    assert kv["_sort_priority"] == 50
    assert kv["HUBAPP_URI"] == "pshome:gamehub?titleId=WKKS00001"
    con2.close()


def create_legacy_fixture_dbs(app_db_path, info_db_path):
    """Build minimal older-FW app.db / appinfo.db lacking concept tables,
    pprHubAppUri, AppInfoJson, and tbl_conceptinfo."""
    con = sqlite3.connect(app_db_path)
    con.executescript(
        """
        CREATE TABLE tbl_contentinfo (
            titleId TEXT PRIMARY KEY,
            titleName TEXT,
            dispLocation INT,
            sortPriority INT
        );
        CREATE TABLE tbl_iconinfo_0395971800 (
            titleId TEXT PRIMARY KEY,
            dispLocation INT,
            visible INT
        );
        """
    )
    con.executemany(
        "INSERT INTO tbl_contentinfo VALUES (?,?,?,?)",
        [
            ("PPSA21564", "ASTRO BOT", 138, 100),
            ("WKKS00001", "Nano JB", 188, 100),
        ],
    )
    con.executemany(
        "INSERT INTO tbl_iconinfo_0395971800 VALUES (?,?,?)",
        [
            ("PPSA21564", 138, 1),
            ("WKKS00001", 188, 0),
        ],
    )
    con.commit()
    con.close()

    con2 = sqlite3.connect(info_db_path)
    con2.executescript(
        """
        CREATE TABLE tbl_appinfo (titleId TEXT, key TEXT, val);
        """
    )
    con2.executemany(
        "INSERT INTO tbl_appinfo VALUES (?,?,?)",
        [
            ("WKKS00001", "DISPLAYLOCATION", 188),
            ("WKKS00001", "_sort_priority", 100),
            ("PPSA21564", "_sort_priority", 100),
        ],
    )
    con2.commit()
    con2.close()


def verify_legacy_fixture_dbs(app_db_path, info_db_path):
    con = sqlite3.connect(app_db_path)
    row = con.execute(
        "SELECT dispLocation, sortPriority FROM tbl_contentinfo WHERE titleId='WKKS00001'"
    ).fetchone()
    assert row == (138, 50), row
    ic = con.execute(
        "SELECT dispLocation, visible FROM tbl_iconinfo_0395971800 WHERE titleId='WKKS00001'"
    ).fetchone()
    assert ic == (138, 1), ic
    ppsa = con.execute(
        "SELECT dispLocation, sortPriority FROM tbl_contentinfo WHERE titleId='PPSA21564'"
    ).fetchone()
    assert ppsa == (138, 100), ppsa
    con.close()

    con2 = sqlite3.connect(info_db_path)
    kv = dict(con2.execute("SELECT key, val FROM tbl_appinfo WHERE titleId='WKKS00001'"))
    assert kv == {"DISPLAYLOCATION": 138, "_sort_priority": 50}, kv
    con2.close()


def main():
    cc = os.environ.get("HOST_CC", "cc")
    with tempfile.TemporaryDirectory(prefix="wkal-home-placement-") as tmp:
        # 1. Always run pure C helper tests (zero SQLite build dependency).
        pure_bin = os.path.join(tmp, "test-home-placement-pure")
        subprocess.run(
            [
                cc,
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O1",
                "-DWKAL_HOME_PLACEMENT_NO_SQLITE",
                "-I" + os.path.join(REPO, "include"),
                os.path.join(REPO, "src", "home_placement.c"),
                os.path.join(REPO, "tools", "test_home_placement.c"),
                "-o",
                pure_bin,
            ],
            check=True,
        )
        subprocess.run([pure_bin], check=True)

        # 2. When SQLite amalgamation is present locally, also run full DB tests.
        if os.path.isfile(SQLITE_C) and os.path.isfile(SQLITE_H):
            sq_obj = os.path.join(tmp, "sqlite3.o")
            subprocess.run(
                [
                    cc,
                    "-O1",
                    "-I" + SQLITE_DIR,
                    "-DSQLITE_THREADSAFE=1",
                    "-DSQLITE_OMIT_LOAD_EXTENSION=1",
                    "-DSQLITE_ENABLE_JSON1=1",
                    "-c",
                    SQLITE_C,
                    "-o",
                    sq_obj,
                ],
                check=True,
            )
            db_bin = os.path.join(tmp, "test-home-placement-db")
            subprocess.run(
                [
                    cc,
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-O1",
                    "-pthread",
                    "-I" + os.path.join(REPO, "include"),
                    "-I" + SQLITE_DIR,
                    os.path.join(REPO, "src", "home_placement.c"),
                    os.path.join(REPO, "tools", "test_home_placement.c"),
                    sq_obj,
                    "-o",
                    db_bin,
                ],
                check=True,
            )
            app_db = os.path.join(tmp, "app.db")
            info_db = os.path.join(tmp, "appinfo.db")
            create_fixture_dbs(app_db, info_db)
            subprocess.run([db_bin, app_db, info_db], check=True)
            verify_fixture_dbs(app_db, info_db)

            legacy_app_db = os.path.join(tmp, "legacy_app.db")
            legacy_info_db = os.path.join(tmp, "legacy_appinfo.db")
            create_legacy_fixture_dbs(legacy_app_db, legacy_info_db)
            subprocess.run([db_bin, legacy_app_db, legacy_info_db], check=True)
            verify_legacy_fixture_dbs(legacy_app_db, legacy_info_db)

            fw5_app_db = os.path.join(tmp, "fw5_app.db")
            fw5_info_db = os.path.join(tmp, "fw5_appinfo.db")
            create_fw5_to_10_fixture_dbs(fw5_app_db, fw5_info_db)
            subprocess.run([db_bin, fw5_app_db, fw5_info_db], check=True)
            verify_fw5_to_10_fixture_dbs(fw5_app_db, fw5_info_db)

            # Partially migrated DB: dispLocation & sortPriority already match (138, 50),
            # but pprHubAppUri is still psmediahub:, visible=0, emsDeletedFlag=1, validFlag=0.
            # Must NOT return UNCHANGED; must repair all fields and then become UNCHANGED.
            partial_app_db = os.path.join(tmp, "partial_app.db")
            partial_info_db = os.path.join(tmp, "partial_appinfo.db")
            create_fw5_to_10_fixture_dbs(partial_app_db, partial_info_db)
            con_p = sqlite3.connect(partial_app_db)
            con_p.execute("UPDATE tbl_contentinfo SET dispLocation=138, sortPriority=50 WHERE titleId='WKKS00001'")
            con_p.execute("UPDATE tbl_conceptmetadata SET dispLocation=138, sortPriority=50 WHERE localConceptId='cid:local:WKKS00001'")
            con_p.execute("UPDATE tbl_iconinfo_0395971800 SET dispLocation=138, visible=0, emsDeletedFlag=1 WHERE titleId='WKKS00001'")
            con_p.execute("UPDATE tbl_concepticoninfo_0395971800 SET dispLocation=1162, validFlag=0 WHERE primaryTitleId='WKKS00001'")
            con_p.commit()
            con_p.close()
            con_pi = sqlite3.connect(partial_info_db)
            con_pi.execute("UPDATE tbl_appinfo SET val=138 WHERE titleId='WKKS00001' AND key='DISPLAYLOCATION'")
            con_pi.execute("UPDATE tbl_appinfo SET val=50 WHERE titleId='WKKS00001' AND key='_sort_priority'")
            con_pi.execute("UPDATE tbl_conceptinfo SET val=138 WHERE local_concept_id='cid:local:WKKS00001' AND key='display_location'")
            con_pi.execute("UPDATE tbl_conceptinfo SET val=50 WHERE local_concept_id='cid:local:WKKS00001' AND key='sort_priority'")
            con_pi.commit()
            con_pi.close()
            subprocess.run([db_bin, partial_app_db, partial_info_db], check=True)
            verify_fw5_to_10_fixture_dbs(partial_app_db, partial_info_db)

            # Also verify missing appinfo.db (early FW without split appinfo.db)
            no_info_app_db = os.path.join(tmp, "no_info_app.db")
            create_legacy_fixture_dbs(no_info_app_db, os.path.join(tmp, "unused.db"))
            subprocess.run([db_bin, no_info_app_db, os.path.join(tmp, "missing_appinfo.db")], check=True)
            con_ni = sqlite3.connect(no_info_app_db)
            assert con_ni.execute(
                "SELECT dispLocation, sortPriority FROM tbl_contentinfo WHERE titleId='WKKS00001'"
            ).fetchone() == (138, 50)
            con_ni.close()

            # Existing but read-only appinfo.db must fail cleanly before mutating app.db
            if os.geteuid() != 0:
                ro_app_db = os.path.join(tmp, "ro_app.db")
                ro_info_db = os.path.join(tmp, "ro_appinfo.db")
                create_legacy_fixture_dbs(ro_app_db, ro_info_db)
                os.chmod(ro_info_db, 0o444)
                try:
                    subprocess.run([db_bin, "--expect-db-err", ro_app_db, ro_info_db], check=True)
                    con_ro = sqlite3.connect(ro_app_db)
                    assert con_ro.execute(
                        "SELECT dispLocation, sortPriority FROM tbl_contentinfo WHERE titleId='WKKS00001'"
                    ).fetchone() == (188, 100)
                    con_ro.close()
                finally:
                    os.chmod(ro_info_db, 0o644)

            # Verify NPXS40002 AsyncStorage query cache clearing (WAL-safe, symlink-safe)
            home_priv = os.path.join(tmp, "home_priv")
            asi_dir = os.path.join(home_priv, "179a0cd8", "nobackup", "rnps", "NPXS40002")
            os.makedirs(asi_dir)
            asi_db = os.path.join(asi_dir, "asi_sqlite.db")
            con_asi = sqlite3.connect(asi_db)
            con_asi.executescript(
                """
                PRAGMA journal_mode=WAL;
                CREATE TABLE table_key_value (key TEXT PRIMARY KEY, value TEXT);
                INSERT INTO table_key_value VALUES ('rnps-home-ui:query-cache:games', 'stale');
                INSERT INTO table_key_value VALUES ('rnps-home-ui:prefs', 'keep');
                """
            )
            con_asi.commit()
            con_asi.close()
            # Symlinked user dir must be ignored safely
            os.symlink(os.path.join(home_priv, "179a0cd8"), os.path.join(home_priv, "deadbeef"))
            subprocess.run([db_bin, "--clear-cache", home_priv], check=True)
            con_asi = sqlite3.connect(asi_db)
            keys = [r[0] for r in con_asi.execute("SELECT key FROM table_key_value")]
            con_asi.close()
            assert keys == ["rnps-home-ui:prefs"], keys

            print("Home placement checks passed: pure helpers + live SQLite app.db/appinfo.db/asi_sqlite.db fixtures (FW 11.60 + FW 5-10 field_list + legacy schemas).")
        else:
            print("Home placement checks passed: pure helpers (SQLite amalgamation not cached).")


if __name__ == "__main__":
    sys.exit(main())
