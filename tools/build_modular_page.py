#!/usr/bin/env python3
"""Build the minimal modular PS5 WebKit shortcut page directory.

Stages only the assets required for direct Wobkot/Relapse execution so the
AppCache stays small and the WebKit heap stays lean:
  - index.html, style.css, app.js (direct silent runner)
  - src/ (wobkot_bootstrap.js, wobkot_adapter.js, utils/int64.js)
  - vendor/wobkot/ (Wobkot PS5 firmware implementation and deferred kernel scripts)
  - shared/ (kexp binary and embedded one-shot launcher ELF)
"""

import argparse
import html as html_lib
import json
import os
import shutil
import sys

from gen_version import get_version_info
from profile_config import load_profile


def json_js(value):
    return json.dumps(value).replace("</", "<\\/")


def copy_file_tree(root, dst, relatives):
    for relative in relatives:
        source = os.path.join(root, relative)
        if not os.path.isfile(source):
            raise SystemExit(f"Error: required runtime asset not found: {source}")
        target = os.path.join(dst, relative)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copy2(source, target)


def find_kexp_binary(shared_dir):
    candidates = sorted(
        name for name in os.listdir(shared_dir)
        if name.startswith("kexp") and name.endswith(".bin")
        and os.path.isfile(os.path.join(shared_dir, name))
    )
    if len(candidates) != 1:
        raise SystemExit(
            f"Error: expected exactly one kexp*.bin in {shared_dir}, found: {candidates}"
        )
    return candidates[0]


def main():
    parser = argparse.ArgumentParser(description="Build modular PS5 WebKit shortcut directory")
    parser.add_argument("--output-dir", required=True, help="Destination directory (e.g. build/autoloader)")
    parser.add_argument("--loader-dir", required=True, help="Path to ps5-webkit-remote-loader")
    parser.add_argument("--version", default=None, help="Full version string")
    parser.add_argument("--build-time", default=None, help="Build time string")
    parser.add_argument("--profile", default=None, help="Build profile name or JSON path")
    parser.add_argument("--app-name", default=None, help="Override display app name")
    parser.add_argument("--payload-name", default=None, help="Override display payload name")
    parser.add_argument("--elfldr-name", default=None, help="Virtual name for launcher ELF in shared/")
    parser.add_argument("--elfldr-bin", default=None, help="Path to launcher ELF binary")
    args = parser.parse_args()

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    output_dir = os.path.abspath(args.output_dir)
    loader_dir = os.path.abspath(args.loader_dir)

    wobkot_userland = os.path.join(loader_dir, "vendor", "wobkot", "src", "userland.js")
    if not os.path.isfile(wobkot_userland):
        raise SystemExit(
            "remote-loader's Wobkot submodule is not initialized; run: "
            "git submodule update --init --recursive"
        )

    if not args.elfldr_bin or not os.path.isfile(args.elfldr_bin):
        raise SystemExit(f"Error: launcher binary not found: {args.elfldr_bin}")

    profile = load_profile(args.profile)
    version_info = get_version_info()
    version = args.version or version_info["full"]
    build_time = args.build_time or version_info["build_time"]
    app_name = args.app_name or profile["app_name"]
    payload_name = args.payload_name or profile["payload"]["name"]
    elfldr_name = args.elfldr_name or profile["launcher_name"]

    # 1. Clean / create destination directories so stale assets never linger in AppCache.
    if os.path.isdir(output_dir):
        shutil.rmtree(output_dir)
    os.makedirs(os.path.join(output_dir, "src"), exist_ok=True)
    os.makedirs(os.path.join(output_dir, "shared"), exist_ok=True)
    os.makedirs(os.path.join(output_dir, "vendor", "wobkot"), exist_ok=True)

    # 2. Copy only the minimal Wobkot host glue and PS5 runtime from remote-loader.
    copy_file_tree(
        os.path.join(loader_dir, "src"),
        os.path.join(output_dir, "src"),
        (
            "wobkot_bootstrap.js",
            "wobkot_adapter.js",
            "utils/int64.js",
        ),
    )
    copy_file_tree(
        os.path.join(loader_dir, "vendor", "wobkot"),
        os.path.join(output_dir, "vendor", "wobkot"),
        (
            "LICENSE.txt",
            "src/misc.js",
            "src/userland.js",
            "src/kernel.js",
            "src/ps5/impl.js",
            "src/ps5/relapse.js",
        ),
    )

    # 3. Copy kexp binary and the profile's one-shot launcher ELF.
    shared_src = os.path.join(loader_dir, "shared")
    kexp_name = find_kexp_binary(shared_src)
    shutil.copy2(os.path.join(shared_src, kexp_name), os.path.join(output_dir, "shared", kexp_name))
    shutil.copy2(args.elfldr_bin, os.path.join(output_dir, "shared", elfldr_name))

    # 4. Copy silent frontend runner.
    shutil.copy2(os.path.join(repo_root, "frontend", "autoloader", "style.css"), os.path.join(output_dir, "style.css"))
    shutil.copy2(os.path.join(repo_root, "frontend", "autoloader", "app.js"), os.path.join(output_dir, "app.js"))

    # 5. Generate index.html from template.
    template_path = os.path.join(repo_root, "frontend", "autoloader", "index.html")
    with open(template_path, "r", encoding="utf-8") as f:
        html = f.read()

    for req_marker in ("[[KEXP_FILENAME]]", "[[ELFLDR_FILENAME]]"):
        if req_marker not in html:
            raise SystemExit(f"Error: {template_path} is missing required placeholder {req_marker!r}")

    html = html.replace("[[APP_NAME_PLACEHOLDER]]", html_lib.escape(app_name, quote=True))
    html = html.replace("[[APP_NAME_JSON]]", json_js(app_name))
    html = html.replace("[[PAYLOAD_NAME_JSON]]", json_js(payload_name))
    html = html.replace("[[VERSION_PLACEHOLDER]]", html_lib.escape(version, quote=True))
    html = html.replace("[[BUILD_TIME_PLACEHOLDER]]", html_lib.escape(build_time, quote=True))
    html = html.replace("[[KEXP_FILENAME]]", kexp_name)
    html = html.replace("[[ELFLDR_FILENAME]]", elfldr_name)

    if "[[" in html and "]]" in html:
        raise SystemExit("Error: unresolved template placeholder remained in index.html")

    with open(os.path.join(output_dir, "index.html"), "w", encoding="utf-8") as f:
        f.write(html)

    print(f"Staged minimal Wobkot shortcut into {output_dir}")
    print(f"  app:         {app_name} (payload: {payload_name})")
    print(f"  entry:       index.html ({len(html)} bytes)")
    print(f"  kexp:        shared/{kexp_name}")
    print(f"  launcher:    shared/{elfldr_name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
