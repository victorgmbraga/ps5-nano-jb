#!/usr/bin/env python3
"""Load, validate, and export build profiles for independent PS5 shortcuts.

Each profile in profiles/<id>.json defines a self-contained homescreen app:
unique PS5 Title ID, unique loopback port (so its HTML5 AppCache does not
overwrite other shortcuts), display name, icon, and one or more embedded ELF
payloads (`payload` for single-payload shortcuts or `payloads` for sequential
combo shortcuts).

Profiles may optionally declare `"variant_of": "<base_id>"` to share the exact
PS5 homescreen identity (`title_id`, `port`, `thread_name`) of a base profile
as mutually exclusive install choices (e.g. `kstuff-ng` vs `kstuff-ng` combos).

Usage:
    profile_config.py --sync-header          # write include/wkali_profile.h if changed
    profile_config.py --write-mk <path>      # write Make variable assignments if changed
    profile_config.py --get <field>          # print one resolved field
    profile_config.py --shell                # emit POSIX shell assignments
    profile_config.py --json                 # print full resolved profile JSON
    profile_config.py --validate-all         # validate all profiles/*.json
    profile_config.py --list                 # list available profile IDs
"""

import argparse
import glob
import json
import os
import re
import shlex
import struct
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILES_DIR = os.path.join(REPO, "profiles")
PROFILE_HEADER = os.path.join(REPO, "include", "wkali_profile.h")
DEFAULT_PROFILE = "nano-jb"
MAX_COMBO_PAYLOADS = 8

# Reserved upstream identities that checked-in fork profiles must never collide with:
# - itsPLK/ps5-webkit-autoloader: WKAL00001 on 127.0.0.1:18181
# - itsPLK/ps5-webkit-remote-loader: WKRL00001 on 127.0.0.1:18180
RESERVED_UPSTREAM_TITLE_IDS = {
    "WKAL00001": "upstream ps5-webkit-autoloader",
    "WKRL00001": "ps5-webkit-remote-loader",
    "WKMG00001": "PS5 Nano Store (victorgmbraga/ps5-nano-store)",
}
RESERVED_UPSTREAM_PORTS = {
    18181: "upstream ps5-webkit-autoloader",
    18180: "ps5-webkit-remote-loader",
    18191: "PS5 Nano Store AppCache",
    18199: "PS5 Nano Store HTTP server",
}

RE_ID = re.compile(r"^[a-z0-9][a-z0-9_-]{0,31}$")
RE_TITLE_ID = re.compile(r"^[A-Z0-9]{9}$")
RE_THREAD_NAME = re.compile(r"^[A-Za-z0-9._-]{1,15}$")
RE_ELF_PREFIX = re.compile(r"^[A-Za-z0-9._-]{1,64}$")
RE_PROCESS_NAME = re.compile(r"^[A-Za-z0-9._-]{1,19}$")
RE_REPO = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$")
RE_SHA256 = re.compile(r"^[0-9a-fA-F]{64}$")
RE_CONTROL = re.compile(r"[\x00-\x1f\x7f]")


class ProfileError(ValueError):
    """Raised when a profile definition or override is invalid."""


def _parse_bool(value, field_name):
    if isinstance(value, bool):
        return value
    if isinstance(value, str):
        low = value.strip().lower()
        if low in ("1", "true", "yes", "on"):
            return True
        if low in ("0", "false", "no", "off"):
            return False
    raise ProfileError(f"Invalid boolean for {field_name}: {value!r}")


def _parse_optional_int(raw_val, env_val, field_name, min_val, max_val):
    if env_val is not None:
        s = env_val.strip()
        if s == "" or s == "0" or s.lower() in ("none", "default"):
            return None
        val = s
    else:
        val = raw_val
        if val is None or val == "":
            return None
    if isinstance(val, bool):
        raise ProfileError(f"Invalid integer for {field_name}: {val!r}")
    try:
        parsed = int(val)
    except (TypeError, ValueError) as exc:
        raise ProfileError(f"Invalid integer for {field_name}: {val!r}") from exc
    if not (min_val <= parsed <= max_val):
        raise ProfileError(
            f"{field_name} out of range ({parsed}; expected {min_val}..{max_val})"
        )
    return parsed


def _parse_nonneg_int(raw_val, default_val, field_name, max_val=30000):
    if raw_val is None or raw_val == "":
        return default_val
    if isinstance(raw_val, bool):
        raise ProfileError(f"Invalid integer for {field_name}: {raw_val!r}")
    try:
        parsed = int(raw_val)
    except (TypeError, ValueError) as exc:
        raise ProfileError(f"Invalid integer for {field_name}: {raw_val!r}") from exc
    if not (0 <= parsed <= max_val):
        raise ProfileError(
            f"{field_name} out of range ({parsed}; expected 0..{max_val})"
        )
    return parsed


PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
PNG_COLOR_TYPES_ALLOWED = {2: "RGB", 6: "RGBA"}


def validate_png_icon(icon_path):
    """Verify a PNG icon meets PS5 homescreen icon0.png requirements:
    512x512, 8-bit/channel RGB or RGBA, non-interlaced.
    """
    try:
        with open(icon_path, "rb") as f:
            header = f.read(29)
    except OSError as exc:
        raise ProfileError(f"Unable to read PNG icon {icon_path}: {exc}") from exc

    if len(header) < 29 or header[:8] != PNG_MAGIC:
        raise ProfileError(f"Icon {icon_path} is not a valid PNG file")

    ihdr_len, chunk_type = struct.unpack(">I4s", header[8:16])
    if chunk_type != b"IHDR" or ihdr_len != 13:
        raise ProfileError(f"Icon {icon_path} has an invalid PNG IHDR chunk")

    width, height, bit_depth, color_type, _comp, _filt, interlace = struct.unpack(
        ">IIBBBBB", header[16:29]
    )
    if (width, height) != (512, 512):
        raise ProfileError(
            f"PNG icon {icon_path} must be 512x512 (got {width}x{height})"
        )
    if bit_depth != 8 or color_type not in PNG_COLOR_TYPES_ALLOWED:
        raise ProfileError(
            f"PNG icon {icon_path} must be 8-bit RGB or RGBA "
            f"(got bit_depth={bit_depth}, color_type={color_type})"
        )
    if interlace != 0:
        raise ProfileError(
            f"PNG icon {icon_path} must be non-interlaced (got interlace={interlace})"
        )


def _check_display_text(value, field_name, max_len=48):
    if not isinstance(value, str):
        raise ProfileError(f"{field_name} must be a string")
    value = value.strip()
    if not value or len(value) > max_len:
        raise ProfileError(f"{field_name} must be 1..{max_len} characters")
    if RE_CONTROL.search(value):
        raise ProfileError(f"{field_name} must not contain control characters")
    return value


def resolve_profile_path(profile_spec=None, env=None):
    """Resolve a profile name or JSON path to an existing file path."""
    env = os.environ if env is None else env
    spec = (profile_spec if profile_spec is not None else env.get("PROFILE", "")).strip()
    if not spec:
        spec = DEFAULT_PROFILE

    candidates = []
    if spec.endswith(".json") or os.sep in spec or "/" in spec:
        if os.path.isabs(spec):
            candidates.append(spec)
        else:
            candidates.append(os.path.join(REPO, spec))
            candidates.append(os.path.abspath(spec))
    else:
        candidates.append(os.path.join(PROFILES_DIR, f"{spec}.json"))

    for path in candidates:
        if os.path.isfile(path):
            return os.path.abspath(path)

    available = sorted(
        os.path.splitext(os.path.basename(p))[0]
        for p in glob.glob(os.path.join(PROFILES_DIR, "*.json"))
    )
    hint = f" Available profiles: {', '.join(available)}." if available else ""
    raise ProfileError(f"Profile not found: {spec!r}.{hint}")


def _resolve_repo_path(path, base_dir):
    if os.path.isabs(path):
        return path
    repo_candidate = os.path.join(REPO, path)
    if os.path.exists(repo_candidate) or os.path.abspath(base_dir) == os.path.abspath(PROFILES_DIR):
        return os.path.abspath(repo_candidate)
    return os.path.abspath(os.path.join(base_dir, path))


def _normalize_payload(raw_payload, idx, profile_id, app_name, deps_dir, base_dir, env, is_primary, used_dests):
    if not isinstance(raw_payload, dict):
        raise ProfileError(f"Profile {profile_id!r} payload[{idx}] must be a JSON object")

    label = "payload" if is_primary else f"payloads[{idx}]"

    payload_name = _check_display_text(
        (env.get("PAYLOAD_NAME") if is_primary else None)
        or raw_payload.get("name")
        or (app_name if is_primary else ""),
        f"{label}.name",
    )
    process_name = str(
        (env.get("PAYLOAD_PROCESS_NAME") if is_primary else None)
        or raw_payload.get("process_name", "")
    ).strip()
    if not RE_PROCESS_NAME.match(process_name):
        raise ProfileError(
            f"Invalid {label}.process_name {process_name!r}; expected 1..19 chars matching {RE_PROCESS_NAME.pattern}"
        )

    dedup_raw = (
        env.get("PAYLOAD_DEDUP")
        if is_primary and env.get("PAYLOAD_DEDUP") not in (None, "")
        else raw_payload.get("deduplicate", True)
    )
    deduplicate = _parse_bool(dedup_raw, f"{label}.deduplicate")

    default_retry = process_name == "kstuff.elf"
    retry_raw = raw_payload.get("retry_on_early_exit", default_retry)
    retry_on_early_exit = _parse_bool(retry_raw, f"{label}.retry_on_early_exit")

    verify_ms = _parse_nonneg_int(
        raw_payload.get("verify_ms"),
        1500 if retry_on_early_exit else 0,
        f"{label}.verify_ms",
    )
    delay_after_ms = _parse_nonneg_int(
        raw_payload.get("delay_after_ms"),
        0,
        f"{label}.delay_after_ms",
    )
    required = _parse_bool(raw_payload.get("required", True), f"{label}.required")

    # Payload source: local path (PAYLOAD_BIN or payload.path) OR GitHub release (repo + tag).
    local_override = (env.get("PAYLOAD_BIN") or "").strip() if is_primary else ""
    local_profile_path = str(raw_payload.get("path") or "").strip()
    payload_path = local_override or local_profile_path

    default_repo = str(raw_payload.get("repo") or "").strip()
    default_tag = str(raw_payload.get("tag") or "").strip()
    default_asset = str(raw_payload.get("asset") or process_name).strip()
    default_archive_member = str(raw_payload.get("archive_member") or "").strip()
    default_asset_sha256 = str(raw_payload.get("asset_sha256") or "").strip().lower()
    default_sha256 = str(raw_payload.get("sha256") or "").strip().lower()

    payload_repo = str((env.get("PAYLOAD_REPO") if is_primary else None) or default_repo).strip()
    if is_primary and env.get("PAYLOAD_TAG"):
        payload_tag = env["PAYLOAD_TAG"].strip()
    elif is_primary and profile_id in ("nano-jb", "kstuff-ng") and env.get("KSTUFF_TAG"):
        payload_tag = env["KSTUFF_TAG"].strip()
    else:
        payload_tag = default_tag

    payload_asset = str((env.get("PAYLOAD_ASSET") if is_primary else None) or default_asset).strip()
    archive_member = default_archive_member

    explicit_sha = None
    if is_primary and "PAYLOAD_SHA256" in env:
        explicit_sha = env["PAYLOAD_SHA256"].strip().lower()
    elif is_primary and profile_id in ("nano-jb", "kstuff-ng") and "KSTUFF_SHA256" in env:
        explicit_sha = env["KSTUFF_SHA256"].strip().lower()

    source_overridden = (
        not payload_path
        and (payload_repo != default_repo or payload_tag != default_tag or payload_asset != default_asset)
    )
    if explicit_sha is not None:
        payload_sha256 = explicit_sha
    elif local_override or source_overridden:
        payload_sha256 = ""
    else:
        payload_sha256 = default_sha256

    if local_override or source_overridden:
        payload_asset_sha256 = ""
    else:
        payload_asset_sha256 = default_asset_sha256

    if payload_sha256 and not RE_SHA256.match(payload_sha256):
        raise ProfileError(f"Invalid {label} sha256 {payload_sha256!r}; expected 64 hex characters")
    if payload_asset_sha256 and not RE_SHA256.match(payload_asset_sha256):
        raise ProfileError(f"Invalid {label} asset_sha256 {payload_asset_sha256!r}; expected 64 hex characters")

    if payload_path:
        if archive_member:
            raise ProfileError(f"Profile {profile_id!r} {label}.archive_member is only supported for GitHub .zip assets")
        resolved_local = _resolve_repo_path(payload_path, base_dir)
        payload_source = "local"
        payload_dest = resolved_local
        payload_repo = ""
        payload_tag = ""
        payload_asset = os.path.basename(resolved_local)
        payload_asset_sha256 = ""
    else:
        if not payload_repo or not payload_tag:
            raise ProfileError(
                f"Profile {profile_id!r} {label} must define either 'path' or both 'repo' and 'tag'"
            )
        if not RE_REPO.match(payload_repo):
            raise ProfileError(f"Invalid {label}.repo {payload_repo!r}; expected 'owner/repo'")
        if (
            RE_CONTROL.search(payload_tag)
            or any(ch in payload_tag for ch in (" ", "/", "\\", "?", "#"))
            or ".." in payload_tag
        ):
            raise ProfileError(f"Invalid {label}.tag {payload_tag!r}")
        if (
            not payload_asset
            or "/" in payload_asset
            or "\\" in payload_asset
            or ".." in payload_asset
            or payload_asset in (".", "..")
            or RE_CONTROL.search(payload_asset)
        ):
            raise ProfileError(f"Invalid {label}.asset {payload_asset!r}")
        if archive_member:
            if not payload_asset.lower().endswith(".zip"):
                raise ProfileError(
                    f"Profile {profile_id!r} {label}.archive_member requires a .zip asset (got {payload_asset!r})"
                )
            parts = archive_member.split("/")
            if (
                RE_CONTROL.search(archive_member)
                or "\\" in archive_member
                or archive_member.startswith("/")
                or archive_member.endswith("/")
                or any(part in ("", ".", "..") for part in parts)
            ):
                raise ProfileError(f"Invalid {label}.archive_member {archive_member!r}")
        payload_source = "github"
        dest_name = os.path.basename(archive_member) if archive_member else payload_asset
        candidate_dest = os.path.join(deps_dir, dest_name)
        if candidate_dest in used_dests:
            candidate_dest = os.path.join(deps_dir, f"{idx}_{dest_name}")
        payload_dest = candidate_dest

    used_dests.add(payload_dest)

    shell_icon = None
    raw_si = raw_payload.get("shell_icon")
    if raw_si is not None:
        if not isinstance(raw_si, dict):
            raise ProfileError(f"Profile {profile_id!r} {label}.shell_icon must be a JSON object")
        si_tid = str(raw_si.get("title_id") or "").strip()
        if not RE_TITLE_ID.match(si_tid):
            raise ProfileError(
                f"Invalid {label}.shell_icon.title_id {si_tid!r}; expected 9 uppercase alphanumeric chars"
            )
        if si_tid.startswith("NPXS"):
            raise ProfileError(
                f"Profile {profile_id!r} {label}.shell_icon cannot target PS5 system title {si_tid}"
            )
        si_icon_rel = str(raw_si.get("icon") or "").strip()
        if not si_icon_rel:
            raise ProfileError(f"Profile {profile_id!r} {label}.shell_icon.icon is required")
        si_icon_path = _resolve_repo_path(si_icon_rel, base_dir)
        if not os.path.isfile(si_icon_path):
            raise ProfileError(
                f"Shell icon file not found: {si_icon_rel!r} (resolved to {si_icon_path})"
            )
        if si_icon_path.lower().endswith(".png"):
            validate_png_icon(si_icon_path)
        si_notify = str(raw_si.get("notify_icon_path") or "").strip()
        if si_notify:
            if (
                not si_notify.startswith("/user/data/")
                or len(si_notify) > 200
                or RE_CONTROL.search(si_notify)
                or "\\" in si_notify
                or ".." in si_notify.split("/")
            ):
                raise ProfileError(f"Invalid {label}.shell_icon.notify_icon_path {si_notify!r}")
        shell_icon = {
            "title_id": si_tid,
            "icon_path": si_icon_path,
            "notify_icon_path": si_notify,
        }

    return {
        "name": payload_name,
        "process_name": process_name,
        "deduplicate": deduplicate,
        "retry_on_early_exit": retry_on_early_exit,
        "verify_ms": verify_ms,
        "delay_after_ms": delay_after_ms,
        "required": required,
        "source": payload_source,
        "repo": payload_repo,
        "tag": payload_tag,
        "asset": payload_asset,
        "archive_member": archive_member,
        "asset_sha256": payload_asset_sha256,
        "sha256": payload_sha256,
        "dest": payload_dest,
        "shell_icon": shell_icon,
    }


def load_profile(profile_spec=None, env=None):
    """Load, apply env overrides, validate, and normalize a build profile."""
    env = os.environ if env is None else env
    source_path = resolve_profile_path(profile_spec, env=env)
    base_dir = os.path.dirname(source_path)

    try:
        with open(source_path, "r", encoding="utf-8") as f:
            raw = json.load(f)
    except (OSError, json.JSONDecodeError) as exc:
        raise ProfileError(f"Failed to read profile {source_path}: {exc}") from exc

    if not isinstance(raw, dict):
        raise ProfileError(f"Profile {source_path} must be a JSON object")

    has_single = "payload" in raw
    has_multi = "payloads" in raw
    if has_single and has_multi:
        raise ProfileError(f"Profile {source_path} must define either 'payload' or 'payloads', not both")
    if has_multi:
        raw_payloads = raw.get("payloads")
        if not isinstance(raw_payloads, list) or not (1 <= len(raw_payloads) <= MAX_COMBO_PAYLOADS):
            raise ProfileError(
                f"Profile {source_path} 'payloads' must be a list of 1..{MAX_COMBO_PAYLOADS} objects"
            )
    elif has_single:
        if not isinstance(raw.get("payload"), dict):
            raise ProfileError(f"Profile {source_path} 'payload' must be a JSON object")
        raw_payloads = [raw["payload"]]
    else:
        raise ProfileError(f"Profile {source_path} must contain 'payload' or 'payloads'")

    profile_id = str(raw.get("id") or os.path.splitext(os.path.basename(source_path))[0]).strip()
    if not RE_ID.match(profile_id):
        raise ProfileError(
            f"Invalid profile id {profile_id!r}; expected lowercase slug matching {RE_ID.pattern}"
        )

    variant_of = str(raw.get("variant_of") or "").strip()
    if variant_of:
        if not RE_ID.match(variant_of):
            raise ProfileError(f"Invalid variant_of {variant_of!r}")
        if variant_of == profile_id:
            raise ProfileError(f"Profile {profile_id!r} cannot set variant_of to itself")

    app_name = _check_display_text(env.get("APP_NAME") or raw.get("app_name", ""), "app_name")

    title_id = str(env.get("TITLE_ID") or raw.get("title_id", "")).strip()
    if not RE_TITLE_ID.match(title_id):
        raise ProfileError(f"Invalid title_id {title_id!r}; expected 9 uppercase alphanumeric chars (e.g. WKKS00001)")
    if title_id.startswith("NPXS"):
        raise ProfileError(f"Profile {profile_id!r} cannot use system title_id {title_id}")

    port_raw = env.get("WKALI_PORT") if env.get("WKALI_PORT") not in (None, "") else raw.get("port")
    try:
        if isinstance(port_raw, bool):
            raise ValueError("bool is not a valid port")
        port = int(port_raw)
    except (TypeError, ValueError) as exc:
        raise ProfileError(f"Invalid port {port_raw!r}") from exc
    if not (1024 <= port <= 65535):
        raise ProfileError(f"Port {port} out of range (expected 1024..65535)")

    thread_name = str(env.get("THREAD_NAME") or raw.get("thread_name", "")).strip()
    if not RE_THREAD_NAME.match(thread_name):
        raise ProfileError(
            f"Invalid thread_name {thread_name!r}; expected 1..15 chars matching {RE_THREAD_NAME.pattern}"
        )

    elf_prefix = str(
        env.get("ELF_PREFIX") or raw.get("elf_prefix") or f"nano-jb-{profile_id}"
    ).strip()
    if not RE_ELF_PREFIX.match(elf_prefix):
        raise ProfileError(f"Invalid elf_prefix {elf_prefix!r}")

    icon_rel = str(env.get("ICON_PATH") or raw.get("icon") or "assets/kstuff-ng-icon.svg").strip()
    icon_path = _resolve_repo_path(icon_rel, base_dir)
    if not os.path.isfile(icon_path):
        raise ProfileError(f"Icon file not found: {icon_rel!r} (resolved to {icon_path})")
    if icon_path.lower().endswith(".png"):
        validate_png_icon(icon_path)

    display_location = _parse_optional_int(
        raw.get("display_location"),
        env.get("DISPLAY_LOCATION"),
        "display_location",
        1,
        65535,
    )
    sort_priority = _parse_optional_int(
        raw.get("sort_priority"),
        env.get("SORT_PRIORITY"),
        "sort_priority",
        1,
        999,
    )

    hide_raw = (
        env.get("HIDE_AFTER_LAUNCH")
        if env.get("HIDE_AFTER_LAUNCH") not in (None, "")
        else raw.get("hide_after_launch", False)
    )
    hide_after_launch = _parse_bool(hide_raw, "hide_after_launch")

    local_dns_raw = (
        env.get("CONFIGURE_LOCAL_DNS")
        if env.get("CONFIGURE_LOCAL_DNS") not in (None, "")
        else raw.get("configure_local_dns", False)
    )
    configure_local_dns = _parse_bool(local_dns_raw, "configure_local_dns")

    local_elfldr_raw = (
        env.get("LOCAL_ELFLDR")
        if env.get("LOCAL_ELFLDR") not in (None, "")
        else raw.get("local_elfldr", False)
    )
    local_elfldr = _parse_bool(local_elfldr_raw, "local_elfldr")

    deps_dir = os.path.join(REPO, "build", "deps", profile_id)
    launcher_name = f"{profile_id}-launcher.elf"
    launcher_bin = os.path.join(deps_dir, launcher_name)
    launcher_work = os.path.join(REPO, "build", "launcher", profile_id)
    deps_stamp = os.path.join(deps_dir, ".deps.stamp")

    payloads = []
    seen_procs = set()
    used_dests = set()
    shell_icon = None
    for idx, item in enumerate(raw_payloads):
        norm = _normalize_payload(
            item,
            idx=idx,
            profile_id=profile_id,
            app_name=app_name,
            deps_dir=deps_dir,
            base_dir=base_dir,
            env=env,
            is_primary=(idx == 0),
            used_dests=used_dests,
        )
        if norm["process_name"] in seen_procs:
            raise ProfileError(
                f"Profile {profile_id!r} has duplicate payload process_name {norm['process_name']!r}"
            )
        seen_procs.add(norm["process_name"])
        if norm.get("shell_icon"):
            if shell_icon is not None:
                raise ProfileError(
                    f"Profile {profile_id!r} may define at most one payload shell_icon"
                )
            si = norm["shell_icon"]
            if si["title_id"] == title_id:
                raise ProfileError(
                    f"Profile {profile_id!r} shell_icon.title_id cannot equal own title_id"
                )
            if si["title_id"] in RESERVED_UPSTREAM_TITLE_IDS:
                raise ProfileError(
                    f"Profile {profile_id!r} shell_icon.title_id collides with reserved {si['title_id']}"
                )
            png_rel = f"build/icons/{profile_id}-shell-icon0.png"
            shell_icon = {
                "payload_index": idx,
                "payload_name": norm["name"],
                "title_id": si["title_id"],
                "icon_path": si["icon_path"],
                "notify_icon_path": si["notify_icon_path"],
                "png_rel": png_rel,
                "png_path": os.path.join(REPO, png_rel),
            }
        payloads.append(norm)

    if local_elfldr and "elfldr.elf" in seen_procs:
        raise ProfileError(
            f"Profile {profile_id!r} cannot enable local_elfldr alongside an explicit elfldr.elf payload"
        )

    companion_installer = None
    raw_comp = raw.get("companion_installer")
    comp_enabled_env = env.get("COMPANION_INSTALLER")
    comp_enabled = (
        _parse_bool(comp_enabled_env, "COMPANION_INSTALLER")
        if comp_enabled_env not in (None, "")
        else True
    )
    if raw_comp is not None and comp_enabled:
        if not isinstance(raw_comp, dict):
            raise ProfileError(f"Profile {profile_id!r} 'companion_installer' must be a JSON object")
        comp_name = _check_display_text(raw_comp.get("name", ""), "companion_installer.name")
        comp_profile_id = str(raw_comp.get("profile_id", "")).strip()
        if not RE_ID.match(comp_profile_id):
            raise ProfileError(f"Invalid companion_installer.profile_id {comp_profile_id!r}")
        comp_tid = str(raw_comp.get("title_id", "")).strip()
        if not RE_TITLE_ID.match(comp_tid):
            raise ProfileError(f"Invalid companion_installer.title_id {comp_tid!r}")
        if comp_tid == title_id:
            raise ProfileError(f"Profile {profile_id!r} companion_installer.title_id cannot equal own title_id")
        if shell_icon and comp_tid == shell_icon["title_id"]:
            raise ProfileError(
                f"Profile {profile_id!r} companion_installer.title_id cannot equal shell_icon.title_id"
            )
        if comp_tid.startswith("NPXS"):
            raise ProfileError(
                f"Profile {profile_id!r} companion_installer.title_id cannot target PS5 system title {comp_tid}"
            )
        if comp_tid in ("WKAL00001", "WKRL00001"):
            raise ProfileError(f"Profile {profile_id!r} companion_installer.title_id collides with reserved {comp_tid}")
        comp_thread = str(raw_comp.get("thread_name", "")).strip()
        if not RE_THREAD_NAME.match(comp_thread):
            raise ProfileError(f"Invalid companion_installer.thread_name {comp_thread!r}")
        if comp_thread == thread_name:
            raise ProfileError(f"Profile {profile_id!r} companion_installer.thread_name cannot equal own thread_name")

        comp_local = (env.get("COMPANION_BIN") or "").strip() or str(raw_comp.get("path") or "").strip()
        comp_repo = str(raw_comp.get("repo") or "").strip()
        comp_tag = str(raw_comp.get("tag") or "").strip()
        comp_asset = str(raw_comp.get("asset") or "").strip()
        comp_sha = "" if (env.get("COMPANION_BIN") or "").strip() else str(raw_comp.get("sha256") or "").strip().lower()
        if comp_sha and not RE_SHA256.match(comp_sha):
            raise ProfileError(f"Invalid companion_installer.sha256 {comp_sha!r}")

        if comp_local:
            comp_source = "local"
            comp_dest = _resolve_repo_path(comp_local, base_dir)
            if not comp_asset:
                comp_asset = os.path.basename(comp_dest)
        else:
            if not comp_repo or not comp_tag or not comp_asset:
                raise ProfileError(
                    f"Profile {profile_id!r} companion_installer must define 'path' or 'repo', 'tag', and 'asset'"
                )
            if not RE_REPO.match(comp_repo):
                raise ProfileError(f"Invalid companion_installer.repo {comp_repo!r}")
            if (
                RE_CONTROL.search(comp_tag)
                or any(ch in comp_tag for ch in (" ", "/", "\\", "?", "#"))
                or ".." in comp_tag
            ):
                raise ProfileError(f"Invalid companion_installer.tag {comp_tag!r}")
            if (
                "/" in comp_asset
                or "\\" in comp_asset
                or ".." in comp_asset
                or comp_asset in (".", "..")
                or RE_CONTROL.search(comp_asset)
            ):
                raise ProfileError(f"Invalid companion_installer.asset {comp_asset!r}")
            comp_source = "github"
            comp_dest = os.path.join(deps_dir, comp_asset)
            if comp_dest in used_dests:
                comp_dest = os.path.join(deps_dir, f"companion_{comp_asset}")

        used_dests.add(comp_dest)
        companion_installer = {
            "name": comp_name,
            "profile_id": comp_profile_id,
            "title_id": comp_tid,
            "thread_name": comp_thread,
            "source": comp_source,
            "repo": comp_repo,
            "tag": comp_tag,
            "asset": comp_asset,
            "sha256": comp_sha,
            "dest": comp_dest,
        }

    return {
        "id": profile_id,
        "variant_of": variant_of,
        "source_path": source_path,
        "app_name": app_name,
        "title_id": title_id,
        "port": port,
        "thread_name": thread_name,
        "elf_prefix": elf_prefix,
        "icon_path": icon_path,
        "display_location": display_location,
        "sort_priority": sort_priority,
        "hide_after_launch": hide_after_launch,
        "configure_local_dns": configure_local_dns,
        "local_elfldr": local_elfldr,
        "companion_installer": companion_installer,
        "shell_icon": shell_icon,
        "deps_dir": deps_dir,
        "deps_stamp": deps_stamp,
        "launcher_name": launcher_name,
        "launcher_bin": launcher_bin,
        "launcher_work": launcher_work,
        "payload": payloads[0],
        "payloads": payloads,
    }


def c_string(value):
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


def header_text(profile):
    payload = profile["payload"]
    comp = profile.get("companion_installer")
    si = profile.get("shell_icon")
    return (
        "#pragma once\n"
        "/* Auto-generated by tools/profile_config.py - do not edit. */\n"
        "\n"
        f'#define WKAL_PROFILE_ID {c_string(profile["id"])}\n'
        f'#define WKAL_APP_NAME {c_string(profile["app_name"])}\n'
        f'#define WKAL_TITLE_ID {c_string(profile["title_id"])}\n'
        f'#define WKALI_PORT {profile["port"]}\n'
        f'#define WKALI_THREAD_NAME {c_string(profile["thread_name"])}\n'
        f'#define WKAL_PAYLOAD_NAME {c_string(payload["name"])}\n'
        f'#define WKAL_PAYLOAD_PROCESS_NAME {c_string(payload["process_name"])}\n'
        f'#define WKAL_PAYLOAD_DEDUP {1 if payload["deduplicate"] else 0}\n'
        f'#define WKAL_PAYLOAD_COUNT {len(profile["payloads"])}\n'
        f'#define WKAL_DISPLAY_LOCATION {profile["display_location"] or 0}\n'
        f'#define WKAL_SORT_PRIORITY {profile["sort_priority"] or 0}\n'
        f'#define WKAL_HIDE_AFTER_LAUNCH {1 if profile["hide_after_launch"] else 0}\n'
        f'#define WKAL_CONFIGURE_LOCAL_DNS {1 if profile["configure_local_dns"] else 0}\n'
        f'#define WKAL_LOCAL_ELFLDR {1 if profile["local_elfldr"] else 0}\n'
        f'#define WKAL_HAS_COMPANION_INSTALLER {1 if comp else 0}\n'
        f'#define WKAL_COMPANION_NAME {c_string(comp["name"] if comp else "")}\n'
        f'#define WKAL_COMPANION_PROFILE_ID {c_string(comp["profile_id"] if comp else "")}\n'
        f'#define WKAL_COMPANION_TITLE_ID {c_string(comp["title_id"] if comp else "")}\n'
        f'#define WKAL_COMPANION_THREAD_NAME {c_string(comp["thread_name"] if comp else "")}\n'
        f'#define WKAL_COMPANION_REPO {c_string(comp["repo"] if comp else "")}\n'
        f'#define WKAL_COMPANION_TAG {c_string(comp["tag"] if comp else "")}\n'
        f'#define WKAL_HAS_SHELL_ICON {1 if si else 0}\n'
        f'#define WKAL_SHELL_ICON_TITLE_ID {c_string(si["title_id"] if si else "")}\n'
        f'#define WKAL_SHELL_ICON_NOTIFY_PATH {c_string(si["notify_icon_path"] if si else "")}\n'
        f'#define WKAL_SHELL_ICON_PNG {c_string(si["png_rel"] if si else "")}\n'
    )


def write_if_changed(path, data):
    try:
        with open(path, "rb") as f:
            if f.read() == data:
                return False
    except OSError:
        pass
    parent = os.path.dirname(os.path.abspath(path))
    os.makedirs(parent, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".tmp-", dir=parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise
    return True


def sync_profile_header(profile=None, dest=PROFILE_HEADER):
    if profile is None:
        profile = load_profile()
    return write_if_changed(dest, header_text(profile).encode("utf-8"))


def flat_fields(profile):
    payload = profile["payload"]
    payload_dests = [p["dest"] for p in profile["payloads"]]
    comp = profile.get("companion_installer")
    si = profile.get("shell_icon")
    return {
        "id": profile["id"],
        "variant_of": profile["variant_of"],
        "source_path": profile["source_path"],
        "app_name": profile["app_name"],
        "title_id": profile["title_id"],
        "port": str(profile["port"]),
        "thread_name": profile["thread_name"],
        "elf_prefix": profile["elf_prefix"],
        "icon_path": profile["icon_path"],
        "display_location": str(profile["display_location"] or 0),
        "sort_priority": str(profile["sort_priority"] or 0),
        "home_placement": "1" if (profile["display_location"] or profile["sort_priority"]) else "0",
        "hide_after_launch": "1" if profile["hide_after_launch"] else "0",
        "configure_local_dns": "1" if profile["configure_local_dns"] else "0",
        "local_elfldr": "1" if profile["local_elfldr"] else "0",
        "has_companion": "1" if comp else "0",
        "companion_name": comp["name"] if comp else "",
        "companion_title_id": comp["title_id"] if comp else "",
        "companion_bin": comp["dest"] if comp else "",
        "has_shell_icon": "1" if si else "0",
        "shell_icon_title_id": si["title_id"] if si else "",
        "shell_icon_src": si["icon_path"] if si else "",
        "shell_icon_png": si["png_rel"] if si else "",
        "deps_dir": profile["deps_dir"],
        "deps_stamp": profile["deps_stamp"],
        "launcher_name": profile["launcher_name"],
        "launcher_bin": profile["launcher_bin"],
        "launcher_work": profile["launcher_work"],
        "payload_count": str(len(profile["payloads"])),
        "payload_name": payload["name"],
        "payload_process_name": payload["process_name"],
        "payload_deduplicate": "1" if payload["deduplicate"] else "0",
        "payload_source": payload["source"],
        "payload_repo": payload["repo"],
        "payload_tag": payload["tag"],
        "payload_asset": payload["asset"],
        "payload_sha256": payload["sha256"],
        "payload_dest": payload["dest"],
        "payload_dests": " ".join(payload_dests),
    }


def make_vars_text(profile):
    fields = flat_fields(profile)
    def mk_escape(val):
        return val.replace("$", "$$")
    return (
        "# Auto-generated by tools/profile_config.py - do not edit.\n"
        f"PROFILE_ID := {mk_escape(fields['id'])}\n"
        f"PROFILE_FILE := {mk_escape(fields['source_path'])}\n"
        f"PROFILE_ICON := {mk_escape(fields['icon_path'])}\n"
        f"PAYLOAD_BIN := {mk_escape(fields['payload_dest'])}\n"
        f"PAYLOAD_BINS := {mk_escape(fields['payload_dests'])}\n"
        f"PAYLOAD_DEPS_STAMP := {mk_escape(fields['deps_stamp'])}\n"
        f"PAYLOAD_LAUNCHER := {mk_escape(fields['launcher_bin'])}\n"
        f"PAYLOAD_LAUNCHER_NAME := {mk_escape(fields['launcher_name'])}\n"
        f"PROFILE_DISPLAY_LOCATION := {mk_escape(fields['display_location'])}\n"
        f"PROFILE_SORT_PRIORITY := {mk_escape(fields['sort_priority'])}\n"
        f"PROFILE_HOME_PLACEMENT := {mk_escape(fields['home_placement'])}\n"
        f"PROFILE_CONFIGURE_LOCAL_DNS := {mk_escape(fields['configure_local_dns'])}\n"
        f"PROFILE_LOCAL_ELFLDR := {mk_escape(fields['local_elfldr'])}\n"
        f"PROFILE_HAS_COMPANION := {mk_escape(fields['has_companion'])}\n"
        f"COMPANION_BIN := {mk_escape(fields['companion_bin'])}\n"
        f"PROFILE_HAS_SHELL_ICON := {mk_escape(fields['has_shell_icon'])}\n"
        f"SHELL_ICON_SRC := {mk_escape(fields['shell_icon_src'])}\n"
        f"SHELL_ICON_PNG := {mk_escape(fields['shell_icon_png'])}\n"
    )


def sync_make_vars(profile, dest):
    return write_if_changed(dest, make_vars_text(profile).encode("utf-8"))


def validate_all_profiles(profiles_dir=PROFILES_DIR):
    paths = sorted(glob.glob(os.path.join(profiles_dir, "*.json")))
    if not paths:
        raise ProfileError(f"No profile JSON files found in {profiles_dir}")

    loaded = []
    by_id = {}
    seen_elf_prefixes = {}

    for path in paths:
        p = load_profile(path, env={})
        pid = p["id"]
        tid = p["title_id"]
        port = p["port"]
        elf_prefix = p["elf_prefix"]

        if tid in RESERVED_UPSTREAM_TITLE_IDS:
            raise ProfileError(
                f"Profile {pid!r} title_id {tid} collides with {RESERVED_UPSTREAM_TITLE_IDS[tid]}"
            )
        if port in RESERVED_UPSTREAM_PORTS:
            raise ProfileError(
                f"Profile {pid!r} port {port} collides with {RESERVED_UPSTREAM_PORTS[port]}"
            )
        if pid in by_id:
            raise ProfileError(f"Duplicate profile id {pid!r} in {path} and {by_id[pid]['source_path']}")
        if elf_prefix in seen_elf_prefixes:
            raise ProfileError(
                f"Duplicate elf_prefix {elf_prefix!r} in {pid!r} and {seen_elf_prefixes[elf_prefix]!r}"
            )

        for idx, item in enumerate(p["payloads"]):
            if item["source"] == "github" and not item["sha256"]:
                raise ProfileError(
                    f"Checked-in GitHub profile {pid!r} payload[{idx}] ({item['name']}) must pin sha256"
                )
            if item["source"] == "github" and item["archive_member"] and not item["asset_sha256"]:
                raise ProfileError(
                    f"Checked-in GitHub archive profile {pid!r} payload[{idx}] ({item['name']}) must pin asset_sha256"
                )

        comp = p.get("companion_installer")
        if comp and comp["source"] == "github" and not comp["sha256"]:
            raise ProfileError(
                f"Checked-in GitHub profile {pid!r} companion_installer ({comp['name']}) must pin sha256"
            )

        by_id[pid] = p
        seen_elf_prefixes[elf_prefix] = pid
        loaded.append(p)

    # Validate identity uniqueness across base profiles and exact identity match for variants.
    seen_title_ids = {}
    seen_ports = {}
    seen_threads = {}

    for p in loaded:
        if p["variant_of"]:
            continue
        pid = p["id"]
        tid = p["title_id"]
        port = p["port"]
        thread = p["thread_name"]

        if tid in seen_title_ids:
            raise ProfileError(f"Duplicate title_id {tid} in {pid!r} and {seen_title_ids[tid]!r}")
        if port in seen_ports:
            raise ProfileError(f"Duplicate port {port} in {pid!r} and {seen_ports[port]!r}")
        if thread in seen_threads:
            raise ProfileError(f"Duplicate thread_name {thread!r} in {pid!r} and {seen_threads[thread]!r}")

        seen_title_ids[tid] = pid
        seen_ports[port] = pid
        seen_threads[thread] = pid

    for p in loaded:
        base_id = p["variant_of"]
        if not base_id:
            continue
        pid = p["id"]
        base = by_id.get(base_id)
        if base is None:
            raise ProfileError(f"Profile {pid!r} declares variant_of={base_id!r}, which does not exist")
        if base["variant_of"]:
            raise ProfileError(
                f"Profile {pid!r} cannot chain variant_of={base_id!r} (already a variant of {base['variant_of']!r})"
            )
        for field in ("title_id", "port", "thread_name"):
            if p[field] != base[field]:
                raise ProfileError(
                    f"Variant {pid!r} {field}={p[field]!r} must match base profile {base_id!r} ({base[field]!r})"
                )

    return loaded


def main(argv=None):
    parser = argparse.ArgumentParser(description="Resolve and export PS5 WebKit shortcut build profiles.")
    parser.add_argument("--profile", default=None, help="Profile name (under profiles/) or path to JSON.")
    parser.add_argument("--sync-header", action="store_true", help="Write include/wkali_profile.h if changed.")
    parser.add_argument("--header-out", default=PROFILE_HEADER, help="Destination path for --sync-header.")
    parser.add_argument("--write-mk", default=None, help="Write Make variable definitions to this path if changed.")
    parser.add_argument("--get", default=None, help="Print one flattened field value.")
    parser.add_argument("--shell", action="store_true", help="Emit POSIX shell variable assignments.")
    parser.add_argument("--json", action="store_true", help="Emit resolved profile JSON.")
    parser.add_argument("--validate-all", action="store_true", help="Validate all profiles/*.json.")
    parser.add_argument("--list", action="store_true", help="List available profile IDs (default profile and its variants first).")
    args = parser.parse_args(argv)

    try:
        if args.list:
            profiles = validate_all_profiles()
            default_group = []
            others = []
            for p in profiles:
                if p["id"] == DEFAULT_PROFILE:
                    default_group.insert(0, p["id"])
                elif p["variant_of"] == DEFAULT_PROFILE:
                    default_group.append(p["id"])
                else:
                    others.append(p["id"])
            if default_group and default_group[0] == DEFAULT_PROFILE:
                default_group = [DEFAULT_PROFILE] + sorted(default_group[1:])
            else:
                default_group.sort()
            for pid in default_group + sorted(others):
                print(pid)
            return 0

        if args.validate_all:
            profiles = validate_all_profiles()
            print(f"Validated {len(profiles)} profile(s): {', '.join(p['id'] for p in profiles)}")
            return 0

        profile = load_profile(args.profile)

        if args.sync_header:
            sync_profile_header(profile, dest=args.header_out)
        if args.write_mk:
            sync_make_vars(profile, dest=args.write_mk)

        if args.get is not None:
            fields = flat_fields(profile)
            if args.get not in fields:
                raise ProfileError(f"Unknown field {args.get!r}; valid: {', '.join(sorted(fields))}")
            print(fields[args.get])
        elif args.shell:
            for key, value in flat_fields(profile).items():
                print(f"PROFILE_{key.upper()}={shlex.quote(value)}")
        elif args.json:
            print(json.dumps(profile, indent=2))
        elif not args.sync_header and not args.write_mk:
            print(json.dumps(profile, indent=2))
    except ProfileError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
