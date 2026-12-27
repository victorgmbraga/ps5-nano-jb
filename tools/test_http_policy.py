#!/usr/bin/env python3
"""Compile and run the loopback-server request-policy unit test."""

import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def compile_and_run(compiler, directory, name, extra_flags=()):
    binary = os.path.join(directory, name)
    subprocess.run(
        [
            compiler,
            "-D_GNU_SOURCE",
            "-Wall",
            "-Wextra",
            "-Werror",
            *extra_flags,
            "-I" + os.path.join(ROOT, "include"),
            "-I" + os.path.join(ROOT, "src"),
            os.path.join(ROOT, "src", "http_policy.c"),
            os.path.join(ROOT, "tools", "test_http_policy.c"),
            "-o",
            binary,
        ],
        check=True,
    )
    subprocess.run([binary], check=True)


def main():
    compiler = (shutil.which(os.environ.get("HOST_CC", "cc"))
                or shutil.which("clang") or shutil.which("gcc"))
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-http-policy-") as directory:
        # Test the active profile / default port (18182).
        compile_and_run(compiler, directory, "test-http-policy-default")
        # Also verify a custom profile port isolates its origin allow-list.
        custom_inc = os.path.join(directory, "custom-inc")
        os.makedirs(custom_inc)
        with open(os.path.join(custom_inc, "wkali_profile.h"), "w", encoding="utf-8") as f:
            f.write("#pragma once\n#define WKALI_PORT 19001\n")
        compile_and_run(
            compiler,
            directory,
            "test-http-policy-custom",
            extra_flags=("-I" + custom_inc,),
        )

    print("HTTP policy checks passed: origin allow-list, per-profile port isolation, POST-only actions and request marker.")


if __name__ == "__main__":
    sys.exit(main())
