#!/usr/bin/env python3
"""Compile and run the SceShellCore service-ID guard matcher unit tests on the host."""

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

    with tempfile.TemporaryDirectory(prefix="wkal-shellcore-guard-") as directory:
        binary = os.path.join(directory, "test-shellcore-guard")
        subprocess.run(
            [
                compiler,
                "-DWKAL_SHELLCORE_GUARD_HOST_TEST",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I" + os.path.join(ROOT, "include"),
                os.path.join(ROOT, "launcher", "shellcore_guard.c"),
                os.path.join(ROOT, "tools", "test_shellcore_guard.c"),
                "-o",
                binary,
            ],
            check=True,
        )
        subprocess.run([binary], check=True)

    print("ShellCore guard checks passed: FW 11.60/12.40 matching, chunk overlap, patched detection and false-positive rejection.")


if __name__ == "__main__":
    main()
