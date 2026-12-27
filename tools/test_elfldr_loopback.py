#!/usr/bin/env python3
"""Compile and run host unit tests for the hardened loopback ELF loader."""

import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    compiler = (
        shutil.which(os.environ.get("HOST_CC", "cc"))
        or shutil.which("clang")
        or shutil.which("gcc")
    )
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-elfldr-loopback-") as tmp:
        binary = os.path.join(tmp, "test-elfldr-loopback")
        subprocess.run(
            [
                compiler,
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O1",
                "-I" + os.path.join(ROOT, "include"),
                os.path.join(ROOT, "launcher", "elfldr_loopback_proto.c"),
                os.path.join(ROOT, "tools", "test_elfldr_loopback.c"),
                "-o",
                binary,
            ],
            check=True,
        )

        # Also stream a real ELF64 binary (the test binary itself) to verify
        # exact header-based framing without waiting for EOF.
        subprocess.run([binary, tmp, binary], check=True)

    print(
        "Loopback ELF loader checks passed: 127.0.0.1:9021 bind, raw ELF/SELF, "
        "file:/ URI + args/pipe, HTTP/remote URI rejection, and bounds guards."
    )


if __name__ == "__main__":
    sys.exit(main())
