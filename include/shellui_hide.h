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

/* Format XOM-safe 12-byte detour jump (movabs rax, target; jmp rax) padded with NOPs. */
void wkal_sh_build_xom_jump(uint8_t out[32], size_t orig_len, uintptr_t target);

/* Format trampoline: original prologue bytes + XOM-safe jump back to resume_addr. */
void wkal_sh_build_trampoline(uint8_t out[64], const uint8_t *orig_bytes,
                              size_t orig_len, uintptr_t resume_addr);

/* Format trampoline relocating supported RIP-relative prologue instructions
 * (cmpb $imm8, disp32(%rip) -> movabs r11, abs; cmpb [r11], imm8).
 * Returns 0 on success, -1 if relocation overflows the 64-byte slot. */
int wkal_sh_build_trampoline_reloc(uint8_t out[64], uintptr_t orig_addr,
                                   const uint8_t *orig_bytes, size_t orig_len,
                                   uintptr_t resume_addr);

/* Locate a 0-based MethodDef index by class & method name in an ECMA-335 RO image. */
int wkal_sh_find_cli_method_index(const uint8_t *ro_buf, size_t ro_len,
                                  const char *target_class,
                                  const char *target_method,
                                  uint32_t *out_method_index);

/* Decode a 5-byte Mono AOT method_addresses call slot (0xe8 rel32). */
int wkal_sh_decode_aot_call_slot(const uint8_t insn[5], uintptr_t slot_addr,
                                 uintptr_t *out_target);

#ifndef WKAL_SHELLUI_HIDE_HOST_TEST
enum wkal_shellui_hide_status wkal_shellui_hide_apply(const char *title_id);
#endif
