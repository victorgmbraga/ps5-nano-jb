// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Runtime SceShellCore RAM guard against malformed whitespace-only PS4
 * SERVICE_ID_ADDCONT_ADD_* metadata (e.g. "\r\n  "), which otherwise triggers
 * an uncaught std::out_of_range ("invalid string position") exception in
 * SceAppInstallerJobQueue ~3 minutes after boot on affected firmwares.
 *
 * Locates the collector check dynamically by a position-independent opcode
 * signature (requiring an exact single match plus a unique throw-site
 * cross-check) and changes:
 *   cmp byte ptr [r15], 0x00 ; je  <disp8>
 * to:
 *   cmp byte ptr [r15], 0x20 ; jbe <disp8>
 *
 * Non-fatal by design: on unsupported firmwares or ambiguous matches, nothing
 * is modified and the launcher proceeds normally.
 */

enum {
  WKAL_SCG_COLLECTOR_LEN = 103,
  WKAL_SCG_PATCH_OFFSET = 0x2e,
  WKAL_SCG_PATCH_LEN = 6,
  WKAL_SCG_THROW_LEN = 10,
};

enum wkal_scg_site_state {
  WKAL_SCG_SITE_NONE = 0,
  WKAL_SCG_SITE_ORIGINAL = 1,
  WKAL_SCG_SITE_PATCHED = 2,
};

enum wkal_shellcore_guard_status {
  WKAL_SCG_ERROR = -1,
  WKAL_SCG_APPLIED = 0,
  WKAL_SCG_ALREADY_PATCHED = 1,
  WKAL_SCG_SKIPPED = 2,
};

struct wkal_scg_scan_state {
  uint32_t site_hits;
  uint64_t site_offset; /* relative to SceShellCore.elf mapbase (start of collector window) */
  enum wkal_scg_site_state site_state;
  uint8_t site_disp;
  uint32_t throw_hits;
};

struct wkal_scg_vma {
  uintptr_t start;
  uintptr_t end;
  int is_exec;
};

void wkal_scg_scan_init(struct wkal_scg_scan_state *st);

int wkal_scg_select_exec_range(const struct wkal_scg_vma *vmas, size_t count,
                               uintptr_t base,
                               uintptr_t *out_start, uintptr_t *out_end);

int wkal_scg_match_collector(const uint8_t *buf, size_t len,
                             enum wkal_scg_site_state *out_state,
                             uint8_t *out_disp);

int wkal_scg_match_throw(const uint8_t *buf, size_t len);

void wkal_scg_scan_chunk(struct wkal_scg_scan_state *st,
                         uint64_t chunk_rel_offset,
                         const uint8_t *buf, size_t buf_len,
                         size_t scan_limit);

void wkal_scg_format_site_bytes(uint8_t disp, int patched, uint8_t out[6]);

#ifndef WKAL_SHELLCORE_GUARD_HOST_TEST
enum wkal_shellcore_guard_status wkal_shellcore_guard_apply(void);
#endif
