#!/usr/bin/env bash
# Build the static PS5 User's Guide site (dns-host/site/) serving a single
# PS5 Nano JB variant directly at the web root (default: kstuff-shadowmount-nanodns).
#
# Usage:
#   ./dns-host/build_site.sh                                # latest release, full combo
#   ./dns-host/build_site.sh --tag v2                       # specific release tag
#   ./dns-host/build_site.sh --variant kstuff-ng --tag v2   # alternate variant
#   ./dns-host/build_site.sh --elf-dir /dir                 # local pre-built ELF
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DNS_DIR="$ROOT/dns-host"
SITE_DIR="$DNS_DIR/site"
IMAGE_NAME="${PS5_SDK_IMAGE:-ps5-nano-jb-sdk}"
REPO="${GITHUB_REPOSITORY:-victorgmbraga/ps5-nano-jb}"

TAG=""
ELF_DIR=""
VARIANT="kstuff-shadowmount-nanodns"
while [ "$#" -gt 0 ]; do
    case "$1" in
        --tag) TAG="$2"; shift 2 ;;
        --elf-dir) ELF_DIR="$2"; shift 2 ;;
        --variant) VARIANT="$2"; shift 2 ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

if [ -z "$(docker images -q "$IMAGE_NAME")" ]; then
    docker build -t "$IMAGE_NAME" -f "$ROOT/third_party/ps5-webkit-remote-loader/Dockerfile.sdk" "$ROOT/third_party/ps5-webkit-remote-loader"
fi

WORK="$(mktemp -d "$ROOT/build/dns-work.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

if [ -z "$ELF_DIR" ]; then
    ELF_DIR="$WORK/release-elfs"
    mkdir -p "$ELF_DIR"
    if [ -z "$TAG" ]; then
        TAG="$(gh release view --repo "$REPO" --json tagName --jq .tagName)"
    fi
    echo "Downloading PS5 Nano JB ${VARIANT} (${TAG}) from ${REPO}..."
    gh release download "$TAG" --repo "$REPO" --dir "$ELF_DIR" \
        -p "nano-jb-${VARIANT}_*.elf"
fi

elf_file="$(ls "$ELF_DIR/nano-jb-${VARIANT}_v"*.elf 2>/dev/null | head -n 1 || true)"
if [ -z "$elf_file" ] || [ ! -s "$elf_file" ]; then
    echo "Error: missing installer ELF for variant '$VARIANT' in $ELF_DIR" >&2
    exit 1
fi

if [ -z "$TAG" ]; then
    TAG="v$(basename "$elf_file" | sed -E "s/^nano-jb-${VARIANT}_v(.+)\.elf$/\1/")"
fi
VERSION="${TAG#v}"

elf_rel="${elf_file#"$ROOT/"}"
if [ "$elf_rel" = "$elf_file" ]; then
    cp "$elf_file" "$WORK/nano-jb-${VARIANT}.elf"
    elf_rel="${WORK#"$ROOT/"}/nano-jb-${VARIANT}.elf"
fi

USER_ARGS=()
if ! docker --version 2>/dev/null | grep -qi podman; then
    USER_ARGS=(-u "$(id -u):$(id -g)")
fi

rm -rf "$SITE_DIR"
mkdir -p "$SITE_DIR"

profile_id="dns-${VARIANT}"
tmp_prof="$WORK/${profile_id}.json"
cat > "$tmp_prof" <<EOF
{
  "id": "${profile_id}",
  "app_name": "PS5 Nano JB (${VARIANT})",
  "title_id": "WKKS00001",
  "port": 18182,
  "thread_name": "wkks.elf",
  "elf_prefix": "dns-${VARIANT}",
  "icon": "assets/kstuff-ng-icon.svg",
  "hide_after_launch": false,
  "payload": {
    "name": "PS5 Nano JB ${VARIANT}",
    "process_name": "wkks.elf",
    "path": "${elf_rel}",
    "deduplicate": false,
    "retry_on_early_exit": false
  }
}
EOF

prof_rel="${tmp_prof#"$ROOT/"}"
echo "=== Staging direct DNS installer page for ${VARIANT} (${TAG}) ==="
docker run --rm "${USER_ARGS[@]}" \
    -e "PROFILE=${prof_rel}" \
    -e "BUILD_VERSION=${VERSION}" \
    -v "$ROOT":/src -w /src "$IMAGE_NAME" \
    bash -c "set -euo pipefail
        ./tools/download_deps.sh
        ./tools/build_launcher.sh
        python3 tools/build_modular_page.py \
            --output-dir 'dns-host/site' \
            --loader-dir third_party/ps5-webkit-remote-loader \
            --version '${VERSION}' \
            --elfldr-name '${profile_id}-launcher.elf' \
            --elfldr-bin 'build/deps/${profile_id}/${profile_id}-launcher.elf'
        rm -rf 'build/deps/${profile_id}' 'build/launcher/${profile_id}'
    "

rm -f "$ROOT/include/wkali_profile.h"

echo "Built direct PS5 Nano JB DNS site (${VARIANT} ${TAG}) into $SITE_DIR:"
du -sh "$SITE_DIR"
