#!/usr/bin/env python3
"""Generate PS5 homescreen icon assets from the active profile's icon.

Profile SVGs using an `id="iconBg"` background rect with rounded corners (for
README and favicon display) have their `rx` stripped automatically so the
rendered PS5 homescreen tile is opaque and full-bleed (the PS5 UI applies its
own corner mask). Custom SVGs without `id="iconBg"` are rendered directly, and
pre-rendered PNG icons are copied as-is.

Outputs:
  assets/icon0.png                        PS5 homescreen icon (512x512)

Rendering: rsvg-convert when available (installed in the ps5-nano-jb-sdk
docker image), qlmanage as the built-in macOS fallback. Run via `make icons`.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

from profile_config import load_profile, validate_png_icon

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
ICON0 = os.path.join(ROOT, "assets", "icon0.png")

def build_full_bleed_svg(master_src):
    """Square off the master SVG background rect for full-bleed PS5 tiles."""
    updated, count = re.subn(
        r'(<rect\b[^>]*\bid="iconBg"[^>]*?)\s+rx="[^"]*"',
        r"\1",
        master_src,
        count=1,
    )
    return updated if count else None


def rsvg_render(svg_path, size):
    """Render the SVG to PNG bytes at the given size via rsvg-convert."""
    return subprocess.run(
        ["rsvg-convert", "-w", str(size), "-h", str(size), svg_path],
        check=True,
        capture_output=True,
    ).stdout


def ql_render(svg_path, size):
    """Render via QuickLook; use a unique temp filename to dodge its cache."""
    with tempfile.TemporaryDirectory(prefix="wkal-icon-") as tmpdir:
        tmp_svg = os.path.join(tmpdir, os.urandom(4).hex() + ".svg")
        shutil.copyfile(svg_path, tmp_svg)
        subprocess.run(["qlmanage", "-t", "-s", str(size), "-o", tmpdir, tmp_svg],
                       check=True, capture_output=True)
        rendered = os.path.join(tmpdir, os.path.basename(tmp_svg) + ".png")
        with open(rendered, "rb") as f:
            return f.read()


def find_renderer():
    if shutil.which("rsvg-convert"):
        return rsvg_render
    if sys.platform == "darwin" and shutil.which("qlmanage"):
        return ql_render
    sys.exit(
        "Error: no SVG renderer found.\n"
        "  Run the build inside the ps5-nano-jb-sdk docker image "
        "(has rsvg-convert),\n"
        "  or use macOS where qlmanage is available."
    )


def main(argv=None):
    parser = argparse.ArgumentParser(description="Generate PS5 icon0.png for the active build profile.")
    parser.add_argument("--input", default=None, help="Source SVG or PNG path (defaults to active profile icon).")
    parser.add_argument("--output", default=ICON0, help="Output PNG path (default: assets/icon0.png).")
    args = parser.parse_args(argv)

    source = args.input or load_profile()["icon_path"]
    output = args.output
    os.makedirs(os.path.dirname(os.path.abspath(output)), exist_ok=True)

    if source.lower().endswith(".png"):
        validate_png_icon(source)
        shutil.copyfile(source, output)
        print(f"Copied PNG icon asset from {os.path.relpath(source, ROOT)}:")
        print(f"  {os.path.relpath(output, ROOT)} ({os.path.getsize(output)} bytes)")
        return 0

    with open(source, "r", encoding="utf-8") as f:
        master_src = f.read()

    full_bleed = build_full_bleed_svg(master_src)
    render = find_renderer()

    with tempfile.TemporaryDirectory(prefix="wkal-icon-") as tmp:
        if full_bleed is not None:
            svg_to_render = os.path.join(tmp, "icon-bg.svg")
            with open(svg_to_render, "w", encoding="utf-8") as f:
                f.write(full_bleed)
        else:
            svg_to_render = source

        # PS5 homescreen icon (512x512)
        with open(output, "wb") as f:
            f.write(render(svg_to_render, 512))

    print(f"Generated icon assets from {os.path.relpath(source, ROOT)}:")
    print(f"  {os.path.relpath(output, ROOT)} ({os.path.getsize(output)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
