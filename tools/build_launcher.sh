#!/usr/bin/env bash
# Build a one-shot embedded payload launcher from the pinned ps5-elfldr sources
# using the active build profile (PROFILE, default: kstuff-ng).
# Supports single-payload and sequential multi-payload (combo) profiles.
# Payloads are stored raw-DEFLATE compressed inside runner.elf and inflated one
# at a time via puff() so WebKit AppCache and SceRedisServer stay lean.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK="${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
CC="$SDK/bin/prospero-clang"
LOADER="$ROOT/third_party/ps5-elfldr"
INSTALLER_COMMON="$ROOT/third_party/ps5-webkit-remote-loader/installer/common"

eval "$(python3 "$ROOT/tools/profile_config.py" --sync-header --shell)"

OUT="$PROFILE_LAUNCHER_BIN"
WORK="$PROFILE_LAUNCHER_WORK"

if [ ! -x "$CC" ]; then
    echo "Error: PS5 SDK not found at $SDK (set PS5_PAYLOAD_SDK)." >&2
    exit 1
fi
if [ ! -f "$LOADER/elfldr.c" ]; then
    echo "Error: ps5-elfldr submodule is not initialised." >&2
    exit 1
fi
if [ ! -f "$INSTALLER_COMMON/inflate.c" ] || [ ! -f "$INSTALLER_COMMON/inflate.h" ]; then
    echo "Error: ps5-webkit-remote-loader submodule is not initialised." >&2
    exit 1
fi

rm -rf "$WORK"
mkdir -p "$WORK" "$(dirname "$OUT")"
cp "$LOADER"/*.c "$LOADER"/*.h "$WORK"/
cp "$INSTALLER_COMMON/inflate.c" "$WORK/inflate.c"
cp "$INSTALLER_COMMON/inflate.h" "$WORK/inflate.h"
cp "$ROOT/launcher/bootstrap.c" "$WORK/bootstrap.c"
cp "$ROOT/launcher/runner.c" "$WORK/runner.c"
cp "$ROOT/launcher/runner_plan.c" "$WORK/runner_plan.c"
cp "$ROOT/include/runner_plan.h" "$WORK/runner_plan.h"
cp "$ROOT/launcher/shellcore_guard.c" "$WORK/shellcore_guard.c"
cp "$ROOT/include/shellcore_guard.h" "$WORK/shellcore_guard.h"
cp "$ROOT/launcher/shellui_hide.c" "$WORK/shellui_hide.c"
cp "$ROOT/launcher/shellui_hide_hooks.c" "$WORK/shellui_hide_hooks.c"
cp "$ROOT/launcher/shellui_hide_boot.S" "$WORK/shellui_hide_boot.S"
cp "$ROOT/launcher/shellui_hide.ld" "$WORK/shellui_hide.ld"
cp "$ROOT/include/shellui_hide.h" "$WORK/shellui_hide.h"
cp "$ROOT/include/shellui_hide_shared.h" "$WORK/shellui_hide_shared.h"
cp "$ROOT/src/browser_close.c" "$WORK/browser_close.c"
cp "$ROOT/include/browser_close.h" "$WORK/browser_close.h"
cp "$ROOT/src/proc_find.c" "$WORK/proc_find.c"
cp "$ROOT/include/proc_find.h" "$WORK/proc_find.h"
cp "$ROOT/include/wkali_profile.h" "$WORK/wkali_profile.h"

LOCAL_ELFLDR_BIN=""
if [ "${PROFILE_LOCAL_ELFLDR:-0}" = "1" ]; then
    cp "$ROOT/launcher/elfldr_loopback.c" "$WORK/elfldr_loopback.c"
    cp "$ROOT/launcher/elfldr_loopback_proto.c" "$WORK/elfldr_loopback_proto.c"
    cp "$ROOT/include/elfldr_loopback.h" "$WORK/elfldr_loopback.h"
    LOCAL_ELFLDR_BIN="$WORK/elfldr-loopback.elf"
fi

EXTRA_RUNNER_OBJS=""
if [ "${PROFILE_HIDE_AFTER_LAUNCH:-0}" = "1" ]; then
    EXTRA_RUNNER_OBJS="shellui_hide.o"
fi

cat > "$WORK/Makefile" <<EOF
PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
include \$(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

CFLAGS += -Wall -Werror -O1
STUB_CC := \$(if \$(wildcard \$(PS5_PAYLOAD_SDK)/bin/clang),\$(PS5_PAYLOAD_SDK)/bin/clang,clang)
STUB_LD := \$(if \$(wildcard \$(PS5_PAYLOAD_SDK)/bin/ld.lld),\$(PS5_PAYLOAD_SDK)/bin/ld.lld,ld.lld)
STUB_CFLAGS := --target=x86_64-sie-ps5 -ffreestanding -fPIC -fvisibility=hidden -Os -Wall -Werror \\
               -fno-stack-protector -fno-jump-tables -fno-builtin \\
               -fno-asynchronous-unwind-tables
EXTRA_RUNNER_OBJS := ${EXTRA_RUNNER_OBJS}

all: launcher.elf

elfldr_loopback_proto.o: elfldr_loopback_proto.c elfldr_loopback.h
	\$(CC) \$(CFLAGS) -c -o \$@ elfldr_loopback_proto.c
elfldr_loopback.o: elfldr_loopback.c elfldr_loopback.h elfldr.h selfldr.h proc_find.h log.h
	\$(CC) \$(CFLAGS) -c -o \$@ elfldr_loopback.c
selfldr.o: selfldr.c selfldr.h log.h
	\$(CC) \$(CFLAGS) -c -o \$@ selfldr.c
proc_find.o: proc_find.c proc_find.h
	\$(CC) \$(CFLAGS) -c -o \$@ proc_find.c
elfldr-loopback.elf: elfldr_loopback.o elfldr_loopback_proto.o proc_find.o elfldr.o selfldr.o pt.o notify.o
	\$(CC) -o \$@ \$^
	\$(STRIP) \$@

shellui_hide_boot.o: shellui_hide_boot.S shellui_hide_shared.h
	\$(STUB_CC) \$(STUB_CFLAGS) -c -o \$@ shellui_hide_boot.S
shellui_hide_hooks.o: shellui_hide_hooks.c shellui_hide_shared.h
	\$(STUB_CC) \$(STUB_CFLAGS) -c -o \$@ shellui_hide_hooks.c
shellui_hide_stub.bin: shellui_hide_boot.o shellui_hide_hooks.o shellui_hide.ld
	\$(STUB_LD) --no-relax --oformat=binary -T shellui_hide.ld -o \$@ shellui_hide_boot.o shellui_hide_hooks.o
shellui_hide.o: shellui_hide.c shellui_hide.h shellui_hide_shared.h shellui_hide_stub.bin
	\$(CC) \$(CFLAGS) -c -o \$@ shellui_hide.c

inflate.o: inflate.c inflate.h
	\$(CC) \$(CFLAGS) -c -o \$@ inflate.c
runner_plan.o: runner_plan.c runner_plan.h inflate.h
	\$(CC) \$(CFLAGS) -c -o \$@ runner_plan.c
browser_close.o: browser_close.c browser_close.h proc_find.h
	\$(CC) \$(CFLAGS) -c -o \$@ browser_close.c
shellcore_guard.o: shellcore_guard.c shellcore_guard.h proc_find.h
	\$(CC) \$(CFLAGS) -c -o \$@ shellcore_guard.c
runner.o: runner.c wkali_profile.h runner_plan.h payload_table.h browser_close.h proc_find.h shellcore_guard.h shellui_hide.h shellui_hide_shared.h notify.h \$(PAYLOAD_ASSETS)
	\$(CC) \$(CFLAGS) -c -o \$@ runner.c
bootstrap.o: bootstrap.c proc_find.h runner.elf
	\$(CC) \$(CFLAGS) -c -o \$@ bootstrap.c
main.o: main.c bootstrap.elf
	\$(CC) \$(CFLAGS) -c -o \$@ main.c
elfldr.o: elfldr.c
	\$(CC) \$(CFLAGS) -c -o \$@ elfldr.c
pt.o: pt.c
	\$(CC) \$(CFLAGS) -c -o \$@ pt.c
notify.o: notify.c
	\$(CC) \$(CFLAGS) -c -o \$@ notify.c

runner.elf: runner.o runner_plan.o inflate.o browser_close.o proc_find.o shellcore_guard.o \$(EXTRA_RUNNER_OBJS) elfldr.o pt.o notify.o
	\$(CC) -o \$@ \$^ -lSceUserService
	\$(STRIP) \$@

bootstrap.elf: bootstrap.o proc_find.o elfldr.o pt.o notify.o
	\$(CC) -o \$@ \$^
	\$(STRIP) \$@

launcher.elf: main.o elfldr.o pt.o notify.o
	\$(CC) -o \$@ \$^
	\$(STRIP) \$@

clean:
	rm -f *.o *.elf shellui_hide_stub.bin
EOF

if [ -n "$LOCAL_ELFLDR_BIN" ]; then
    make -C "$WORK" -j"$(nproc)" elfldr-loopback.elf
fi

# Stage all profile payloads (plus the built-in hardened loopback ELF loader
# when enabled), raw-DEFLATE compressed when smaller, and emit payload_table.h.
PAYLOAD_ASSETS="$(python3 - "$ROOT" "$WORK" "$LOCAL_ELFLDR_BIN" <<'PY'
import os
import sys
import zlib

root, work, local_elfldr_bin = sys.argv[1], sys.argv[2], sys.argv[3]
sys.path.insert(0, os.path.join(root, "tools"))
from patch_elf_icon import IconPatchError, patch_elf_icon_bytes
from profile_config import c_string, load_profile

profile = load_profile()
payloads = list(profile["payloads"])
shell_icon = profile.get("shell_icon")

if local_elfldr_bin:
    payloads.append(
        {
            "name": "Local ELF Loader",
            "process_name": "elfldr.elf",
            "dest": local_elfldr_bin,
            "deduplicate": True,
            "retry_on_early_exit": True,
            "verify_ms": 1000,
            "delay_after_ms": 0,
            "required": True,
            "shell_icon": None,
        }
    )

asset_files = []
lines = [
    "#pragma once",
    "/* Auto-generated by tools/build_launcher.sh - do not edit. */",
    "",
]

entries = []
for idx, p in enumerate(payloads):
    src = p["dest"]
    if not os.path.isfile(src) or os.path.getsize(src) == 0:
        print(f"Error: {src} is missing; run ./tools/download_deps.sh first.", file=sys.stderr)
        sys.exit(1)

    with open(src, "rb") as f:
        raw = f.read()
    if len(raw) < 4 or raw[:4] != b"\x7fELF":
        print(f"Error: {src} is not a valid ELF binary.", file=sys.stderr)
        sys.exit(1)

    if p.get("shell_icon"):
        png_path = shell_icon["png_path"] if shell_icon else ""
        if not png_path or not os.path.isfile(png_path):
            print(
                f"Error: rendered shell icon PNG {png_path!r} is missing; run 'make icons' first.",
                file=sys.stderr,
            )
            sys.exit(1)
        with open(png_path, "rb") as pf:
            png_bytes = pf.read()
        try:
            raw, info = patch_elf_icon_bytes(raw, png_bytes)
        except IconPatchError as exc:
            print(f"Error patching embedded icon in {p['name']}: {exc}", file=sys.stderr)
            sys.exit(1)
        print(
            f"Patched embedded icon in {p['name']} "
            f"(offset=0x{info['png_offset']:x}, {info['orig_size']} -> {info['new_size']} bytes)",
            file=sys.stderr,
        )

    co = zlib.compressobj(level=9, wbits=-15)
    comp = co.compress(raw) + co.flush()
    if len(comp) < len(raw):
        stored = comp
        compressed = 1
    else:
        stored = raw
        compressed = 0

    bin_name = f"payload_{idx}.bin"
    with open(os.path.join(work, bin_name), "wb") as f:
        f.write(stored)
    asset_files.append(bin_name)

    sym = f"wkal_payload_{idx}_data"
    lines.append(f'INCASSET({sym}, "{bin_name}");')
    entries.append(
        "  {\n"
        f"    .name = {c_string(p['name'])},\n"
        f"    .process_name = {c_string(p['process_name'])},\n"
        f"    .data = {sym},\n"
        f"    .stored_size = {len(stored)}u,\n"
        f"    .orig_size = {len(raw)}u,\n"
        f"    .compressed = {compressed},\n"
        f"    .deduplicate = {1 if p['deduplicate'] else 0},\n"
        f"    .retry_on_early_exit = {1 if p['retry_on_early_exit'] else 0},\n"
        f"    .verify_ms = {p['verify_ms']}u,\n"
        f"    .delay_after_ms = {p['delay_after_ms']}u,\n"
        f"    .required = {1 if p['required'] else 0},\n"
        "  },"
    )

lines += [
    "",
    f"#define WKAL_RUNNER_PAYLOAD_COUNT {len(payloads)}u",
    "",
    "static const wkal_payload_asset_t wkal_runner_payloads[WKAL_RUNNER_PAYLOAD_COUNT] = {",
    *entries,
    "};",
    "",
]

with open(os.path.join(work, "payload_table.h"), "w", encoding="utf-8") as f:
    f.write("\n".join(lines))

print(" ".join(asset_files))
PY
)"

make -C "$WORK" -j"$(nproc)" PAYLOAD_ASSETS="$PAYLOAD_ASSETS" launcher.elf
cp "$WORK/launcher.elf" "${OUT}.tmp"
mv -f "${OUT}.tmp" "$OUT"
echo "Built $OUT (profile: $PROFILE_ID, payloads: $PROFILE_PAYLOAD_COUNT, local_elfldr: ${PROFILE_LOCAL_ELFLDR:-0})"
