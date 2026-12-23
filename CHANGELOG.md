# Changelog

All notable changes to this project will be documented in this file.

## [Unreleased]

### Added
* Initial release of **PS5 Nano JB** (`ps5-nano-jb`), derived from [ps5-nano-loader](https://github.com/victorgmbraga/ps5-nano-loader) (fork of [itsPLK/ps5-webkit-autoloader](https://github.com/itsPLK/ps5-webkit-autoloader)), focused exclusively on the offline **kstuff-ng** homescreen jailbreak shortcut (`WKKS00001`, AppCache port `18182`, Games tab 1st slot, RAM-only auto-hide):
  - `kstuff-ng` (`nano-jb-kstuff-ng_vN.elf`) — standalone [kstuff-ng](https://github.com/EchoStretch/kstuff-ng) `v1.05`
  - `kstuff-shadowmount` (`nano-jb-kstuff-shadowmount_vN.elf`) — `kstuff-ng` `v1.05` + [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) `1.7beta13` (with verified `.zip` archive extraction support)
  - `kstuff-shadowmount-nanodns` (`nano-jb-kstuff-shadowmount-nanodns_vN.elf`) — `kstuff-ng` `v1.05` + `ShadowMountPlus` `1.7beta13` + [nanoDNS](https://github.com/drakmor/nanoDNS) `0.4`
* Silent blank-screen Wobkot/Relapse execution (FW **3.00–13.60**, fully offline via [ps5-webkit-remote-loader](https://github.com/itsPLK/ps5-webkit-remote-loader) `v0.3.2` and [Wobkot](https://github.com/ufm42/wobkot) `728f988`).
* Two-stage `SceRedisServer` bootstrapper (`launcher/bootstrap.c`) and disposable `wkal-runner.elf` (`launcher/runner.c` + `launcher/runner_plan.c`) with raw-DEFLATE payload compression, per-step deduplication, early-exit retry on `kstuff.elf`, `SceShellCore` RAM guard (`launcher/shellcore_guard.c`), automatic browser close back to Home (`src/browser_close.c`), and RAM-only `SceShellUI` auto-hide (`launcher/shellui_hide.c`).
* Games-tab first-slot placement (`src/home_placement.c`) using a pinned Public Domain SQLite amalgamation (`3.46.1`).
* Hardened loopback-only (`127.0.0.1:18182`) installer HTTP server with origin allow-list, `POST` + `X-WKALI-Request: 1` action gates, symlink-safe WebKit cleaner, and one-shot cache self-heal.
* Hardened `SceShellUI` attach/retry backoff in `launcher/shellui_hide.c` (`SH_MAX_ATTEMPTS=12`, transient `ptrace` attach retry within timeout) to avoid race failures when hiding `WKKS00001` right after combo payload startup.
* Set the PS5 homescreen shortcut label to **Nano JB** across all three `WKKS00001` variants, and added a lightweight 5-second cancelable countdown screen to `dns-host/` before launching `/run/index.html`.
* Added automatic local DNS configuration (`src/local_dns.c`, enabled via `configure_local_dns` on `kstuff-shadowmount-nanodns`) in both the installer and the homescreen launcher: updates the active `NET_01_10` profile in `SceRegMgr` to `127.0.0.1` / `0.0.0.0` (read-before-write) and applies it immediately to the kernel resolver via `sceNetSetDnsInfoToKernel` + `sceNetClearDnsCache` without requiring a reboot.
* Added release `manifest.json` generation (`tools/gen_release_manifest.py`) and `nano_meta.txt` install tracking (`src/http_server.c`) so [ps5-nano-store](https://github.com/victorgmbraga/ps5-nano-store)'s on-console Nano Store (formerly [ps5-nano-loader](https://github.com/victorgmbraga/ps5-nano-loader)'s Nano Manager) can discover, install, and update Nano JB variants directly from `victorgmbraga/ps5-nano-jb`.
* Replaced destructive `rm -rf /user/home/<uid>/webkit/shell/*` WebKit self-heal cleanup (`src/webkit_cleaner.c`) with surgical per-origin SQLite cleanup targeting only `:18182` (`http_127.0.0.1_18182` / `http_localhost_18182`) in `appcache/ApplicationCache.db` after closing `SceNKWebProcess` (`wkal_wait_browser_closed()`), so self-healing Nano JB never wipes other WebKit shortcuts' offline AppCaches or cookies.
* Added `dns-host/` self-contained closed-DNS + HTTPS stack (`CoreDNS` with zero upstream forwarding + `nginx` 80/443 + `build_site.sh`) for direct User's Guide installation (`147.224.218.57`).
* Unified **PS5 Nano JB** into a single full-featured profile (`profiles/nano-jb.json`, `nano-jb_v*.elf`) bundling **kstuff-ng** + **ShadowMountPlus** + **nanoDNS** with automatic `127.0.0.1` DNS setup, removing the separate standalone/partial variant builds.
* Added automatic offline companion installation of **[PS5 Nano Store](https://github.com/victorgmbraga/ps5-nano-store)** (`WKMG00001`) inside `installer.elf` (`src/companion_install.c`, `tools/gen_companion_asset.py`): installs or upgrades Nano Store whenever missing, legacy (`ps5-nano-loader` / `nano-manager`), or older than the bundled release, while skipping automatically if an equal or newer Nano Store is already installed (never downgrading).
* Updated bundled **PS5 Nano Store** companion installer (`profiles/nano-jb.json`) to `v3` (rolling decoupled `catalog` release with per-app versioning and dynamic `icons.json`).
* GitHub Actions CI, weekly upstream payload update checker (`tools/check_updates.py`), and automatic sequential release publishing (`v1`, `v2`, ...).
