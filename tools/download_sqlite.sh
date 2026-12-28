#!/usr/bin/env bash
# Fetch and verify the pinned SQLite amalgamation (Public Domain) used by the
# installer when a build profile configures display_location or sort_priority.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST_DIR="$ROOT/build/deps/sqlite"

python3 - "$DEST_DIR" <<'PY'
import hashlib
import io
import os
import sys
import tempfile
import time
import urllib.request
import zipfile

dest_dir = sys.argv[1]
SQLITE_URL = "https://www.sqlite.org/2024/sqlite-amalgamation-3460100.zip"
MAX_DOWNLOAD_BYTES = 16 * 1024 * 1024
EXPECTED = {
    "sqlite3.c": "6c35bc5f7f85eac9c49928bacbb02bb694b547aabf69197e058cca245ad80e83",
    "sqlite3.h": "89b62c671c5964e137409ce034941b7b05a3af2c9875aba41f47f9483d0c2515",
}


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def all_present_and_verified():
    for name, want in EXPECTED.items():
        path = os.path.join(dest_dir, name)
        if not os.path.isfile(path) or sha256_file(path) != want:
            return False
    return True


if all_present_and_verified():
    print("SQLite amalgamation (3.46.1) already present and verified.")
    sys.exit(0)

os.makedirs(dest_dir, exist_ok=True)
print(f"Downloading SQLite amalgamation from {SQLITE_URL}...")
last_err = None
blob = None
class _HttpsOnlyRedirectHandler(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not str(newurl).lower().startswith("https://"):
            raise ValueError(f"Refusing non-HTTPS redirect target: {newurl}")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


_HTTPS_OPENER = urllib.request.build_opener(_HttpsOnlyRedirectHandler)

for attempt in range(5):
    try:
        req = urllib.request.Request(
            SQLITE_URL, headers={"User-Agent": "ps5-nano-jb-build"}
        )
        with _HTTPS_OPENER.open(req, timeout=60) as resp:
            raw = resp.read(MAX_DOWNLOAD_BYTES + 1)
            if len(raw) > MAX_DOWNLOAD_BYTES:
                raise ValueError(f"SQLite download exceeds {MAX_DOWNLOAD_BYTES} bytes limit")
            blob = raw
        break
    except Exception as exc:
        last_err = exc
        if attempt + 1 < 5:
            time.sleep(1 + attempt)

if blob is None:
    print(f"Error: failed to download SQLite amalgamation ({last_err}).", file=sys.stderr)
    sys.exit(1)

try:
    with zipfile.ZipFile(io.BytesIO(blob)) as zf:
        extracted = {}
        for member in zf.namelist():
            base = os.path.basename(member)
            if base in EXPECTED:
                data = zf.read(member)
                actual = hashlib.sha256(data).hexdigest()
                if actual != EXPECTED[base]:
                    print(
                        f"Error: {base} sha256 mismatch (got {actual}, expected {EXPECTED[base]}).",
                        file=sys.stderr,
                    )
                    sys.exit(1)
                extracted[base] = data
except zipfile.BadZipFile as exc:
    print(f"Error: downloaded SQLite archive is not a valid zip file ({exc}).", file=sys.stderr)
    sys.exit(1)

if set(extracted) != set(EXPECTED):
    print("Error: SQLite archive missing sqlite3.c or sqlite3.h.", file=sys.stderr)
    sys.exit(1)

for name, data in extracted.items():
    final = os.path.join(dest_dir, name)
    fd, tmp = tempfile.mkstemp(prefix=f".{name}.", dir=dest_dir)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.chmod(tmp, 0o644)
        os.replace(tmp, final)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise

print(f"SQLite amalgamation (3.46.1) verified in {dest_dir}.")
PY
