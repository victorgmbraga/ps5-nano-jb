#!/usr/bin/env python3
"""Compile and run the surgical per-origin WebKit AppCache cleaner tests."""

import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMMON = os.path.join(ROOT, "third_party", "ps5-webkit-remote-loader",
                      "installer", "common")
SQLITE_DIR = os.path.join(ROOT, "build", "deps", "sqlite")
SQLITE_C = os.path.join(SQLITE_DIR, "sqlite3.c")
SQLITE_H = os.path.join(SQLITE_DIR, "sqlite3.h")


def ensure_sqlite(compiler, tmpdir):
    """Return (include_flags, link_inputs) for SQLite on the host."""
    if not (os.path.isfile(SQLITE_C) and os.path.isfile(SQLITE_H)):
        if os.path.isfile("/usr/include/sqlite3.h"):
            return ([], ["-lsqlite3"])
        subprocess.run(
            [os.path.join(ROOT, "tools", "download_sqlite.sh")],
            cwd=ROOT,
            check=True,
        )

    sq_obj = os.path.join(tmpdir, "sqlite3.o")
    subprocess.run(
        [
            compiler,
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
    return (["-I" + SQLITE_DIR], [sq_obj])


def create_ps5_appcache_db(db_path):
    """Create a WAL-mode SQLite DB matching the exact PS5 WebKit schema & triggers."""
    con = sqlite3.connect(db_path)
    con.executescript(
        """
        PRAGMA journal_mode=WAL;

        CREATE TABLE Origins (
            origin TEXT UNIQUE ON CONFLICT IGNORE,
            quota INTEGER NOT NULL ON CONFLICT FAIL
        );
        CREATE TABLE CacheGroups (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            manifestHostHash INTEGER NOT NULL ON CONFLICT FAIL,
            manifestURL TEXT UNIQUE ON CONFLICT FAIL,
            newestCache INTEGER,
            origin TEXT
        );
        CREATE TABLE Caches (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            cacheGroup INTEGER,
            size INTEGER
        );
        CREATE TABLE CacheEntries (
            cache INTEGER NOT NULL ON CONFLICT FAIL,
            type INTEGER,
            resource INTEGER NOT NULL
        );
        CREATE TABLE CacheResources (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            url TEXT NOT NULL ON CONFLICT FAIL,
            statusCode INTEGER NOT NULL,
            responseURL TEXT NOT NULL,
            mimeType TEXT,
            textEncodingName TEXT,
            headers TEXT,
            data INTEGER NOT NULL ON CONFLICT FAIL
        );
        CREATE TABLE CacheResourceData (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            data BLOB,
            path TEXT
        );
        CREATE TABLE CacheWhitelistURLs (
            url TEXT NOT NULL ON CONFLICT FAIL,
            cache INTEGER NOT NULL ON CONFLICT FAIL
        );
        CREATE TABLE CacheAllowsAllNetworkRequests (
            wildcard INTEGER NOT NULL ON CONFLICT FAIL,
            cache INTEGER NOT NULL ON CONFLICT FAIL
        );
        CREATE TABLE FallbackURLs (
            namespace TEXT NOT NULL ON CONFLICT FAIL,
            fallbackURL TEXT NOT NULL ON CONFLICT FAIL,
            cache INTEGER NOT NULL ON CONFLICT FAIL
        );
        CREATE TABLE DeletedCacheResources (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            path TEXT
        );

        CREATE TRIGGER CacheDeleted AFTER DELETE ON Caches FOR EACH ROW BEGIN
            DELETE FROM CacheEntries WHERE cache = OLD.id;
            DELETE FROM CacheWhitelistURLs WHERE cache = OLD.id;
            DELETE FROM CacheAllowsAllNetworkRequests WHERE cache = OLD.id;
            DELETE FROM FallbackURLs WHERE cache = OLD.id;
        END;
        CREATE TRIGGER CacheEntryDeleted AFTER DELETE ON CacheEntries FOR EACH ROW BEGIN
            DELETE FROM CacheResources WHERE id = OLD.resource;
        END;
        CREATE TRIGGER CacheResourceDeleted AFTER DELETE ON CacheResources FOR EACH ROW BEGIN
            DELETE FROM CacheResourceData WHERE id = OLD.data;
        END;
        CREATE TRIGGER CacheResourceDataDeleted AFTER DELETE ON CacheResourceData FOR EACH ROW
        WHEN OLD.path NOT NULL BEGIN
            INSERT INTO DeletedCacheResources (path) values (OLD.path);
        END;

        -- Origin 1: Nano JB (port 18182)
        INSERT INTO Origins VALUES ('http_127.0.0.1_18182', 9223372036854775807);
        INSERT INTO CacheGroups (id, manifestHostHash, manifestURL, newestCache, origin)
            VALUES (1, 11828382, 'http://127.0.0.1:18182/cache.appcache', 1, 'http_127.0.0.1_18182');
        INSERT INTO Caches (id, cacheGroup, size) VALUES (1, 1, 3117204);
        INSERT INTO CacheResourceData (id, data, path) VALUES (1, X'6B7374756666', NULL);
        INSERT INTO CacheResources (id, url, statusCode, responseURL, mimeType, textEncodingName, headers, data)
            VALUES (1, 'http://127.0.0.1:18182/app/index.html', 200, 'http://127.0.0.1:18182/app/index.html', 'text/html', 'utf-8', '', 1);
        INSERT INTO CacheEntries (cache, type, resource) VALUES (1, 1, 1);

        -- Origin 2: ELF Loader (port 18185 - target to clean, both 127.0.0.1 and localhost)
        INSERT INTO Origins VALUES ('http_127.0.0.1_18185', 9223372036854775807);
        INSERT INTO Origins VALUES ('http_localhost_18185', 9223372036854775807);
        INSERT INTO CacheGroups (id, manifestHostHash, manifestURL, newestCache, origin)
            VALUES (2, 11828385, 'http://127.0.0.1:18185/cache.appcache', 2, 'http_127.0.0.1_18185');
        INSERT INTO CacheGroups (id, manifestHostHash, manifestURL, newestCache, origin)
            VALUES (3, 11828386, 'http://localhost:18185/cache.appcache', 3, 'http_localhost_18185');
        INSERT INTO Caches (id, cacheGroup, size) VALUES (2, 2, 900000);
        INSERT INTO Caches (id, cacheGroup, size) VALUES (3, 3, 10000);
        INSERT INTO CacheResourceData (id, data, path) VALUES (2, X'656C666C6472', NULL);
        INSERT INTO CacheResourceData (id, data, path) VALUES (3, NULL, 'ext_18185.bin');
        INSERT INTO CacheResourceData (id, data, path) VALUES (4, X'6C6F63616C', NULL);
        INSERT INTO CacheResourceData (id, data, path) VALUES (6, NULL, 'sub/nested_18185.bin');
        INSERT INTO CacheResources (id, url, statusCode, responseURL, mimeType, textEncodingName, headers, data)
            VALUES (2, 'http://127.0.0.1:18185/app/index.html', 200, 'http://127.0.0.1:18185/app/index.html', 'text/html', 'utf-8', '', 2);
        INSERT INTO CacheResources (id, url, statusCode, responseURL, mimeType, textEncodingName, headers, data)
            VALUES (3, 'http://127.0.0.1:18185/app/16/elfldr.elf', 200, 'http://127.0.0.1:18185/app/16/elfldr.elf', 'application/octet-stream', '', '', 3);
        INSERT INTO CacheResources (id, url, statusCode, responseURL, mimeType, textEncodingName, headers, data)
            VALUES (4, 'http://localhost:18185/app/index.html', 200, 'http://localhost:18185/app/index.html', 'text/html', 'utf-8', '', 4);
        INSERT INTO CacheResources (id, url, statusCode, responseURL, mimeType, textEncodingName, headers, data)
            VALUES (6, 'http://127.0.0.1:18185/app/16/nested.bin', 200, 'http://127.0.0.1:18185/app/16/nested.bin', 'application/octet-stream', '', '', 6);
        INSERT INTO CacheEntries (cache, type, resource) VALUES (2, 1, 2);
        INSERT INTO CacheEntries (cache, type, resource) VALUES (2, 2, 3);
        INSERT INTO CacheEntries (cache, type, resource) VALUES (2, 2, 6);
        INSERT INTO CacheEntries (cache, type, resource) VALUES (3, 1, 4);
        INSERT INTO CacheWhitelistURLs VALUES ('http://127.0.0.1:18185/install', 2);
        INSERT INTO CacheAllowsAllNetworkRequests VALUES (1, 2);
        INSERT INTO FallbackURLs VALUES ('/fallback', '/index.html', 2);

        -- Origin 3: Nano Store (port 18191) with its own external file
        INSERT INTO Origins VALUES ('http_127.0.0.1_18191', 9223372036854775807);
        INSERT INTO CacheGroups (id, manifestHostHash, manifestURL, newestCache, origin)
            VALUES (4, 11828391, 'http://127.0.0.1:18191/cache.appcache', 4, 'http_127.0.0.1_18191');
        INSERT INTO Caches (id, cacheGroup, size) VALUES (4, 4, 2400000);
        INSERT INTO CacheResourceData (id, data, path) VALUES (5, NULL, 'ext_18191.bin');
        INSERT INTO CacheResources (id, url, statusCode, responseURL, mimeType, textEncodingName, headers, data)
            VALUES (5, 'http://127.0.0.1:18191/app/index.html', 200, 'http://127.0.0.1:18191/app/index.html', 'text/html', 'utf-8', '', 5);
        INSERT INTO CacheEntries (cache, type, resource) VALUES (4, 1, 5);
        """
    )
    con.commit()
    con.close()


def verify_multi_origin_after_18185_clear(db_path):
    con = sqlite3.connect(db_path)
    origins = [r[0] for r in con.execute("SELECT origin FROM Origins ORDER BY origin")]
    assert origins == ["http_127.0.0.1_18182", "http_127.0.0.1_18191"], origins

    groups = [r[0] for r in con.execute("SELECT manifestURL FROM CacheGroups ORDER BY id")]
    assert groups == [
        "http://127.0.0.1:18182/cache.appcache",
        "http://127.0.0.1:18191/cache.appcache",
    ], groups

    caches = [r[0] for r in con.execute("SELECT id FROM Caches ORDER BY id")]
    assert caches == [1, 4], caches

    entries = [r[0] for r in con.execute("SELECT cache FROM CacheEntries ORDER BY cache")]
    assert entries == [1, 4], entries

    resources = [r[0] for r in con.execute("SELECT url FROM CacheResources ORDER BY id")]
    assert resources == [
        "http://127.0.0.1:18182/app/index.html",
        "http://127.0.0.1:18191/app/index.html",
    ], resources

    data_rows = con.execute("SELECT id, data, path FROM CacheResourceData ORDER BY id").fetchall()
    assert data_rows == [(1, b"kstuff", None), (5, None, "ext_18191.bin")], data_rows

    assert con.execute("SELECT COUNT(*) FROM CacheWhitelistURLs").fetchone()[0] == 0
    assert con.execute("SELECT COUNT(*) FROM CacheAllowsAllNetworkRequests").fetchone()[0] == 0
    assert con.execute("SELECT COUNT(*) FROM FallbackURLs").fetchone()[0] == 0
    assert con.execute("SELECT COUNT(*) FROM DeletedCacheResources").fetchone()[0] == 0
    con.close()


def main():
    compiler = (shutil.which(os.environ.get("HOST_CC", "cc"))
                or shutil.which("clang") or shutil.which("gcc"))
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-cleaner-") as directory:
        inc_flags, link_inputs = ensure_sqlite(compiler, directory)

        work = os.path.join(directory, "work")
        tree = os.path.join(directory, "user-tree")
        user_home = os.path.join(tree, "user", "home")
        shell_2a = os.path.join(user_home, "0000002a", "webkit", "shell")
        appcache_2a = os.path.join(shell_2a, "appcache")
        rls_2a = os.path.join(shell_2a, "resourceloadstatistics")
        user_2b = os.path.join(user_home, "0000002b")

        os.makedirs(work)
        os.makedirs(appcache_2a)
        os.makedirs(rls_2a)
        os.makedirs(user_2b)

        with open(os.path.join(shell_2a, "NKCookie.jar.db"), "wb") as f:
            f.write(b"cookies-keep")
        with open(os.path.join(rls_2a, "observations.db"), "wb") as f:
            f.write(b"rls-keep")
        with open(os.path.join(appcache_2a, "ext_18185.bin"), "wb") as f:
            f.write(b"delete-only-18185")
        os.makedirs(os.path.join(appcache_2a, "sub"))
        with open(os.path.join(appcache_2a, "sub", "nested_18185.bin"), "wb") as f:
            f.write(b"delete-nested-18185")
        with open(os.path.join(appcache_2a, "ext_18191.bin"), "wb") as f:
            f.write(b"keep-18191")
        with open(os.path.join(user_2b, "keep"), "wb") as f:
            f.write(b"other user")

        db_2a = os.path.join(appcache_2a, "ApplicationCache.db")
        create_ps5_appcache_db(db_2a)

        # Fixture for unsafe DeletedCacheResources path traversal + symlink test
        shell_unsafe = os.path.join(tree, "unsafe-shell")
        appcache_unsafe = os.path.join(shell_unsafe, "appcache")
        os.makedirs(appcache_unsafe)
        db_unsafe = os.path.join(appcache_unsafe, "ApplicationCache.db")
        create_ps5_appcache_db(db_unsafe)
        with open(os.path.join(shell_unsafe, "outside.txt"), "wb") as f:
            f.write(b"do-not-delete")
        outside_dir = os.path.join(shell_unsafe, "outside-dir")
        os.makedirs(outside_dir)
        with open(os.path.join(outside_dir, "target.bin"), "wb") as f:
            f.write(b"do-not-delete-via-dir-symlink")
        os.symlink(os.path.join(shell_unsafe, "outside.txt"),
                   os.path.join(appcache_unsafe, "evil_link.bin"))
        os.symlink(outside_dir, os.path.join(appcache_unsafe, "symdir"))
        con = sqlite3.connect(db_unsafe)
        con.execute("UPDATE CacheResourceData SET path='../outside.txt' WHERE id=3")
        con.execute("UPDATE CacheResourceData SET path='symdir/target.bin' WHERE id=6")
        con.execute("INSERT INTO DeletedCacheResources (path) VALUES ('evil_link.bin')")
        con.execute("INSERT INTO DeletedCacheResources (path) VALUES ('ApplicationCache.db')")
        con.commit()
        con.close()

        # Fixture for corrupt DB recovery test
        shell_corrupt = os.path.join(tree, "corrupt-shell")
        appcache_corrupt = os.path.join(shell_corrupt, "appcache")
        os.makedirs(appcache_corrupt)
        with open(os.path.join(shell_corrupt, "NKCookie.jar.db"), "wb") as f:
            f.write(b"cookies-survive-corrupt")
        with open(os.path.join(appcache_corrupt, "ApplicationCache.db"), "wb") as f:
            f.write(b"THIS IS NOT A VALID SQLITE DATABASE FILE" * 4)
        with open(os.path.join(appcache_corrupt, "ApplicationCache.db-wal"), "wb") as f:
            f.write(b"garbage-wal")
        with open(os.path.join(appcache_corrupt, "ApplicationCache.db-shm"), "wb") as f:
            f.write(b"garbage-shm")
        with open(os.path.join(appcache_corrupt, "ApplicationCache.db-journal"), "wb") as f:
            f.write(b"garbage-journal")

        # Fixture for read-only (non-corrupt) DB error test
        shell_ro = os.path.join(tree, "ro-shell")
        appcache_ro = os.path.join(shell_ro, "appcache")
        os.makedirs(appcache_ro)
        db_ro = os.path.join(appcache_ro, "ApplicationCache.db")
        create_ps5_appcache_db(db_ro)
        os.chmod(db_ro, 0o444)

        # Fixture for valid SQLite DB with zero AppCache tables yet
        shell_empty_tables = os.path.join(tree, "empty-tables-shell")
        appcache_empty = os.path.join(shell_empty_tables, "appcache")
        os.makedirs(appcache_empty)
        con_e = sqlite3.connect(os.path.join(appcache_empty, "ApplicationCache.db"))
        con_e.execute("CREATE TABLE unrelated (x INT)")
        con_e.commit()
        con_e.close()

        with open(os.path.join(work, "installer_config.h"), "w", encoding="utf-8") as config:
            config.write(
                "#pragma once\n"
                '#define INSTALLER_LOG_PREFIX "[TEST]"\n'
                "#define WKALI_PORT 18185\n"
                f'#define WKAL_USER_HOME_BASE "{user_home}"\n'
            )

        binary = os.path.join(directory, "test-webkit-cleaner")
        subprocess.run(
            [
                compiler,
                "-D_GNU_SOURCE",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-pthread",
                "-I" + work,
                "-I" + os.path.join(ROOT, "include"),
                "-I" + COMMON,
                *inc_flags,
                os.path.join(ROOT, "src", "webkit_cleaner.c"),
                os.path.join(ROOT, "tools", "test_webkit_cleaner.c"),
                *link_inputs,
                "-o",
                binary,
            ],
            check=True,
        )

        try:
            subprocess.run([binary, tree], check=True)
            verify_multi_origin_after_18185_clear(db_2a)
        finally:
            if os.path.exists(db_ro):
                os.chmod(db_ro, 0o644)

    print("WebKit cleaner checks passed: surgical per-origin SQLite cleanup, symlink/traversal guards, and corrupt-DB recovery.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
