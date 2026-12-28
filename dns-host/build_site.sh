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

if [ -n "$TAG" ] && [[ ! "$TAG" =~ ^v[0-9]+([.-][A-Za-z0-9._-]+)?$ ]]; then
    echo "Error: invalid release tag: '$TAG'" >&2
    exit 1
fi

CONTAINER_CMD="${CONTAINER_CMD:-}"
if [ -z "$CONTAINER_CMD" ]; then
    if command -v docker >/dev/null 2>&1; then
        CONTAINER_CMD="docker"
    elif command -v podman >/dev/null 2>&1; then
        CONTAINER_CMD="podman"
    else
        echo "Error: neither docker nor podman found in PATH." >&2
        exit 1
    fi
fi

if [ -z "$("$CONTAINER_CMD" images -q "$IMAGE_NAME")" ]; then
    "$CONTAINER_CMD" build -t "$IMAGE_NAME" -f "$ROOT/third_party/ps5-webkit-remote-loader/Dockerfile.sdk" "$ROOT/third_party/ps5-webkit-remote-loader"
fi

RESOLVED_PROFILE_ID="$(PROFILE="$PROFILE_NAME" python3 "$ROOT/tools/profile_config.py" --get id)"
ELF_PREFIX="$(PROFILE="$PROFILE_NAME" python3 "$ROOT/tools/profile_config.py" --get elf_prefix)"
profile_id="dns-${RESOLVED_PROFILE_ID}"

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
    rm -rf "$ROOT/build/deps/${profile_id}" "$ROOT/build/launcher/${profile_id}"
    rm -rf "$WORK"
}
trap cleanup EXIT

DOWNLOADED_FROM_RELEASE=0
if [ -z "$ELF_DIR" ]; then
    DOWNLOADED_FROM_RELEASE=1
    ELF_DIR="$WORK/release-elfs"
    mkdir -p "$ELF_DIR"
    if [ -z "$TAG" ]; then
        TAG="$(gh release view --repo "$REPO" --json tagName --jq .tagName)"
        if [[ ! "$TAG" =~ ^v[0-9]+([.-][A-Za-z0-9._-]+)?$ ]]; then
            echo "Error: unexpected tag from GitHub release: '$TAG'" >&2
            exit 1
        fi
    fi
    echo "Downloading PS5 Nano JB (${PROFILE_NAME} ${TAG}) from ${REPO}..."
    gh release download "$TAG" --repo "$REPO" --dir "$ELF_DIR" \
        -p "${ELF_PREFIX}_v*.elf" -p "manifest.json"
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

# Verify ELF magic and (when manifest.json is available) verify SHA-256 against it.
python3 - "$elf_file" "$ELF_DIR/manifest.json" "$RESOLVED_PROFILE_ID" "$DOWNLOADED_FROM_RELEASE" <<'PY'
import hashlib, json, os, sys

elf_path, manifest_path, prof_id, downloaded = sys.argv[1:5]
with open(elf_path, "rb") as f:
    data = f.read()
if len(data) < 64 or data[:4] != b"\x7fELF":
    raise SystemExit(f"Error: {elf_path} is not a valid ELF binary")

if os.path.isfile(manifest_path):
    with open(manifest_path, encoding="utf-8") as f:
        manifest = json.load(f)
    elf_name = os.path.basename(elf_path)
    entries = manifest.get("profiles") or []
    match = next(
        (e for e in entries if e.get("id") == prof_id or e.get("elf") == elf_name),
        None,
    )
    if not match or not match.get("sha256"):
        raise SystemExit(
            f"Error: {manifest_path} does not contain a sha256 entry for {prof_id} ({elf_name})"
        )
    expected = str(match["sha256"]).lower()
    actual = hashlib.sha256(data).hexdigest().lower()
    if actual != expected:
        raise SystemExit(
            f"Error: SHA-256 mismatch for {elf_name}: expected {expected}, got {actual}"
        )
    print(f"Verified {elf_name} SHA-256 against manifest.json ({actual[:16]}...)")
elif downloaded == "1":
    print(f"Warning: manifest.json not present in release; verified ELF magic for {os.path.basename(elf_path)}")
PY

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
if ! "$CONTAINER_CMD" --version 2>/dev/null | grep -qi podman; then
    USER_ARGS=(-u "$(id -u):$(id -g)")
fi

STAGE_SITE="$WORK/site"
STAGE_RUN="$STAGE_SITE/run"
mkdir -p "$STAGE_RUN"
stage_run_rel="${STAGE_RUN#"$ROOT/"}"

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
echo "=== Staging DNS installer page for ${RESOLVED_PROFILE_ID} (${TAG}) ==="
"$CONTAINER_CMD" run --rm "${USER_ARGS[@]}" \
    -e "PROFILE=${prof_rel}" \
    -e "BUILD_VERSION=${VERSION}" \
    -e "DNS_PROFILE_ID=${profile_id}" \
    -e "DNS_STAGE_RUN=${stage_run_rel}" \
    -v "$ROOT":/src -w /src "$IMAGE_NAME" \
    bash -c 'set -euo pipefail
        ./tools/download_deps.sh
        ./tools/build_launcher.sh
        python3 tools/build_modular_page.py \
            --output-dir "$DNS_STAGE_RUN" \
            --loader-dir third_party/ps5-webkit-remote-loader \
            --version "$BUILD_VERSION" \
            --elfldr-name "${DNS_PROFILE_ID}-launcher.elf" \
            --elfldr-bin "build/deps/${DNS_PROFILE_ID}/${DNS_PROFILE_ID}-launcher.elf"
        rm -rf "build/deps/${DNS_PROFILE_ID}" "build/launcher/${DNS_PROFILE_ID}"
    '

# Render lightweight 5-second cancelable countdown page into staged site/index.html
python3 - "$ROOT" "$DNS_DIR/countdown.html" "$STAGE_SITE/index.html" "$PROFILE_NAME" "$TAG" <<'PY'
import html as html_lib
import os, re, sys

root, tmpl_path, out_path, profile_name, tag = sys.argv[1:6]
sys.path.insert(0, os.path.join(root, "tools"))
from profile_config import load_profile

prof = load_profile(profile_name)
names = [item["name"] for item in prof.get("payloads") or []]
if prof.get("local_elfldr"):
    names.append("elfldr 127.0.0.1:9021")
comp = prof.get("companion_installer")
if comp and comp.get("name"):
    names.append(comp["name"])
summary = " + ".join(names) if names else prof["app_name"]

with open(tmpl_path, encoding="utf-8") as f:
    html = f.read()
html = html.replace("[[VARIANT_SUMMARY]]", html_lib.escape(summary, quote=True))
html = html.replace("[[VERSION]]", html_lib.escape(tag, quote=True))
unresolved = re.findall(r"\[\[[A-Z0-9_]+\]\]", html)
if unresolved:
    raise SystemExit(f"Error: unresolved placeholders in countdown HTML: {unresolved}")
with open(out_path, "w", encoding="utf-8") as f:
    f.write(html)
print(f"Rendered lightweight countdown {out_path} ({len(html)} bytes)")
PY

# Ensure staged files and directories are world-readable regardless of host
# umask so the non-root nginx worker (uid 101) can serve them cleanly.
chmod -R u+rwX,go+rX,go-w "$STAGE_SITE"

# Swap contents inside SITE_DIR in place only after staging succeeds completely,
# keeping SITE_DIR's inode intact if nginx already bind-mounts it.
mkdir -p "$SITE_DIR"
chmod 0755 "$SITE_DIR"
SITE_BACKUP="$WORK/site-backup"
mkdir -p "$SITE_BACKUP"
shopt -s dotglob nullglob
old_items=("$SITE_DIR"/*)
if [ "${#old_items[@]}" -gt 0 ]; then
    if ! mv -- "${old_items[@]}" "$SITE_BACKUP"/; then
        restore_items=("$SITE_BACKUP"/*)
        if [ "${#restore_items[@]}" -gt 0 ]; then
            mv -- "${restore_items[@]}" "$SITE_DIR"/ || true
        fi
        echo "Error: failed to back up existing site from $SITE_DIR" >&2
        exit 1
    fi
fi
new_items=("$STAGE_SITE"/*)
if ! mv -- "${new_items[@]}" "$SITE_DIR"/; then
    rm -rf -- "$SITE_DIR"/*
    restore_items=("$SITE_BACKUP"/*)
    if [ "${#restore_items[@]}" -gt 0 ]; then
        mv -- "${restore_items[@]}" "$SITE_DIR"/ || true
    fi
    echo "Error: failed to move staged site into $SITE_DIR" >&2
    exit 1
fi
shopt -u dotglob nullglob

echo "Built PS5 Nano JB DNS site (${RESOLVED_PROFILE_ID} ${TAG}) into $SITE_DIR:"
du -sh "$SITE_DIR" "$RUN_DIR"
