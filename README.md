<p align="center">
  <img src="./assets/kstuff-ng-icon.svg" width="128" alt="PS5 Nano JB" />
</p>

<h1 align="center">PS5 Nano JB</h1>

<p align="center">
  Unified, self-contained PS5 homescreen WebKit jailbreak shortcut (<b>kstuff-ng</b> + <b>ShadowMountPlus</b> + <b>nanoDNS</b>) with automatic <b>PS5 Nano Store</b> setup.<br>
  Supports firmwares <b>3.00&ndash;13.60</b> via Wobkot Relapse.<br>
  Companion to <a href="https://github.com/victorgmbraga/ps5-nano-store">ps5-nano-store</a> (originally derived from <a href="https://github.com/itsPLK/ps5-webkit-autoloader">itsPLK/ps5-webkit-autoloader</a>)
</p>

## Why PS5 Nano JB?

WebKit exploits are usually loaded by pointing your PS5's DNS at a third-party server on the internet. If that server goes down, changes, or disappears, your setup breaks.

**PS5 Nano JB** installs a single, unified offline jailbreak shortcut (**Nano JB**, `WKKS00001`) bundling **kstuff-ng** + **ShadowMountPlus** + **nanoDNS**, and automatically installs **[PS5 Nano Store](https://github.com/victorgmbraga/ps5-nano-store)** (`WKMG00001`) right alongside it:

- **Self-contained cache, no third-party DNS.** After a one-time install, all files live in the console's local HTML5 AppCache. No external host is needed.
- **Fully offline after setup.** Once installed, launch **Nano JB** from your PS5 homescreen — no PC, DNS server, or internet connection required (Wobkot Relapse runs fully offline).
- **Silent, one-shot execution.** Embeds pinned, SHA-256-verified **kstuff-ng**, **ShadowMountPlus**, and **nanoDNS** compressed inside a disposable runner. Opening **Nano JB** runs the WebKit exploit on a blank screen, closes the browser back to Home, applies a RAM-only `SceShellCore` crash guard, and spawns all three payloads in order. Local DNS (`127.0.0.1` for `nanoDNS`) is configured once during installation and is not overwritten on subsequent launches, so any custom PS5 DNS settings you change later are preserved.
- **Automatic Nano Store companion install.** When you run the **Nano JB** installer (via User's Guide DNS or `elfldr`), it checks `/user/app/WKMG00001` and automatically installs or upgrades **[PS5 Nano Store](https://github.com/victorgmbraga/ps5-nano-store)** offline from a pinned, SHA-256-verified copy embedded in the installer (skipping automatically if an equal or newer **Nano Store** is already installed so it never downgrades).
- **Clean Games-tab integration.** Placed first in the **Games** tab (`displayLocation = 138`, `sortPriority = 50`) and hides itself strictly in `SceShellUI` RAM once running, reappearing automatically after a reboot without modifying `app.db` or overwriting the HomeUI fast-boot cache.
- **Isolated and coexists with upstream.** Uses its own PS5 Title ID (`WKKS00001`) and loopback AppCache port (`18182`), coexisting cleanly alongside **Nano Store** (`WKMG00001` / `18191`) and upstream `WebKit Autoloader` (`WKAL00001` / `18181`).

> Wobkot supports firmwares **3.00–13.60**, while each bundled payload (`kstuff-ng`, `ShadowMountPlus`, `nanoDNS`) only runs on the firmwares supported by that upstream release.

## What Gets Installed

A single pre-built installer ELF (`nano-jb_vN.elf`) is published on the [Releases](https://github.com/victorgmbraga/ps5-nano-jb/releases) page:

| Homescreen Shortcut | Tab / Placement | Title ID / Port | Bundled Payloads / Behavior |
|---|---|---|---|
| **Nano JB** | Games tab *(1st slot, RAM-only auto-hide)* | `WKKS00001` / `:18182` | [kstuff-ng](https://github.com/EchoStretch/kstuff-ng) `v1.05` → [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) `1.17beta13b` → [nanoDNS](https://github.com/drakmor/nanoDNS) `0.4` *(sets PS5 DNS to `127.0.0.1` on install)* |
| **Nano Store** *(auto-installed companion)* | Media tab | `WKMG00001` / `:18191` | [PS5 Nano Store](https://github.com/victorgmbraga/ps5-nano-store) on-console app store (`127.0.0.1:18199`) to install, update, or uninstall utility shortcuts (`ELF Loader`, `FTP`, `SMB`, `Web Server`, `File Manager`, `PS5Save`, `PSWloader`, `PS5 Linux`) and **Nano JB** |

> Looking for Payload Manager, `autoload.txt`, or a PC-hosted first install? See [itsPLK/ps5-webkit-autoloader](https://github.com/itsPLK/ps5-webkit-autoloader).

## Setup Instructions

### Option A: Direct Install via Public DNS *(No PC or Existing Jailbreak Required)*

Installs **Nano JB** (`kstuff-ng + ShadowMountPlus + nanoDNS`) **and** **Nano Store** directly from your PS5's User's Guide on firmwares **3.00–13.60**:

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

The browser stays intentionally blank during execution, runs Wobkot Relapse, closes back to Home, starts `kstuff-ng` → `ShadowMountPlus` → `nanoDNS` in order, and hides the tile in `SceShellUI` RAM until the next reboot (without modifying your PS5 DNS settings on subsequent launches).

## Security & Hardening

- The temporary installer HTTP server binds to `127.0.0.1` only and uses an origin allow-list instead of `*` CORS.
- `/install`, `/exit`, and `/clear-webkit-data` require `POST` plus the `X-WKALI-Request: 1` header.
- Clearing WebKit data during self-heal closes `SceNKWebProcess` first and surgically removes only the active shortcut's loopback origin (`http_127.0.0.1_<port>`) from `ApplicationCache.db` (never following symlinks, rejecting over-long paths, and leaving all other shortcuts' AppCaches and cookies untouched).
- The `/logs` stream and `/version` endpoint were removed.

## Additional Info

<details>
<summary><i>How to update?</i></summary>

Open **Nano Store** on your PS5 and click **Update Installed** — it fetches the latest `ps5-nano-jb` release and updates **Nano JB** in place (skipping the bundled companion installer automatically when an equal or newer **Nano Store** is already installed). You can also send `nano-jb_vN.elf` directly via `elfldr`.
</details>

<details>
<summary><i>Why does the shortcut disappear after launching?</i></summary>

After confirming every required payload started and stayed up, the launcher installs a RAM-only filter in `SceShellUI` (`launcher/shellui_hide.c`) that hides `WKKS00001` for the rest of the current boot without writing to `app.db` or overwriting the HomeUI fast-boot cache. Once you reboot the PS5, the shortcut reappears automatically in the first slot of the **Games** tab.
</details>

<details>
<summary><i>What happens if the AppCache download is corrupted during install?</i></summary>

The installer has a silent one-shot cache self-heal (`?retry=1` loop guard). If triggered, it closes the browser and surgically clears only the active shortcut's origin (`http_127.0.0.1_<port>`) from `ApplicationCache.db` before retrying — other installed shortcuts and cookies are left untouched (only falling back to resetting `ApplicationCache.db*` if SQLite itself reports database corruption).
</details>

<details>
<summary><i>How are bundled payload versions managed?</i></summary>

`profiles/nano-jb.json` pins exact upstream release tags and SHA-256 digests for `kstuff-ng`, `ShadowMountPlus`, `nanoDNS`, and the bundled `Nano Store` companion installer, verified at build time before embedding (checked weekly in CI via `tools/check_updates.py`).
</details>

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

# Optional overrides (e.g. disable companion installer or auto-hide)
COMPANION_INSTALLER=0 HIDE_AFTER_LAUNCH=0 ./build_release.sh
```

Useful `Makefile` targets:

- `make test` — runs all offline Python and Node.js test suites (profiles, modular staging, HTTP policy, WebKit cleaner, browser close, combo runner, `SceShellCore` guard, `SceShellUI` hide, home placement, local DNS, companion installer policy/embedding, release manifest, installer & runner flows).
- `make test-native` — runs the stubbed native installer helper tests.
- `make all` / `make page` — compiles directly on the host (requires a local [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) via `PS5_PAYLOAD_SDK` or `/opt/ps5-payload-sdk`).
- `make dev` — serves the built homescreen page locally at `http://127.0.0.1:8123` for preview.
- `python3 tools/check_updates.py` — checks GitHub for newer upstream releases across `kstuff-ng`, `ShadowMountPlus`, `nanoDNS`, and `ps5-nano-store`.

See [ARCHITECTURE.md](ARCHITECTURE.md) for full details on Wobkot/Relapse staging, the two-stage `SceRedisServer` bootstrapper + disposable `runner.elf`, compressed sequential combo execution, `SceShellCore` RAM guard, `SceShellUI` hide hooks, and the companion installer flow.

## Credits

* **[itsPLK](https://github.com/itsPLK)** — original [ps5-webkit-autoloader](https://github.com/itsPLK/ps5-webkit-autoloader) and [ps5-webkit-remote-loader](https://github.com/itsPLK/ps5-webkit-remote-loader)
* **[ufm42](https://github.com/ufm42)** — [Wobkot](https://github.com/ufm42/wobkot), the active userland, ROP, and Relapse base
* **[soniciso1](https://github.com/soniciso1)**, **[ntfargo](https://github.com/ntfargo)** & contributors — [Relapse](https://github.com/soniciso1/relapse)
* **[john-tornblom](https://github.com/john-tornblom)** — [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) and [elfldr](https://github.com/ps5-payload-dev/elfldr)
* **[EchoStretch](https://github.com/EchoStretch)** — [kstuff-ng](https://github.com/EchoStretch/kstuff-ng)
* **[drakmor](https://github.com/drakmor)** — [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) and [nanoDNS](https://github.com/drakmor/nanoDNS)
* **[owendswang](https://github.com/owendswang)** — [ps5-syslang](https://github.com/owendswang/ps5-syslang) (`SceShellUI` thread bootstrap reference)
* **[skimasklover](https://github.com/skimasklover/Relapse-RDR2-Fix)** — upstream reference for the `SceShellCore` guard
* See [ps5-webkit-remote-loader](https://github.com/itsPLK/ps5-webkit-remote-loader) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for runtime, toolchain, and third-party license notices.
* Everyone else contributing to the PS5 homebrew scene.

## Disclaimer

This tool is provided as-is for research and development purposes only. Use at your own risk. The developers are not responsible for any damage, data loss, or consequences resulting from the use of this software.

## License

This project is licensed under the GPL-3.0 License — see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for bundled payload licenses and required notices.
