#!/usr/bin/env python3
"""Compute the build version and generate include/wkali_version.h + assets/param.json.

Independent sequential version scheme (decoupled from upstream semver):

    stable:       <N>                      (clean tree -> tag v1, v2, v3, ...)
                  <N>-dirty-<timestamp>    (dirty tree)
    dev:          <N>-dev-<hash|timestamp>
    pre-release:  <N>-pre-<hash|timestamp>
    custom:       <N>-<custom>             (when CUSTOM_VERSION is set)

The sequential number <N> is derived automatically from existing pure-integer
fork release tags (`v1`, `v2`, `v3`, ...), ignoring upstream semver tags such
as `v0.9.1`:
  - If the working tree is clean and HEAD already has a `v<N>` tag, <N> is that
    tag's number (reproducible builds and duplicate-release protection).
  - Otherwise, <N> is `max(existing v<N> tags, 0) + 1`.

BUILD_TYPE is taken from the BUILD_TYPE environment variable (default: dev).
The PS5 homescreen title uses the profile's app_name without the version
(appending only CUSTOM_VERSION when set).

Usage:
    gen_version.py                 # (re)generate version header and app metadata
    gen_version.py --print         # print the full version string
"""

import datetime
import json
import os
import re
import subprocess
import sys

from profile_config import c_string, load_profile, sync_profile_header

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = os.path.join(REPO, "include", "wkali_version.h")
PARAM_JSON = os.path.join(REPO, "assets", "param.json")
PARAM_TEMPLATE = os.path.join(REPO, "assets", "param.json.template")

SEQUENTIAL_TAG_RE = re.compile(r"^v([1-9][0-9]*)$")
SAFE_VERSION_RE = re.compile(r"^[A-Za-z0-9._-]{1,64}$")


def _validate_version_token(value, label):
    if not SAFE_VERSION_RE.match(value) or ".." in value:
        raise ValueError(
            f"Invalid {label} {value!r}; expected 1..64 chars matching {SAFE_VERSION_RE.pattern} without '..'"
        )
    return value


def git(*args):
    """Run a git command in the repo; returns stdout stripped or ''."""
    try:
        return subprocess.run(
            ["git", *args], cwd=REPO, capture_output=True, text=True, errors="replace"
        ).stdout.strip()
    except OSError:
        return ""


def parse_sequential_tags(tags):
    """Extract sorted integer release numbers from exact `v<N>` tags."""
    nums = []
    for tag in tags:
        m = SEQUENTIAL_TAG_RE.match(tag.strip())
        if m:
            nums.append(int(m.group(1)))
    return sorted(set(nums))


def resolve_base_version(all_tags=None, head_tags=None, dirty=False):
    """Return the sequential release number (`1`, `2`, `3`, ...) as a string."""
    if all_tags is None:
        all_tags = git("tag", "--list", "v*").splitlines()
    if head_tags is None:
        head_tags = git("tag", "--points-at", "HEAD", "--list", "v*").splitlines()

    all_nums = parse_sequential_tags(all_tags)
    head_nums = parse_sequential_tags(head_tags)

    if not dirty and head_nums:
        return str(max(head_nums))
    return str((max(all_nums) if all_nums else 0) + 1)


def get_version_info(build_type=None, env=None, all_tags=None, head_tags=None, git_hash=None, dirty=None):
    """Compute the version components. Returns a dict with 'full' being the
    version string to display everywhere."""
    env_map = os.environ if env is None else env
    if build_type is None:
        build_type = env_map.get("BUILD_TYPE", "dev")
    if build_type not in ("dev", "stable", "pre-release"):
        build_type = "dev"

    if git_hash is None:
        git_hash = git("rev-parse", "--short", "HEAD")
    if dirty is None:
        dirty = bool(git("status", "--porcelain"))
    else:
        dirty = bool(dirty)

    base = resolve_base_version(all_tags=all_tags, head_tags=head_tags, dirty=dirty)
    custom = env_map.get("CUSTOM_VERSION", "").strip()
    if custom:
        _validate_version_token(custom, "CUSTOM_VERSION")

    suffix = git_hash or "unknown"
    if dirty:
        suffix = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d%H%M%S")

    if custom:
        full = f"{base}-{custom}"
    elif build_type == "stable":
        full = f"{base}-dirty-{suffix}" if dirty else base
    else:
        segment = "pre" if build_type == "pre-release" else "dev"
        full = f"{base}-{segment}-{suffix}"

    override_full = (env_map.get("BUILD_VERSION") or "").strip()
    if override_full:
        _validate_version_token(override_full, "BUILD_VERSION")

    return {
        "base": base,
        "build_type": build_type,
        "suffix": suffix,
        "full": override_full or full,
        "git_hash": git_hash or "unknown",
        "dirty": dirty,
        "build_time": datetime.datetime.now(datetime.timezone.utc).strftime(
            "%Y-%m-%d %H:%M:%S UTC"
        ),
        "custom": custom,
        "title": full if custom else base,
    }


def _sanitize_header_val(val):
    return re.sub(r"[\x00-\x1f\x7f]", "", str(val))


def header_text(info):
    return (
        "#pragma once\n"
        "/* Auto-generated by tools/gen_version.py - do not edit. */\n"
        "\n"
        f'#define WKAL_BASE_VERSION {c_string(_sanitize_header_val(info["base"]))}\n'
        f'#define WKAL_BUILD_TYPE {c_string(_sanitize_header_val(info["build_type"]))}\n'
        f'#define WKAL_BUILD_SUFFIX {c_string(_sanitize_header_val(info["suffix"]))}\n'
        f'#define WKAL_FULL_VERSION {c_string(_sanitize_header_val(info["full"]))}\n'
        f'#define WKAL_BUILD_TIME {c_string(_sanitize_header_val(info["build_time"]))}\n'
    )


def render_param_json(profile, info, template_path=PARAM_TEMPLATE):
    with open(template_path, "r", encoding="utf-8") as f:
        param = json.load(f)

    param["titleId"] = profile["title_id"]
    param["deeplinkUri"] = f"http://127.0.0.1:{profile['port']}/app/index.html"
    if profile.get("display_location") is not None:
        param["displayLocation"] = profile["display_location"]
    else:
        param.pop("displayLocation", None)
    localized = param.setdefault("localizedParameters", {})
    en_us = localized.setdefault("en-US", {})
    custom = (info.get("custom") or "").strip() if isinstance(info, dict) else ""
    en_us["titleName"] = f"{profile['app_name']} ({custom})" if custom else profile["app_name"]
    return (json.dumps(param, indent=4) + "\n").encode("utf-8")


def write_if_changed(path, data):
    """Atomically write bytes only when the content differs."""
    try:
        with open(path, "rb") as f:
            if f.read() == data:
                return
    except OSError:
        pass
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    tmp = f"{path}.{os.getpid()}.tmp"
    try:
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def main(argv=None):
    argv = argv if argv is not None else sys.argv[1:]
    if argv and argv[0] == "--print":
        print(get_version_info()["full"])
        return 0
    if argv and argv[0] == "--build-time":
        print(get_version_info()["build_time"])
        return 0
    if argv and argv[0] == "--header-only":
        info = get_version_info()
        write_if_changed(HEADER, header_text(info).encode("utf-8"))
        return 0

    profile = load_profile()
    sync_profile_header(profile)
    info = get_version_info()

    write_if_changed(HEADER, header_text(info).encode("utf-8"))

    # PS5 homescreen app metadata — titleId, loopback port, and titleName all
    # come from the active build profile.
    write_if_changed(PARAM_JSON, render_param_json(profile, info))
    return 0


if __name__ == "__main__":
    sys.exit(main())
