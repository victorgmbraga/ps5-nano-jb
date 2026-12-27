// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Shared layout and pure SQL WHERE-clause rewriter used by both the freestanding
 * PIC stub mapped into SceShellUI and the launcher/host test code.
 */
#pragma once

#define WKAL_SH_MAGIC         0x574B414C48494445ULL /* "WKALHIDE" */
#define WKAL_SH_PS5_PAGE_SIZE 0x4000

#define WKAL_SH_BOOT_ENTRY  136
#define WKAL_SH_BOOT_ARGS   144
#define WKAL_SH_BOOT_RIP    152
#define WKAL_SH_BOOT_SELF   160
#define WKAL_SH_BOOT_STATUS 168
#define WKAL_SH_BOOT_XMASK  176
#define WKAL_SH_BOOT_XSTATE 192

#define WKAL_SH_TRAMP_APP_OFF     0x1000
#define WKAL_SH_TRAMP_CON_OFF     0x1040
#define WKAL_SH_TRAMP_MIX_OFF     0x1080
#define WKAL_SH_TRAMP_ASI_SET_OFF 0x10C0
#define WKAL_SH_TRAMP_ASI_REM_OFF 0x1100
#define WKAL_SH_TRAMP_ASI_GET_OFF 0x1140
#define WKAL_SH_SHARED_OFF        0x4000

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>

struct wkal_sh_boot_state {
  uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
  uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax, rsp, rflags;
  uint64_t entry, args, orig_rip, self_addr;
  int32_t status;
  uint32_t reserved;
  uint64_t xmask;
  uint64_t padding;
  uint8_t xstate[1024];
};
_Static_assert(offsetof(struct wkal_sh_boot_state, entry) == WKAL_SH_BOOT_ENTRY, "entry offset");
_Static_assert(offsetof(struct wkal_sh_boot_state, args) == WKAL_SH_BOOT_ARGS, "args offset");
_Static_assert(offsetof(struct wkal_sh_boot_state, orig_rip) == WKAL_SH_BOOT_RIP, "orig_rip offset");
_Static_assert(offsetof(struct wkal_sh_boot_state, self_addr) == WKAL_SH_BOOT_SELF, "self_addr offset");
_Static_assert(offsetof(struct wkal_sh_boot_state, status) == WKAL_SH_BOOT_STATUS, "status offset");
_Static_assert(offsetof(struct wkal_sh_boot_state, xmask) == WKAL_SH_BOOT_XMASK, "xmask offset");
_Static_assert(offsetof(struct wkal_sh_boot_state, xstate) == WKAL_SH_BOOT_XSTATE, "xstate offset");

struct wkal_sh_shared {
  /* First member at +0x4000 so boot.xstate (+192) is always 64-byte aligned. */
  struct wkal_sh_boot_state boot;

  uint64_t magic;
  volatile uint32_t active;
  uint32_t title_id_len;
  char title_id[16];

  /* Resolved Mono & ReactApplicationSceneManager function pointers. */
  uint64_t mono_get_root_domain;
  uint64_t mono_thread_attach;
  uint64_t mono_string_new;
  uint64_t mono_string_length;
  uint64_t mono_string_chars;
  uint64_t fn_reload_app;

  volatile uint32_t calls_app;
  volatile uint32_t calls_con;
  volatile uint32_t calls_mix;
  volatile uint32_t filtered_app;
  volatile uint32_t filtered_con;
  volatile uint32_t filtered_mix;
  volatile uint32_t calls_asi_set;
  volatile uint32_t calls_asi_rem;
  volatile uint32_t calls_asi_get;
  volatile uint32_t blocked_asi;
  volatile uint32_t reload_count;
  uint32_t pad;
};
_Static_assert(sizeof(struct wkal_sh_shared) <= WKAL_SH_PS5_PAGE_SIZE, "shared exceeds 1 PS5 page");

/* Fixed entry-point table at offset 0 of the mapped RX stub page. */
struct wkal_sh_stub_header {
  uint64_t magic;
  uint64_t off_boot;
  uint64_t off_do_reload;
  uint64_t off_hook_app;
  uint64_t off_hook_con;
  uint64_t off_hook_mix;
  uint64_t off_hook_asi_set;
  uint64_t off_hook_asi_rem;
  uint64_t off_hook_asi_get;
};

static inline int wkal_sh_is_space(uint16_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline uint16_t wkal_sh_toupper(uint16_t c) {
  if (c >= 'a' && c <= 'z') {
    return (uint16_t)(c - ('a' - 'A'));
  }
  return c;
}

static inline int wkal_sh_append_cstr(char *dst, int *pos, int cap, const char *s) {
  while (*s) {
    if (*pos + 1 >= cap) {
      return -1;
    }
    dst[(*pos)++] = *s++;
  }
  return 0;
}

static inline int wkal_sh_append_u16_ascii(char *dst, int *pos, int cap,
                                           const uint16_t *src, int n) {
  for (int i = 0; i < n; i++) {
    uint16_t c = src[i];
    if (c == 0 || c >= 0x80 || *pos + 1 >= cap) {
      return -1;
    }
    dst[(*pos)++] = (char)c;
  }
  return 0;
}

static inline int wkal_sh_is_ident_char(uint16_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '_';
}

/* Case-insensitive ASCII word search inside UTF-16LE buffer (word boundaries). */
static inline int wkal_sh_u16_contains_word_ci(const uint16_t *hay, int hay_len,
                                               const char *word) {
  if (!hay || hay_len <= 0 || !word || !word[0]) {
    return 0;
  }
  int wlen = 0;
  while (word[wlen] != '\0') {
    wlen++;
  }
  if (wlen > hay_len) {
    return 0;
  }
  int limit = hay_len - wlen;
  for (int i = 0; i <= limit; i++) {
    if (i > 0 && wkal_sh_is_ident_char(hay[i - 1])) {
      continue;
    }
    if (i + wlen < hay_len && wkal_sh_is_ident_char(hay[i + wlen])) {
      continue;
    }
    int j = 0;
    while (j < wlen &&
           wkal_sh_toupper(hay[i + j]) ==
               wkal_sh_toupper((uint16_t)(unsigned char)word[j])) {
      j++;
    }
    if (j == wlen) {
      return 1;
    }
  }
  return 0;
}

/*
 * Rewrite an AppBrowse/ConceptBrowse/MixedItemAccessor SQLite WHERE clause
 * (UTF-16LE input from MonoString) into an ASCII/UTF-8 NUL-terminated buffer
 * excluding `title_id` on `col_expr` while preserving NULL rows.
 *
 * Returns output length (>0) on success, or -1 to leave the original string
 * untouched (unrecognized syntax, post-WHERE clauses, non-ASCII characters,
 * or buffer overflow).
 */
static inline int wkal_sh_rewrite_where_u16(const uint16_t *orig, int orig_len,
                                            const char *col_expr,
                                            const char *title_id,
                                            char *out, int out_cap) {
  if (!col_expr || !title_id || !out || out_cap < 64) {
    return -1;
  }
  for (int i = 0; i < 9; i++) {
    unsigned char c = (unsigned char)title_id[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
      return -1;
    }
  }
  if (title_id[9] != '\0') {
    return -1;
  }
  if (orig_len < 0 || orig_len > 1800) {
    return -1;
  }
  if (orig_len > 0 && !orig) {
    return -1;
  }

  int start = 0;
  while (start < orig_len && wkal_sh_is_space(orig[start])) {
    start++;
  }
  int end = orig_len;
  while (end > start && wkal_sh_is_space(orig[end - 1])) {
    end--;
  }

  int pos = 0;
  if (start == end) {
    if (wkal_sh_append_cstr(out, &pos, out_cap, " WHERE (") != 0 ||
        wkal_sh_append_cstr(out, &pos, out_cap, col_expr) != 0 ||
        wkal_sh_append_cstr(out, &pos, out_cap, " IS NULL OR ") != 0 ||
        wkal_sh_append_cstr(out, &pos, out_cap, col_expr) != 0 ||
        wkal_sh_append_cstr(out, &pos, out_cap, " <> '") != 0 ||
        wkal_sh_append_cstr(out, &pos, out_cap, title_id) != 0 ||
        wkal_sh_append_cstr(out, &pos, out_cap, "') ") != 0) {
      return -1;
    }
    out[pos] = '\0';
    return pos;
  }

  int rem = end - start;
  if (rem < 6 ||
      wkal_sh_toupper(orig[start + 0]) != 'W' ||
      wkal_sh_toupper(orig[start + 1]) != 'H' ||
      wkal_sh_toupper(orig[start + 2]) != 'E' ||
      wkal_sh_toupper(orig[start + 3]) != 'R' ||
      wkal_sh_toupper(orig[start + 4]) != 'E' ||
      (!wkal_sh_is_space(orig[start + 5]) && orig[start + 5] != '(')) {
    return -1;
  }

  int cond_start = start + 5;
  while (cond_start < end && wkal_sh_is_space(orig[cond_start])) {
    cond_start++;
  }
  if (cond_start >= end) {
    return -1;
  }

  /* Reject semicolons, SQL comments, or post-WHERE clauses that cannot safely
   * be wrapped inside AND (...). */
  int cond_len = end - cond_start;
  for (int i = 0; i < cond_len; i++) {
    uint16_t c = orig[cond_start + i];
    if (c == ';') {
      return -1;
    }
    if (i + 1 < cond_len) {
      uint16_t next = orig[cond_start + i + 1];
      if ((c == '-' && next == '-') || (c == '/' && next == '*')) {
        return -1;
      }
    }
  }
  if (wkal_sh_u16_contains_word_ci(orig + cond_start, cond_len, "ORDER") ||
      wkal_sh_u16_contains_word_ci(orig + cond_start, cond_len, "GROUP") ||
      wkal_sh_u16_contains_word_ci(orig + cond_start, cond_len, "HAVING") ||
      wkal_sh_u16_contains_word_ci(orig + cond_start, cond_len, "LIMIT") ||
      wkal_sh_u16_contains_word_ci(orig + cond_start, cond_len, "UNION")) {
    return -1;
  }

  if (wkal_sh_append_cstr(out, &pos, out_cap, " WHERE (") != 0 ||
      wkal_sh_append_cstr(out, &pos, out_cap, col_expr) != 0 ||
      wkal_sh_append_cstr(out, &pos, out_cap, " IS NULL OR ") != 0 ||
      wkal_sh_append_cstr(out, &pos, out_cap, col_expr) != 0 ||
      wkal_sh_append_cstr(out, &pos, out_cap, " <> '") != 0 ||
      wkal_sh_append_cstr(out, &pos, out_cap, title_id) != 0 ||
      wkal_sh_append_cstr(out, &pos, out_cap, "') AND (") != 0 ||
      wkal_sh_append_u16_ascii(out, &pos, out_cap, orig + cond_start, cond_len) != 0 ||
      wkal_sh_append_cstr(out, &pos, out_cap, ") ") != 0) {
    return -1;
  }

  out[pos] = '\0';
  return pos;
}

/* Case-sensitive ASCII substring search inside a Mono UTF-16LE string buffer. */
static inline int wkal_sh_u16_contains_ascii(const uint16_t *hay, int hay_len,
                                             const char *needle) {
  if (!hay || hay_len <= 0 || !needle || !needle[0]) {
    return 0;
  }
  int nlen = 0;
  while (needle[nlen] != '\0') {
    nlen++;
  }
  if (nlen > hay_len) {
    return 0;
  }
  int limit = hay_len - nlen;
  for (int i = 0; i <= limit; i++) {
    int j = 0;
    while (j < nlen && hay[i + j] == (uint16_t)(unsigned char)needle[j]) {
      j++;
    }
    if (j == nlen) {
      return 1;
    }
  }
  return 0;
}
#endif
