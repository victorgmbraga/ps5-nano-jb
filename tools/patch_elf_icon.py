#!/usr/bin/env python3
"""Patch an embedded 512x512 icon0.png inside a payload ELF (e.g. ShadowMount+).

ShadowMountPlus embeds its 512x512 icon via an xxd-style C byte array followed
immediately by its 4-byte little-endian length (`uint32_t ..._len`). All three
runtime consumers in ShadowMountPlus — homescreen tile (`FAKE10101`), PS5
notification icon (`/user/data/shadowmount/smp_icon.png`), and WebUI
(`/favicon.png`) — read from that single embedded buffer and length.

This module replaces the embedded PNG bytes in memory when staging the payload
for compression (leaving the SHA-256-verified upstream binary on disk
untouched), zero-fills any trailing capacity in the original slot, and updates
the adjacent uint32 length field.
"""

import argparse
import os
import struct
import sys
import tempfile
import zlib

PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
PNG_COLOR_TYPES_ALLOWED = {2, 6}  # RGB, RGBA


class IconPatchError(ValueError):
    """Raised when an ELF or replacement PNG cannot be safely patched."""


def _is_valid_chunk_type(ctype):
    return len(ctype) == 4 and all(
        (65 <= b <= 90) or (97 <= b <= 122) for b in ctype
    )


def parse_png_at(buf, start):
    """Parse a PNG starting at `start` by walking its chunk chain.

    Returns (end_offset, width, height, bit_depth, color_type, interlace) or
    None if `buf[start:]` is not a well-formed PNG.
    """
    n = len(buf)
    if start + 33 > n or buf[start : start + 8] != PNG_MAGIC:
        return None

    ihdr_len, ihdr_type = struct.unpack_from(">I4s", buf, start + 8)
    if ihdr_len != 13 or ihdr_type != b"IHDR":
        return None

    width, height, bit_depth, color_type, _comp, _filt, interlace = struct.unpack_from(
        ">IIBBBBB", buf, start + 16
    )

    pos = start + 8
    seen_iend = False
    while pos + 12 <= n:
        chunk_len, chunk_type = struct.unpack_from(">I4s", buf, pos)
        if chunk_len > 0x7FFFFFFF or not _is_valid_chunk_type(chunk_type):
            return None
        next_pos = pos + 12 + chunk_len
        if next_pos > n:
            return None
        expected_crc = struct.unpack_from(">I", buf, pos + 8 + chunk_len)[0]
        actual_crc = zlib.crc32(buf[pos + 4 : pos + 8 + chunk_len]) & 0xFFFFFFFF
        if actual_crc != expected_crc:
            return None
        pos = next_pos
        if chunk_type == b"IEND":
            if chunk_len != 0:
                return None
            seen_iend = True
            break

    if not seen_iend:
        return None

    return (pos, width, height, bit_depth, color_type, interlace)


def validate_replacement_png(png_bytes):
    """Verify replacement PNG is a complete 512x512 8-bit RGB/RGBA non-interlaced PNG."""
    parsed = parse_png_at(png_bytes, 0)
    if parsed is None:
        raise IconPatchError("Replacement icon is not a valid PNG file")
    end_off, w, h, bit_depth, color_type, interlace = parsed
    if end_off != len(png_bytes):
        raise IconPatchError(
            f"Replacement PNG has trailing bytes after IEND ({len(png_bytes) - end_off} bytes)"
        )
    if (w, h) != (512, 512):
        raise IconPatchError(f"Replacement PNG must be 512x512 (got {w}x{h})")
    if bit_depth != 8 or color_type not in PNG_COLOR_TYPES_ALLOWED:
        raise IconPatchError(
            f"Replacement PNG must be 8-bit RGB or RGBA (got depth={bit_depth}, type={color_type})"
        )
    if interlace != 0:
        raise IconPatchError(f"Replacement PNG must be non-interlaced (got interlace={interlace})")


def find_embedded_512_pngs(elf_bytes):
    """Locate all valid 512x512 PNG blobs embedded inside `elf_bytes`."""
    matches = []
    pos = 0
    while True:
        idx = elf_bytes.find(PNG_MAGIC, pos)
        if idx == -1:
            break
        parsed = parse_png_at(elf_bytes, idx)
        if parsed is not None:
            end_off, w, h, _bit_depth, _color_type, _interlace = parsed
            if (w, h) == (512, 512):
                matches.append((idx, end_off))
                pos = end_off
                continue
        pos = idx + len(PNG_MAGIC)
    return matches


def locate_length_dword(elf_bytes, png_start, png_end):
    """Find the adjacent 4-byte little-endian uint32 length field after `png_end`."""
    orig_len = png_end - png_start
    aligned4 = (png_end + 3) & ~3
    candidates = [aligned4]
    aligned8 = (png_end + 7) & ~7
    if aligned8 != aligned4:
        candidates.append(aligned8)

    for off in candidates:
        if off + 4 > len(elf_bytes):
            continue
        # Any alignment padding between the end of the PNG and the length field must be zero.
        if any(b != 0 for b in elf_bytes[png_end:off]):
            continue
        val = struct.unpack_from("<I", elf_bytes, off)[0]
        if val == orig_len:
            return off

    raise IconPatchError(
        f"Could not find adjacent uint32 length field == {orig_len} after PNG at 0x{png_end:x}"
    )


def patch_elf_icon_bytes(elf_bytes, png_bytes):
    """Return `(patched_elf_bytes, info)` with the embedded 512x512 PNG replaced."""
    if len(elf_bytes) < 64 or elf_bytes[:4] != b"\x7fELF":
        raise IconPatchError("Input payload is not a valid ELF binary")

    validate_replacement_png(png_bytes)

    matches = find_embedded_512_pngs(elf_bytes)
    if len(matches) != 1:
        raise IconPatchError(
            f"Expected exactly 1 embedded 512x512 PNG in ELF, found {len(matches)}"
        )

    png_start, png_end = matches[0]
    orig_len = png_end - png_start
    len_offset = locate_length_dword(elf_bytes, png_start, png_end)

    new_len = len(png_bytes)
    if new_len > orig_len:
        raise IconPatchError(
            f"Replacement PNG ({new_len} bytes) exceeds embedded ELF icon slot ({orig_len} bytes)"
        )

    out = bytearray(elf_bytes)
    out[png_start : png_start + new_len] = png_bytes
    if new_len < orig_len:
        out[png_start + new_len : png_end] = b"\x00" * (orig_len - new_len)
    struct.pack_into("<I", out, len_offset, new_len)

    return bytes(out), {
        "png_offset": png_start,
        "len_offset": len_offset,
        "orig_size": orig_len,
        "new_size": new_len,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Replace the embedded 512x512 PNG icon inside a payload ELF."
    )
    parser.add_argument("--elf-in", required=True, help="Source payload ELF path")
    parser.add_argument("--icon-png", required=True, help="Replacement 512x512 PNG path")
    parser.add_argument("--elf-out", required=True, help="Destination patched ELF path")
    args = parser.parse_args(argv)

    try:
        with open(args.elf_in, "rb") as f:
            elf_bytes = f.read()
        with open(args.icon_png, "rb") as f:
            png_bytes = f.read()
        patched, info = patch_elf_icon_bytes(elf_bytes, png_bytes)
        out_dir = os.path.dirname(os.path.abspath(args.elf_out)) or "."
        os.makedirs(out_dir, exist_ok=True)
        fd, tmp_path = tempfile.mkstemp(prefix=".patch_elf_icon_", suffix=".tmp", dir=out_dir)
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(patched)
            os.chmod(tmp_path, 0o644)
            os.replace(tmp_path, args.elf_out)
        except Exception:
            try:
                os.unlink(tmp_path)
            except OSError:
                pass
            raise
    except (OSError, IconPatchError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1

    print(
        f"Patched embedded icon in {args.elf_in} -> {args.elf_out} "
        f"(offset=0x{info['png_offset']:x}, len_offset=0x{info['len_offset']:x}, "
        f"{info['orig_size']} -> {info['new_size']} bytes)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
