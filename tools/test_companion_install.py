#!/usr/bin/env python3
"""Compile and run host unit tests for src/companion_install.c and gen_companion_asset.py."""

import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from gen_companion_asset import generate_companion_asset


def main():
    with tempfile.TemporaryDirectory(prefix="wkal-companion-") as tmp:
        bin_path = os.path.join(tmp, "test_companion_install")
        cmd = [
            "cc",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-DWKAL_COMPANION_HOST_TEST",
            f"-I{os.path.join(ROOT, 'include')}",
            os.path.join(ROOT, "tools", "test_companion_install.c"),
            os.path.join(ROOT, "src", "companion_install.c"),
            "-o",
            bin_path,
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([bin_path, tmp], check=True)

        # Test companion asset generator (compressible ELF -> raw-DEFLATE).
        fake_elf = os.path.join(tmp, "fake_store.elf")
        with open(fake_elf, "wb") as f:
            f.write(b"\x7fELF" + b"\x00" * 4096)
        out_dir = os.path.join(tmp, "companion_out")
        generate_companion_asset(fake_elf, out_dir, incbin_rel="build/companion/companion.bin")
        hdr = open(os.path.join(out_dir, "companion_asset.h"), encoding="utf-8").read()
        assert "WKAL_COMPANION_COMPRESSED 1" in hdr, hdr
        assert "WKAL_COMPANION_ORIG_SIZE 4100u" in hdr, hdr
        assert 'INCASSET(wkal_companion_data, "build/companion/companion.bin")' in hdr, hdr

        # Reject non-ELF input.
        bad_file = os.path.join(tmp, "not_elf.bin")
        with open(bad_file, "wb") as f:
            f.write(b"NOT_AN_ELF")
        failed = False
        try:
            generate_companion_asset(bad_file, out_dir)
        except SystemExit:
            failed = True
        assert failed, "gen_companion_asset must reject non-ELF input"

    print("Companion installer checks passed: version parsing, install/upgrade/no-downgrade policy, and asset embedding.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
