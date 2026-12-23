#!/usr/bin/env bash
# Configure CoreDNS (strict closed DNS), self-signed TLS cert for
# manuals.playstation.net, and start the PS5 Nano JB DNS/HTTPS host.
set -euo pipefail

cd "$(dirname "$0")"

SERVER_IP="${1:-${SERVER_IP:-}}"
if [ -z "$SERVER_IP" ]; then
    SERVER_IP="$(curl -fsS --max-time 5 https://api.ipify.org 2>/dev/null || true)"
fi
if ! [[ "$SERVER_IP" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "Usage: ./setup.sh <PUBLIC_IPV4>" >&2
    exit 1
fi

if [ ! -f site/index.html ] || [ ! -f site/run/index.html ] || ! ls site/run/shared/dns-*-launcher.elf >/dev/null 2>&1; then
    echo "Error: site/ is missing built PS5 Nano JB files. Run ./dns-host/build_site.sh first." >&2
    exit 1
fi

sed "s/__SERVER_IP__/${SERVER_IP}/g" Corefile.template > Corefile
echo "Generated Corefile for ${SERVER_IP}"

mkdir -p certs
if [ ! -f certs/manuals.crt ] || [ ! -f certs/manuals.key ]; then
    TMPDIR="$(mktemp -d)"
    trap 'rm -rf "$TMPDIR"' EXIT
    touch "$TMPDIR/index"
    openssl rand -hex 16 > "$TMPDIR/serial"
    cat > "$TMPDIR/openssl.cnf" <<EOF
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
database = ${TMPDIR}/index
serial = ${TMPDIR}/serial
new_certs_dir = ${TMPDIR}
default_md = sha256
policy = policy
x509_extensions = ext
[policy]
commonName = supplied
EOF
    openssl req -new -newkey rsa:2048 -nodes -sha256 \
        -keyout certs/manuals.key -out "$TMPDIR/req.pem" \
        -config "$TMPDIR/openssl.cnf" 2>/dev/null
    STARTDATE="$(date -u -d 'yesterday' +%Y%m%d%H%M%SZ 2>/dev/null || date -u +%Y%m%d%H%M%SZ)"
    openssl ca -selfsign -batch -notext \
        -config "$TMPDIR/openssl.cnf" \
        -keyfile certs/manuals.key \
        -in "$TMPDIR/req.pem" \
        -out certs/manuals.crt \
        -startdate "$STARTDATE" \
        -days 825 2>/dev/null
    chmod 600 certs/manuals.key
    chmod 644 certs/manuals.crt
    echo "Generated self-signed TLS cert for manuals.playstation.net (IP: ${SERVER_IP})"
fi

docker compose up -d --force-recreate
docker compose ps
