# PS5 Nano JB Public DNS Host

Self-contained Docker stack (`CoreDNS` + `nginx`) that shows a lightweight 5-second cancelable countdown screen at **Settings → User's Guide** and then launches the unified **Nano JB** installer (`kstuff-ng` + `ShadowMountPlus` + `nanoDNS`, automatic `127.0.0.1` DNS setup, and automatic **PS5 Nano Store** installation) from a clean `/run/index.html` context.

## Security Model (Zero Upstream DNS)

`CoreDNS` performs **no** external forwarding and is never an open resolver:

| Domain | Response | Purpose |
|---|---|---|
| `manuals.playstation.net` | Server public IPv4 | Serves the direct PS5 Nano JB installer page |
| `*.playstation.net`, `*.playstation.com`, `*.sonyentertainmentnetwork.com`, `*.playstation.org`, `*.scea.com` | `0.0.0.0` | Blocks PS5 firmware updates & telemetry |
| Everything else | `REFUSED` | Prevents DNS amplification / DDoS abuse |

## Building & Deploying

1. Build the static site from the latest GitHub Release (`nano-jb_v*.elf`):
   ```sh
   ./dns-host/build_site.sh
   ```
2. Copy `dns-host/` (including generated `dns-host/site/`) to your VPS and run:
   ```sh
   cd /opt/ps5-nano-dns
   ./setup.sh <YOUR_PUBLIC_IPV4>
   ```
