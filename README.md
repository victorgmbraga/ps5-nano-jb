<p align="center">
  <img src="./assets/kstuff-ng-icon.svg" width="128" alt="PS5 Nano JB" />
</p>

<h1 align="center">PS5 Nano JB</h1>

<p align="center">
  Minimal, self-contained PS5 homescreen WebKit jailbreak shortcut for <b>kstuff-ng</b> (standalone &amp; combo variants).<br>
  Supports firmwares <b>3.00&ndash;13.60</b> via Wobkot Relapse.<br>
  Companion to <a href="https://github.com/victorgmbraga/ps5-nano-store">ps5-nano-store</a> (originally derived from <a href="https://github.com/itsPLK/ps5-webkit-autoloader">itsPLK/ps5-webkit-autoloader</a>)
</p>

## Why PS5 Nano JB?

WebKit exploits are usually loaded by pointing your PS5's DNS at a third-party server on the internet. If that server goes down, changes, or disappears, your setup breaks.

**PS5 Nano JB** is a focused, single-app distribution that installs only the offline **kstuff-ng** homescreen jailbreak shortcut on your PS5 — available as a standalone `kstuff-ng` build or pre-bundled with **ShadowMountPlus** and **nanoDNS**:

- **Self-contained cache, no third-party DNS.** After a one-time install, all files are stored in the console's local HTML5 AppCache. No external host is needed.
- **Fully offline after setup.** Once installed, launch the shortcut from your PS5 homescreen — no PC, DNS server, or internet connection required (Wobkot Relapse runs fully offline).
- **Silent, one-shot execution.** Each variant embeds pinned, SHA-256-verified ELF payload(s) compressed inside a disposable runner. Opening it runs the WebKit exploit on a blank screen, closes the browser back to Home, applies a RAM-only `SceShellCore` crash guard, and spawns the embedded payload(s) in order.
- **Clean Games-tab integration.** The shortcut is placed first in the **Games** tab (`displayLocation = 138`, `sortPriority = 50`) and hides itself strictly in `SceShellUI` RAM once running, reappearing automatically after a reboot without modifying `app.db` or overwriting the HomeUI fast-boot cache.
- **Isolated and coexists with upstream.** Uses its own PS5 Title ID (`WKKS00001`) and loopback AppCache port (`18182`), coexisting cleanly alongside upstream `WebKit Autoloader` (`WKAL00001` / `18181`).

> Wobkot supports firmwares **3.00–13.60**, while each bundled payload (`kstuff-ng`, `ShadowMountPlus`, `nanoDNS`) only runs on the firmwares supported by that upstream release.

## Included Variants (`WKKS00001`)

Pre-built installer ELFs (`nano-jb-<variant>_vN.elf`) are published on the [Releases](https://github.com/victorgmbraga/ps5-nano-jb/releases) page.

All three variants share the exact same PS5 identity (`WKKS00001`, AppCache port `18182`, Games tab 1st slot, RAM-only auto-hide, and `kstuff-ng` icon). Pick **one** installer — installing another variant cleanly replaces the previous one:

| Variant (`PROFILE=`) | Release ELF | Homescreen Label | Sequential Payloads |
|---|---|---|---|
| `kstuff-ng` *(default)* | `nano-jb-kstuff-ng_vN.elf` | **Nano JB** | [kstuff-ng](https://github.com/EchoStretch/kstuff-ng) `v1.05` |
| `kstuff-shadowmount` | `nano-jb-kstuff-shadowmount_vN.elf` | **Nano JB** | [kstuff-ng](https://github.com/EchoStretch/kstuff-ng) `v1.05` → [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) `1.7beta13` |
| `kstuff-shadowmount-nanodns` | `nano-jb-kstuff-shadowmount-nanodns_vN.elf` | **Nano JB** | [kstuff-ng](https://github.com/EchoStretch/kstuff-ng) `v1.05` → [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) `1.7beta13` → [nanoDNS](https://github.com/drakmor/nanoDNS) `0.4` *(auto-sets PS5 DNS to `127.0.0.1`)* |

> Looking for additional Media-tab utility shortcuts (FTP, SMB, Web Server, PS5 Linux, PSWloader, etc.) or the on-console app store (**Nano Store**)? See [victorgmbraga/ps5-nano-store](https://github.com/victorgmbraga/ps5-nano-store).
> Looking for Payload Manager, `autoload.txt`, or a first install without an existing jailbreak? See [itsPLK/ps5-webkit-autoloader](https://github.com/itsPLK/ps5-webkit-autoloader).

## Setup Instructions

### Option A: Direct Install via Public DNS *(No PC or Existing Jailbreak Required)*

Installs the full combo (**kstuff-ng + ShadowMountPlus + nanoDNS**) directly from your PS5's User's Guide on firmwares **3.00–13.60**:

1. On your PS5, go to **Settings → Network → Settings → Set Up Internet Connection → Advanced Settings → DNS Settings → Manual**:
   - **Primary DNS:** `147.224.218.57`
   - **Secondary DNS:** `0.0.0.0`
2. Open **Settings → User's Guide, Health and Safety, and Other Information → User's Guide**.
3. A minimal 5-second countdown appears (with a **Cancel** button if opened by mistake), then the installer runs automatically, caches the offline **Nano JB** shortcut, configures your active PS5 network profile to DNS `127.0.0.1` (for `nanoDNS`), closes the browser, and shows a completion notification.
4. **Reboot once** and launch **Nano JB** from the **1st slot of the Games tab** (the shortcut works 100% offline, starts `nanoDNS` on `127.0.0.1`, and ensures the kernel and active network profile use `127.0.0.1` immediately without needing a reboot).

*(Want to self-host the closed DNS server on your own VPS? See [dns-host/README.md](dns-host/README.md).)*

### Option B: Individual Variant Installer ELF *(via Existing Payload Loader)*

1. Download one installer ELF from the [Releases](https://github.com/victorgmbraga/ps5-nano-jb/releases) page:
   - `nano-jb-kstuff-ng_vN.elf` — standalone **kstuff-ng**
   - `nano-jb-kstuff-shadowmount_vN.elf` — **kstuff-ng + ShadowMountPlus**
   - `nano-jb-kstuff-shadowmount-nanodns_vN.elf` — **kstuff-ng + ShadowMountPlus + nanoDNS**
2. Send it to your PS5 using your existing payload loader (for example `elfldr`).
3. The installer silently opens the browser to cache the homescreen page, registers the `WKKS00001` shortcut in the first slot of the **Games** tab, closes the browser, and exits.
4. **Reboot once**, then launch the shortcut directly from the **Games** tab on your PS5 homescreen.

## How to Use

After the one-time install, launch the shortcut from the **Games** tab.

The browser stays intentionally blank during execution, runs Wobkot Relapse, closes back to Home, starts the embedded payload(s) in order, and hides the tile in `SceShellUI` RAM until the next reboot. There is no `autoload.txt`, no payload socket, and no runtime configuration.

## Security & Hardening

- The temporary installer HTTP server binds to `127.0.0.1` only and uses an origin allow-list instead of `*` CORS.
- `/install`, `/exit`, and `/clear-webkit-data` require `POST` plus the `X-WKALI-Request: 1` header.
- Clearing WebKit data during self-heal closes `SceNKWebProcess` first and surgically removes only the active shortcut's loopback origin (`http_127.0.0.1_<port>`) from `ApplicationCache.db` (never following symlinks, rejecting over-long paths, and leaving all other shortcuts' AppCaches and cookies untouched).
- The `/logs` stream and `/version` endpoint were removed.

## Additional Info

<details>
<summary><i>How to update or switch variants?</i></summary>

Send the new `nano-jb-<variant>_vN.elf` to your PS5 using any payload loader, just like the initial install, and reboot once. All three variants share `WKKS00001` and `:18182`, so switching between standalone and combo variants replaces the previous shortcut cleanly.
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

Each variant in `profiles/*.json` pins exact upstream release tags and SHA-256 digests, verified at build time before embedding into the one-shot launcher. Updating a bundled payload requires updating its profile pin and rebuilding (checked weekly in CI via `tools/check_updates.py`).
</details>

## For Developers

### Building

Clone with recursive submodules:

```sh
git clone --recurse-submodules https://github.com/victorgmbraga/ps5-nano-jb.git
```

Build an installer ELF using **Docker** or **rootless Podman** (builds the `ps5-nano-jb-sdk` image automatically on first run from `third_party/ps5-webkit-remote-loader/Dockerfile.sdk`):

```sh
# Standalone kstuff-ng (default)
./build_release.sh

# Combo: kstuff-ng + ShadowMountPlus
PROFILE=kstuff-shadowmount ./build_release.sh

# Combo: kstuff-ng + ShadowMountPlus + nanoDNS
PROFILE=kstuff-shadowmount-nanodns ./build_release.sh

# Optional version / behavior overrides
PROFILE=kstuff-ng BUILD_TYPE=stable CUSTOM_VERSION=custom HIDE_AFTER_LAUNCH=0 ./build_release.sh
```

Useful `Makefile` targets:

- `make test` — runs all offline Python and Node.js test suites (profiles, modular staging, HTTP policy, WebKit cleaner, browser close, combo runner, `SceShellCore` guard, `SceShellUI` hide, home placement, installer & runner flows).
- `make test-native` — runs the stubbed native installer helper tests.
- `make all` / `make page` — compiles directly on the host (requires a local [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) via `PS5_PAYLOAD_SDK` or `/opt/ps5-payload-sdk`).
- `make dev` — serves the built homescreen page locally at `http://127.0.0.1:8123` for preview.
- `python3 tools/check_updates.py` — checks GitHub for newer upstream releases across `kstuff-ng`, `ShadowMountPlus`, and `nanoDNS`.

See [ARCHITECTURE.md](ARCHITECTURE.md) for full details on Wobkot/Relapse staging, the two-stage `SceRedisServer` bootstrapper + disposable `runner.elf`, compressed sequential combo execution, `SceShellCore` RAM guard, and `SceShellUI` hide hooks.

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
