#!/usr/bin/env python3
"""Compile and run the PS5 local DNS configuration unit tests on the host."""

import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    compiler = (shutil.which(os.environ.get("HOST_CC", "cc"))
                or shutil.which("clang") or shutil.which("gcc"))
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-local-dns-") as directory:
        binary = os.path.join(directory, "test-local-dns")
        subprocess.run(
            [
                compiler,
                "-DWKAL_LOCAL_DNS_HOST_TEST",
                "-Wall",
                "-Werror",
                "-I" + os.path.join(ROOT, "include"),
                os.path.join(ROOT, "src", "local_dns.c"),
                os.path.join(ROOT, "tools", "test_local_dns.c"),
                "-o",
                binary,
            ],
            check=True,
        )
        subprocess.run([binary], check=True)

    print("Local DNS checks passed: NET_01_10 key math, idempotent RegMgr writes, secondary DNS leak guard, immediate kernel update and partial-failure isolation.")


if __name__ == "__main__":
    sys.exit(main())
