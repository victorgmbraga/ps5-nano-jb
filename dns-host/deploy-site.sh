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
MAX_BYTES=$((32 * 1024 * 1024))
MAX_UNCOMPRESSED_BYTES=$((64 * 1024 * 1024))
MAX_ENTRIES=256

mkdir -p "$SITE_DIR"
chmod u+rwx,go+rx,go-w "$SITE_DIR" 2>/dev/null || true

WORK_DIR="${PS5_DNS_WORK_DIR:-}"
if [ -z "$WORK_DIR" ]; then
    if [ -d "${BASE_DIR}/deploy-work" ] && [ -w "${BASE_DIR}/deploy-work" ]; then
        WORK_DIR="${BASE_DIR}/deploy-work"
    elif [ -w "$BASE_DIR" ]; then
        WORK_DIR="$BASE_DIR"
    else
        echo "Error: neither ${BASE_DIR}/deploy-work nor ${BASE_DIR} is writable by $(id -un)." >&2
        exit 1
    fi
fi
mkdir -p "$WORK_DIR"
LOCK_FILE="${WORK_DIR}/.deploy.lock"

exec 9>"$LOCK_FILE"
flock -x -w 30 9

TMP="$(mktemp -d "${WORK_DIR}/.deploy.XXXXXX")"
cleanup() {
    rm -rf "$TMP"
}
trap cleanup EXIT

ARCHIVE="$TMP/site.tar.gz"
TAR_FILE="$TMP/site.tar"
STAGE="$TMP/stage"
BACKUP="$TMP/backup"
mkdir -p "$STAGE" "$BACKUP"

# Cap compressed stdin at MAX_BYTES + 1 so oversized payloads fail instead of truncating.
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

# Decompress once with a strict uncompressed cap to defeat gzip bombs.
# Handle SIGPIPE (141) cleanly when head -c stops reading an oversized stream.
gzip_rc=0
head_rc=0
set +e
gzip -dc "$ARCHIVE" | head -c "$((MAX_UNCOMPRESSED_BYTES + 1))" > "$TAR_FILE"
pipe_rc=("${PIPESTATUS[@]}")
set -e
gzip_rc="${pipe_rc[0]:-1}"
head_rc="${pipe_rc[1]:-1}"
if [ "$head_rc" -ne 0 ]; then
    echo "Error: failed reading decompressed deployment archive." >&2
    exit 1
fi
TAR_SIZE="$(wc -c < "$TAR_FILE" | tr -d '[:space:]')"
if [ "$TAR_SIZE" -gt "$MAX_UNCOMPRESSED_BYTES" ]; then
    echo "Error: decompressed archive exceeds ${MAX_UNCOMPRESSED_BYTES} byte limit." >&2
    exit 1
fi
if [ "$gzip_rc" -ne 0 ]; then
    echo "Error: deployment archive failed gzip decompression (exit ${gzip_rc})." >&2
    exit 1
fi
if [ "$TAR_SIZE" -eq 0 ]; then
    echo "Error: empty decompressed tar archive." >&2
    exit 1
fi

# Reject symlinks, hardlinks, sparse entries, devices, FIFOs, absolute paths,
# traversal, and excessive entry counts BEFORE extraction.
TAR_VERBOSE="$(tar -tvf "$TAR_FILE")"
entry_count=0
while IFS= read -r line; do
    [ -n "$line" ] || continue
    entry_count=$((entry_count + 1))
    if [ "$entry_count" -gt "$MAX_ENTRIES" ]; then
        echo "Error: archive exceeds ${MAX_ENTRIES} entry limit." >&2
        exit 1
    fi
    ftype="${line:0:1}"
    if [ "$ftype" != "-" ] && [ "$ftype" != "d" ]; then
        echo "Error: non-regular archive entry rejected: $line" >&2
        exit 1
    fi
done <<< "$TAR_VERBOSE"

if [ "$entry_count" -eq 0 ]; then
    echo "Error: deployment archive contains no entries." >&2
    exit 1
fi

TAR_NAMES="$(tar -tf "$TAR_FILE")"
while IFS= read -r member; do
    [ -n "$member" ] || continue
    case "$member" in
        /*|..|../*|*/..|*/../*)
            echo "Error: unsafe archive path rejected: $member" >&2
            exit 1
            ;;
    esac
done <<< "$TAR_NAMES"

tar --no-same-owner --no-same-permissions -xf "$TAR_FILE" -C "$STAGE"

# Allow only regular files and directories (no symlinks, FIFOs, or device nodes).
UNSAFE_ENTRY="$(find "$STAGE" ! -type f ! -type d -print -quit)"
if [ -n "$UNSAFE_ENTRY" ]; then
    echo "Error: non-regular entry rejected: $UNSAFE_ENTRY" >&2
    exit 1
fi

# Validate expected PS5 Nano JB DNS site layout (require regular non-empty files).
if [ ! -f "$STAGE/index.html" ] || [ ! -s "$STAGE/index.html" ] ||
   [ ! -f "$STAGE/run/index.html" ] || [ ! -s "$STAGE/run/index.html" ]; then
    echo "Error: missing required regular index.html or run/index.html." >&2
    exit 1
fi

LAUNCHER="$STAGE/run/shared/dns-nano-jb-launcher.elf"
if [ ! -f "$LAUNCHER" ] || [ ! -s "$LAUNCHER" ]; then
    echo "Error: missing regular run/shared/dns-nano-jb-launcher.elf." >&2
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
# Docker bind-mount inode intact). Roll back from BACKUP if either move fails.
shopt -s dotglob nullglob
restore_from_backup() {
    local restore_items=("$BACKUP"/*)
    if [ "${#restore_items[@]}" -gt 0 ]; then
        if ! mv -- "${restore_items[@]}" "$SITE_DIR"/; then
            local saved="${WORK_DIR}/backup-failed-$$"
            mv -- "$BACKUP" "$saved" 2>/dev/null || true
            echo "Error: rollback into $SITE_DIR failed; previous site preserved at $saved" >&2
        fi
    fi
}

old_items=("$SITE_DIR"/*)
if [ "${#old_items[@]}" -gt 0 ]; then
    if ! mv -- "${old_items[@]}" "$BACKUP"/; then
        echo "Error: failed to back up existing site from $SITE_DIR; restoring." >&2
        restore_from_backup
        exit 1
    fi
fi

new_items=("$STAGE"/*)
if ! mv -- "${new_items[@]}" "$SITE_DIR"/; then
    echo "Error: failed to move staged site into $SITE_DIR; rolling back." >&2
    rm -rf -- "$SITE_DIR"/*
    restore_from_backup
    exit 1
fi

DEPLOYED_VER="$(grep -oE '&middot; v[0-9]+([.-][A-Za-z0-9._-]+)?' "$SITE_DIR/index.html" | head -n 1 | sed 's/^&middot; //' || true)"
if [ -z "$DEPLOYED_VER" ]; then
    DEPLOYED_VER="$(grep -oE 'v[0-9]+([.-][A-Za-z0-9._-]+)?' "$SITE_DIR/index.html" | head -n 1 || true)"
fi
LAUNCHER_SIZE="$(wc -c < "$SITE_DIR/run/shared/dns-nano-jb-launcher.elf" | tr -d '[:space:]')"
LAUNCHER_SHA="$(sha256sum "$SITE_DIR/run/shared/dns-nano-jb-launcher.elf" | awk '{print $1}')"
echo "Deployed PS5 Nano JB DNS site (${DEPLOYED_VER:-unknown}): launcher=${LAUNCHER_SIZE} bytes sha256=${LAUNCHER_SHA}"
