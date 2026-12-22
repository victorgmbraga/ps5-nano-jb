#!/usr/bin/env bash
# Fetch or verify all embedded ELF payloads for the active build profile.
# Verified GitHub release digests are cached alongside each binary under
# build/deps/<profile_id>/.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

python3 - "$ROOT" <<'PY'
import gzip
import hashlib
import json
import os
import sys
import time
import urllib.request

root = sys.argv[1]
sys.path.insert(0, os.path.join(root, "tools"))
from profile_config import load_profile

github_token = os.environ.get("GITHUB_TOKEN", "").strip()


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
            with urllib.request.urlopen(req, timeout=60) as resp:
                data = resp.read()
                if resp.headers.get("Content-Encoding", "").lower() == "gzip":
                    data = gzip.decompress(data)
                return data
        except Exception as exc:
            last = exc
            time.sleep(1 + i)
    raise last


def download_release(repo, tag, dest, pinned_sha, asset_name):
    pinned_sha = pinned_sha.lower()
    sidecar = dest + ".sha256"  # "<tag> <sha256>" cached after a successful verify

    # Offline fast path: asset + verified hash (pinned or cached sidecar).
    if os.path.isfile(dest):
        if pinned_sha and sha256_of(dest) == pinned_sha:
            with open(sidecar, "w", encoding="utf-8") as f:
                f.write(f"{tag} {pinned_sha}\n")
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

    if pinned_sha and api_digest and api_digest != pinned_sha:
        print(
            f"Error: release {tag} API digest ({api_digest}) does not match pinned sha256 ({pinned_sha}).",
            file=sys.stderr,
        )
        sys.exit(1)

    digest = pinned_sha or api_digest
    if not digest:
        print(
            f"Error: release {tag} has no sha256 digest; set PAYLOAD_SHA256 to verify the download.",
            file=sys.stderr,
        )
        sys.exit(1)

    if os.path.isfile(dest) and sha256_of(dest) == digest:
        with open(sidecar, "w", encoding="utf-8") as f:
            f.write(f"{tag} {digest}\n")
        print(f"{os.path.basename(dest)} already present and verified ({tag}).")
        return

    url = asset["browser_download_url"]
    print(f"Fetching release metadata for {repo}@{tag}...")
    print(f"Downloading {url} ...")
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    tmp = dest + ".tmp"
    try:
        data = fetch(url)
    except Exception as exc:
        print(f"Error: download failed ({exc}).", file=sys.stderr)
        sys.exit(1)
    with open(tmp, "wb") as f:
        f.write(data)

    actual = hashlib.sha256(data).hexdigest()
    if actual != digest:
        os.remove(tmp)
        print(f"Error: sha256 mismatch (got {actual}, expected {digest}).", file=sys.stderr)
        sys.exit(1)
    print(f"sha256 verified: {actual}")

    os.replace(tmp, dest)
    with open(sidecar, "w", encoding="utf-8") as f:
        f.write(f"{tag} {digest}\n")
    print(f"{os.path.basename(dest)} ready ({tag}): {dest}")


profile = load_profile()
for item in profile["payloads"]:
    if item["source"] == "local":
        verify_local(item["dest"], item["sha256"])
    else:
        download_release(
            item["repo"],
            item["tag"],
            item["dest"],
            item["sha256"],
            item["asset"],
        )
PY
