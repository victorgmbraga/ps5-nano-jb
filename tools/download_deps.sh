#!/usr/bin/env bash
# Fetch or verify all embedded ELF payloads for the active build profile.
# Verified GitHub release digests are cached alongside each binary under
# build/deps/<profile_id>/.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

python3 - "$ROOT" <<'PY'
import hashlib
import io
import json
import os
import sys
import tempfile
import time
import urllib.parse
import urllib.request
import zipfile
import zlib

root = sys.argv[1]
sys.path.insert(0, os.path.join(root, "tools"))
from profile_config import load_profile

github_token = (os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN") or "").strip()
MAX_PAYLOAD_BYTES = 32 * 1024 * 1024
MAX_DOWNLOAD_BYTES = 64 * 1024 * 1024


class _HttpsOnlyRedirectHandler(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not str(newurl).lower().startswith("https://"):
            raise ValueError(f"Refusing non-HTTPS redirect target: {newurl}")
        new_req = super().redirect_request(req, fp, code, msg, headers, newurl)
        if new_req is not None and req is not None:
            old_host = urllib.parse.urlparse(req.full_url).netloc.lower()
            new_host = urllib.parse.urlparse(str(newurl)).netloc.lower()
            if old_host != new_host:
                new_req.headers.pop("Authorization", None)
                new_req.unredirected_hdrs.pop("Authorization", None)
        return new_req


_HTTPS_OPENER = urllib.request.build_opener(_HttpsOnlyRedirectHandler)


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_local(dest, pinned_sha):
    pinned_sha = pinned_sha.lower()
    if not os.path.isfile(dest) or os.path.getsize(dest) == 0:
        print(f"Error: local payload binary not found or empty: {dest}", file=sys.stderr)
        sys.exit(1)

    actual = sha256_of(dest)
    if pinned_sha and actual != pinned_sha:
        print(
            f"Error: local payload sha256 mismatch (got {actual}, expected {pinned_sha}).",
            file=sys.stderr,
        )
        sys.exit(1)

    if pinned_sha:
        print(f"Local payload verified ({actual}): {dest}")
    else:
        print(f"Local payload ready ({actual}): {dest}")


def fetch(url, attempts=5):
    """Fetch a URL, tolerating GitHub's flaky release CDN.

    Two things break urllib against github.com release downloads:
      - http.client adds `Accept-Encoding: identity` when unset, and the asset
        CDN (release-assets.githubusercontent.com) deterministically drops those
        connections. We send `gzip` and decompress by hand.
      - The CDN also intermittently closes connections before responding, so we
        retry with a short backoff.
    """
    if not str(url).lower().startswith("https://"):
        raise ValueError(f"Refusing non-HTTPS URL: {url}")
    last = None
    for i in range(attempts):
        headers = {
            "User-Agent": "ps5-nano-jb-build",
            "Accept-Encoding": "gzip",
        }
        if github_token and url.startswith("https://api.github.com/"):
            headers["Authorization"] = f"Bearer {github_token}"
        req = urllib.request.Request(url, headers=headers)
        try:
            with _HTTPS_OPENER.open(req, timeout=60) as resp:
                is_gzip = resp.headers.get("Content-Encoding", "").strip().lower() == "gzip"
                decomp = zlib.decompressobj(16 + zlib.MAX_WBITS) if is_gzip else None
                chunks = []
                total_wire = 0
                total_out = 0
                while True:
                    chunk = resp.read(1 << 16)
                    if not chunk:
                        break
                    total_wire += len(chunk)
                    if total_wire > MAX_DOWNLOAD_BYTES:
                        raise ValueError(f"Download exceeds {MAX_DOWNLOAD_BYTES} bytes limit")
                    if decomp is not None:
                        out = decomp.decompress(chunk, MAX_DOWNLOAD_BYTES - total_out + 1)
                        total_out += len(out)
                        if total_out > MAX_DOWNLOAD_BYTES or decomp.unconsumed_tail:
                            raise ValueError(f"Decompressed download exceeds {MAX_DOWNLOAD_BYTES} bytes limit")
                        chunks.append(out)
                    else:
                        chunks.append(chunk)
                if decomp is not None:
                    tail = decomp.flush(MAX_DOWNLOAD_BYTES - total_out + 1)
                    total_out += len(tail)
                    if total_out > MAX_DOWNLOAD_BYTES:
                        raise ValueError(f"Decompressed download exceeds {MAX_DOWNLOAD_BYTES} bytes limit")
                    chunks.append(tail)
                return b"".join(chunks)
        except ValueError:
            raise
        except Exception as exc:
            last = exc
            if i + 1 < attempts:
                time.sleep(1 + i)
    raise last


def extract_zip_member(zip_bytes, archive_member):
    """Extract a single file from a verified .zip archive in memory."""
    def _strip_dot_slash(p):
        while p.startswith("./"):
            p = p[2:]
        return p

    try:
        with zipfile.ZipFile(io.BytesIO(zip_bytes)) as zf:
            infos = [info for info in zf.infolist() if not info.is_dir()]
            exact = [info for info in infos if _strip_dot_slash(info.filename) == archive_member]
            if len(exact) == 1:
                member = exact[0]
            else:
                target_base = os.path.basename(archive_member)
                by_base = [info for info in infos if os.path.basename(info.filename) == target_base]
                if len(by_base) == 1:
                    member = by_base[0]
                elif len(by_base) > 1:
                    names = ", ".join(info.filename for info in by_base)
                    print(
                        f"Error: archive has multiple matches for {archive_member!r} ({names}).",
                        file=sys.stderr,
                    )
                    sys.exit(1)
                else:
                    print(
                        f"Error: archive does not contain {archive_member!r}.",
                        file=sys.stderr,
                    )
                    sys.exit(1)
            if member.flag_bits & 0x1:
                print(
                    f"Error: encrypted archive member {archive_member!r} is not supported.",
                    file=sys.stderr,
                )
                sys.exit(1)
            if member.file_size > MAX_PAYLOAD_BYTES:
                print(
                    f"Error: archive member {archive_member!r} exceeds {MAX_PAYLOAD_BYTES} bytes.",
                    file=sys.stderr,
                )
                sys.exit(1)
            chunks = []
            total = 0
            with zf.open(member, "r") as stream:
                while True:
                    chunk = stream.read(1 << 16)
                    if not chunk:
                        break
                    total += len(chunk)
                    if total > MAX_PAYLOAD_BYTES:
                        print(
                            f"Error: archive member {archive_member!r} exceeds {MAX_PAYLOAD_BYTES} bytes.",
                            file=sys.stderr,
                        )
                        sys.exit(1)
                    chunks.append(chunk)
            extracted = b"".join(chunks)
    except (zipfile.BadZipFile, zlib.error) as exc:
        print(f"Error: downloaded archive is not a valid zip file ({exc}).", file=sys.stderr)
        sys.exit(1)

    if not extracted:
        print(f"Error: extracted archive member {archive_member!r} is empty.", file=sys.stderr)
        sys.exit(1)
    return extracted


def write_atomic(path, data, binary=False):
    parent = os.path.dirname(os.path.abspath(path))
    os.makedirs(parent, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".tmp-", dir=parent)
    mode = "wb" if binary else "w"
    kwargs = {} if binary else {"encoding": "utf-8"}
    try:
        with os.fdopen(fd, mode, **kwargs) as f:
            f.write(data)
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def download_release(repo, tag, dest, pinned_sha, asset_name, archive_member="", asset_sha256=""):
    pinned_sha = pinned_sha.lower()
    asset_sha256 = asset_sha256.lower()
    sidecar = dest + ".sha256"  # "<tag> <sha256>" cached after a successful verify

    # Offline fast path: asset + verified hash (pinned or cached sidecar).
    if os.path.isfile(dest):
        if pinned_sha and sha256_of(dest) == pinned_sha:
            write_atomic(sidecar, f"{tag} {pinned_sha}\n")
            print(f"{os.path.basename(dest)} already present and verified ({tag}).")
            return
        if not pinned_sha and os.path.isfile(sidecar):
            with open(sidecar, encoding="utf-8") as f:
                parts = f.read().split()
            st_tag, st_hash = (parts[0], parts[1]) if len(parts) == 2 else ("", "")
            if st_tag == tag and st_hash and sha256_of(dest) == st_hash:
                print(f"{os.path.basename(dest)} already present and verified ({tag}).")
                return
        print("Existing asset does not match the pinned release - re-checking...")

    try:
        release = json.loads(fetch(f"https://api.github.com/repos/{repo}/releases/tags/{tag}"))
    except Exception as exc:
        print(f"Error: could not fetch release {repo}@{tag} ({exc}).", file=sys.stderr)
        sys.exit(1)

    expected_name = asset_name or os.path.basename(dest)
    ext = os.path.splitext(expected_name)[1] or os.path.splitext(dest)[1]
    assets = release.get("assets", [])
    exact = [a for a in assets if a.get("name") == expected_name]
    if len(exact) == 1:
        asset = exact[0]
    else:
        matching_ext = [a for a in assets if a.get("name", "").endswith(ext)]
        if len(matching_ext) == 1:
            asset = matching_ext[0]
        elif len(matching_ext) > 1:
            names = ", ".join(a.get("name", "") for a in matching_ext)
            print(
                f"Error: release {tag} has multiple {ext} assets ({names}) and no {expected_name}.",
                file=sys.stderr,
            )
            sys.exit(1)
        else:
            print(f"Error: release {tag} has no {ext} asset.", file=sys.stderr)
            sys.exit(1)

    api_digest = asset.get("digest", "")
    api_digest = api_digest.split(":", 1)[-1].lower() if ":" in api_digest else api_digest.lower()

    expected_download_sha = asset_sha256 if archive_member else pinned_sha
    if expected_download_sha and api_digest and api_digest != expected_download_sha:
        print(
            f"Error: release {tag} API digest ({api_digest}) does not match pinned sha256 ({expected_download_sha}).",
            file=sys.stderr,
        )
        sys.exit(1)

    download_digest = expected_download_sha or api_digest
    if not download_digest:
        print(
            f"Error: release {tag} has no sha256 digest; set PAYLOAD_SHA256 to verify the download.",
            file=sys.stderr,
        )
        sys.exit(1)

    if not archive_member and os.path.isfile(dest) and sha256_of(dest) == download_digest:
        write_atomic(sidecar, f"{tag} {download_digest}\n")
        print(f"{os.path.basename(dest)} already present and verified ({tag}).")
        return

    url = asset["browser_download_url"]
    print(f"Fetching release metadata for {repo}@{tag}...")
    print(f"Downloading {url} ...")
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    try:
        data = fetch(url)
    except Exception as exc:
        print(f"Error: download failed ({exc}).", file=sys.stderr)
        sys.exit(1)

    actual_download = hashlib.sha256(data).hexdigest()
    if actual_download != download_digest:
        print(f"Error: asset sha256 mismatch (got {actual_download}, expected {download_digest}).", file=sys.stderr)
        sys.exit(1)
    print(f"asset sha256 verified: {actual_download}")

    if archive_member:
        out_data = extract_zip_member(data, archive_member)
        actual = hashlib.sha256(out_data).hexdigest()
        if pinned_sha and actual != pinned_sha:
            print(
                f"Error: extracted {archive_member} sha256 mismatch (got {actual}, expected {pinned_sha}).",
                file=sys.stderr,
            )
            sys.exit(1)
        print(f"extracted {archive_member} sha256 verified: {actual}")
    else:
        out_data = data
        actual = actual_download

    write_atomic(dest, out_data, binary=True)
    write_atomic(sidecar, f"{tag} {actual}\n")
    print(f"{os.path.basename(dest)} ready ({tag}): {dest}")


profile = load_profile()
items = list(profile["payloads"])
if profile.get("companion_installer"):
    items.append(profile["companion_installer"])
for item in items:
    if item["source"] == "local":
        verify_local(item["dest"], item["sha256"])
    else:
        download_release(
            item["repo"],
            item["tag"],
            item["dest"],
            item["sha256"],
            item["asset"],
            archive_member=item.get("archive_member", ""),
            asset_sha256=item.get("asset_sha256", ""),
        )
PY
