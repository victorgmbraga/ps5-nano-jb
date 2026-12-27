# Third-Party Licenses & Notices

This repository (`ps5-nano-jb`) is licensed under the **GNU General Public License v3.0** (`GPL-3.0`); see [LICENSE](LICENSE).

Build profiles under `profiles/*.json` download pinned upstream ELF payloads (verified by SHA-256) at build time and bundle them as standalone executables inside the generated installer ELFs (each spawned in its own separate process via `elfldr_spawn()`; ShadowMount+'s embedded 512×512 PNG icon is replaced in memory at staging time via `tools/patch_elf_icon.py`). Below are the licenses, copyright notices, and corresponding source locations for all third-party components used by this project.

## Submodules, Libraries & Runtime Components

| Component | Upstream Repository | License | Notes |
|---|---|---|---|
| **ps5-nano-store** / **ps5-nano-loader** (companion / parent derivative) | [victorgmbraga/ps5-nano-store](https://github.com/victorgmbraga/ps5-nano-store) | `GPL-3.0` | Companion store & utility shortcut repository (successor to `ps5-nano-loader`) |
| **ps5-webkit-autoloader** (upstream base) | [itsPLK/ps5-webkit-autoloader](https://github.com/itsPLK/ps5-webkit-autoloader) | `GPL-3.0` | Original base installer & repository |
| **ps5-webkit-remote-loader** | [itsPLK/ps5-webkit-remote-loader](https://github.com/itsPLK/ps5-webkit-remote-loader) | `MIT` | `Copyright (c) 2026 itsPLK` |
| **Wobkot** (vendored in remote-loader) | [ufm42/wobkot](https://github.com/ufm42/wobkot) | `MIT` | `Copyright (c) 2026 ufm42` |
| **ps5-elfldr** | [ps5-payload-dev/elfldr](https://github.com/ps5-payload-dev/elfldr) | `GPL-3.0` | `Copyright (C) 2024 John Törnblom` |
| **ps5-payload-sdk** | [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk) | `GPL-3.0` | Toolchain, CRT & libraries (including GNU `libmicrohttpd`, `LGPL-2.1-or-later`) |
| **Relapse-RDR2-Fix** (reference) | [skimasklover/Relapse-RDR2-Fix](https://github.com/skimasklover/Relapse-RDR2-Fix) | `GPL-3.0-or-later` | Independent diagnosis of the `SceShellCore` `SERVICE_ID_ADDCONT_ADD_*` whitespace exception referenced by `launcher/shellcore_guard.c` |
| **ps5-syslang** (reference) | [owendswang/ps5-syslang](https://github.com/owendswang/ps5-syslang) | `GPL-3.0-or-later` | Preserved-context `xsave64`/`xrstor64` thread bootstrap pattern referenced by `launcher/shellui_hide_boot.S` |
| **SQLite** (amalgamation `3.46.1`, downloaded on demand) | [sqlite.org](https://www.sqlite.org/) | `Public Domain` | Embedded SQLite engine linked into `installer.elf` for Games-tab placement (`src/home_placement.c`) and surgical per-origin AppCache cleanup (`src/webkit_cleaner.c`) |

## Embedded Profile Payloads & Companion Installer (Downloaded at Build Time)

### `kstuff-ng` (`profiles/nano-jb.json`)
- **Upstream & Corresponding Source:** [EchoStretch/kstuff-ng](https://github.com/EchoStretch/kstuff-ng) (pinned tag in `profiles/nano-jb.json`)
- **License:** `GPL-3.0`

### `ShadowMountPlus` (`profiles/nano-jb.json`)
- **Upstream & Corresponding Source:** [drakmor/ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) (pinned tag in `profiles/nano-jb.json`)
- **License:** `GPL-3.0`

### `nanoDNS` (`profiles/nano-jb.json`)
- **Upstream & Corresponding Source:** [drakmor/nanoDNS](https://github.com/drakmor/nanoDNS) (pinned tag in `profiles/nano-jb.json`)
- **License:** `GPL-3.0`

### `PS5 Nano Store` companion installer (`profiles/nano-jb.json`)
- **Upstream & Corresponding Source:** [victorgmbraga/ps5-nano-store](https://github.com/victorgmbraga/ps5-nano-store) (pinned `nano-store-shortcut_v*.elf` in `profiles/nano-jb.json`)
- **License:** `GPL-3.0` (see `ps5-nano-store`'s `THIRD_PARTY_NOTICES.md` for embedded Mbed TLS, libcurl, and Mozilla CA notices)

## Trademarks

- **PlayStation** and **PS5** are registered trademarks of Sony Interactive Entertainment Inc. The SVG icon under `assets/` is original artwork created for this project.
