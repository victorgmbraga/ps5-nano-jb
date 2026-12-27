#!/usr/bin/env python3
"""Generate release manifest.json consumed by PS5 Nano Store.

Publishes the PS5 Nano JB WKKS00001 variants (kstuff-ng and its combos) along
with their SHA-256 digests, sizes, and GitHub Release download URLs so
ps5-nano-store's on-console Nano Store can install and update Nano JB
directly from victorgmbraga/ps5-nano-jb without duplicating builds.
"""

import argparse
import datetime
import hashlib
import json
import os
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from profile_config import DEFAULT_PROFILE, validate_all_profiles


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def order_profiles(profiles):
    default_group = []
    others = []
    for p in profiles:
        if p["id"] == DEFAULT_PROFILE:
            default_group.insert(0, p)
        elif p["variant_of"] == DEFAULT_PROFILE:
            default_group.append(p)
        else:
            others.append(p)
    if default_group and default_group[0]["id"] == DEFAULT_PROFILE:
        default_group = [default_group[0]] + sorted(default_group[1:], key=lambda x: x["id"])
    else:
        default_group.sort(key=lambda x: x["id"])
    others.sort(key=lambda x: x["id"])
    return default_group + others


def payload_summary(profile):
    parts = []
    for item in profile["payloads"]:
        tag = item.get("tag") or "local"
        parts.append(f"{item['name']} {tag}")
    if profile.get("local_elfldr"):
        parts.append("elfldr 127.0.0.1:9021")
    summary = " + ".join(parts)
    notes = []
    if profile.get("configure_local_dns"):
        notes.append("sets DNS 127.0.0.1 on install")
    comp = profile.get("companion_installer")
    if comp:
        notes.append(f"installs {comp['name']}")
    if notes:
        summary += f" ({', '.join(notes)})"
    return summary


def build_manifest(assets_dir, version, tag, repo, profiles=None, generated_at=None):
    if profiles is None:
        profiles = order_profiles(validate_all_profiles())
    else:
        profiles = order_profiles(profiles)

    generated_at = generated_at or (
        datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    )

    entries = []
    for p in profiles:
        elf_name = f"{p['elf_prefix']}_v{version}.elf"
        elf_path = os.path.join(assets_dir, elf_name)
        if not os.path.isfile(elf_path):
            continue
        size = os.path.getsize(elf_path)
        digest = sha256_file(elf_path)
        placement = "games" if (p.get("display_location") == 138) else "media"
        author = str(p.get("author") or "").strip() or (
            str(repo).split("/", 1)[0].strip() if "/" in str(repo) else ""
        )
        entries.append(
            {
                "id": p["id"],
                "variant_of": p.get("variant_of") or "",
                "app_name": p["app_name"],
                "author": author,
                "title_id": p["title_id"],
                "port": p["port"],
                "thread_name": p["thread_name"],
                "placement": placement,
                "hide_after_launch": bool(p.get("hide_after_launch", False)),
                "summary": payload_summary(p),
                "elf": elf_name,
                "sha256": digest,
                "size": size,
                "url": f"https://github.com/{repo}/releases/download/{tag}/{elf_name}",
            }
        )

    if not entries:
        raise SystemExit(f"Error: no matching profile ELFs found in {assets_dir} for version {version!r}")

    return {
        "schema": 1,
        "version": str(version),
        "tag": str(tag),
        "repo": str(repo),
        "generated_at": generated_at,
        "profiles": entries,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description="Generate PS5 Nano JB release manifest.json.")
    parser.add_argument("--assets-dir", required=True, help="Directory containing built release ELFs.")
    parser.add_argument("--version", required=True, help="Release version string (without leading v).")
    parser.add_argument("--tag", required=True, help="GitHub release tag (e.g. v6).")
    parser.add_argument("--repo", default="victorgmbraga/ps5-nano-jb", help="GitHub owner/repo.")
    parser.add_argument("--output", required=True, help="Output path for manifest.json.")
    args = parser.parse_args(argv)

    manifest = build_manifest(
        assets_dir=args.assets_dir,
        version=args.version,
        tag=args.tag,
        repo=args.repo,
    )
    parent = os.path.dirname(os.path.abspath(args.output))
    os.makedirs(parent, exist_ok=True)
    fd, tmp_path = tempfile.mkstemp(prefix=".tmp-", dir=parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump(manifest, f, indent=2)
            f.write("\n")
        os.chmod(tmp_path, 0o644)
        os.replace(tmp_path, args.output)
    except BaseException:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
        raise

    print(f"Generated {args.output} ({len(manifest['profiles'])} profiles, tag={args.tag})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
