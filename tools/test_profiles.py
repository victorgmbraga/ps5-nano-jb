#!/usr/bin/env python3
"""Verify build profile validation, isolation, and multi-shortcut generation."""

import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(ROOT, "tools")
LOADER = os.path.join(ROOT, "third_party", "ps5-webkit-remote-loader")
sys.path.insert(0, TOOLS)

import check_updates
import gen_version
import profile_config


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def expect_profile_error(fn, label):
    try:
        fn()
    except profile_config.ProfileError:
        return
    raise AssertionError(f"Expected ProfileError for {label}")


def main():
    # 1. Checked-in profile must validate cleanly and avoid upstream collisions.
    checked_in = profile_config.validate_all_profiles()
    checked_in_ids = {p["id"] for p in checked_in}
    require(checked_in_ids == {"nano-jb"}, f"unexpected checked-in profiles: {sorted(checked_in_ids)}")

    default = profile_config.load_profile(env={})
    require(default["id"] == "nano-jb", f"expected default profile nano-jb, got {default['id']}")
    require(default["app_name"] == "Nano JB", f"unexpected app_name: {default['app_name']}")
    require(default["title_id"] == "WKKS00001", f"unexpected title_id: {default['title_id']}")
    require(default["port"] == 18182, f"unexpected port: {default['port']}")
    require(default["thread_name"] == "wkks.elf", f"unexpected thread_name: {default['thread_name']}")
    require(default["elf_prefix"] == "nano-jb", f"unexpected elf_prefix: {default['elf_prefix']}")
    require(default["display_location"] == 138, f"unexpected display_location: {default['display_location']}")
    require(default["sort_priority"] == 50, f"unexpected sort_priority: {default['sort_priority']}")
    require(default["hide_after_launch"] is True, "nano-jb must enable hide_after_launch")
    require(default["configure_local_dns"] is True, "nano-jb must enable configure_local_dns")
    require(default["local_elfldr"] is True, "nano-jb must enable local_elfldr")
    require(len(default["payloads"]) == 3, f"expected 3 payloads, got {len(default['payloads'])}")
    require(default["payloads"][0]["process_name"] == "kstuff.elf" and default["payloads"][0]["delay_after_ms"] == 5000,
            "unexpected kstuff-ng step in nano-jb")
    require(
        default["payloads"][1]["repo"] == "drakmor/ShadowMountPlus"
        and default["payloads"][1]["asset"] == "ShadowMountPlus_1.17beta13b.zip"
        and default["payloads"][1]["archive_member"] == "shadowmountplus.elf"
        and os.path.basename(default["payloads"][1]["dest"]) == "shadowmountplus.elf"
        and default["payloads"][1]["retry_on_early_exit"] is True
        and default["payloads"][1]["verify_ms"] == 1000,
        "unexpected ShadowMountPlus step in nano-jb",
    )
    si = default.get("shell_icon")
    require(si is not None, "nano-jb must configure shell_icon for ShadowMountPlus")
    require(si["title_id"] == "FAKE10101", f"unexpected shell_icon title_id: {si['title_id']}")
    require(
        os.path.basename(si["icon_path"]) == "shadowmount-plus-icon.svg",
        f"unexpected shell_icon icon_path: {si['icon_path']}",
    )
    require(
        si["notify_icon_path"] == "/user/data/shadowmount/smp_icon.png",
        f"unexpected shell_icon notify_icon_path: {si['notify_icon_path']}",
    )
    require(
        default["payloads"][2]["repo"] == "drakmor/nanoDNS"
        and default["payloads"][2]["asset"] == "nanodns.elf"
        and default["payloads"][2]["retry_on_early_exit"] is True
        and default["payloads"][2]["verify_ms"] == 1000,
        "unexpected nanoDNS step in nano-jb",
    )

    comp = default.get("companion_installer")
    require(comp is not None, "nano-jb must configure companion_installer for Nano Store")
    require(comp["name"] == "Nano Store" and comp["profile_id"] == "nano-store", "unexpected companion name/profile_id")
    require(comp["title_id"] == "WKMG00001" and comp["thread_name"] == "wkmn.elf", "unexpected companion identity")
    require(comp["repo"] == "victorgmbraga/ps5-nano-store" and bool(comp["sha256"]), "unexpected companion repo/sha256")

    # Legacy KSTUFF_TAG override drops the old pinned SHA-256 unless explicitly provided,
    # and behavior flags / COMPANION_INSTALLER=0 override cleanly.
    overridden = profile_config.load_profile(
        "nano-jb",
        env={
            "KSTUFF_TAG": "v9.99",
            "HIDE_AFTER_LAUNCH": "0",
            "DISPLAY_LOCATION": "0",
            "SORT_PRIORITY": "0",
            "CONFIGURE_LOCAL_DNS": "0",
            "LOCAL_ELFLDR": "0",
            "COMPANION_INSTALLER": "0",
        },
    )
    require(overridden["payload"]["tag"] == "v9.99", "KSTUFF_TAG override failed")
    require(overridden["payload"]["sha256"] == "", "stale SHA-256 must be cleared on tag override")
    require(overridden["hide_after_launch"] is False, "HIDE_AFTER_LAUNCH=0 env override failed")
    require(overridden["display_location"] is None, "DISPLAY_LOCATION=0 env override failed")
    require(overridden["sort_priority"] is None, "SORT_PRIORITY=0 env override failed")
    require(overridden["configure_local_dns"] is False, "CONFIGURE_LOCAL_DNS=0 env override failed")
    require(overridden["local_elfldr"] is False, "LOCAL_ELFLDR=0 env override failed")
    require(overridden["companion_installer"] is None, "COMPANION_INSTALLER=0 env override failed")

    # Verify default nano-jb param.json includes displayLocation=138
    kstuff_param = json.loads(gen_version.render_param_json(default, {"title": "0.9.1", "custom": ""}).decode("utf-8"))
    require(kstuff_param.get("displayLocation") == 138, "nano-jb param.json must set displayLocation=138")
    require(kstuff_param.get("applicationCategoryType") == 65536, "nano-jb param.json must keep applicationCategoryType=65536")

    with tempfile.TemporaryDirectory(prefix="wkal-profiles-") as tmp:
        # 2. Custom local-payload profile end-to-end (header, param.json, deps, page, registry).
        payload_bytes = b"\x7fELFdummy-custom-payload"
        payload_sha = hashlib.sha256(payload_bytes).hexdigest()
        local_payload = os.path.join(tmp, "custom-jb.elf")
        with open(local_payload, "wb") as f:
            f.write(payload_bytes)

        custom_profile_path = os.path.join(tmp, "custom-jb.json")
        custom_data = {
            "id": "custom-jb",
            "app_name": "Custom & JB '26",
            "title_id": "WKCJ00001",
            "port": 19183,
            "thread_name": "wkcj.elf",
            "icon": "assets/kstuff-ng-icon.svg",
            "payload": {
                "name": "custom-jb",
                "process_name": "custom.elf",
                "path": local_payload,
                "sha256": payload_sha,
                "deduplicate": False,
            },
        }
        with open(custom_profile_path, "w", encoding="utf-8") as f:
            json.dump(custom_data, f)

        custom = profile_config.load_profile(custom_profile_path, env={})
        require(custom["id"] == "custom-jb", "custom id mismatch")
        require(custom["port"] == 19183, "custom port mismatch")
        require(custom["elf_prefix"] == "nano-jb-custom-jb", "default custom elf_prefix mismatch")
        require(custom["launcher_name"] == "custom-jb-launcher.elf", "custom launcher_name mismatch")
        require(custom["payload"]["source"] == "local", "expected local payload source")
        require(custom["payload"]["deduplicate"] is False, "expected deduplicate=False")

        # Generated C profile header and Make vars
        header_path = os.path.join(tmp, "wkali_profile.h")
        changed = profile_config.sync_profile_header(custom, dest=header_path)
        require(changed is True, "first sync_profile_header should write file")
        require(
            profile_config.sync_profile_header(custom, dest=header_path) is False,
            "second sync_profile_header should be a no-op",
        )
        mk_path = os.path.join(tmp, "profile.mk")
        require(profile_config.sync_make_vars(custom, dest=mk_path) is True, "first sync_make_vars should write")
        require(profile_config.sync_make_vars(custom, dest=mk_path) is False, "second sync_make_vars should be no-op")
        with open(mk_path, encoding="utf-8") as f:
            mk_txt = f.read()
        require("PROFILE_ID := custom-jb\n" in mk_txt, "PROFILE_ID missing in profile.mk")
        require("PAYLOAD_BINS :=" in mk_txt, "PAYLOAD_BINS missing in profile.mk")
        require("PAYLOAD_DEPS_STAMP :=" in mk_txt, "PAYLOAD_DEPS_STAMP missing in profile.mk")
        require("PAYLOAD_LAUNCHER_NAME := custom-jb-launcher.elf\n" in mk_txt, "PAYLOAD_LAUNCHER_NAME missing in profile.mk")
        with open(header_path, encoding="utf-8") as f:
            hdr = f.read()
        for snippet in (
            '#define WKAL_PROFILE_ID "custom-jb"',
            '#define WKAL_APP_NAME "Custom & JB \'26"',
            '#define WKAL_TITLE_ID "WKCJ00001"',
            "#define WKALI_PORT 19183",
            '#define WKALI_THREAD_NAME "wkcj.elf"',
            '#define WKAL_PAYLOAD_NAME "custom-jb"',
            '#define WKAL_PAYLOAD_PROCESS_NAME "custom.elf"',
            "#define WKAL_PAYLOAD_DEDUP 0",
            "#define WKAL_PAYLOAD_COUNT 1",
            "#define WKAL_DISPLAY_LOCATION 0",
            "#define WKAL_SORT_PRIORITY 0",
            "#define WKAL_HIDE_AFTER_LAUNCH 0",
            "#define WKAL_CONFIGURE_LOCAL_DNS 0",
            "#define WKAL_LOCAL_ELFLDR 0",
            "#define WKAL_HAS_COMPANION_INSTALLER 0",
            "#define WKAL_HAS_SHELL_ICON 0",
        ):
            require(snippet in hdr, f"missing in generated wkali_profile.h: {snippet}")

        # Generated param.json (no base version in homescreen menu title)
        param_bytes = gen_version.render_param_json(custom, {"title": "0.9.1", "custom": ""})
        param = json.loads(param_bytes.decode("utf-8"))
        require(param["titleId"] == "WKCJ00001", "param.json titleId mismatch")
        require("displayLocation" not in param, "default custom param.json must omit displayLocation")
        require(
            param["deeplinkUri"] == "http://127.0.0.1:19183/app/index.html",
            "param.json deeplinkUri mismatch",
        )
        require(
            param["localizedParameters"]["en-US"]["titleName"] == "Custom & JB '26",
            "param.json titleName must omit base version",
        )
        param_custom = json.loads(
            gen_version.render_param_json(custom, {"title": "0.9.1-test", "custom": "test"}).decode("utf-8")
        )
        require(
            param_custom["localizedParameters"]["en-US"]["titleName"] == "Custom & JB '26 (test)",
            "param.json titleName should keep explicit custom suffix without base version",
        )

        # download_deps.sh local payload verification (good and bad SHA-256)
        env = os.environ.copy()
        env["PROFILE"] = custom_profile_path
        subprocess.run(["bash", os.path.join(TOOLS, "download_deps.sh")], cwd=ROOT, env=env, check=True)

        bad_env = env.copy()
        bad_env["PAYLOAD_SHA256"] = "0" * 64
        bad_run = subprocess.run(
            ["bash", os.path.join(TOOLS, "download_deps.sh")],
            cwd=ROOT,
            env=bad_env,
            capture_output=True,
            text=True,
        )
        require(bad_run.returncode != 0, "download_deps.sh must reject mismatched local payload SHA-256")

        # Modular page + file registry generation with custom profile
        page_dir = os.path.join(tmp, "page")
        launcher_dummy = os.path.join(tmp, "custom-jb-launcher.elf")
        with open(launcher_dummy, "wb") as f:
            f.write(b"\x7fELFlauncher")
        subprocess.run(
            [
                sys.executable,
                os.path.join(TOOLS, "build_modular_page.py"),
                "--output-dir", page_dir,
                "--loader-dir", LOADER,
                "--version", "0.9.1-test",
                "--build-time", "2026-12-17 UTC",
                "--profile", custom_profile_path,
                "--elfldr-bin", launcher_dummy,
            ],
            cwd=ROOT,
            check=True,
        )
        with open(os.path.join(page_dir, "index.html"), encoding="utf-8") as f:
            page_html = f.read()
        require("Custom &amp; JB &#x27;26 v0.9.1-test" in page_html, "HTML title not escaped properly")
        require('appName: "Custom & JB \'26"' in page_html, "JS appName missing in autoloader index")
        require('payloadName: "custom-jb"' in page_html, "JS payloadName missing in autoloader index")
        require('ELFLDR_ELF: "shared/custom-jb-launcher.elf"' in page_html, "custom launcher filename missing")
        require("kstuff-ng" not in page_html, "kstuff-ng leaked into custom profile page")

        stage_dir = os.path.join(tmp, "dist")
        os.makedirs(os.path.join(stage_dir, "app", "0.9.1-test"))
        shutil.copy2(os.path.join(ROOT, "frontend", "installer-page", "index.html"), os.path.join(stage_dir, "index.html"))
        shutil.copy2(os.path.join(ROOT, "frontend", "pointer", "index.html"), os.path.join(stage_dir, "app", "index.html"))
        shutil.copytree(page_dir, os.path.join(stage_dir, "app", "0.9.1-test"), dirs_exist_ok=True)

        reg_env = env.copy()
        reg_env["BUILD_VERSION"] = "0.9.1-test"
        reg_h = os.path.join(tmp, "file_registry.h")
        reg_c = os.path.join(tmp, "file_registry.c")
        subprocess.run(
            [sys.executable, os.path.join(TOOLS, "gen_file_registry.py"), stage_dir, reg_h, reg_c],
            cwd=ROOT,
            env=reg_env,
            check=True,
        )
        with open(os.path.join(stage_dir, "cache.appcache"), encoding="utf-8") as f:
            manifest = f.read()
        require("# Custom & JB '26 v0.9.1-test" in manifest, "custom app_name missing from AppCache manifest")
        require("/app/0.9.1-test/shared/custom-jb-launcher.elf" in manifest, "custom launcher missing from manifest")

        # 2b. Multi-payload combo profile + variant_of validation and download_deps.sh
        payload2_bytes = b"\x7fELFdummy-second-payload"
        payload2_sha = hashlib.sha256(payload2_bytes).hexdigest()
        local_payload2 = os.path.join(tmp, "second.elf")
        with open(local_payload2, "wb") as f:
            f.write(payload2_bytes)

        combo_profile_path = os.path.join(tmp, "combo.json")
        combo_data = {
            "id": "combo-test",
            "variant_of": "custom-jb",
            "app_name": "Combo Test",
            "title_id": "WKCJ00001",
            "port": 19183,
            "thread_name": "wkcj.elf",
            "icon": "assets/kstuff-ng-icon.svg",
            "payloads": [
                {
                    "name": "custom-jb",
                    "process_name": "custom.elf",
                    "path": local_payload,
                    "sha256": payload_sha,
                    "delay_after_ms": 1200,
                },
                {
                    "name": "second",
                    "process_name": "second.elf",
                    "path": local_payload2,
                    "sha256": payload2_sha,
                    "required": False,
                },
            ],
        }
        with open(combo_profile_path, "w", encoding="utf-8") as f:
            json.dump(combo_data, f)

        combo = profile_config.load_profile(combo_profile_path, env={})
        require(len(combo["payloads"]) == 2, "expected 2 payloads in combo profile")
        require(combo["payloads"][0]["delay_after_ms"] == 1200, "combo delay_after_ms mismatch")
        require(combo["payloads"][1]["required"] is False, "combo required=False mismatch")
        combo_hdr = profile_config.header_text(combo)
        require("#define WKAL_PAYLOAD_COUNT 2\n" in combo_hdr, "WKAL_PAYLOAD_COUNT=2 missing")

        combo_env = os.environ.copy()
        combo_env["PROFILE"] = combo_profile_path
        subprocess.run(["bash", os.path.join(TOOLS, "download_deps.sh")], cwd=ROOT, env=combo_env, check=True)

        # Bad combo variants: both payload & payloads, duplicate process_name
        bad_both = os.path.join(tmp, "bad_both.json")
        with open(bad_both, "w", encoding="utf-8") as f:
            json.dump({**combo_data, "payload": combo_data["payloads"][0]}, f)
        expect_profile_error(lambda: profile_config.load_profile(bad_both, env={}), "both payload and payloads")

        bad_dup_proc = os.path.join(tmp, "bad_dup_proc.json")
        dup_combo = json.loads(json.dumps(combo_data))
        dup_combo["payloads"][1]["process_name"] = "custom.elf"
        with open(bad_dup_proc, "w", encoding="utf-8") as f:
            json.dump(dup_combo, f)
        expect_profile_error(lambda: profile_config.load_profile(bad_dup_proc, env={}), "duplicate combo process_name")

        # variant_of directory checks: valid match passes, mismatched port/missing base fails
        var_dir = os.path.join(tmp, "variants")
        os.makedirs(var_dir)
        with open(os.path.join(var_dir, "custom-jb.json"), "w", encoding="utf-8") as f:
            json.dump(custom_data, f)
        with open(os.path.join(var_dir, "combo.json"), "w", encoding="utf-8") as f:
            json.dump(combo_data, f)
        require(len(profile_config.validate_all_profiles(var_dir)) == 2, "valid variant_of should pass")

        bad_var_port = json.loads(json.dumps(combo_data))
        bad_var_port["port"] = 19199
        with open(os.path.join(var_dir, "combo.json"), "w", encoding="utf-8") as f:
            json.dump(bad_var_port, f)
        expect_profile_error(lambda: profile_config.validate_all_profiles(var_dir), "variant_of mismatched port")

        bad_var_base = json.loads(json.dumps(combo_data))
        bad_var_base["variant_of"] = "missing-base"
        with open(os.path.join(var_dir, "combo.json"), "w", encoding="utf-8") as f:
            json.dump(bad_var_base, f)
        expect_profile_error(lambda: profile_config.validate_all_profiles(var_dir), "variant_of unknown base")

        # 3. Negative validation checks
        def write_variant(name, mutate):
            d = json.loads(json.dumps(custom_data))
            mutate(d)
            p = os.path.join(tmp, name)
            with open(p, "w", encoding="utf-8") as f:
                json.dump(d, f)
            return p

        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_tid.json", lambda d: d.update(title_id="bad")), env={}),
            "invalid title_id",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_port.json", lambda d: d.update(port=80)), env={}),
            "privileged port",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_thread.json", lambda d: d.update(thread_name="waytoolongthreadname.elf")), env={}),
            "overlong thread_name",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_sha.json", lambda d: d["payload"].update(sha256="xyz")), env={}),
            "invalid sha256",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_hide.json", lambda d: d.update(hide_after_launch="maybe")), env={}),
            "invalid hide_after_launch",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_local_dns.json", lambda d: d.update(configure_local_dns="maybe")), env={}),
            "invalid configure_local_dns",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_local_elfldr.json", lambda d: d.update(local_elfldr="maybe")), env={}),
            "invalid local_elfldr",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(
                write_variant(
                    "dup_local_elfldr.json",
                    lambda d: (d.update(local_elfldr=True), d["payload"].update(process_name="elfldr.elf")),
                ),
                env={},
            ),
            "local_elfldr colliding with explicit elfldr.elf payload",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_disp.json", lambda d: d.update(display_location=70000)), env={}),
            "out-of-range display_location",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(write_variant("bad_sort.json", lambda d: d.update(sort_priority=1000)), env={}),
            "out-of-range sort_priority",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(
                write_variant(
                    "bad_shell_icon_tid.json",
                    lambda d: d["payload"].update(
                        shell_icon={"title_id": "WKCJ00001", "icon": "assets/shadowmount-plus-icon.svg"}
                    ),
                ),
                env={},
            ),
            "shell_icon title_id colliding with own title_id",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(
                write_variant(
                    "bad_shell_icon_notify.json",
                    lambda d: d["payload"].update(
                        shell_icon={
                            "title_id": "FAKE10101",
                            "icon": "assets/shadowmount-plus-icon.svg",
                            "notify_icon_path": "/etc/passwd",
                        }
                    ),
                ),
                env={},
            ),
            "shell_icon notify_icon_path outside /user/data/",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(
                write_variant(
                    "bad_zip_member_ext.json",
                    lambda d: d.update(
                        payload={
                            "name": "zip-bad",
                            "process_name": "zip.elf",
                            "repo": "example/zip-bad",
                            "tag": "v1",
                            "asset": "payload.elf",
                            "archive_member": "payload.elf",
                            "sha256": "a" * 64,
                        }
                    ),
                ),
                env={},
            ),
            "archive_member on non-zip asset",
        )
        expect_profile_error(
            lambda: profile_config.load_profile(
                write_variant(
                    "bad_zip_member_traversal.json",
                    lambda d: d.update(
                        payload={
                            "name": "zip-trav",
                            "process_name": "zip.elf",
                            "repo": "example/zip-trav",
                            "tag": "v1",
                            "asset": "payload.zip",
                            "archive_member": "../evil.elf",
                            "asset_sha256": "b" * 64,
                            "sha256": "a" * 64,
                        }
                    ),
                ),
                env={},
            ),
            "path traversal archive_member",
        )

        # Collision checks in validate_all_profiles
        col_dir = os.path.join(tmp, "collisions")
        os.makedirs(col_dir)
        upstream_collision = json.loads(json.dumps(custom_data))
        upstream_collision["title_id"] = "WKAL00001"
        with open(os.path.join(col_dir, "a.json"), "w", encoding="utf-8") as f:
            json.dump(upstream_collision, f)
        expect_profile_error(
            lambda: profile_config.validate_all_profiles(col_dir),
            "upstream title_id collision",
        )

        upstream_port_col = json.loads(json.dumps(custom_data))
        upstream_port_col["port"] = 18181
        with open(os.path.join(col_dir, "a.json"), "w", encoding="utf-8") as f:
            json.dump(upstream_port_col, f)
        expect_profile_error(
            lambda: profile_config.validate_all_profiles(col_dir),
            "upstream port collision",
        )

        # Duplicate port across two profiles
        with open(os.path.join(col_dir, "a.json"), "w", encoding="utf-8") as f:
            json.dump(custom_data, f)
        second = json.loads(json.dumps(custom_data))
        second["id"] = "other"
        second["title_id"] = "WKOT00001"
        second["thread_name"] = "wkot.elf"
        with open(os.path.join(col_dir, "b.json"), "w", encoding="utf-8") as f:
            json.dump(second, f)
        expect_profile_error(
            lambda: profile_config.validate_all_profiles(col_dir),
            "duplicate port between two profiles",
        )

        # 4. PNG icon validation (512x512, 8-bit RGB/RGBA, non-interlaced)
        def write_png(name, w, h, bit_depth, color_type, interlace=0):
            p = os.path.join(tmp, name)
            ihdr = struct.pack(">IIBBBBB", w, h, bit_depth, color_type, 0, 0, interlace)
            with open(p, "wb") as f:
                f.write(b"\x89PNG\r\n\x1a\n" + struct.pack(">I4s", 13, b"IHDR") + ihdr + b"\x00\x00\x00\x00")
            return p

        good_rgba = write_png("good_rgba.png", 512, 512, 8, 6, 0)
        good_rgb = write_png("good_rgb.png", 512, 512, 8, 2, 0)
        profile_config.validate_png_icon(good_rgba)
        profile_config.validate_png_icon(good_rgb)

        bad_size = write_png("bad_size.png", 256, 256, 8, 6, 0)
        bad_pal = write_png("bad_pal.png", 512, 512, 4, 3, 0)
        bad_interlaced = write_png("bad_interlaced.png", 512, 512, 8, 6, 1)
        expect_profile_error(lambda: profile_config.validate_png_icon(bad_size), "wrong PNG dimensions")
        expect_profile_error(lambda: profile_config.validate_png_icon(bad_pal), "4-bit paletted PNG")
        expect_profile_error(lambda: profile_config.validate_png_icon(bad_interlaced), "interlaced PNG")

        # 5. Update checker matching logic (exact asset, date-stamped fallback, markdown)
        mock_releases = [
            {
                "tag_name": "v2.0",
                "draft": True,
                "html_url": "https://example.invalid/draft",
                "assets": [{"name": "kstuff.elf", "digest": "sha256:" + "a" * 64}],
            },
            {
                "tag_name": default["payload"]["tag"],
                "draft": False,
                "html_url": "https://example.invalid/current",
                "published_at": "2026-12-16T00:00:00Z",
                "assets": [{"name": default["payload"]["asset"], "digest": "sha256:" + default["payload"]["sha256"]}],
            },
        ]
        res_same = check_updates.compare_profile_release(default, mock_releases)
        require(res_same["update_available"] is False and res_same["status"] == "up-to-date", "expected up-to-date")

        mock_versioned_profile = {
            "id": "versioned-sample",
            "app_name": "Versioned Sample",
            "payload": {
                "name": "versioned-sample",
                "repo": "example/versioned-sample",
                "tag": "v1.17",
                "asset": "sample-v1.17.elf",
                "sha256": "e" * 64,
            },
            "payloads": [
                {
                    "name": "versioned-sample",
                    "repo": "example/versioned-sample",
                    "tag": "v1.17",
                    "asset": "sample-v1.17.elf",
                    "sha256": "e" * 64,
                }
            ],
        }
        mock_reused = [
            {
                "tag_name": "v1.99",
                "draft": False,
                "html_url": "https://example.invalid/reused",
                "published_at": "2026-12-30T00:00:00Z",
                "assets": [
                    {"name": "sample-v1.99.elf.sha256"},
                    {"name": "sample-v1.99.elf", "digest": "sha256:" + "e" * 64},
                ],
            }
        ]
        res_reused = check_updates.compare_profile_release(mock_versioned_profile, mock_reused)
        require(res_reused["update_available"] is False and res_reused["status"] == "up-to-date", "identical binary across tags should be up-to-date")

        mock_dated = [
            {
                "tag_name": "v1.18",
                "draft": False,
                "html_url": "https://example.invalid/new",
                "published_at": "2026-12-31T00:00:00Z",
                "assets": [
                    {"name": "sample-v1.18.elf.sha256"},
                    {"name": "sample-v1.18.elf", "digest": "sha256:" + "b" * 64},
                ],
            }
        ]
        res_new = check_updates.compare_profile_release(mock_versioned_profile, mock_dated)
        require(res_new["update_available"] is True and res_new["latest_tag"] == "v1.18", "expected update detected")
        md = check_updates.format_markdown([res_same, res_new])
        require("Up to date" in md and "Update available" in md, "unexpected markdown output")

        # Multi-ELF release with a helper binary must still match version-stamped main ELF
        mock_multi_elf_update = [
            {
                "tag_name": "v1.18",
                "draft": False,
                "html_url": "https://example.invalid/multi-v1.18",
                "published_at": "2026-12-31T00:00:00Z",
                "assets": [
                    {"name": "helper-tool.elf", "digest": "sha256:" + "c" * 64},
                    {"name": "sample-v1.18.elf", "digest": "sha256:" + "d" * 64},
                ],
            }
        ]
        res_multi = check_updates.compare_profile_release(mock_versioned_profile, mock_multi_elf_update)
        require(
            res_multi["update_available"] is True
            and res_multi["latest_tag"] == "v1.18"
            and res_multi["latest_asset"] == "sample-v1.18.elf",
            f"multi-ELF versioned update detection failed: {res_multi}",
        )

        # Multi-payload combo update report labels entries as "<profile>/<payload>"
        # and compares .zip asset digests against asset_sha256.
        mock_sm_rel = [
            {
                "tag_name": default["payloads"][1]["tag"],
                "draft": False,
                "html_url": "https://example.invalid/sm",
                "published_at": "2026-12-22T00:00:00Z",
                "assets": [
                    {
                        "name": default["payloads"][1]["asset"],
                        "digest": "sha256:" + default["payloads"][1]["asset_sha256"],
                    }
                ],
            }
        ]
        res_sm = check_updates.compare_profile_release(default, mock_sm_rel, payload=default["payloads"][1])
        require(
            res_sm["profile"] == "nano-jb/ShadowMountPlus" and res_sm["status"] == "up-to-date",
            f"unexpected combo update check result: {res_sm}",
        )

        mock_sm_next_zip = [
            {
                "tag_name": "1.7beta14",
                "draft": False,
                "html_url": "https://example.invalid/sm-14",
                "published_at": "2026-12-31T00:00:00Z",
                "assets": [
                    {"name": "ShadowMountPlus_1.7beta14.zip", "digest": "sha256:" + "e" * 64}
                ],
            }
        ]
        res_sm_zip = check_updates.compare_profile_release(default, mock_sm_next_zip, payload=default["payloads"][1])
        require(
            res_sm_zip["update_available"] is True and res_sm_zip["latest_asset"] == "ShadowMountPlus_1.7beta14.zip",
            f"zip-to-zip update detection failed: {res_sm_zip}",
        )

        mock_sm_bare_elf = [
            {
                "tag_name": "1.7beta15",
                "draft": False,
                "html_url": "https://example.invalid/sm-15",
                "published_at": "2026-12-31T00:00:00Z",
                "assets": [
                    {"name": "shadowmountplus.elf", "digest": "sha256:" + "f" * 64}
                ],
            }
        ]
        res_sm_elf = check_updates.compare_profile_release(default, mock_sm_bare_elf, payload=default["payloads"][1])
        require(
            res_sm_elf["update_available"] is True and res_sm_elf["latest_asset"] == "shadowmountplus.elf",
            f"zip-to-elf update detection failed: {res_sm_elf}",
        )

        # Companion installer update detection (multi-ELF ps5-nano-store release)
        mock_store_next = [
            {
                "tag_name": "v99",
                "draft": False,
                "html_url": "https://example.invalid/store-v99",
                "published_at": "2026-12-31T00:00:00Z",
                "assets": [
                    {"name": "nano-store_v99.elf", "digest": "sha256:" + "1" * 64},
                    {"name": "nano-store-elfldr_v99.elf", "digest": "sha256:" + "2" * 64},
                    {"name": "nano-store-shortcut_v99.elf", "digest": "sha256:" + "3" * 64},
                ],
            }
        ]
        res_comp = check_updates.compare_profile_release(default, mock_store_next, payload=comp)
        require(
            res_comp["update_available"] is True
            and res_comp["latest_tag"] == "v99"
            and res_comp["latest_asset"] == "nano-store-shortcut_v99.elf",
            f"companion update detection failed: {res_comp}",
        )

        # Independent sequential versioning (v1, v2, v3, ... ignoring upstream semver tags)
        upstream_only = ["v0.8.4", "v0.9.0", "v0.9.1-17064f8", "v0.9.1-pre-8736bec", "v1-pre-abc1234", "vkstuff-shadowmount-2"]
        require(gen_version.parse_sequential_tags(upstream_only) == [], "upstream/non-integer tags must be ignored")
        require(gen_version.resolve_base_version(all_tags=upstream_only, head_tags=[], dirty=False) == "1", "first fork version must be 1")

        # Numeric sorting: v10 > v9 -> next is 11
        seq_tags = upstream_only + ["v1", "v2", "v9", "v10"]
        require(gen_version.parse_sequential_tags(seq_tags) == [1, 2, 9, 10], "numeric tag parsing failed")
        require(gen_version.resolve_base_version(all_tags=seq_tags, head_tags=[], dirty=False) == "11", "next version after v10 must be 11")

        # Clean checkout already tagged v10 reproduces v10; dirty checkout advances to 11
        require(gen_version.resolve_base_version(all_tags=seq_tags, head_tags=["v10"], dirty=False) == "10", "clean tagged HEAD must keep its v<N>")
        require(gen_version.resolve_base_version(all_tags=seq_tags, head_tags=["v10"], dirty=True) == "11", "dirty tagged HEAD must advance to next N")

        stable_clean = gen_version.get_version_info(
            build_type="stable", env={}, all_tags=["v1", "v2"], head_tags=[], git_hash="abc1234", dirty=False
        )
        require(stable_clean["base"] == "3" and stable_clean["full"] == "3", f"unexpected stable version: {stable_clean}")

        stable_dirty = gen_version.get_version_info(
            build_type="stable", env={}, all_tags=["v1", "v2"], head_tags=[], git_hash="abc1234", dirty=True
        )
        require(stable_dirty["full"].startswith("3-dirty-"), f"unexpected dirty stable version: {stable_dirty}")

        dev_clean = gen_version.get_version_info(
            build_type="dev", env={}, all_tags=["v1", "v2"], head_tags=[], git_hash="abc1234", dirty=False
        )
        require(dev_clean["full"] == "3-dev-abc1234", f"unexpected dev version: {dev_clean}")

        pre_clean = gen_version.get_version_info(
            build_type="pre-release", env={}, all_tags=["v1", "v2"], head_tags=[], git_hash="abc1234", dirty=False
        )
        require(pre_clean["full"] == "3-pre-abc1234", f"unexpected pre-release version: {pre_clean}")

        custom_ver = gen_version.get_version_info(
            build_type="stable", env={"CUSTOM_VERSION": "cache-test"}, all_tags=["v1"], head_tags=[], git_hash="abc1234", dirty=False
        )
        require(custom_ver["full"] == "2-cache-test", f"unexpected custom version: {custom_ver}")

        # Unsafe CUSTOM_VERSION / BUILD_VERSION tokens must be rejected.
        for bad_ver in ("../evil", "a/b", "foo'bar", "bad space"):
            failed_ver = False
            try:
                gen_version.get_version_info(
                    build_type="stable", env={"CUSTOM_VERSION": bad_ver}, all_tags=["v1"], head_tags=[], git_hash="abc1234", dirty=False
                )
            except ValueError:
                failed_ver = True
            require(failed_ver, f"expected ValueError for unsafe CUSTOM_VERSION={bad_ver!r}")

        # process_name > 19 chars (FreeBSD/PS5 MAXCOMLEN) must be rejected.
        expect_profile_error(
            lambda: profile_config.load_profile(
                write_variant("bad_proc_len.json", lambda d: d["payload"].update(process_name="a" * 20)),
                env={},
            ),
            "process_name exceeding 19-char kernel limit",
        )

        # HTTP downgrade redirect in check_updates must be refused.
        redir_blocked = False
        try:
            check_updates._HttpsOnlyRedirectHandler().redirect_request(
                None, None, 302, "Found", {}, "http://evil.example/releases"
            )
        except ValueError:
            redir_blocked = True
        require(redir_blocked, "non-HTTPS redirect must be rejected by check_updates")

    print("Profile checks passed: validation, PNG icons, update checker, upstream isolation, custom shortcut staging and collision guards.")


if __name__ == "__main__":
    main()
