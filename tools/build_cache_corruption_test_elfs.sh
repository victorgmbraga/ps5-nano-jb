#!/usr/bin/env bash
# Build test ELFs that simulate a corrupted WebKit AppCache.
#
# Produces:
#   installer-simulate-once.elf   - cache download fails until the one-shot
#                                   silent self-heal clears the origin cache,
#                                   then the ?retry=1 attempt succeeds
#   installer-simulate-always.elf - cache download always fails, verifying the
#                                   non-looping terminal failure path on retry=1
#
# The build ends with a normal (SIMULATE=0) installer.elf restored.
#
# Usage from the repo root:
#   bash tools/build_cache_corruption_test_elfs.sh
# or inside the SDK container:
#   docker run --rm -v "$(pwd)":/src -w /src ps5-nano-jb-sdk \
#       bash tools/build_cache_corruption_test_elfs.sh

set -euo pipefail
cd "$(dirname "$0")/.."

build() {
    local mode="$1"
    if [ -x /opt/ps5-payload-sdk/bin/prospero-clang ]; then
        make clean all "SIMULATE=$mode"
    else
        echo "  (no local SDK - building via Docker/Podman ps5-nano-jb-sdk)"
        local rt="${DOCKER:-$(command -v docker || command -v podman || true)}"
        if [ -z "$rt" ]; then
            echo "Error: neither docker nor podman was found in PATH." >&2
            exit 1
        fi
        local user_args=()
        if ! "$rt" --version 2>/dev/null | grep -qi podman; then
            user_args=(-u "$(id -u):$(id -g)")
        fi
        "$rt" run --rm "${user_args[@]}" -v "$(pwd)":/src -w /src ps5-nano-jb-sdk \
            make clean all "SIMULATE=$mode"
    fi
}

echo "=== [1/3] SIMULATE=1 (fail until clear, then heal) ==="
build 1
cp installer.elf installer-simulate-once.elf

echo "=== [2/3] SIMULATE=2 (always fail) ==="
build 2
cp installer.elf installer-simulate-always.elf

echo "=== [3/3] Restoring normal SIMULATE=0 build ==="
build 0

echo ""
echo "Done. Test payloads (send to PS5 via your payload loader):"
ls -la installer.elf installer-simulate-once.elf installer-simulate-always.elf
