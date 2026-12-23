# PS5 Nano JB Public DNS Host

Self-contained Docker stack (`CoreDNS` + `nginx`) that serves the **PS5 Nano JB** full combo (`kstuff-shadowmount-nanodns`: `kstuff-ng` + `ShadowMountPlus` + `nanoDNS`) directly at the web root for **Settings → User's Guide** without an intermediate menu.

## Security Model (Zero Upstream DNS)

`CoreDNS` performs **no** external forwarding and is never an open resolver:

| Domain | Response | Purpose |
|---|---|---|
| `manuals.playstation.net` | Server public IPv4 | Serves the direct PS5 Nano JB installer page |
| `*.playstation.net`, `*.playstation.com`, `*.sonyentertainmentnetwork.com`, `*.playstation.org`, `*.scea.com` | `0.0.0.0` | Blocks PS5 firmware updates & telemetry |
| Everything else | `REFUSED` | Prevents DNS amplification / DDoS abuse |

## Building & Deploying

1. Build the static site from the latest GitHub Release (defaults to `kstuff-shadowmount-nanodns`):
   ```sh
   ./dns-host/build_site.sh
   ```
2. Copy `dns-host/` (including generated `dns-host/site/`) to your VPS and run:
   ```sh
   cd /opt/ps5-nano-dns
   ./setup.sh <YOUR_PUBLIC_IPV4>
   ```
