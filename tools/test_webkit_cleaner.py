#!/usr/bin/env python3
"""Compile and run the hardened WebKit cleaner against a temporary /user tree."""

import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMMON = os.path.join(ROOT, "third_party", "ps5-webkit-remote-loader",
                      "installer", "common")


def main():
    if not sys.platform.startswith("linux"):
        print("WebKit cleaner test skipped: GNU --wrap is Linux-only")
        return 0

    compiler = (shutil.which(os.environ.get("HOST_CC", "cc"))
                or shutil.which("clang") or shutil.which("gcc"))
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-cleaner-") as directory:
        work = os.path.join(directory, "work")
        os.makedirs(work)
        with open(os.path.join(work, "installer_config.h"), "w", encoding="utf-8") as config:
            config.write(
                "#pragma once\n"
                '#define INSTALLER_LOG_PREFIX "[TEST]"\n'
            )

        binary = os.path.join(directory, "test-webkit-cleaner")
        subprocess.run(
            [
                compiler,
                "-D_GNU_SOURCE",
                "-Wall",
                "-Werror",
                "-pthread",
                "-I" + work,
                "-I" + COMMON,
                "-I" + os.path.join(ROOT, "src"),
                os.path.join(ROOT, "src", "webkit_cleaner.c"),
                os.path.join(ROOT, "tools", "test_webkit_cleaner.c"),
                "-Wl,--wrap=lstat",
                "-Wl,--wrap=opendir",
                "-Wl,--wrap=unlink",
                "-Wl,--wrap=rmdir",
                "-o",
                binary,
            ],
            check=True,
        )

        tree = os.path.join(directory, "user-tree")
        os.makedirs(tree)
        subprocess.run([binary, tree], check=True)

    print("WebKit cleaner checks passed.")


if __name__ == "__main__":
    sys.exit(main())
