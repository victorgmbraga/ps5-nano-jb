#!/usr/bin/env python3
"""Verify the minimal Wobkot/Relapse homescreen staging tree."""

import os
import subprocess
import sys
import tempfile


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOADER = os.path.join(ROOT, "third_party", "ps5-webkit-remote-loader")


def require(condition, message):
    if not condition:
        raise AssertionError(message)


with tempfile.TemporaryDirectory() as temporary:
    output = os.path.join(temporary, "page")
    os.makedirs(os.path.join(output, "payloads", "lua"))
    open(os.path.join(output, "payloads", "lua", "relapse.lua"), "wb").close()
    elfldr = os.path.join(temporary, "kstuff-ng-launcher.elf")
    with open(elfldr, "wb") as stream:
        stream.write(b"\x7fELFtest")

    subprocess.run([
        sys.executable, os.path.join(ROOT, "tools", "build_modular_page.py"),
        "--output-dir", output,
        "--loader-dir", LOADER,
        "--version", "test",
        "--build-time", "test",
        "--elfldr-bin", elfldr,
        "--elfldr-name", "kstuff-ng-launcher.elf",
    ], cwd=ROOT, check=True)

    def present(relative):
        return os.path.isfile(os.path.join(output, relative))

    require(present("vendor/wobkot/src/userland.js"), "Wobkot userland was not staged")
    require(present("vendor/wobkot/src/kernel.js"), "deferred Wobkot kernel was not staged")
    require(present("vendor/wobkot/src/ps5/impl.js"), "Wobkot PS5 impl was not staged")
    require(present("vendor/wobkot/src/ps5/relapse.js"), "Wobkot PS5 relapse was not staged")
    require(present("src/wobkot_bootstrap.js"), "Wobkot bootstrap glue was not staged")
    require(present("src/wobkot_adapter.js"), "Wobkot adapter was not staged")
    require(present("src/utils/int64.js"), "int64 helper was not staged")
    require(present("shared/kstuff-ng-launcher.elf"), "launcher ELF was not staged")
    require(
        any(f.startswith("kexp") and f.endswith(".bin") for f in os.listdir(os.path.join(output, "shared"))),
        "kexp binary was not staged",
    )

    require(not present("vendor/wobkot/host.py"), "upstream Wobkot host was staged")
    require(not present("vendor/wobkot/src/ps4/impl.js"), "unused PS4 runtime was staged")
    require(not os.path.isdir(os.path.join(output, "payloads")), "unused payloads/ dir was staged")
    require(not os.path.isdir(os.path.join(output, "offsets")), "retired Poops offsets were staged")
    for unused in (
        "site.js", "loader.js", "standalone.js", "net.js", "inlinefetch.js", "binaries.js",
        "firmware.js", "rop.js", "webkit.js", "main.js", "kexp.js",
        "utils/mem.js", "utils/syscalls.js", "utils/rop_slave.js",
    ):
        require(not present("src/" + unused), "unused remote-loader file was staged: " + unused)
    require(not present("shared/README.md"), "shared README was staged in AppCache")

    with open(os.path.join(output, "index.html"), encoding="utf-8") as stream:
        html = stream.read()
    order = [
        html.find("src/wobkot_bootstrap.js"),
        html.find("vendor/wobkot/src/misc.js"),
        html.find("vendor/wobkot/src/ps5/impl.js"),
        html.find("vendor/wobkot/src/userland.js"),
        html.find("src/wobkot_adapter.js"),
        html.find("KEXP_BIN:"),
        html.find('ELFLDR_ELF: "shared/kstuff-ng-launcher.elf"'),
        html.find("src/utils/int64.js"),
        html.find('src="./app.js"'),
    ]
    require(all(position >= 0 for position in order), "modular index is missing Wobkot or direct runner")
    require(order == sorted(order), "Wobkot scripts or app.js are out of order")
    require("site.js" not in html and "STANDALONE" not in html, "index.html must not load site.js/STANDALONE")
    for hidden_ui in ('id="console"', 'id="hud"', 'id="hud-fw"', 'id="hud-addr"'):
        require(hidden_ui not in html, "autoloader page must not render on-screen logs or HUD: " + hidden_ui)

    with open(os.path.join(output, "app.js"), encoding="utf-8") as stream:
        app_js = stream.read()
    for hidden_widget in ("logWrapper", "progressContainer", "buildInfo"):
        require(hidden_widget not in app_js, "app.js must not inject visible UI widget: " + hidden_widget)
    require("WKAL_CLOSE_BROWSER" in app_js, "app.js must expose browser close helper")

    missing = subprocess.run([
        sys.executable, os.path.join(ROOT, "tools", "build_modular_page.py"),
        "--output-dir", os.path.join(temporary, "missing"),
        "--loader-dir", LOADER,
        "--version", "test",
        "--build-time", "test",
        "--elfldr-bin", os.path.join(temporary, "does-not-exist.elf"),
        "--elfldr-name", "kstuff-ng-launcher.elf",
    ], cwd=ROOT, capture_output=True, text=True)
    require(missing.returncode != 0, "missing --elfldr-bin must fail instead of staging stock elfldr")

print("Minimal Wobkot + Relapse staging passed")
