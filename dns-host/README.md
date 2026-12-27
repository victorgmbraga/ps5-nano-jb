# PS5 Nano JB Public DNS Host

Self-contained Docker stack (`CoreDNS` + `nginx`) that shows a lightweight 5-second cancelable countdown screen at **Settings → User's Guide** and then launches the unified **Nano JB** installer (`kstuff-ng` + `ShadowMountPlus` + `nanoDNS` + loopback `elfldr` `127.0.0.1:9021`, automatic `127.0.0.1` DNS setup, and automatic **PS5 Nano Store** installation) from a clean `/run/index.html` context.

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

## Automated Deploys (GitHub Actions)

Stable releases built by `.github/workflows/release.yml` automatically build `dns-host/site/` and deploy it to the DNS host right after publishing (and `.github/workflows/deploy-dns.yml` allows re-deploying any release tag on demand).

On the DNS host:

1. Install the validated forced-command receiver script as `root` and create a staging directory owned by the deploy user:
   ```sh
   sudo install -o root -g root -m 0755 deploy-site.sh /opt/ps5-nano-dns/deploy-site.sh
   sudo install -d -o <DNS_USER> -m 0750 /opt/ps5-nano-dns/deploy-work
   ```
2. Add a dedicated SSH deploy public key to `~/.ssh/authorized_keys` restricted to that script only:
   ```text
   restrict,command="/opt/ps5-nano-dns/deploy-site.sh" ssh-ed25519 <PUBKEY> github-actions-ps5-nano-dns
   ```
3. Configure these GitHub Actions repository secrets (if omitted, the deploy step is skipped cleanly):
   - `DNS_HOST` — public IPv4 or hostname of the DNS VPS
   - `DNS_USER` — SSH user owning `/opt/ps5-nano-dns/site` and `/opt/ps5-nano-dns/deploy-work`
   - `DNS_SSH_KEY` — private key matching the restricted `authorized_keys` entry
   - `DNS_SSH_KNOWN_HOSTS` — pinned SSH host key line (`<host> ssh-ed25519 <key>`)
