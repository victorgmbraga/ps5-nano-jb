#!/usr/bin/env bash
# Build the static PS5 User's Guide site (dns-host/site/) with a lightweight
# 5-second cancelable countdown at /index.html that redirects to /run/index.html
# for a clean WebKit execution context (unified Nano JB + automatic Nano Store).
#
# Usage:
#   ./dns-host/build_site.sh                # latest release (nano-jb)
#   ./dns-host/build_site.sh --tag v8       # specific release tag
#   ./dns-host/build_site.sh --elf-dir /dir # local pre-built ELF
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DNS_DIR="$ROOT/dns-host"
SITE_DIR="$DNS_DIR/site"
RUN_DIR="$SITE_DIR/run"
IMAGE_NAME="${PS5_SDK_IMAGE:-ps5-nano-jb-sdk}"
REPO="${GITHUB_REPOSITORY:-victorgmbraga/ps5-nano-jb}"

TAG=""
ELF_DIR=""
PROFILE_NAME="nano-jb"
while [ "$#" -gt 0 ]; do
    case "$1" in
        --tag|--elf-dir|--profile)
            if [ "$#" -lt 2 ] || [ -z "$2" ]; then
                echo "Error: $1 requires a non-empty value" >&2
                exit 1
            fi
            case "$1" in
                --tag) TAG="$2" ;;
                --elf-dir) ELF_DIR="$2" ;;
                --profile) PROFILE_NAME="$2" ;;
            esac
            shift 2
            ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

if [ -z "$(docker images -q "$IMAGE_NAME")" ]; then
    docker build -t "$IMAGE_NAME" -f "$ROOT/third_party/ps5-webkit-remote-loader/Dockerfile.sdk" "$ROOT/third_party/ps5-webkit-remote-loader"
fi

mkdir -p "$ROOT/build"
WORK="$(mktemp -d "$ROOT/build/dns-work.XXXXXX")"
PROFILE_HDR="$ROOT/include/wkali_profile.h"
HAD_PROFILE_HDR=0
if [ -f "$PROFILE_HDR" ]; then
    cp "$PROFILE_HDR" "$WORK/orig_wkali_profile.h"
    HAD_PROFILE_HDR=1
fi
cleanup() {
    if [ "$HAD_PROFILE_HDR" -eq 1 ] && [ -f "$WORK/orig_wkali_profile.h" ]; then
        cp "$WORK/orig_wkali_profile.h" "$PROFILE_HDR"
    else
        rm -f "$PROFILE_HDR"
    fi
    rm -rf "$WORK"
}
trap cleanup EXIT

ELF_PREFIX="$(PROFILE="$PROFILE_NAME" python3 "$ROOT/tools/profile_config.py" --get elf_prefix)"

if [ -z "$ELF_DIR" ]; then
    ELF_DIR="$WORK/release-elfs"
    mkdir -p "$ELF_DIR"
    if [ -z "$TAG" ]; then
        TAG="$(gh release view --repo "$REPO" --json tagName --jq .tagName)"
    fi
    echo "Downloading PS5 Nano JB (${PROFILE_NAME} ${TAG}) from ${REPO}..."
    gh release download "$TAG" --repo "$REPO" --dir "$ELF_DIR" \
        -p "${ELF_PREFIX}_v*.elf"
fi

elf_file=""
if [ -n "$TAG" ]; then
    candidate="$ELF_DIR/${ELF_PREFIX}_v${TAG#v}.elf"
    if [ -s "$candidate" ]; then
        elf_file="$candidate"
    fi
fi
if [ -z "$elf_file" ]; then
    elf_file="$(ls -1 "$ELF_DIR/${ELF_PREFIX}_v"*.elf 2>/dev/null | sort -V | tail -n 1 || true)"
fi
if [ -z "$elf_file" ] || [ ! -s "$elf_file" ]; then
    echo "Error: missing installer ELF matching '${ELF_PREFIX}_v*.elf' in $ELF_DIR" >&2
    exit 1
fi

if [ -z "$TAG" ]; then
    TAG="v$(basename "$elf_file" | sed -E "s/^${ELF_PREFIX}_v(.+)\.elf$/\1/")"
fi
VERSION="${TAG#v}"

elf_rel="${elf_file#"$ROOT/"}"
if [ "$elf_rel" = "$elf_file" ]; then
    cp "$elf_file" "$WORK/${ELF_PREFIX}.elf"
    elf_rel="${WORK#"$ROOT/"}/${ELF_PREFIX}.elf"
fi

USER_ARGS=()
if ! docker --version 2>/dev/null | grep -qi podman; then
    USER_ARGS=(-u "$(id -u):$(id -g)")
fi

rm -rf "$SITE_DIR"
mkdir -p "$RUN_DIR"

profile_id="dns-${PROFILE_NAME}"
tmp_prof="$WORK/${profile_id}.json"
python3 - "$ROOT" "$tmp_prof" "$PROFILE_NAME" "$profile_id" "$elf_rel" <<'PY'
import json, os, sys

root, out_path, profile_name, profile_id, elf_rel = sys.argv[1:6]
sys.path.insert(0, os.path.join(root, "tools"))
from profile_config import load_profile

base = load_profile(profile_name)
prof = {
    "id": profile_id,
    "app_name": base["app_name"],
    "title_id": base["title_id"],
    "port": base["port"],
    "thread_name": base["thread_name"],
    "elf_prefix": profile_id,
    "icon": os.path.relpath(base["icon_path"], root),
    "hide_after_launch": False,
    "local_elfldr": False,
    "payload": {
        "name": base["app_name"],
        "process_name": base["thread_name"],
        "path": elf_rel,
        "deduplicate": False,
        "retry_on_early_exit": False,
    },
}
with open(out_path, "w", encoding="utf-8") as f:
    json.dump(prof, f, indent=2)
    f.write("\n")
PY

prof_rel="${tmp_prof#"$ROOT/"}"
echo "=== Staging DNS installer page for ${PROFILE_NAME} (${TAG}) ==="
docker run --rm "${USER_ARGS[@]}" \
    -e "PROFILE=${prof_rel}" \
    -e "BUILD_VERSION=${VERSION}" \
    -e "DNS_PROFILE_ID=${profile_id}" \
    -v "$ROOT":/src -w /src "$IMAGE_NAME" \
    bash -c 'set -euo pipefail
        ./tools/download_deps.sh
        ./tools/build_launcher.sh
        python3 tools/build_modular_page.py \
            --output-dir "dns-host/site/run" \
            --loader-dir third_party/ps5-webkit-remote-loader \
            --version "$BUILD_VERSION" \
            --elfldr-name "${DNS_PROFILE_ID}-launcher.elf" \
            --elfldr-bin "build/deps/${DNS_PROFILE_ID}/${DNS_PROFILE_ID}-launcher.elf"
        rm -rf "build/deps/${DNS_PROFILE_ID}" "build/launcher/${DNS_PROFILE_ID}"
    '

# Render lightweight 5-second cancelable countdown page at site/index.html
python3 - "$ROOT" "$DNS_DIR/countdown.html" "$SITE_DIR/index.html" "$PROFILE_NAME" "$TAG" <<'PY'
import html as html_lib
import json, os, sys

root, tmpl_path, out_path, profile_name, tag = sys.argv[1:6]
prof_path = os.path.join(root, "profiles", f"{profile_name}.json")
if os.path.isfile(prof_path):
    prof = json.load(open(prof_path, encoding="utf-8"))
    items = prof.get("payloads") or ([prof["payload"]] if "payload" in prof else [])
    names = [item["name"] for item in items]
    if prof.get("local_elfldr"):
        names.append("elfldr 127.0.0.1:9021")
    comp = prof.get("companion_installer")
    if comp and comp.get("name"):
        names.append(comp["name"])
    summary = " + ".join(names)
else:
    summary = profile_name

html = open(tmpl_path, encoding="utf-8").read()
html = html.replace("[[VARIANT_SUMMARY]]", html_lib.escape(summary, quote=True))
html = html.replace("[[VERSION]]", html_lib.escape(tag, quote=True))
with open(out_path, "w", encoding="utf-8") as f:
    f.write(html)
print(f"Rendered lightweight countdown {out_path} ({len(html)} bytes)")
PY

echo "Built PS5 Nano JB DNS site (${PROFILE_NAME} ${TAG}) into $SITE_DIR:"
du -sh "$SITE_DIR" "$RUN_DIR"
