#!/usr/bin/env bash
# Build the versioned installer ELF for PS5 Nano JB (default: nano-jb).
set -euo pipefail
cd "$(dirname "$0")"
if [ "$#" -ne 0 ]; then
    echo "Usage: PROFILE=nano-jb BUILD_TYPE=stable|dev|pre-release CUSTOM_VERSION=<suffix> ./build_release.sh" >&2
    exit 1
fi
PROFILE="${PROFILE:-nano-jb}"
export PROFILE
ELF_PREFIX="$(python3 tools/profile_config.py --get elf_prefix)"
BUILD_VERSION="$(python3 tools/gen_version.py --print)"
if [ -z "$BUILD_VERSION" ] || [ -z "$ELF_PREFIX" ]; then
    echo "Error: Could not compute version or profile metadata" >&2
    exit 1
fi
export BUILD_VERSION
OUTPUT_ELF="${ELF_PREFIX}_v${BUILD_VERSION}.elf"
IMAGE_NAME="ps5-nano-jb-sdk"

CONTAINER_RT="${DOCKER:-}"
if [ -z "$CONTAINER_RT" ]; then
    if command -v docker >/dev/null 2>&1; then
        CONTAINER_RT="docker"
    elif command -v podman >/dev/null 2>&1; then
        CONTAINER_RT="podman"
    else
        echo "Error: neither docker nor podman was found in PATH." >&2
        exit 1
    fi
fi

if [ -z "$("$CONTAINER_RT" images -q "$IMAGE_NAME")" ]; then
    "$CONTAINER_RT" build -t "$IMAGE_NAME" -f third_party/ps5-webkit-remote-loader/Dockerfile.sdk third_party/ps5-webkit-remote-loader
fi

ENV_ARGS=(
    -e PROFILE
    -e BUILD_VERSION
    -e "BUILD_TYPE=${BUILD_TYPE:-dev}"
    -e "CUSTOM_VERSION=${CUSTOM_VERSION:-}"
)
for var in GITHUB_TOKEN GH_TOKEN APP_NAME TITLE_ID WKALI_PORT THREAD_NAME ELF_PREFIX ICON_PATH \
           DISPLAY_LOCATION SORT_PRIORITY HIDE_AFTER_LAUNCH CONFIGURE_LOCAL_DNS \
           LOCAL_ELFLDR COMPANION_INSTALLER COMPANION_BIN \
           PAYLOAD_NAME PAYLOAD_PROCESS_NAME PAYLOAD_REPO PAYLOAD_TAG PAYLOAD_ASSET \
           PAYLOAD_SHA256 PAYLOAD_BIN PAYLOAD_DEDUP KSTUFF_TAG KSTUFF_SHA256; do
    if [ "${!var+x}" = "x" ]; then
        ENV_ARGS+=(-e "$var")
    fi
done

USER_ARGS=()
# Rootless Podman maps container root (0:0) to the invoking host user; passing
# -u uid:gid breaks write permissions on the bind-mounted /src volume.
if ! "$CONTAINER_RT" --version 2>/dev/null | grep -qi podman; then
    USER_ARGS=(-u "$(id -u):$(id -g)")
fi

"$CONTAINER_RT" run --rm "${USER_ARGS[@]}" \
    "${ENV_ARGS[@]}" \
    -v "$(pwd)":/src -w /src "$IMAGE_NAME" bash -c "make clean && make all"

# Remove previous versioned outputs for this profile only after the new build succeeds.
rm -f "${ELF_PREFIX}_v"*.elf
mv installer.elf "$OUTPUT_ELF"
echo "Built $OUTPUT_ELF (profile: $PROFILE)."
