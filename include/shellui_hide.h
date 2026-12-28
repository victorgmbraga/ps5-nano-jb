// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "shellui_hide_shared.h"

/*
 * RAM-only SceShellUI homescreen shortcut hider.
 *
 * Hides a specific PS5 Title ID (e.g. WKKS00001 / kstuff-ng) from the PS5
 * homescreen and library purely in RAM after the profile's payload has launched
 * successfully, without writing to /system_data/priv/mms/app.db or appinfo.db.
 * Because the filter lives strictly in SceShellUI memory, the shortcut returns
 * automatically on every reboot or panic.
 *
 * Mechanism:
 *   1. Passively resolves BuildWhereClause methods in Sce.Vsh.Accessor.Db.dll.sprx
 *      and ReactApplicationSceneManager.ReloadApp in ReactNative.Vsh.Common.dll.sprx
 *      by parsing their ECMA-335 CLI metadata and Mono AOT method_addresses table
 *      (no firmware-hardcoded offsets).
 *   2. Maps two 16 KiB pages (RX stub + trampolines, RW shared state) into
 *      SceShellUI and installs XOM-safe 12-byte jumps (movabs rax, addr; jmp rax)
 *      on verified non-RIP-relative prologues while checking all thread RIPs.
 *   3. Invokes ReactApplicationSceneManager.ReloadApp("NPXS40002") from
 *      SceShellUI's idle sceKernelWaitEventFlag wait site (inspired by
 *      owendswang/ps5-syslang) so the home screen refreshes in place.
 *
 * Non-fatal by design: on unsupported firmwares or unexpected layouts, nothing
 * is modified and the launcher finishes normally.
 */

enum wkal_shellui_hide_status {
  WKAL_SH_ERROR = -1,
  WKAL_SH_APPLIED = 0,
  WKAL_SH_ALREADY_ACTIVE = 1,
  WKAL_SH_SKIPPED = 2,
};

/* Validate PS5 Title ID (exactly 9 uppercase ASCII alphanumerics, e.g. WKKS00001). */
int wkal_sh_validate_title_id(const char *title_id);

/* Measure safe non-RIP-relative x86_64 prologue length (>= 12 bytes, <= 28 bytes). */
size_t wkal_sh_measure_safe_prologue(const uint8_t *code, size_t max_len);

/* Match libkernel_sys syscall 542 (evf_wait) stub; returns offset right after syscall. */
size_t wkal_sh_match_evf_stub(const uint8_t code[32]);

/* Locate a `syscall` (0f 05) instruction inside a libkernel syscall wrapper.
 * Returns offset in [1..14] on success, or 0 if not found. */
size_t wkal_sh_find_syscall_insn(const uint8_t code[16]);

/* Format XOM-safe 12-byte detour jump (movabs rax, target; jmp rax) padded with NOPs. */
void wkal_sh_build_xom_jump(uint8_t out[32], size_t orig_len, uintptr_t target);

/* Format trampoline: original prologue bytes + RIP-relative indirect jump
 * (jmp qword ptr [rip + 0]) back to resume_addr without clobbering any GPR. */
void wkal_sh_build_trampoline(uint8_t out[64], const uint8_t *orig_bytes,
                              size_t orig_len, uintptr_t resume_addr);

/* Format trampoline relocating supported RIP-relative prologue instructions
 * (cmpb $imm8, disp32(%rip) -> movabs r11, abs; cmpb [r11], imm8) and resuming
 * via a zero-clobber RIP-relative indirect jump (jmp qword ptr [rip + 0]).
 * Returns 0 on success, -1 if relocation overflows the 64-byte slot. */
int wkal_sh_build_trampoline_reloc(uint8_t out[64], uintptr_t orig_addr,
                                   const uint8_t *orig_bytes, size_t orig_len,
                                   uintptr_t resume_addr);

struct wkal_sh_cli_method_spec {
  const char *class_name;
  const char *method_name;
  int expect_static;      /* -1 = ignore, 0 = instance, 1 = static */
  int expect_param_count; /* -1 = ignore, >= 0 = exact explicit parameter count */
};

struct wkal_sh_cli_method_info {
  uint32_t method_index; /* 0-based MethodDef index */
  uint32_t method_count; /* total MethodDef rows in assembly */
};

/* Locate a unique MethodDef matching class, name, and optional ECMA-335 #Blob
 * signature constraints (static/instance flag, non-generic, parameter count). */
int wkal_sh_find_cli_method(const uint8_t *ro_buf, size_t ro_len,
                            const struct wkal_sh_cli_method_spec *spec,
                            struct wkal_sh_cli_method_info *out);

/* Locate a 0-based MethodDef index by class & method name in an ECMA-335 RO image. */
int wkal_sh_find_cli_method_index(const uint8_t *ro_buf, size_t ro_len,
                                  const char *target_class,
                                  const char *target_method,
                                  uint32_t *out_method_index);

/* Verify that an ECMA-335 #US (User Strings) stream references both the expected
 * SQL table alias (e.g. "icon" as "icon." or " icon") and column name (e.g.
 * "titleId") in UTF-16LE before hooking a BuildWhereClause method. */
int wkal_sh_verify_cli_us_sql_alias(const uint8_t *ro_buf, size_t ro_len,
                                    const char *alias, const char *column);

/* Decode a 5-byte Mono AOT method_addresses call slot (0xe8 rel32). */
int wkal_sh_decode_aot_call_slot(const uint8_t insn[5], uintptr_t slot_addr,
                                 uintptr_t *out_target);

/* Locate Mono AOT method_addresses inside mono_aot_file_info words[] without
 * assuming a single fixed field index. Tries index 8 first, then scans words[]
 * for a unique valid table pointing into [exec_start, exec_end). */
int wkal_sh_find_aot_method_table(const uint64_t *words, size_t word_count,
                                  uintptr_t ro_start, const uint8_t *ro_buf,
                                  size_t ro_len,
                                  uintptr_t exec_start, uintptr_t exec_end,
                                  uint32_t method_count,
                                  uint32_t target_method_index,
                                  uintptr_t *out_maddrs,
                                  uintptr_t *out_target_fn);

/* Compute next padded sysctl buffer size (with upper cap) for KERN_PROC_*. */
size_t wkal_sh_next_sysctl_cap(size_t current_cap, size_t probe_size);

struct wkal_sh_pid_cand {
  int32_t pid;
  int has_home_modules;
};

/* Select the primary SceShellUI PID among matching candidates.
 * Returns the unique candidate when only one matches; when multiple instances
 * exist (e.g. a transient helper alongside the primary SceShellUI), prefers
 * candidates with HomeUI modules loaded and breaks ties by lowest PID. */
int32_t wkal_sh_select_shellui_pid(const struct wkal_sh_pid_cand *cands,
                                   size_t count);

#ifndef WKAL_SHELLUI_HIDE_HOST_TEST
enum wkal_shellui_hide_status wkal_shellui_hide_apply(const char *title_id);

/*
 * Trigger ReactApplicationSceneManager.ReloadApp("NPXS40002") inside SceShellUI
 * without installing or modifying any BuildWhereClause hide hooks. If a
 * shellui_hide stub is already mapped, invokes its reload entry point directly;
 * otherwise maps a temporary stub, triggers ReloadApp, and unmaps it cleanly.
 */
enum wkal_shellui_hide_status wkal_shellui_reload_home(void);
#endif
