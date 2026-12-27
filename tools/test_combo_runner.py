#!/usr/bin/env python3
"""Compile and run the multi-payload combo runner + puff() unit test on the host."""

import os
import shutil
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INSTALLER_COMMON = os.path.join(
    ROOT, "third_party", "ps5-webkit-remote-loader", "installer", "common"
)


def make_elf_fixture(size, tag_byte):
    body = bytearray(b"\x7fELF" + bytes((i * 31 + tag_byte) & 0xFF for i in range(size - 5)))
    body.append(tag_byte)
    return bytes(body)


def raw_deflate(data):
    co = zlib.compressobj(level=9, wbits=-15)
    return co.compress(data) + co.flush()


def emit_c_array(name, data):
    hex_bytes = ", ".join(f"0x{b:02x}" for b in data)
    return f"static const uint8_t {name}[] = {{{hex_bytes}}};\n"


def main():
    compiler = (
        shutil.which(os.environ.get("HOST_CC", "cc"))
        or shutil.which("clang")
        or shutil.which("gcc")
    )
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    kstuff_raw = make_elf_fixture(4096, 0xA1)
    sm_raw = make_elf_fixture(2048, 0xB2)
    dns_raw = make_elf_fixture(64, 0xC3)

    kstuff_def = raw_deflate(kstuff_raw)
    sm_def = raw_deflate(sm_raw)

    fixture_h = (
        "#pragma once\n"
        "#include <stdint.h>\n"
        f"#define FIXTURE_KSTUFF_ORIG_SIZE {len(kstuff_raw)}u\n"
        f"#define FIXTURE_SM_ORIG_SIZE {len(sm_raw)}u\n"
        + emit_c_array("fixture_kstuff_deflate", kstuff_def)
        + emit_c_array("fixture_sm_deflate", sm_def)
        + emit_c_array("fixture_dns_raw", dns_raw)
    )

    with tempfile.TemporaryDirectory(prefix="wkal-combo-runner-") as tmp:
        with open(os.path.join(tmp, "combo_test_fixtures.h"), "w", encoding="utf-8") as f:
            f.write(fixture_h)

        binary = os.path.join(tmp, "test-combo-runner")
        subprocess.run(
            [
                compiler,
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O1",
                "-I" + tmp,
                "-I" + os.path.join(ROOT, "include"),
                "-I" + INSTALLER_COMMON,
                os.path.join(ROOT, "launcher", "runner_plan.c"),
                os.path.join(INSTALLER_COMMON, "inflate.c"),
                os.path.join(ROOT, "tools", "test_combo_runner.c"),
                "-o",
                binary,
            ],
            check=True,
        )
        subprocess.run([binary], check=True)

    print(
        "Combo runner checks passed: raw-DEFLATE inflate, ordered multi-ELF spawn, "
        "dedup, early-exit retry, required abort and optional fault tolerance."
    )


if __name__ == "__main__":
    sys.exit(main())
