# PS5 Nano JB architecture

This repository installs the unified offline PS5 homescreen jailbreak shortcut
(`WKKS00001`, **Nano JB**) bundling a modular HTML page built from
`third_party/ps5-webkit-remote-loader` and an embedded launcher for
**kstuff-ng** + **ShadowMountPlus** + **nanoDNS** + a hardened loopback
**ELF Loader** (`127.0.0.1:9021`, with automatic `127.0.0.1` DNS setup and
automatic companion installation of **PS5 Nano Store**).

Remote-loader owns WebKit, the Wobkot firmware implementation, native-call ROP,
Relapse, the shared native installer helpers, and the SDK Docker recipe. This
repository provides `include/installer_config.h` for its app name, title ID,
assets and log prefix. Remote-loader has no dependency on this repository.

## Runtime

`tools/build_modular_page.py` stages only the minimal modular frontend
directory (`index.html`, `style.css`, `app.js`, `src/wobkot_bootstrap.js`,
`src/wobkot_adapter.js`, `src/utils/int64.js`, `vendor/wobkot/`, and `shared/`),
omitting remote-loader's `site.js`, `loader.js`, `standalone.js`, `net.js`, and
`payloads/` layers. The homescreen build embeds `nano-jb-launcher.elf` and
`kexp*.bin` in `shared/`.
The entry page (`index.html`) is lightweight (~0.9 KB), while all scripts, Wobkot
firmware data, and binaries are pre-cached individually via HTML5 AppCache
(`cache.appcache`) and requested via standard relative URLs. This keeps the
JavaScript heap virtually empty when Wobkot starts, avoiding Out-Of-Memory (OOM)
crashes on the PS5.

The homescreen page runs `frontend/autoloader/app.js` directly:

1. `app.js` silences `window.writeLog` and `window.alert`, then initializes
   Wobkot userland via `window.wobkot.initialize()`.
2. `isJailbroken(chain)` probes if the process already has root privileges
   (`uid 0` via `syscall(24)`). If already jailbroken, it skips the kernel
   exploit and triggers `window.close()`.
3. Otherwise it calls `await window.wobkot.runRelapse()` directly.
   The exploit's kexp stage loads the ELF configured as `ELFLDR_ELF` and runs
   its entry in a fresh process.
4. `ELFLDR_ELF` is `shared/<profile>-launcher.elf`. Its `bootstrap.elf` runs
   briefly inside `SceRedisServer`, spawns a disposable `runner.elf` process
   (`wkal-runner.elf`), and restores `SceRedisServer` privileges immediately.
   `runner.elf` closes the WebKit browser first via `libSceShellUIUtil.sprx`
   (`pshomeui:navigateToHome?bootCondition=psButton`), applies the
   signature-based `SceShellCore` service-ID whitespace guard in RAM, waits
   briefly for WebKit/kernel memory pressure to settle, and then executes the
   unified payload plan (`launcher/runner_plan.c`):
   `kstuff.elf` → `shadowmountplus.elf` → `nanodns.elf` → `elfldr.elf`
   (when `local_elfldr` is enabled, `tools/build_launcher.sh` compiles
   `launcher/elfldr_loopback.c` + `launcher/elfldr_loopback_proto.c` into
   `elfldr-loopback.elf` and appends it compressed to `payload_table.h`).
   `elfldr-loopback.elf` binds strictly to `127.0.0.1:9021`, rejects HTTP
   methods and remote `http(s)://` URIs, enforces a 64 MiB size cap and 15 s
   socket I/O timeout, and accepts raw ELF, PS4/PS5 SELF, and local `file:/`
   URIs so native on-console apps like ProsperoStore work out of the box without
   opening a LAN port. Because it runs as `elfldr.elf`, launching the LAN-facing
   **ELF Loader** from **Nano Store** replaces it cleanly on demand. (Local DNS `127.0.0.1`
   configuration is performed once during installation, not on every launch, so
   any manual PS5 DNS settings are preserved across reboots.) When staging
   `shadowmountplus.elf`, `tools/build_launcher.sh` replaces its embedded
   512×512 PNG icon in memory via `tools/patch_elf_icon.py` with the rendered
   `assets/shadowmount-plus-icon.svg` (keeping the SHA-256-verified upstream
   binary in `build/deps/` untouched) so ShadowMount+'s homescreen tile
   (`FAKE10101`), notification icon (`/user/data/shadowmount/smp_icon.png`),
   and WebUI favicon all match the Nano JB / Nano Store visual language.

   Each ELF is stored raw-DEFLATE compressed inside `runner.elf` (keeping
   AppCache, WebKit heap, and `SceRedisServer` mappings lean) and inflated one
   at a time via `puff()` (`inflate.c`) right before `elfldr_spawn()`, then
   freed immediately. Each step supports per-item deduplication, early-exit
   retry (enabled on `kstuff.elf` to handle transient `core_main.c:125`
   allocation failures), post-launch `delay_after_ms`, and `required` failure
   aborting so dependent payloads never run if a prerequisite fails. When
   `hide_after_launch` is enabled (true for all checked-in `kstuff-ng`
   variants), and only after every required payload is confirmed up,
   `runner.elf` installs a RAM-only `SceShellUI` SQL `BuildWhereClause` filter
   plus an in-RAM `AsyncStorageNativeImpl` guard (`launcher/shellui_hide.c`)
   that freezes `NPXS40002`'s `rnps-home-ui:query-cache:` fast-boot snapshot
   while hidden, then reloads `NPXS40002` (HomeUI) in place so `WKKS00001`
   disappears until the next reboot without writing to `app.db`, `appinfo.db`,
   or overwriting the fast-boot experience cache. `runner.elf` then exits and
   `app.js` triggers a `window.close()` fallback when done.

When `payload.deduplicate` is enabled (the default), the launcher skips spawning
when a process matching `payload.process_name` (e.g. `kstuff.elf`) already
exists, so opening the homescreen app again does not start a duplicate instance.

The installation and dispatch flow is fully automated:

1. The installer page loads. On all supported firmwares (3.00–13.60), caching
   starts immediately without user intervention or manual exploit pickers.
2. The server withholds `manifest="/cache.appcache"` only when the requesting
   firmware is unsupported, stopping AppCache before it begins. Supported
   firmwares are served with the attribute immediately.
3. The modular files are downloaded individually into AppCache.
4. Once the cache completes, the page checks the `__complete__` marker and calls
   `/install` to create the `WKKS00001` homescreen shortcut. Because the
   profiles configure `display_location = 138` (Games tab) and
   `sort_priority = 50` (first slot), the installer also synchronizes only
   `WKKS00001`'s rows in `app.db` and `appinfo.db` (`src/home_placement.c`)
   using a pinned Public Domain SQLite amalgamation downloaded on demand
   (`tools/download_sqlite.sh`). When `configure_local_dns` is enabled, `/install`
   also calls `wkal_local_dns_apply()` (`src/local_dns.c`) once to configure the
   active `NET_01_10` profile and kernel resolver to `127.0.0.1` for `nanoDNS`
   without touching DNS on later homescreen launches. If ShadowMount+'s
   `FAKE10101` shortcut or `/user/data/shadowmount/smp_icon.png` already exist
   from an earlier installation, `/install` also calls `wkal_shell_icon_sync()`
   (`src/shell_icon_sync.c`) to update `icon0.png`, re-register `FAKE10101` via
   `SceAppInstUtil`, sync `/user/appmeta/FAKE10101/icon0.png`, and refresh the
   notification icon.
5. On subsequent launches from the homescreen, the pointer page (`/app/index.html`)
   checks cache completeness and navigates directly to `/app/<version>/index.html`.

The server's only selection logic is deciding per request whether to include the
`manifest="/cache.appcache"` attribute on `/index.html`. It stores no selection state
in memory or C variables.

The Wobkot adapter rejects unsupported firmware before running WebKit. The active
WebKit/Relapse range is 3.00–13.60. The former Poops and Lua layers are not
packaged (intentionally omitted for code simplicity; Wobkot Relapse runs fully
offline).

## Build

The build stages the upstream remote-loader sources without modifying the
submodule:

- `make page`: verify/download the active profile's payload(s), build its
  embedded one-shot launcher (`tools/build_launcher.sh`), then stage only
  remote-loader's Wobkot glue/runtime, `kexp`, the silent `app.js` runner, and
  the launcher into `build/autoloader/`.
- `make all`: stage the installer page, stable pointer and generated HTML;
  generate a compressed C registry and AppCache manifest; compile
  `installer.elf` with the PS5 SDK (linking the SQLite amalgamation for
  Games-tab placement and surgical AppCache cleanup). The native build replaces
  the shared WebKit cleaner with `src/webkit_cleaner.c`, which closes
  `SceNKWebProcess` first (via `src/main.c`) and surgically deletes only the
  active installer's loopback origin (`http_127.0.0.1_<port>` /
  `http_localhost_<port>`) from `appcache/ApplicationCache.db` using SQLite
  (with `lstat()` symlink refusal, bounded paths, and corrupt-DB-only fallback)
  so other WebKit shortcuts and cookies are never wiped. `build_release.sh`
  builds the `ps5-nano-jb-sdk` image
  directly from `third_party/ps5-webkit-remote-loader/Dockerfile.sdk`.
- `make dev`: serve the generated page on `localhost:8123`.
- `make clean`: remove generated pages, registry and unversioned artifacts;
  retain verified downloads in `build/deps/` for offline rebuilds.

`frontend/autoloader/style.css` and `app.js` keep the homescreen browser
window silent and blank (no on-screen console, HUD, progress bar, or footer),
invoke Wobkot directly without remote-loader's socket/queue modules, and trigger
a `window.close()` fallback when done. No external web resources are required
after the AppCache installation completes.

The unified profile lives in `profiles/nano-jb.json` and is resolved by
`tools/profile_config.py` (selected via `PROFILE`, default `nano-jb`). It
declares `companion_installer` pointing to the pinned, SHA-256-verified
`nano-store-shortcut_v*.elf` release from `victorgmbraga/ps5-nano-store`.
`tools/gen_companion_asset.py` embeds that companion ELF inside `installer.elf`
only (never inside the homescreen AppCache / `nano-jb-launcher.elf`). After
**Nano JB** finishes installing, closing `SceNKWebProcess`, and stopping MHD on
`:18182`, `src/companion_install.c` checks `/user/app/WKMG00001/sce_sys/nano_meta.txt`
and spawns the embedded **Nano Store** installer via `elfldr_spawn()` whenever
`WKMG00001` is missing, legacy (`ps5-nano-loader` / `nano-manager`), or older
than the bundled version — skipping automatically when an equal or newer
**Nano Store** is already installed so it never downgrades.

The stable and pre-release workflows share one build and publish workflow
(`.github/workflows/build-release.yml`). Pushes to `main` automatically build
and publish a sequential release (`v1`, `v2`, ...) containing the unified
installer (`nano-jb_vN.elf`) and `manifest.json`.

## Offline installation

The installer serves on `127.0.0.1:18182` only (distinct from upstream's
`18181`). Action routes (`/install`, `/exit`, and `/clear-webkit-data`) require
a `POST` with `X-WKALI-Request: 1`; CORS is limited to the loopback installer
origin. On all supported firmwares (3.00–13.60), caching begins immediately in a
blank browser window without manual selection prompts or on-screen UI. Once
caching completes (`cached`, `noupdate`, or `updateready`), the page validates
the version marker, calls `/install` to create the homescreen shortcut, and
closes the browser automatically (`window.close()` plus the native
`wkal_close_browser()` call in `src/main.c`). On a mid-download cache error or
incomplete marker during the first attempt, the installer silently triggers a
single `/clear-webkit-data` self-heal and re-launches with `?retry=1`;
persistent failures call `/exit`, close the browser, and post a native PS5
failure notification.

The cache layout is:

```text
/index.html                  installer/cache entry (silent)
/cache.appcache              generated manifest
/app/index.html              stable homescreen pointer (silent)
/app/<version>/index.html    homescreen page (orchestrator + launcher, silent)
/app/<version>/__complete__  version marker, last in CACHE
```

The pointer checks the marker before navigating, then navigates to
`/app/<version>/index.html`. Partial cache downloads cannot start the app. The
HTTP server serves the modular files verbatim and withholds the installer's
manifest attribute only when the requesting firmware is unsupported.

`SIMULATE=1|2` and `tools/build_cache_corruption_test_elfs.sh` are available for
hardware testing of failed-cache repair.

## Verification

`make test-native` runs remote-loader's common native helper tests on Linux (or
inside the SDK container). PS5 services are stubbed and all `/user` filesystem
operations are redirected into a temporary tree.

`make test` runs all offline suites:

- `tools/test_profiles.py` — validates all checked-in `profiles/*.json`,
  `variant_of` identity matching, collision guards against upstream
  `WKAL00001`/`18181`, PNG validation, update checker matching, sequential
  versioning, and end-to-end staging.
- `tools/test_modular_build.py` — verifies a clean Wobkot/Relapse staging tree
  with no Poops or Lua runtime and no on-screen logs/HUD.
- `tools/test_http_policy.py` — checks the loopback server's origin allow-list
  and POST-only action gate.
- `tools/test_webkit_cleaner.py` — checks surgical per-origin SQLite cleanup of
  `ApplicationCache.db` (preserving sibling origins, cookies, and resource-load
  statistics), symlink/path-traversal refusal, and corrupt-DB-only fallback.
- `tools/test_browser_close.py` — verifies `SceNKWebProcess` detection,
  `wkal_wait_browser_closed()` polling, and `libSceShellUIUtil` home-navigation
  close flow.
- `tools/test_combo_runner.py` — compiles and runs host unit tests for
  compressed sequential multi-payload execution, deduplication, retry-on-early-exit,
  delays, and required-step failure aborting.
- `tools/test_elfldr_loopback.py` — compiles and runs host unit tests for
  `launcher/elfldr_loopback_proto.c`: `127.0.0.1:9021` loopback binding, raw
  ELF64 (standard, trailing sections, and stripped) and SELF framing, `file:/`
  URI parsing (`args`/`pipe`), HTTP and `http(s)://` rejection, and size/bounds
  guards.
- `tools/test_shellcore_guard.py` — checks the `SceShellCore` signature matcher.
- `tools/test_shellui_hide.py` — validates the RAM-only `SceShellUI` hider's
  Title ID gate, SQL `WHERE` rewriter, XOM-safe jumps, prologue validator,
  `evf_wait` stub matcher, and ECMA-335 CLI parser.
- `tools/test_home_placement.py` — validates Games-tab placement
  (`displayLocation` / `sortPriority`) helpers and SQLite `app.db`/`appinfo.db`
  synchronization fixtures.
- `tools/test_local_dns.py` — validates `NET_01_10` / legacy `NET_IP_*` RegMgr
  key math, safe write ordering, secondary DNS leak guard, and kernel DNS updates.
- `tools/test_companion_install.py` — checks companion version parsing,
  install/upgrade/no-downgrade/repair policy, and compressed asset embedding.
- `tools/test_shell_icon.py` — verifies embedded 512×512 PNG patching inside
  payload ELFs (`tools/patch_elf_icon.py`) and existing-install homescreen,
  `appmeta`, and notification icon synchronization (`src/shell_icon_sync.c`).
- `tools/test_manifest.py` — validates generated release `manifest.json`
  digests, URLs, and PS5 Nano Store field-size contracts.
- `tools/test_installer.js` & `tools/test_selection_flow.js` — verify the silent
  installer page, cache events, marker gate, firmware gating, browser auto-close,
  and pointer redirection.

None of this can establish exploit reliability; that needs a PS5 hardware run.
