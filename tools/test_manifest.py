#!/usr/bin/env python3
"""Tests for tools/gen_release_manifest.py in PS5 Nano JB."""

import hashlib
import json
import os
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from gen_release_manifest import build_manifest, main as manifest_main
from profile_config import validate_all_profiles


def require(cond, msg):
    if not cond:
        raise AssertionError(msg)


def main():
    profiles = validate_all_profiles()
    with tempfile.TemporaryDirectory() as tmp:
        assets_dir = os.path.join(tmp, "release-assets")
        os.makedirs(assets_dir)

        expected = {}
        for idx, p in enumerate(profiles):
            elf_name = f"{p['elf_prefix']}_v6.elf"
            data = f"DUMMY-JB-ELF-{p['id']}-{idx}".encode("utf-8") * 16
            with open(os.path.join(assets_dir, elf_name), "wb") as f:
                f.write(data)
            expected[p["id"]] = (elf_name, len(data), hashlib.sha256(data).hexdigest())

        out_path = os.path.join(assets_dir, "manifest.json")
        rc = manifest_main([
            "--assets-dir", assets_dir,
            "--version", "6",
            "--tag", "v6",
            "--repo", "victorgmbraga/ps5-nano-jb",
            "--output", out_path,
        ])
        require(rc == 0, "manifest_main returned non-zero")
        with open(out_path, "r", encoding="utf-8") as f:
            m = json.load(f)

        require(m["schema"] == 1, "unexpected schema")
        require(m["version"] == "6" and m["tag"] == "v6", "unexpected version/tag")
        require(m["repo"] == "victorgmbraga/ps5-nano-jb", "unexpected repo")
        require(len(m["profiles"]) == 1, f"expected 1 unified profile, got {len(m['profiles'])}")
        require(m["profiles"][0]["id"] == "nano-jb", "nano-jb must be first")

        by_id = {e["id"]: e for e in m["profiles"]}
        for pid, (elf_name, size, sha) in expected.items():
            e = by_id[pid]
            require(e["app_name"] == "Nano JB", f"unexpected app_name for {pid}")
            require(e["title_id"] == "WKKS00001", f"unexpected title_id for {pid}")
            require(e["placement"] == "games" and e["hide_after_launch"] is True, f"bad placement for {pid}")
            require(e["elf"] == elf_name and e["size"] == size and e["sha256"] == sha, f"digest mismatch for {pid}")
            require(e["url"] == f"https://github.com/victorgmbraga/ps5-nano-jb/releases/download/v6/{elf_name}", "bad url")

        require("elfldr 127.0.0.1:9021" in by_id["nano-jb"]["summary"],
                "nano-jb summary must note built-in loopback elfldr")
        # Enforce PS5 Nano Store ManagerProfile buffer limits (store/manager.h).
        for pid, entry in by_id.items():
            require(len(entry["id"]) < 48, f"{pid} id exceeds 48-byte buffer")
            require(len(entry["app_name"]) < 64, f"{pid} app_name exceeds 64-byte buffer")
            require(len(entry["title_id"]) < 16, f"{pid} title_id exceeds 16-byte buffer")
            require(len(entry["thread_name"]) < 32, f"{pid} thread_name exceeds 32-byte buffer")
            require(len(entry["summary"]) < 160,
                    f"{pid} summary exceeds Nano Store 160-byte buffer: {len(entry['summary'])}")
            require(len(entry["elf"]) < 128, f"{pid} elf exceeds 128-byte buffer")
            require(len(entry["url"]) < 320, f"{pid} url exceeds 320-byte buffer")
        require("sets DNS 127.0.0.1 on install" in by_id["nano-jb"]["summary"],
                "nano-jb summary must note install-time DNS 127.0.0.1 setup")
        require("installs Nano Store" in by_id["nano-jb"]["summary"],
                "nano-jb summary must note automatic Nano Store installation")

        empty = os.path.join(tmp, "empty")
        os.makedirs(empty)
        failed = False
        try:
            build_manifest(empty, "6", "v6", "victorgmbraga/ps5-nano-jb")
        except SystemExit:
            failed = True
        require(failed, "build_manifest must fail on empty dir")

    print("PS5 Nano JB release manifest tests passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
