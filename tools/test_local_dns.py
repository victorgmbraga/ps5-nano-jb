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
                "-Wextra",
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

    # Verify DNS configuration runs only during installation (src/http_server.c)
    # and is NOT invoked or linked into the homescreen launcher.
    with open(os.path.join(ROOT, "src", "http_server.c"), encoding="utf-8") as f:
        http_src = f.read()
    if "wkal_local_dns_apply(" not in http_src:
        raise AssertionError("src/http_server.c must apply local DNS during /install")

    for rel_path in ("launcher/runner.c", "tools/build_launcher.sh"):
        with open(os.path.join(ROOT, rel_path), encoding="utf-8") as f:
            txt = f.read()
        for forbidden in ("local_dns", "WKAL_CONFIGURE_LOCAL_DNS", "PROFILE_CONFIGURE_LOCAL_DNS"):
            if forbidden in txt:
                raise AssertionError(
                    f"{rel_path} must not touch local DNS on launch (found {forbidden!r})"
                )

    print("Local DNS checks passed: NET_01_10 key math, idempotent RegMgr writes, secondary DNS leak guard, immediate kernel update, partial-failure isolation, and install-only scope.")


if __name__ == "__main__":
    sys.exit(main())
