#!/usr/bin/env python3
"""Compile and run the SceShellUI RAM hide helper unit tests on the host."""

import os
import shutil
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    compiler = (shutil.which(os.environ.get("HOST_CC", "cc"))
                or shutil.which("clang") or shutil.which("gcc"))
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-shellui-hide-") as directory:
        binary = os.path.join(directory, "test-shellui-hide")
        subprocess.run(
            [
                compiler,
                "-DWKAL_SHELLUI_HIDE_HOST_TEST",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I" + os.path.join(ROOT, "include"),
                os.path.join(ROOT, "launcher", "shellui_hide.c"),
                os.path.join(ROOT, "tools", "test_shellui_hide.c"),
                "-o",
                binary,
            ],
            check=True,
        )
        subprocess.run([binary], check=True)

    print("ShellUI hide checks passed: Title ID validation, SQL WHERE rewriter, XOM jumps, prologues, evf_wait stub and ECMA-335 parser.")


if __name__ == "__main__":
    main()
