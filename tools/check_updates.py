#!/usr/bin/env python3
"""Check upstream GitHub releases for all checked-in payload profiles.

Usage:
    python3 tools/check_updates.py                  # human-readable table
    python3 tools/check_updates.py --markdown       # GitHub-flavored markdown table
    python3 tools/check_updates.py --json           # JSON report
    python3 tools/check_updates.py --fail-on-updates  # exit 2 if any update is available
"""

import argparse
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

from profile_config import validate_all_profiles

GITHUB_API = "https://api.github.com"
MAX_API_RESPONSE_BYTES = 8 * 1024 * 1024
RE_VERSIONED_ASSET = re.compile(
    r"^(?P<prefix>.+?[-_])(?P<v>v?)\d+(?:\.\d+)*(?:[-._A-Za-z0-9]*)?(?P<ext>\.[^.]+)$"
)
RE_PRERELEASE_TAG = re.compile(r"(?:^|[-._\d])(?:alpha|beta|rc|pre|dev)(?:$|[-._\d])", re.IGNORECASE)
RE_HEX64 = re.compile(r"^[0-9a-f]{64}$")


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


def is_prerelease_tag(tag):
    return bool(RE_PRERELEASE_TAG.search(str(tag or "")))


def _fetch_releases(repo, token="", per_page=30, attempts=3):
    url = f"{GITHUB_API}/repos/{repo}/releases?per_page={per_page}"
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "ps5-nano-jb-update-checker",
    }
    if token:
        headers["Authorization"] = f"Bearer {token}"
    last = None
    for attempt in range(attempts):
        req = urllib.request.Request(url, headers=headers)
        try:
            with _HTTPS_OPENER.open(req, timeout=20) as resp:
                raw = resp.read(MAX_API_RESPONSE_BYTES + 1)
                if len(raw) > MAX_API_RESPONSE_BYTES:
                    raise ValueError(f"GitHub API response exceeds {MAX_API_RESPONSE_BYTES} bytes limit")
                return json.loads(raw.decode("utf-8"))
        except urllib.error.HTTPError as exc:
            if exc.code in (401, 403, 404):
                raise
            last = exc
        except ValueError:
            raise
        except (urllib.error.URLError, TimeoutError, json.JSONDecodeError) as exc:
            last = exc
        if attempt + 1 < attempts:
            time.sleep(1 + attempt)
    raise last


def _extract_sha256(asset):
    digest = str(asset.get("digest") or "").strip().lower()
    if digest.startswith("sha256:"):
        hex_part = digest.split(":", 1)[1]
        if RE_HEX64.match(hex_part):
            return hex_part
    return ""


def _versioned_asset_pattern(expected_asset):
    """Build a regex matching other versions of a version-stamped asset filename
    (e.g. web-file-mgr-v1.17.elf -> ^web-file-mgr-v\\d+...\\.elf$).
    """
    m = RE_VERSIONED_ASSET.match(expected_asset)
    if not m:
        return None
    prefix = re.escape(m.group("prefix"))
    v_opt = "v?" if m.group("v") else ""
    ext = re.escape(m.group("ext"))
    return re.compile(rf"^{prefix}{v_opt}\d+(?:\.\d+)*(?:[-._A-Za-z0-9]*)?{ext}$")


def select_release_asset(releases, expected_asset, archive_member="", include_prereleases=True):
    """Pick the newest non-draft release containing the expected asset.

    Matching order per release:
      1. Exact asset filename match.
      2. Exact archive_member basename match (handles releases switching between
         a .zip bundle and a bare .elf).
      3. Version-stamped stem match (handles multi-asset releases like
         web-file-mgr-vX.Y.elf or ShadowMountPlus_1.7beta13.zip).
      4. Single matching-extension asset fallback (.elf or .zip).
    """
    version_re = _versioned_asset_pattern(expected_asset)
    expected_ext = os.path.splitext(expected_asset)[1].lower()
    member_base = os.path.basename(archive_member) if archive_member else ""

    for rel in releases:
        if rel.get("draft"):
            continue
        if rel.get("prerelease") and not include_prereleases:
            continue
        assets = rel.get("assets") or []
        for asset in assets:
            if asset.get("name") == expected_asset:
                return rel, asset
        if member_base:
            for asset in assets:
                if asset.get("name") == member_base:
                    return rel, asset
        if version_re is not None:
            stem_matches = [
                a for a in assets if version_re.match(str(a.get("name") or ""))
            ]
            if len(stem_matches) == 1:
                return rel, stem_matches[0]
        if expected_ext in (".elf", ".zip"):
            ext_assets = [
                a for a in assets if str(a.get("name") or "").lower().endswith(expected_ext)
            ]
            if len(ext_assets) == 1:
                return rel, ext_assets[0]
        if archive_member:
            elf_assets = [a for a in assets if str(a.get("name") or "").lower().endswith(".elf")]
            if len(elf_assets) == 1:
                return rel, elf_assets[0]
    return None, None


def compare_profile_release(profile, releases, payload=None, include_prereleases=False):
    payload = payload or profile["payload"]
    has_multiple = (
        len(profile.get("payloads") or []) > 1
        or profile.get("companion_installer") is not None
    )
    label = (
        f"{profile['id']}/{payload['name']}"
        if has_multiple
        else profile["id"]
    )
    archive_member = str(payload.get("archive_member") or "")
    pinned_idx = None
    pinned_is_pre = False
    for idx, rel_item in enumerate(releases):
        if str(rel_item.get("tag_name") or "") == payload["tag"]:
            pinned_idx = idx
            pinned_is_pre = bool(rel_item.get("prerelease"))
            break

    allow_pre = include_prereleases or is_prerelease_tag(payload.get("tag")) or pinned_is_pre
    rel, asset = select_release_asset(
        releases,
        payload["asset"],
        archive_member=archive_member,
        include_prereleases=allow_pre,
    )
    if rel is not None and pinned_idx is not None:
        matched_idx = next((idx for idx, r in enumerate(releases) if r is rel), None)
        if matched_idx is not None and matched_idx > pinned_idx:
            # Never downgrade to a release older than the currently pinned tag.
            pinned_rel, pinned_asset = select_release_asset(
                [releases[pinned_idx]],
                payload["asset"],
                archive_member=archive_member,
                include_prereleases=True,
            )
            if pinned_rel and pinned_asset:
                rel, asset = pinned_rel, pinned_asset
            else:
                rel, asset = None, None
    if not rel or not asset:
        return {
            "profile": label,
            "app_name": profile["app_name"],
            "payload_name": payload["name"],
            "repo": payload["repo"],
            "current_tag": payload["tag"],
            "current_asset": payload["asset"],
            "current_sha256": payload["sha256"],
            "latest_tag": None,
            "latest_asset": None,
            "latest_sha256": "",
            "release_url": "",
            "published_at": "",
            "update_available": False,
            "status": "no-matching-release",
        }

    latest_tag = str(rel.get("tag_name") or "")
    latest_asset = str(asset.get("name") or "")
    latest_sha256 = _extract_sha256(asset)
    same_tag = latest_tag == payload["tag"]
    same_asset = latest_asset == payload["asset"]
    if archive_member and latest_asset.lower().endswith(".zip"):
        expected_sha256 = str(payload.get("asset_sha256") or "").lower()
    else:
        expected_sha256 = str(payload.get("sha256") or "").lower()

    if latest_sha256 and expected_sha256:
        update_available = latest_sha256 != expected_sha256
    else:
        update_available = not (same_tag and same_asset)

    return {
        "profile": label,
        "app_name": profile["app_name"],
        "payload_name": payload["name"],
        "repo": payload["repo"],
        "current_tag": payload["tag"],
        "current_asset": payload["asset"],
        "current_sha256": payload["sha256"],
        "latest_tag": latest_tag,
        "latest_asset": latest_asset,
        "latest_sha256": latest_sha256,
        "release_url": str(rel.get("html_url") or ""),
        "published_at": str(rel.get("published_at") or ""),
        "update_available": update_available,
        "status": "update-available" if update_available else "up-to-date",
    }


def format_markdown(results):
    lines = [
        "| Profile | Repo | Pinned | Latest | Status |",
        "|---|---|---|---|---|",
    ]
    for r in results:
        repo_link = f"[{r['repo']}](https://github.com/{r['repo']})"
        latest = f"[{r['latest_tag']}]({r['release_url']})" if r["latest_tag"] and r["release_url"] else (r["latest_tag"] or "—")
        if r["status"] == "update-available":
            status = "Update available"
            if r["latest_sha256"]:
                status += f" (`{r['latest_sha256'][:12]}...`)"
        elif r["status"] == "up-to-date":
            status = "Up to date"
        else:
            status = r["status"]
        lines.append(f"| `{r['profile']}` | {repo_link} | `{r['current_tag']}` | {latest} | {status} |")
    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description="Check upstream GitHub releases for pinned payload profiles.")
    parser.add_argument("--json", action="store_true", help="Emit JSON output.")
    parser.add_argument("--markdown", action="store_true", help="Emit Markdown table.")
    parser.add_argument(
        "--fail-on-updates",
        action="store_true",
        help="Exit with code 2 when any payload update is available.",
    )
    args = parser.parse_args(argv)

    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN") or ""
    profiles = validate_all_profiles()
    results = []
    errors = 0
    release_cache = {}

    for profile in profiles:
        items = list(profile["payloads"])
        if profile.get("companion_installer"):
            items.append(profile["companion_installer"])
        for payload in items:
            if payload["source"] != "github":
                continue
            repo = payload["repo"]
            try:
                if repo not in release_cache:
                    release_cache[repo] = _fetch_releases(repo, token=token)
                results.append(compare_profile_release(profile, release_cache[repo], payload=payload))
            except (urllib.error.URLError, TimeoutError, json.JSONDecodeError, ValueError) as exc:
                errors += 1
                has_multiple = (
                    len(profile.get("payloads") or []) > 1
                    or profile.get("companion_installer") is not None
                )
                label = (
                    f"{profile['id']}/{payload['name']}"
                    if has_multiple
                    else profile["id"]
                )
                results.append({
                    "profile": label,
                    "app_name": profile["app_name"],
                    "payload_name": payload["name"],
                    "repo": repo,
                    "current_tag": payload["tag"],
                    "current_asset": payload["asset"],
                    "current_sha256": payload["sha256"],
                    "latest_tag": None,
                    "latest_asset": None,
                    "latest_sha256": "",
                    "release_url": "",
                    "published_at": "",
                    "update_available": False,
                    "status": f"error: {exc}",
                })

    if args.json:
        print(json.dumps(results, indent=2))
    elif args.markdown:
        print(format_markdown(results))
    else:
        for r in results:
            tag_info = f"{r['current_tag']} -> {r['latest_tag']}" if r["update_available"] else f"{r['current_tag']}"
            extra = f" sha256={r['latest_sha256']}" if r["update_available"] and r["latest_sha256"] else ""
            print(f"{r['profile']:34s} {r['repo']:30s} {tag_info:28s} [{r['status']}]{extra}")

    if errors:
        return 1
    if args.fail_on_updates and any(r["update_available"] for r in results):
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
