<p align="center">
  <img src="./assets/kstuff-ng-icon.svg" width="128" alt="PS5 Nano JB" />
</p>

<h1 align="center">PS5 Nano JB</h1>

<p align="center">
  An offline WebKit jailbreak shortcut for the PS5 home screen, bundled with
  <a href="https://github.com/victorgmbraga/ps5-nano-store">PS5 Nano Store</a>.
</p>

> **Firmware compatibility**
>
> Wobkot Relapse supports PS5 firmware **3.00–13.60**. The supported range for
> kstuff-ng, ShadowMountPlus, and nanoDNS depends on each upstream release.

## Why PS5 Nano JB?

A third-party DNS server can change or go offline. After the initial installation,
Nano JB keeps its files in the console's HTML5 AppCache. It runs from the home
screen without a PC, external host, third-party DNS server, or internet connection.

## What Gets Installed

Each [release](https://github.com/victorgmbraga/ps5-nano-jb/releases) provides one
installer (`nano-jb_vN.elf`) for two shortcuts.

| Shortcut | Home screen | Title ID | Local AppCache port |
|---|---|---|---|
| **Nano JB** | Games, first slot | `WKKS00001` | `18182` |
| **Nano Store** | Media | `WKMG00001` | `18191` |

Both shortcuts can coexist with the original
[WebKit Autoloader](https://github.com/itsPLK/ps5-webkit-autoloader)
(`WKAL00001`, port `18181`), from which Nano JB was derived.

**Nano JB** bundles [kstuff-ng](https://github.com/EchoStretch/kstuff-ng) `v1.06` →
[ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) `1.17beta13b` →
[nanoDNS](https://github.com/drakmor/nanoDNS) `0.4a` → a built-in hardened
loopback **ELF Loader** (`127.0.0.1:9021`) for native on-console apps such as
ProsperoStore.

**Nano Store** runs on the console at `127.0.0.1:18199`. It can install and
update Nano JB, native PS5 homebrew packages (such as ProsperoStore), and
utility shortcuts — ELF Loader, FTP, SMB, Web Server, File Manager, PS5Save,
PSWloader, PS5 Linux, and more (apps are removed normally from the PS5 home
screen).

The installer checks `/user/app/WKMG00001`. If Nano Store is missing or the
installed version is older or legacy, it installs the bundled copy offline.
It skips Nano Store if the installed version is equal to or newer than the bundled one.

> Looking for Payload Manager, `autoload.txt`, or a PC-hosted first install? See [itsPLK/ps5-webkit-autoloader](https://github.com/itsPLK/ps5-webkit-autoloader).

## Setup Instructions

### Option A: Direct Install via Public DNS *(No PC or Existing Jailbreak Required)*

Installs **Nano JB** (`kstuff-ng + ShadowMountPlus + nanoDNS + loopback elfldr`) **and** **Nano Store** directly from your PS5's User's Guide on firmwares **3.00–13.60**:

1. On your PS5, go to **Settings → Network → Settings → Set Up Internet Connection → Advanced Settings → DNS Settings → Manual**:
   - **Primary DNS:** `147.224.218.57`
   - **Secondary DNS:** `0.0.0.0`
2. Open **Settings → User's Guide, Health and Safety, and Other Information → User's Guide**.
3. A minimal 5-second countdown appears (with a **Cancel** button if opened by mistake), then the installer runs automatically:
   - caches the offline **Nano JB** shortcut (`WKKS00001`),
   - configures your active PS5 network profile to DNS `127.0.0.1` (for `nanoDNS`), and
   - automatically installs **Nano Store** (`WKMG00001`) offline if not already installed or up to date.
4. **Reboot once**, launch **Nano JB** from the **1st slot of the Games tab**, and open **Nano Store** from the **Media** tab whenever you want to install or update additional shortcuts.

*(Want to self-host the closed DNS server on your own VPS? See [dns-host/README.md](dns-host/README.md).)*

### Option B: Standalone Installer ELF *(via Existing Payload Loader or Nano Store)*

1. Download `nano-jb_vN.elf` from the [Releases](https://github.com/victorgmbraga/ps5-nano-jb/releases) page (or update directly inside **Nano Store**).
2. Send it to your PS5 using your existing payload loader (for example `elfldr`).
3. The installer caches **Nano JB** (`WKKS00001`), configures local DNS `127.0.0.1`, and automatically installs/upgrades **Nano Store** (`WKMG00001`) if missing, legacy, or older than the bundled version.
4. **Reboot once**, then launch **Nano JB** directly from the **Games** tab on your PS5 homescreen.

## How to Use

After the one-time install, launch **Nano JB** from the **Games** tab.

The browser stays intentionally blank during execution, runs Wobkot Relapse, closes back to Home, starts `kstuff-ng` → `ShadowMountPlus` → `nanoDNS` → local `elfldr` (`127.0.0.1:9021`) in order, and hides the tile in `SceShellUI` RAM until the next reboot (without modifying your PS5 DNS settings on subsequent launches).

A disposable runner holds the compressed payloads. The launcher applies
a RAM-only `SceShellCore` crash guard before starting them in a single run.

### Why does the shortcut disappear?

Once all required payloads start and stay running, a RAM-only filter in
`SceShellUI` (`launcher/shellui_hide.c`) hides Nano JB until
the next reboot. It leaves `app.db` and the HomeUI fast-boot cache untouched.

After reboot, Nano JB returns to the first slot in Games
(`displayLocation = 138`, `sortPriority = 50`).

### How do I update Nano JB?

Open **Nano Store** on your PS5 and click **Update Installed** — it fetches the latest `ps5-nano-jb` release and updates **Nano JB** in place (skipping the bundled companion installer automatically when an equal or newer **Nano Store** is already installed). You can also send `nano-jb_vN.elf` directly via `elfldr`.

## Security & Hardening

### Built-in loopback ELF Loader (`127.0.0.1:9021`)

- Binds strictly to `127.0.0.1:9021` (loopback only — never exposed on the LAN).
- Rejects HTTP requests (`GET`, `POST`, etc.) and remote `http(s)://` URIs so web pages cannot trigger payloads through the PS5 browser; accepts only raw ELF, PS4/PS5 SELF, and local `file:/` URIs with a 64 MiB cap and 15 s socket I/O timeout.
- Uses process name `elfldr.elf` so launching **ELF Loader** from **Nano Store** replaces it cleanly if you explicitly want LAN `:9021` access.

### Installer HTTP server

- The temporary server listens only on `127.0.0.1`. Its CORS policy allows specific origins instead of `*`.
- `/install`, `/exit`, and `/clear-webkit-data` require `POST` and the `X-WKALI-Request: 1` header.
- The `/logs` stream and `/version` endpoint were removed.

### What happens if the AppCache download is corrupt?

The installer silently retries once. The `?retry=1` flag prevents a retry loop.
Before retrying, it closes the browser (`SceNKWebProcess`) and removes only the
active shortcut's origin (`http_127.0.0.1_<port>`) from `ApplicationCache.db`.
The cleaner rejects overly long paths and never follows symlinks.

This cleanup preserves cookies and other shortcuts' caches. The installer resets
`ApplicationCache.db*` **only if SQLite reports database corruption**. That reset
can affect other shortcuts' caches.

### How are bundled versions verified?

[The release profile](profiles/nano-jb.json) pins the upstream release tags and
SHA-256 digests for all three payloads and the Nano Store installer. The build
verifies each file before embedding it. CI checks for updates weekly with
[check_updates.py](tools/check_updates.py).

## For Developers

### Building

Clone with recursive submodules:

```sh
git clone --recurse-submodules https://github.com/victorgmbraga/ps5-nano-jb.git
```

Build the unified installer ELF using **Docker** or **rootless Podman** (builds the `ps5-nano-jb-sdk` image automatically on first run from `third_party/ps5-webkit-remote-loader/Dockerfile.sdk`):

```sh
# Unified Nano JB + Nano Store companion installer (default)
./build_release.sh

# Optional overrides (e.g. disable companion installer, auto-hide, or loopback elfldr)
COMPANION_INSTALLER=0 HIDE_AFTER_LAUNCH=0 LOCAL_ELFLDR=0 ./build_release.sh
```

### Makefile targets

- `make test` — runs the offline Python and Node.js suites covering
  - profiles, modular staging, and the release manifest
  - HTTP policy, WebKit cleanup, browser closure, and local DNS
  - installer and runner flows, the combo runner, the loopback ELF loader, and companion installer policy and embedding
  - the `SceShellCore` guard, `SceShellUI` hiding, home screen placement, and shell icon sync
- `make test-native` — runs the stubbed native installer helper tests.
- `make all` / `make page` — compiles directly on the host (requires a local [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) via `PS5_PAYLOAD_SDK` or `/opt/ps5-payload-sdk`).
- `make dev` — serves the built homescreen page locally at `http://127.0.0.1:8123` for preview.

### Upstream updates

`python3 tools/check_updates.py` checks GitHub for newer releases of `kstuff-ng`,
`ShadowMountPlus`, `nanoDNS`, and `ps5-nano-store`.

### Architecture

[ARCHITECTURE.md](ARCHITECTURE.md) covers Wobkot/Relapse staging, the two-stage
`SceRedisServer` bootstrapper and disposable `runner.elf`, sequential execution of
compressed payloads, the `SceShellCore` RAM guard, `SceShellUI` hide hooks, and
the companion installer.

## Credits

| Contributor | Contribution |
|---|---|
| [itsPLK](https://github.com/itsPLK) | original [ps5-webkit-autoloader](https://github.com/itsPLK/ps5-webkit-autoloader) and [ps5-webkit-remote-loader](https://github.com/itsPLK/ps5-webkit-remote-loader) |
| [ufm42](https://github.com/ufm42) | [Wobkot](https://github.com/ufm42/wobkot), the active userland, ROP, and Relapse base |
| [soniciso1](https://github.com/soniciso1), [ntfargo](https://github.com/ntfargo) & contributors | [Relapse](https://github.com/soniciso1/relapse) |
| [john-tornblom](https://github.com/john-tornblom) | [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) and [elfldr](https://github.com/ps5-payload-dev/elfldr) |
| [EchoStretch](https://github.com/EchoStretch) | [kstuff-ng](https://github.com/EchoStretch/kstuff-ng) |
| [drakmor](https://github.com/drakmor) | [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) and [nanoDNS](https://github.com/drakmor/nanoDNS) |
| [owendswang](https://github.com/owendswang) | [ps5-syslang](https://github.com/owendswang/ps5-syslang) (`SceShellUI` thread bootstrap reference) |
| [skimasklover](https://github.com/skimasklover/Relapse-RDR2-Fix) | upstream reference for the `SceShellCore` guard |

Thanks to everyone else who contributes to the PS5 homebrew scene.

## Disclaimer

This software is provided as is for research and development only. Use it at
your own risk. The developers are not responsible for damage, data loss, or
other consequences of using it.

## License

PS5 Nano JB is licensed under [GPL-3.0](LICENSE). See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and
[ps5-webkit-remote-loader](https://github.com/itsPLK/ps5-webkit-remote-loader)
for bundled payload licenses and required runtime, toolchain, and third-party notices.
