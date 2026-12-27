#!/usr/bin/env python3
"""Host tests for tools/patch_elf_icon.py and src/shell_icon_sync.c."""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from patch_elf_icon import IconPatchError, patch_elf_icon_bytes


def make_chunk(chunk_type, payload):
    crc = zlib.crc32(chunk_type + payload) & 0xFFFFFFFF
    return struct.pack(">I4s", len(payload), chunk_type) + payload + struct.pack(">I", crc)


def make_png(width, height, bit_depth=8, color_type=6, interlace=0, idat_payload=b"dummy"):
    ihdr = struct.pack(">IIBBBBB", width, height, bit_depth, color_type, 0, 0, interlace)
    return (
        b"\x89PNG\r\n\x1a\n"
        + make_chunk(b"IHDR", ihdr)
        + make_chunk(b"IDAT", idat_payload)
        + make_chunk(b"IEND", b"")
    )


def make_fake_elf_with_png(png_bytes, align=4):
    header = b"\x7fELF" + b"\x00" * 124
    tail = b"\xAA\xBB\xCC\xDD" * 16
    len_dword = struct.pack("<I", len(png_bytes))
    png_offset = len(header)
    png_end = png_offset + len(png_bytes)
    pad_len = (-png_end) % align
    len_offset = png_end + pad_len
    return header + png_bytes + (b"\x00" * pad_len) + len_dword + tail, png_offset, len_offset


def expect_patch_error(fn, label):
    try:
        fn()
    except IconPatchError:
        return
    raise AssertionError(f"Expected IconPatchError for {label}")


def test_patcher():
    # Original upstream icon may be 8-bit indexed (color_type=3) like ShadowMountPlus.
    orig_png = make_png(512, 512, bit_depth=8, color_type=3, idat_payload=b"X" * 200)
    new_png = make_png(512, 512, bit_depth=8, color_type=6, idat_payload=b"Y" * 80)
    assert len(new_png) < len(orig_png)

    elf, png_off, len_off = make_fake_elf_with_png(orig_png, align=4)
    patched, info = patch_elf_icon_bytes(elf, new_png)

    assert len(patched) == len(elf), "patched ELF size must be preserved"
    assert info["png_offset"] == png_off
    assert info["len_offset"] == len_off
    assert info["orig_size"] == len(orig_png)
    assert info["new_size"] == len(new_png)
    assert patched[png_off : png_off + len(new_png)] == new_png
    assert all(b == 0 for b in patched[png_off + len(new_png) : png_off + len(orig_png)])
    assert struct.unpack_from("<I", patched, len_off)[0] == len(new_png)
    assert patched[:png_off] == elf[:png_off]
    assert patched[len_off + 4 :] == elf[len_off + 4 :]

    # Reject replacement larger than original slot.
    too_big_png = make_png(512, 512, bit_depth=8, color_type=6, idat_payload=b"Z" * 300)
    expect_patch_error(lambda: patch_elf_icon_bytes(elf, too_big_png), "oversized replacement PNG")

    # Reject non-512x512 or paletted replacement PNG.
    bad_dim = make_png(256, 256, bit_depth=8, color_type=6)
    bad_ct = make_png(512, 512, bit_depth=8, color_type=3)
    expect_patch_error(lambda: patch_elf_icon_bytes(elf, bad_dim), "non-512 replacement PNG")
    expect_patch_error(lambda: patch_elf_icon_bytes(elf, bad_ct), "indexed replacement PNG")

    # Reject replacement PNG with corrupted chunk CRC32.
    corrupt_crc = bytearray(new_png)
    corrupt_crc[29] ^= 0xFF
    expect_patch_error(lambda: patch_elf_icon_bytes(elf, bytes(corrupt_crc)), "corrupt PNG chunk CRC32")

    # Reject ELF with 0 or 2 embedded 512x512 PNGs, or missing length field.
    expect_patch_error(lambda: patch_elf_icon_bytes(b"\x7fELF" + b"\x00" * 128, new_png), "no PNG in ELF")
    dup_elf = elf + orig_png + b"\x00\x00" + struct.pack("<I", len(orig_png))
    expect_patch_error(lambda: patch_elf_icon_bytes(dup_elf, new_png), "multiple PNGs in ELF")
    bad_len_elf = bytearray(elf)
    struct.pack_into("<I", bad_len_elf, len_off, 12345)
    expect_patch_error(lambda: patch_elf_icon_bytes(bytes(bad_len_elf), new_png), "mismatched length dword")
    expect_patch_error(lambda: patch_elf_icon_bytes(b"NOT_ELF" + elf[7:], new_png), "non-ELF input")


def test_sync_c():
    compiler = (
        shutil.which(os.environ.get("HOST_CC", "cc"))
        or shutil.which("clang")
        or shutil.which("gcc")
    )
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-shell-icon-") as tmp:
        bin_path = os.path.join(tmp, "test_shell_icon")
        subprocess.run(
            [
                compiler,
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-DWKAL_SHELL_ICON_HOST_TEST",
                f"-I{os.path.join(ROOT, 'include')}",
                os.path.join(ROOT, "tools", "test_shell_icon.c"),
                os.path.join(ROOT, "src", "shell_icon_sync.c"),
                "-o",
                bin_path,
            ],
            check=True,
        )
        subprocess.run([bin_path, tmp], check=True)


def main():
    test_patcher()
    test_sync_c()
    print(
        "Shell icon checks passed: ELF embedded PNG patching, slot/length safety guards, "
        "and existing-install homescreen/appmeta/notification icon sync."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
