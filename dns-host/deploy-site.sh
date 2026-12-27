#!/usr/bin/env bash
# Forced-command receiver for automated PS5 Nano JB DNS static site deploys.
#
# Intended to be installed at /opt/ps5-nano-dns/deploy-site.sh (root:root 0755)
# and invoked via an OpenSSH authorized_keys entry with:
#   restrict,command="/opt/ps5-nano-dns/deploy-site.sh" ssh-ed25519 ...
#
# Reads a gzipped tar archive of dns-host/site/ from stdin, validates every
# entry and required file, and swaps the contents of /opt/ps5-nano-dns/site in
# place (preserving the directory inode bind-mounted into ps5-nano-nginx).
set -euo pipefail

BASE_DIR="${PS5_DNS_BASE_DIR:-/opt/ps5-nano-dns}"
SITE_DIR="${BASE_DIR}/site"
LOCK_FILE="${BASE_DIR}/.deploy.lock"
MAX_BYTES=$((32 * 1024 * 1024))

mkdir -p "$SITE_DIR"

exec 9>"$LOCK_FILE"
flock -x -w 30 9

TMP="$(mktemp -d "${BASE_DIR}/.deploy.XXXXXX")"
cleanup() {
    rm -rf "$TMP"
}
trap cleanup EXIT

ARCHIVE="$TMP/site.tar.gz"
STAGE="$TMP/stage"
BACKUP="$TMP/backup"
mkdir -p "$STAGE" "$BACKUP"

# Cap stdin at MAX_BYTES + 1 so oversized payloads fail instead of truncating.
head -c "$((MAX_BYTES + 1))" > "$ARCHIVE"
ARCHIVE_SIZE="$(wc -c < "$ARCHIVE" | tr -d '[:space:]')"
if [ "$ARCHIVE_SIZE" -eq 0 ]; then
    echo "Error: empty deployment archive on stdin." >&2
    exit 1
fi
if [ "$ARCHIVE_SIZE" -gt "$MAX_BYTES" ]; then
    echo "Error: deployment archive exceeds ${MAX_BYTES} byte limit." >&2
    exit 1
fi

# Reject symlinks, hardlinks, devices, FIFOs, absolute paths, and traversal
# BEFORE extraction so malicious tar members cannot write outside STAGE.
TAR_VERBOSE="$(tar -tvzf "$ARCHIVE")"
while IFS= read -r line; do
    [ -n "$line" ] || continue
    ftype="${line:0:1}"
    if [ "$ftype" != "-" ] && [ "$ftype" != "d" ]; then
        echo "Error: non-regular archive entry rejected: $line" >&2
        exit 1
    fi
done <<< "$TAR_VERBOSE"

TAR_NAMES="$(tar -tzf "$ARCHIVE")"
while IFS= read -r member; do
    [ -n "$member" ] || continue
    case "$member" in
        /*|..|../*|*/..|*/../*)
            echo "Error: unsafe archive path rejected: $member" >&2
            exit 1
            ;;
    esac
done <<< "$TAR_NAMES"

tar --no-same-owner --no-same-permissions -xzf "$ARCHIVE" -C "$STAGE"

# Allow only regular files and directories (no symlinks, FIFOs, or device nodes).
UNSAFE_ENTRY="$(find "$STAGE" ! -type f ! -type d -print -quit)"
if [ -n "$UNSAFE_ENTRY" ]; then
    echo "Error: non-regular entry rejected: $UNSAFE_ENTRY" >&2
    exit 1
fi

# Validate expected PS5 Nano JB DNS site layout.
if [ ! -s "$STAGE/index.html" ] || [ ! -s "$STAGE/run/index.html" ]; then
    echo "Error: missing required index.html or run/index.html." >&2
    exit 1
fi

LAUNCHER="$STAGE/run/shared/dns-nano-jb-launcher.elf"
if [ ! -s "$LAUNCHER" ]; then
    echo "Error: missing run/shared/dns-nano-jb-launcher.elf." >&2
    exit 1
fi

MAGIC="$(od -An -tx1 -N4 "$LAUNCHER" | tr -d ' \n')"
if [ "$MAGIC" != "7f454c46" ]; then
    echo "Error: dns-nano-jb-launcher.elf does not have a valid ELF header." >&2
    exit 1
fi

if ! find "$STAGE/run/shared" -maxdepth 1 -type f -name 'kexp-*.bin' -size +0c -print -quit | grep -q .; then
    echo "Error: missing non-empty run/shared/kexp-*.bin." >&2
    exit 1
fi

# Ensure nginx container can read everything, with no world-writable bits.
chmod -R u+rwX,go+rX,go-w "$STAGE"

# Swap contents inside SITE_DIR without replacing SITE_DIR itself (keeps the
# Docker bind-mount inode intact). Roll back from BACKUP if moving new files fails.
shopt -s dotglob nullglob
old_items=("$SITE_DIR"/*)
if [ "${#old_items[@]}" -gt 0 ]; then
    mv "${old_items[@]}" "$BACKUP"/
fi

new_items=("$STAGE"/*)
if ! mv "${new_items[@]}" "$SITE_DIR"/; then
    echo "Error: failed to move staged site into $SITE_DIR; rolling back." >&2
    rm -rf "$SITE_DIR"/*
    restore_items=("$BACKUP"/*)
    if [ "${#restore_items[@]}" -gt 0 ]; then
        mv "${restore_items[@]}" "$SITE_DIR"/ || true
    fi
    exit 1
fi

DEPLOYED_VER="$(grep -oE 'v[0-9]+([.-][A-Za-z0-9._-]+)?' "$SITE_DIR/index.html" | head -n 1 || true)"
LAUNCHER_SIZE="$(wc -c < "$SITE_DIR/run/shared/dns-nano-jb-launcher.elf" | tr -d '[:space:]')"
LAUNCHER_SHA="$(sha256sum "$SITE_DIR/run/shared/dns-nano-jb-launcher.elf" | awk '{print $1}')"
echo "Deployed PS5 Nano JB DNS site (${DEPLOYED_VER:-unknown}): launcher=${LAUNCHER_SIZE} bytes sha256=${LAUNCHER_SHA}"
