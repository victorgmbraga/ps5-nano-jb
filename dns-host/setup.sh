#!/usr/bin/env bash
# Configure CoreDNS (strict closed DNS), self-signed TLS cert for
# manuals.playstation.net, and start the PS5 Nano JB DNS/HTTPS host.
set -euo pipefail

cd "$(dirname "$0")"

SERVER_IP="${1:-${SERVER_IP:-}}"
if [ -z "$SERVER_IP" ]; then
    SERVER_IP="$(curl -fsS --max-time 5 https://api.ipify.org 2>/dev/null || true)"
fi
is_valid_ipv4() {
    local ip="$1"
    [[ "$ip" =~ ^([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$ ]] || return 1
    local o
    for o in "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}" "${BASH_REMATCH[3]}" "${BASH_REMATCH[4]}"; do
        [[ "$o" =~ ^0[0-9] ]] && return 1
        (( 10#$o >= 0 && 10#$o <= 255 )) || return 1
    done
    return 0
}

if ! is_valid_ipv4 "$SERVER_IP"; then
    echo "Usage: ./setup.sh <PUBLIC_IPV4>" >&2
    exit 1
fi

if [ ! -f site/index.html ] || [ ! -f site/run/index.html ] || ! ls site/run/shared/dns-*-launcher.elf >/dev/null 2>&1; then
    echo "Error: site/ is missing built PS5 Nano JB files. Run ./dns-host/build_site.sh first." >&2
    exit 1
fi

sed "s/__SERVER_IP__/${SERVER_IP}/g" Corefile.template > Corefile.tmp
mv Corefile.tmp Corefile
echo "Generated Corefile for ${SERVER_IP}"

cert_matches_server() {
    [ -f certs/manuals.crt ] && [ -f certs/manuals.key ] || return 1
    openssl x509 -in certs/manuals.crt -noout -checkend 604800 >/dev/null 2>&1 || return 1
    local san escaped_ip
    san="$(openssl x509 -in certs/manuals.crt -noout -ext subjectAltName 2>/dev/null || true)"
    grep -Eq "(^|[^A-Za-z0-9.-])DNS:manuals\.playstation\.net([^A-Za-z0-9.-]|$)" <<< "$san" || return 1
    escaped_ip="${SERVER_IP//./\\.}"
    grep -Eq "(^|[^0-9.])IP Address:${escaped_ip}([^0-9.]|$)" <<< "$san" || return 1
    local crt_pub key_pub
    crt_pub="$(openssl x509 -in certs/manuals.crt -noout -pubkey 2>/dev/null || true)"
    key_pub="$(openssl pkey -in certs/manuals.key -pubout 2>/dev/null || true)"
    [ -n "$crt_pub" ] && [ "$crt_pub" = "$key_pub" ]
}

mkdir -p certs
if ! cert_matches_server; then
    CERT_TMPDIR="$(mktemp -d)"
    chmod 700 "$CERT_TMPDIR"
    trap 'rm -rf "$CERT_TMPDIR"' EXIT
    touch "$CERT_TMPDIR/index"
    openssl rand -hex 16 > "$CERT_TMPDIR/serial"
    cat > "$CERT_TMPDIR/openssl.cnf" <<EOF
[req]
distinguished_name = dn
x509_extensions = ext
prompt = no
[dn]
CN = manuals.playstation.net
[ext]
subjectAltName = DNS:manuals.playstation.net, DNS:*.playstation.net, IP:${SERVER_IP}
basicConstraints = critical, CA:FALSE
[ca]
default_ca = local
[local]
database = ${CERT_TMPDIR}/index
serial = ${CERT_TMPDIR}/serial
new_certs_dir = ${CERT_TMPDIR}
default_md = sha256
policy = policy
x509_extensions = ext
[policy]
commonName = supplied
EOF
    (
        umask 077
        if ! openssl req -new -newkey rsa:2048 -nodes -sha256 \
            -keyout "$CERT_TMPDIR/manuals.key" -out "$CERT_TMPDIR/req.pem" \
            -config "$CERT_TMPDIR/openssl.cnf" >"$CERT_TMPDIR/openssl.log" 2>&1; then
            cat "$CERT_TMPDIR/openssl.log" >&2
            exit 1
        fi
    )
    STARTDATE="$(date -u -d 'yesterday' +%Y%m%d%H%M%SZ 2>/dev/null || date -u +%Y%m%d%H%M%SZ)"
    if ! openssl ca -selfsign -batch -notext \
        -config "$CERT_TMPDIR/openssl.cnf" \
        -keyfile "$CERT_TMPDIR/manuals.key" \
        -in "$CERT_TMPDIR/req.pem" \
        -out "$CERT_TMPDIR/manuals.crt" \
        -startdate "$STARTDATE" \
        -days 825 >"$CERT_TMPDIR/openssl.log" 2>&1; then
        cat "$CERT_TMPDIR/openssl.log" >&2
        exit 1
    fi
    chmod 600 "$CERT_TMPDIR/manuals.key"
    chmod 644 "$CERT_TMPDIR/manuals.crt"
    mv "$CERT_TMPDIR/manuals.key" certs/manuals.key
    mv "$CERT_TMPDIR/manuals.crt" certs/manuals.crt
    echo "Generated self-signed TLS cert for manuals.playstation.net (IP: ${SERVER_IP})"
fi

if command -v docker >/dev/null 2>&1; then
    docker compose up -d --force-recreate
    docker compose ps
elif command -v podman >/dev/null 2>&1; then
    podman compose up -d --force-recreate
    podman compose ps
else
    echo "Error: neither docker nor podman found in PATH." >&2
    exit 1
fi
