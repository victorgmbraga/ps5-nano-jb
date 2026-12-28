// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * RAM-only SceShellUI homescreen shortcut hider.
 *
 * Installs position-independent BuildWhereClause wrappers into SceShellUI's
 * Sce.Vsh.Accessor.Db.dll.sprx and triggers an in-place NPXS40002 (HomeUI)
 * reload via ReactApplicationSceneManager.ReloadApp. Never writes to app.db
 * or appinfo.db, so the shortcut reappears automatically after any reboot.
 */

#include "shellui_hide.h"

#include <string.h>

static uint16_t sh_rd16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t sh_rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t sh_rd64(const uint8_t *p) {
  return (uint64_t)sh_rd32(p) | ((uint64_t)sh_rd32(p + 4) << 32);
}

static int sh_coded_idx_size(const uint32_t *rows, const int *tables,
                             int ntables, int tag_bits) {
  uint32_t max_rows = 0;
  for (int i = 0; i < ntables; i++) {
    if (tables[i] >= 0 && rows[tables[i]] > max_rows) {
      max_rows = rows[tables[i]];
    }
  }
  return (max_rows < (1u << (16 - tag_bits))) ? 2 : 4;
}

static const char *sh_checked_cstr(const uint8_t *heap, size_t heap_sz,
                                   uint32_t off) {
  if (off >= heap_sz) {
    return NULL;
  }
  const uint8_t *s = heap + off;
  size_t rem = heap_sz - off;
  if (!memchr(s, '\0', rem)) {
    return NULL;
  }
  return (const char *)s;
}

int wkal_sh_validate_title_id(const char *title_id) {
  if (!title_id) {
    return 0;
  }
  for (int i = 0; i < 9; i++) {
    unsigned char c = (unsigned char)title_id[i];
    int ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    if (!ok) {
      return 0;
    }
  }
  return title_id[9] == '\0';
}

static size_t sh_decode_prologue_insn(const uint8_t *code, size_t rem,
                                      int *is_rip_cmpb) {
  *is_rip_cmpb = 0;
  if (!code || rem == 0) {
    return 0;
  }
  uint8_t b = code[0];
  /* 1-byte push r{a,c,d,b,sp,bp,si,di}: 50..57 */
  if (b >= 0x50 && b <= 0x57) {
    return 1;
  }
  /* REX.B push r8..r15: 41 50..57 */
  if (b == 0x41 && rem >= 2 && code[1] >= 0x50 && code[1] <= 0x57) {
    return 2;
  }
  /* mov rbp, rsp: 48 89 e5 or 48 8b ec */
  if (b == 0x48 && rem >= 3 &&
      ((code[1] == 0x89 && code[2] == 0xe5) ||
       (code[1] == 0x8b && code[2] == 0xec))) {
    return 3;
  }
  /* sub rsp, imm8: 48 83 ec imm8 */
  if (b == 0x48 && rem >= 4 && code[1] == 0x83 && code[2] == 0xec) {
    return 4;
  }
  /* sub rsp, imm32: 48 81 ec imm32 */
  if (b == 0x48 && rem >= 7 && code[1] == 0x81 && code[2] == 0xec) {
    return 7;
  }
  /* mov [rbp+disp8], reg64: (48|4c) 89 (ModRM mod=01 rm=101) disp8 */
  if ((b == 0x48 || b == 0x4c) && rem >= 4 &&
      code[1] == 0x89 && (code[2] & 0xc7) == 0x45) {
    return 4;
  }
  /* mov [rbp+disp32], reg64: (48|4c) 89 (ModRM mod=10 rm=101) disp32 */
  if ((b == 0x48 || b == 0x4c) && rem >= 7 &&
      code[1] == 0x89 && (code[2] & 0xc7) == 0x85) {
    return 7;
  }
  /* mov [rsp+disp8], reg64 / mov reg64, [rsp+disp8] (SIB 0x24) */
  if ((b == 0x48 || b == 0x49 || b == 0x4c || b == 0x4d) && rem >= 5 &&
      (code[1] == 0x89 || code[1] == 0x8b) &&
      (code[2] & 0xc7) == 0x44 && code[3] == 0x24) {
    return 5;
  }
  /* mov reg64, [reg64+disp8] (no SIB): (48|49|4c|4d) 8b (mod=01 rm!=100) disp8 */
  if ((b == 0x48 || b == 0x49 || b == 0x4c || b == 0x4d) && rem >= 4 &&
      code[1] == 0x8b && (code[2] & 0xc0) == 0x40 && (code[2] & 0x07) != 0x04) {
    return 4;
  }
  /* mov reg64, reg64 (non-RIP-relative): (48|49|4c|4d) (89|8b) (c0..ff) */
  if ((b == 0x48 || b == 0x49 || b == 0x4c || b == 0x4d) && rem >= 3 &&
      (code[1] == 0x89 || code[1] == 0x8b) && (code[2] & 0xc0) == 0xc0) {
    return 3;
  }
  /* mov/xor/test reg32, reg32 without REX: (89|8b|31|33|85) (c0..ff) */
  if ((b == 0x89 || b == 0x8b || b == 0x31 || b == 0x33 || b == 0x85) &&
      rem >= 2 && (code[1] & 0xc0) == 0xc0) {
    return 2;
  }
  /* mov/xor/test reg, reg with REX (40..4f): rex (89|8b|31|33|85) (c0..ff) */
  if (b >= 0x40 && b <= 0x4f && rem >= 3 &&
      (code[1] == 0x89 || code[1] == 0x8b || code[1] == 0x31 ||
       code[1] == 0x33 || code[1] == 0x85) &&
      (code[2] & 0xc0) == 0xc0) {
    return 3;
  }
  /* Explicit NOPs: 90, 66 90, 0f 1f 00, 0f 1f 40 xx, 0f 1f 44 00 xx */
  if (b == 0x90) {
    return 1;
  }
  if (b == 0x66 && rem >= 2 && code[1] == 0x90) {
    return 2;
  }
  if (b == 0x0f && rem >= 3 && code[1] == 0x1f) {
    if (code[2] == 0x00) {
      return 3;
    }
    if (code[2] == 0x40 && rem >= 4) {
      return 4;
    }
    if (code[2] == 0x44 && rem >= 5 && code[3] == 0x00) {
      return 5;
    }
  }
  /* cmpb $imm8, disp32(%rip): 80 3d <disp32> <imm8> (relocated in trampoline) */
  if (b == 0x80 && rem >= 7 && code[1] == 0x3d) {
    *is_rip_cmpb = 1;
    return 7;
  }
  return 0;
}

size_t wkal_sh_measure_safe_prologue(const uint8_t *code, size_t max_len) {
  if (!code || max_len < 12) {
    return 0;
  }
  size_t pos = 0;
  int rip_cmpb_count = 0;
  while (pos < 12 && pos < max_len) {
    int is_rip = 0;
    size_t ilen = sh_decode_prologue_insn(code + pos, max_len - pos, &is_rip);
    if (ilen == 0) {
      return 0;
    }
    if (is_rip && ++rip_cmpb_count > 1) {
      return 0;
    }
    pos += ilen;
  }
  return (pos >= 12 && pos <= 28) ? pos : 0;
}

size_t wkal_sh_match_evf_stub(const uint8_t code[32]) {
  if (!code) {
    return 0;
  }
  size_t pos;
  uint32_t num = 0;
  if (memcmp(code, "\x48\xc7\xc0", 3) == 0) {
    memcpy(&num, code + 3, sizeof(num));
    pos = 7;
  } else if (code[0] == 0xb8) {
    memcpy(&num, code + 1, sizeof(num));
    pos = 5;
  } else {
    return 0;
  }
  if (num != 542u) {
    return 0;
  }
  if (memcmp(code + pos, "\x49\x89\xca", 3) != 0 &&
      memcmp(code + pos, "\x4c\x8b\xd1", 3) != 0) {
    return 0;
  }
  pos += 3;
  if (memcmp(code + pos, "\x0f\x05\x72\x01\xc3", 5) != 0) {
    return 0;
  }
  return pos + 2;
}

size_t wkal_sh_find_syscall_insn(const uint8_t code[16]) {
  if (!code) {
    return 0;
  }
  if (code[0xa] == 0x0f && code[0xb] == 0x05) {
    return 0xa;
  }
  for (size_t i = 1; i + 3 <= 16; i++) {
    if (code[i] == 0x0f && code[i + 1] == 0x05 &&
        (code[i + 2] == 0x72 || code[i + 2] == 0xc3)) {
      return i;
    }
  }
  return 0;
}

void wkal_sh_build_xom_jump(uint8_t out[32], size_t orig_len, uintptr_t target) {
  if (orig_len > 32) {
    orig_len = 32;
  }
  memset(out, 0x90, orig_len);
  /* XOM-safe 12-byte jump (instruction fetch only, zero data read from .text):
   * movabs rax, target ; jmp rax */
  out[0] = 0x48;
  out[1] = 0xb8;
  uint64_t addr64 = (uint64_t)target;
  memcpy(out + 2, &addr64, sizeof(addr64));
  out[10] = 0xff;
  out[11] = 0xe0;
}

void wkal_sh_build_trampoline(uint8_t out[64], const uint8_t *orig_bytes,
                              size_t orig_len, uintptr_t resume_addr) {
  memset(out, 0xcc, 64);
  if (!orig_bytes || orig_len > 48) {
    return;
  }
  memcpy(out, orig_bytes, orig_len);
  /* RIP-relative indirect jump (14 bytes): jmp qword ptr [rip + 0]; <addr64>.
   * Safe on our RX trampoline page (non-XOM) and preserves every GPR/flag
   * (including RAX when the prologue initializes it, e.g. xor eax, eax). */
  out[orig_len + 0] = 0xff;
  out[orig_len + 1] = 0x25;
  out[orig_len + 2] = 0x00;
  out[orig_len + 3] = 0x00;
  out[orig_len + 4] = 0x00;
  out[orig_len + 5] = 0x00;
  uint64_t addr64 = (uint64_t)resume_addr;
  memcpy(out + orig_len + 6, &addr64, sizeof(addr64));
}

int wkal_sh_build_trampoline_reloc(uint8_t out[64], uintptr_t orig_addr,
                                   const uint8_t *orig_bytes, size_t orig_len,
                                   uintptr_t resume_addr) {
  memset(out, 0xcc, 64);
  if (!orig_bytes || orig_len == 0 || orig_len > 32) {
    return -1;
  }
  size_t ipos = 0;
  size_t opos = 0;
  while (ipos < orig_len) {
    int is_rip = 0;
    size_t ilen = sh_decode_prologue_insn(orig_bytes + ipos, orig_len - ipos,
                                          &is_rip);
    if (ilen == 0) {
      return -1;
    }
    if (is_rip) {
      /* Relocate: 80 3d <disp32> <imm8>  ->  movabs r11, abs; cmpb [r11], imm8 */
      if (opos + 14 + 14 > 64) {
        return -1;
      }
      int32_t disp = 0;
      memcpy(&disp, orig_bytes + ipos + 2, sizeof(disp));
      uint64_t abs_addr = (uint64_t)((intptr_t)(orig_addr + ipos + 7) +
                                     (intptr_t)disp);
      uint8_t imm8 = orig_bytes[ipos + 6];
      out[opos + 0] = 0x49;
      out[opos + 1] = 0xbb;
      memcpy(out + opos + 2, &abs_addr, sizeof(abs_addr));
      out[opos + 10] = 0x41;
      out[opos + 11] = 0x80;
      out[opos + 12] = 0x3b;
      out[opos + 13] = imm8;
      opos += 14;
    } else {
      if (opos + ilen + 14 > 64) {
        return -1;
      }
      memcpy(out + opos, orig_bytes + ipos, ilen);
      opos += ilen;
    }
    ipos += ilen;
  }
  /* Zero-clobber RIP-relative indirect jump: jmp qword ptr [rip + 0]; <addr64> */
  out[opos + 0] = 0xff;
  out[opos + 1] = 0x25;
  out[opos + 2] = 0x00;
  out[opos + 3] = 0x00;
  out[opos + 4] = 0x00;
  out[opos + 5] = 0x00;
  uint64_t addr64 = (uint64_t)resume_addr;
  memcpy(out + opos + 6, &addr64, sizeof(addr64));
  return 0;
}

int wkal_sh_decode_aot_call_slot(const uint8_t insn[5], uintptr_t slot_addr,
                                 uintptr_t *out_target) {
  if (!insn || !out_target || insn[0] != 0xe8) {
    return -1;
  }
  int32_t rel = 0;
  memcpy(&rel, insn + 1, sizeof(rel));
  *out_target = (uintptr_t)((intptr_t)slot_addr + 5 + (intptr_t)rel);
  return 0;
}

struct sh_cli_streams {
  const uint8_t *tilde;
  size_t tilde_sz;
  const uint8_t *strings;
  size_t strings_sz;
  const uint8_t *blob;
  size_t blob_sz;
  const uint8_t *us;
  size_t us_sz;
};

static int sh_read_compressed_uint(const uint8_t *buf, size_t len,
                                   size_t *pos, uint32_t *out) {
  if (!buf || !pos || !out || *pos >= len) {
    return -1;
  }
  uint8_t b0 = buf[*pos];
  if ((b0 & 0x80u) == 0u) {
    *out = b0;
    *pos += 1u;
    return 0;
  }
  if ((b0 & 0xc0u) == 0x80u) {
    if (*pos + 2u > len) {
      return -1;
    }
    *out = (((uint32_t)(b0 & 0x3fu)) << 8) | (uint32_t)buf[*pos + 1u];
    *pos += 2u;
    return 0;
  }
  if ((b0 & 0xe0u) == 0xc0u) {
    if (*pos + 4u > len) {
      return -1;
    }
    *out = (((uint32_t)(b0 & 0x1fu)) << 24) |
           ((uint32_t)buf[*pos + 1u] << 16) |
           ((uint32_t)buf[*pos + 2u] << 8) |
           (uint32_t)buf[*pos + 3u];
    *pos += 4u;
    return 0;
  }
  return -1;
}

static int sh_parse_cli_streams_at(const uint8_t *md, size_t md_len,
                                   struct sh_cli_streams *out) {
  memset(out, 0, sizeof(*out));
  if (md_len < 24) {
    return -1;
  }

  uint32_t ver_len = sh_rd32(md + 12);
  if (ver_len > 256) {
    return -1;
  }
  size_t pos = 16u + ((size_t)(ver_len + 3u) & ~(size_t)3u);
  if (pos + 4 > md_len) {
    return -1;
  }
  uint16_t streams = sh_rd16(md + pos + 2);
  pos += 4;
  if (streams == 0 || streams > 32) {
    return -1;
  }

  for (uint16_t s = 0; s < streams; s++) {
    if (pos + 9 > md_len) {
      return -1;
    }
    uint32_t soff = sh_rd32(md + pos);
    uint32_t ssz = sh_rd32(md + pos + 4);
    const char *sname = sh_checked_cstr(md, md_len, (uint32_t)(pos + 8));
    if (!sname) {
      return -1;
    }
    size_t nlen = strlen(sname);
    if (nlen > 32) {
      return -1;
    }
    size_t entry_sz = 8u + ((nlen + 1u + 3u) & ~(size_t)3u);
    if (entry_sz > md_len - pos) {
      return -1;
    }
    pos += entry_sz;
    if ((size_t)soff > md_len || (size_t)ssz > md_len - (size_t)soff) {
      return -1;
    }
    if (strcmp(sname, "#~") == 0 || strcmp(sname, "#-") == 0) {
      out->tilde = md + soff;
      out->tilde_sz = ssz;
    } else if (strcmp(sname, "#Strings") == 0) {
      out->strings = md + soff;
      out->strings_sz = ssz;
    } else if (strcmp(sname, "#Blob") == 0) {
      out->blob = md + soff;
      out->blob_sz = ssz;
    } else if (strcmp(sname, "#US") == 0) {
      out->us = md + soff;
      out->us_sz = ssz;
    }
  }
  return (out->tilde && out->strings && out->tilde_sz >= 24) ? 0 : -1;
}

static int sh_parse_cli_streams(const uint8_t *ro_buf, size_t ro_len,
                                struct sh_cli_streams *out) {
  memset(out, 0, sizeof(*out));
  if (!ro_buf || ro_len < 64) {
    return -1;
  }

  for (size_t i = 0; i + 24 <= ro_len; i++) {
    if (ro_buf[i] == 'B' && ro_buf[i + 1] == 'S' &&
        ro_buf[i + 2] == 'J' && ro_buf[i + 3] == 'B') {
      if (sh_parse_cli_streams_at(ro_buf + i, ro_len - i, out) == 0) {
        return 0;
      }
    }
  }
  memset(out, 0, sizeof(*out));
  return -1;
}

/* Verify ECMA-335 II.23.2.1 MethodDefSig against expected static/arity. */
static int sh_check_method_sig_blob(const uint8_t *blob, size_t blob_sz,
                                    uint32_t sig_idx, int expect_static,
                                    int expect_param_count) {
  if (!blob || sig_idx >= blob_sz) {
    return 0;
  }
  size_t bpos = (size_t)sig_idx;
  uint32_t sig_len = 0;
  if (sh_read_compressed_uint(blob, blob_sz, &bpos, &sig_len) != 0) {
    return 0;
  }
  if (sig_len < 2u || sig_len > blob_sz - bpos) {
    return 0;
  }

  const uint8_t *sig = blob + bpos;
  uint8_t call_conv = sig[0];
  /* Reject generic methods (extra hidden RGCTX argument in Mono AOT). */
  if (call_conv & 0x10u) {
    return 0;
  }
  int has_this = (call_conv & 0x20u) != 0;
  if (expect_static == 1 && has_this) {
    return 0;
  }
  if (expect_static == 0 && !has_this) {
    return 0;
  }

  size_t spos = 1u;
  uint32_t param_count = 0;
  if (sh_read_compressed_uint(sig, sig_len, &spos, &param_count) != 0) {
    return 0;
  }
  if (expect_param_count >= 0 && param_count != (uint32_t)expect_param_count) {
    return 0;
  }
  return 1;
}

int wkal_sh_find_cli_method(const uint8_t *ro_buf, size_t ro_len,
                            const struct wkal_sh_cli_method_spec *spec,
                            struct wkal_sh_cli_method_info *out) {
  if (!ro_buf || !spec || !spec->class_name || !spec->method_name || !out) {
    return -1;
  }
  struct sh_cli_streams st;
  if (sh_parse_cli_streams(ro_buf, ro_len, &st) != 0) {
    return -1;
  }

  int check_sig = (spec->expect_static >= 0 || spec->expect_param_count >= 0);
  if (check_sig && (!st.blob || st.blob_sz < 2)) {
    return -1;
  }

  const uint8_t *tilde = st.tilde;
  size_t tilde_sz = st.tilde_sz;
  const uint8_t *strings = st.strings;
  size_t strings_sz = st.strings_sz;

  uint8_t hs = tilde[6];
  size_t str_sz = (hs & 1u) ? 4u : 2u;
  size_t guid_sz = (hs & 2u) ? 4u : 2u;
  size_t blob_sz = (hs & 4u) ? 4u : 2u;
  uint64_t valid = sh_rd64(tilde + 8);

  uint32_t rows[64];
  memset(rows, 0, sizeof(rows));
  size_t tp = 24;
  for (int t = 0; t < 64; t++) {
    if (valid & (1ULL << t)) {
      if (tp + 4 > tilde_sz) {
        return -1;
      }
      rows[t] = sh_rd32(tilde + tp);
      tp += 4;
    }
  }
  if (rows[2] == 0 || rows[6] == 0 || rows[2] > 65535u || rows[6] > 262144u) {
    return -1;
  }

  int rs_t[] = {0x00, 0x1a, 0x23, 0x01};
  size_t rs_sz = (size_t)sh_coded_idx_size(rows, rs_t, 4, 2);
  int td_t[] = {0x02, 0x01, 0x1b};
  size_t td_sz = (size_t)sh_coded_idx_size(rows, td_t, 3, 2);
  size_t f_sz = rows[4] < 65536u ? 2u : 4u;
  size_t m_sz = rows[6] < 65536u ? 2u : 4u;
  size_t p_sz = rows[8] < 65536u ? 2u : 4u;

  size_t sz_tbl[7];
  sz_tbl[0] = 2u + str_sz + 3u * guid_sz;
  sz_tbl[1] = rs_sz + 2u * str_sz;
  sz_tbl[2] = 4u + 2u * str_sz + td_sz + f_sz + m_sz;
  sz_tbl[3] = 0u;
  sz_tbl[4] = 2u + str_sz + blob_sz;
  sz_tbl[5] = 0u;
  sz_tbl[6] = 4u + 2u + 2u + str_sz + blob_sz + p_sz;

  const uint8_t *tbl_ptr[7];
  memset(tbl_ptr, 0, sizeof(tbl_ptr));
  for (int t = 0; t <= 6; t++) {
    if (rows[t] > 0 && sz_tbl[t] == 0) {
      return -1;
    }
    size_t bytes = (size_t)rows[t] * sz_tbl[t];
    if (bytes > tilde_sz - tp) {
      return -1;
    }
    tbl_ptr[t] = tilde + tp;
    tp += bytes;
  }

  size_t fo = 4u + 2u * str_sz + td_sz;
  uint32_t matches = 0;
  uint32_t found_idx = 0;

  for (uint32_t i = 0; i < rows[2]; i++) {
    const uint8_t *r = tbl_ptr[2] + (size_t)i * sz_tbl[2];
    uint32_t ni = (str_sz == 4u) ? sh_rd32(r + 4) : sh_rd16(r + 4);
    const char *cname = sh_checked_cstr(strings, strings_sz, ni);
    if (!cname || strcmp(cname, spec->class_name) != 0) {
      continue;
    }

    uint32_t ml = (m_sz == 4u) ? sh_rd32(r + fo + f_sz)
                               : sh_rd16(r + fo + f_sz);
    uint32_t mln = rows[6] + 1u;
    if (i + 1u < rows[2]) {
      const uint8_t *rn = tbl_ptr[2] + (size_t)(i + 1u) * sz_tbl[2];
      mln = (m_sz == 4u) ? sh_rd32(rn + fo + f_sz)
                         : sh_rd16(rn + fo + f_sz);
    }
    if (ml < 1u || mln < ml || mln > rows[6] + 1u) {
      return -1;
    }

    for (uint32_t m = ml; m < mln; m++) {
      const uint8_t *mr = tbl_ptr[6] + (size_t)(m - 1u) * sz_tbl[6];
      uint32_t mi = (str_sz == 4u) ? sh_rd32(mr + 8) : sh_rd16(mr + 8);
      const char *mname = sh_checked_cstr(strings, strings_sz, mi);
      if (!mname || strcmp(mname, spec->method_name) != 0) {
        continue;
      }
      if (spec->expect_static >= 0) {
        uint16_t mflags = sh_rd16(mr + 6);
        int is_static = (mflags & 0x0010u) != 0; /* mdStatic */
        if (is_static != spec->expect_static) {
          continue;
        }
      }
      if (check_sig) {
        uint32_t sig_idx = (blob_sz == 4u) ? sh_rd32(mr + 8 + str_sz)
                                           : sh_rd16(mr + 8 + str_sz);
        if (!sh_check_method_sig_blob(st.blob, st.blob_sz, sig_idx,
                                      spec->expect_static,
                                      spec->expect_param_count)) {
          continue;
        }
      }
      matches++;
      found_idx = m - 1u;
    }
  }

  if (matches != 1u) {
    return -1;
  }
  out->method_index = found_idx;
  out->method_count = rows[6];
  return 0;
}

int wkal_sh_find_cli_method_index(const uint8_t *ro_buf, size_t ro_len,
                                  const char *target_class,
                                  const char *target_method,
                                  uint32_t *out_method_index) {
  if (!out_method_index) {
    return -1;
  }
  struct wkal_sh_cli_method_spec spec = {
      .class_name = target_class,
      .method_name = target_method,
      .expect_static = -1,
      .expect_param_count = -1,
  };
  struct wkal_sh_cli_method_info info;
  if (wkal_sh_find_cli_method(ro_buf, ro_len, &spec, &info) != 0) {
    return -1;
  }
  *out_method_index = info.method_index;
  return 0;
}

static int sh_us_entry_has_alias_token(const uint8_t *u16_bytes, size_t nchars,
                                       const char *alias) {
  size_t alen = strlen(alias);
  if (alen == 0 || alen > nchars) {
    return 0;
  }
  for (size_t i = 0; i + alen <= nchars; i++) {
    uint16_t prev = (i > 0) ? sh_rd16(u16_bytes + (i - 1u) * 2u) : (uint16_t)' ';
    if (wkal_sh_is_ident_char(prev)) {
      continue;
    }
    size_t j = 0;
    while (j < alen) {
      uint16_t c = sh_rd16(u16_bytes + (i + j) * 2u);
      if (wkal_sh_toupper(c) != wkal_sh_toupper((uint16_t)(unsigned char)alias[j])) {
        break;
      }
      j++;
    }
    if (j != alen) {
      continue;
    }
    if (i + alen < nchars) {
      uint16_t next = sh_rd16(u16_bytes + (i + alen) * 2u);
      /* Match "<alias>." or SQL alias delimiter ("AS <alias> ", " <alias>,") */
      if (next == '.' ||
          (wkal_sh_is_space(prev) &&
           (wkal_sh_is_space(next) || next == ',' || next == ')'))) {
        return 1;
      }
    } else if (i > 0 && wkal_sh_is_space(prev)) {
      return 1;
    }
  }
  return 0;
}

static int sh_us_entry_has_ident_ci(const uint8_t *u16_bytes, size_t nchars,
                                    const char *ident) {
  size_t ilen = strlen(ident);
  if (ilen == 0 || ilen > nchars) {
    return 0;
  }
  for (size_t i = 0; i + ilen <= nchars; i++) {
    if (i > 0 && wkal_sh_is_ident_char(sh_rd16(u16_bytes + (i - 1u) * 2u))) {
      continue;
    }
    if (i + ilen < nchars &&
        wkal_sh_is_ident_char(sh_rd16(u16_bytes + (i + ilen) * 2u))) {
      continue;
    }
    size_t j = 0;
    while (j < ilen) {
      uint16_t c = sh_rd16(u16_bytes + (i + j) * 2u);
      if (wkal_sh_toupper(c) != wkal_sh_toupper((uint16_t)(unsigned char)ident[j])) {
        break;
      }
      j++;
    }
    if (j == ilen) {
      return 1;
    }
  }
  return 0;
}

int wkal_sh_verify_cli_us_sql_alias(const uint8_t *ro_buf, size_t ro_len,
                                    const char *alias, const char *column) {
  if (!ro_buf || !alias || !alias[0] || !column || !column[0]) {
    return 0;
  }
  struct sh_cli_streams st;
  if (sh_parse_cli_streams(ro_buf, ro_len, &st) != 0 ||
      !st.us || st.us_sz < 2) {
    return 0;
  }

  int saw_alias = 0;
  int saw_column = 0;
  size_t pos = 1u; /* #US[0] is the empty string sentinel 0x00 */
  while (pos < st.us_sz) {
    uint32_t entry_len = 0;
    if (sh_read_compressed_uint(st.us, st.us_sz, &pos, &entry_len) != 0) {
      break;
    }
    if (entry_len > st.us_sz - pos) {
      break;
    }
    if (entry_len >= 3u) {
      /* ECMA-335 #US entries are UTF-16LE chars + 1 trailing flag byte. */
      size_t nchars = (size_t)(entry_len - 1u) / 2u;
      const uint8_t *chars = st.us + pos;
      if (!saw_alias && sh_us_entry_has_alias_token(chars, nchars, alias)) {
        saw_alias = 1;
      }
      if (!saw_column && sh_us_entry_has_ident_ci(chars, nchars, column)) {
        saw_column = 1;
      }
      if (saw_alias && saw_column) {
        return 1;
      }
    }
    pos += (size_t)entry_len;
  }
  return 0;
}

static int sh_validate_aot_table_cand(uintptr_t cand,
                                      uintptr_t ro_start, const uint8_t *ro_buf,
                                      size_t ro_len,
                                      uintptr_t exec_start, uintptr_t exec_end,
                                      uint32_t method_count,
                                      uint32_t target_method_index,
                                      uintptr_t *out_target_fn) {
  if (!cand || cand < ro_start || cand >= ro_start + ro_len) {
    return 0;
  }
  size_t table_off = (size_t)(cand - ro_start);
  if (method_count == 0 || target_method_index >= method_count) {
    return 0;
  }
  uint64_t total_bytes = (uint64_t)method_count * 5u;
  if (total_bytes > ro_len - table_off) {
    return 0;
  }

  size_t tgt_off = table_off + (size_t)target_method_index * 5u;
  uintptr_t tgt_slot = cand + (uintptr_t)target_method_index * 5u;
  uintptr_t tgt_fn = 0;
  if (wkal_sh_decode_aot_call_slot(ro_buf + tgt_off, tgt_slot, &tgt_fn) != 0) {
    return 0;
  }
  if (tgt_fn < exec_start || tgt_fn + 32u > exec_end) {
    return 0;
  }

  /* Spot-check surrounding slots to rule out accidental single 0xe8 matches. */
  uint32_t win_start = target_method_index > 16u ? target_method_index - 16u : 0u;
  uint32_t win_end = win_start + 32u;
  if (win_end > method_count) {
    win_end = method_count;
  }
  uint32_t valid_calls = 0;
  uint32_t bad_slots = 0;
  for (uint32_t i = win_start; i < win_end; i++) {
    const uint8_t *slot_b = ro_buf + table_off + (size_t)i * 5u;
    uintptr_t slot_a = cand + (uintptr_t)i * 5u;
    if (slot_b[0] == 0xe8) {
      uintptr_t fn = 0;
      if (wkal_sh_decode_aot_call_slot(slot_b, slot_a, &fn) == 0 &&
          fn >= exec_start && fn < exec_end) {
        valid_calls++;
      } else {
        bad_slots++;
      }
    } else if (slot_b[0] != 0x00 && slot_b[0] != 0x90 && slot_b[0] != 0xcc) {
      bad_slots++;
    }
  }
  if (method_count >= 3u && valid_calls < 2u) {
    return 0;
  }
  if (bad_slots > valid_calls) {
    return 0;
  }

  *out_target_fn = tgt_fn;
  return 1;
}

int wkal_sh_find_aot_method_table(const uint64_t *words, size_t word_count,
                                  uintptr_t ro_start, const uint8_t *ro_buf,
                                  size_t ro_len,
                                  uintptr_t exec_start, uintptr_t exec_end,
                                  uint32_t method_count,
                                  uint32_t target_method_index,
                                  uintptr_t *out_maddrs,
                                  uintptr_t *out_target_fn) {
  if (!words || word_count == 0 || !ro_buf || ro_len < 5 ||
      exec_start >= exec_end || !out_maddrs || !out_target_fn) {
    return -1;
  }

  /* Fast-path: check canonical MonoAotFileInfo.method_addresses at index 8. */
  if (word_count > 8u) {
    uintptr_t fn = 0;
    uintptr_t cand = (uintptr_t)words[8];
    if (sh_validate_aot_table_cand(cand, ro_start, ro_buf, ro_len,
                                   exec_start, exec_end, method_count,
                                   target_method_index, &fn)) {
      *out_maddrs = cand;
      *out_target_fn = fn;
      return 0;
    }
  }

  /* Fallback for shifted MonoAotFileInfo layouts across Mono AOT versions:
   * require a unique valid table pointer among all words[]. */
  uintptr_t found_maddrs = 0;
  uintptr_t found_fn = 0;
  int matches = 0;
  for (size_t i = 0; i < word_count; i++) {
    if (i == 8u) {
      continue;
    }
    uintptr_t cand = (uintptr_t)words[i];
    if (matches > 0 && cand == found_maddrs) {
      continue;
    }
    uintptr_t fn = 0;
    if (sh_validate_aot_table_cand(cand, ro_start, ro_buf, ro_len,
                                   exec_start, exec_end, method_count,
                                   target_method_index, &fn)) {
      found_maddrs = cand;
      found_fn = fn;
      matches++;
    }
  }
  if (matches != 1) {
    return -1;
  }
  *out_maddrs = found_maddrs;
  *out_target_fn = found_fn;
  return 0;
}

#define SH_MAX_SYSCTL_CAP (32u * 1024u * 1024u)

size_t wkal_sh_next_sysctl_cap(size_t current_cap, size_t probe_size) {
  size_t base = (current_cap == 0) ? probe_size : current_cap;
  if (base == 0 || base > SH_MAX_SYSCTL_CAP) {
    return 0;
  }
  if (current_cap >= SH_MAX_SYSCTL_CAP) {
    return 0;
  }
  size_t bump = (base / 2u) + 65536u;
  if (bump > SH_MAX_SYSCTL_CAP - base) {
    return SH_MAX_SYSCTL_CAP;
  }
  return base + bump;
}

int32_t wkal_sh_select_shellui_pid(const struct wkal_sh_pid_cand *cands,
                                   size_t count) {
  if (!cands || count == 0) {
    return -1;
  }
  if (count == 1u) {
    return cands[0].pid > 0 ? cands[0].pid : -1;
  }
  int32_t best = -1;
  for (size_t i = 0; i < count; i++) {
    if (cands[i].pid <= 0 || !cands[i].has_home_modules) {
      continue;
    }
    if (best < 0 || cands[i].pid < best) {
      best = cands[i].pid;
    }
  }
  return best;
}

#ifndef WKAL_SHELLUI_HIDE_HOST_TEST

#include <errno.h>
#include <machine/reg.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/klog.h>

#include "asset.h"

INCASSET(wkal_sh_stub_bin, "shellui_hide_stub.bin");

#define SH_DEBUG_AUTHID   0x4800000000010003ULL
#define SH_MAX_ATTEMPTS   12
#define SH_RETRY_DELAY_US 250000
#define SH_MAX_RO_SCAN_SZ (16u * 1024u * 1024u)
#define SH_MAX_RO_SEGS    8
#define SH_NUM_SITES      6

struct sh_ro_seg {
  uintptr_t start;
  uintptr_t end;
};

struct sh_module_ranges {
  uintptr_t exec_start;
  uintptr_t exec_end;
  struct sh_ro_seg ro[SH_MAX_RO_SEGS];
  int ro_count;
};

struct sh_creds {
  pid_t self;
  uint64_t authid;
  uint8_t caps[16];
  int modified;
};

struct sh_evf_site {
  intptr_t syscall_ret;
  intptr_t caller_ret;
  intptr_t sysc_insn;
};

struct sh_hook_site {
  uintptr_t fn;
  size_t orig_len;
  uint8_t orig_bytes[32];
  uint8_t jmp_bytes[32];
  int enabled;
};

static __attribute__((noinline)) long sh_syscall4(long num, long a, long b,
                                                  long c, long d) {
  register long r10 __asm__("r10") = d;
  unsigned char carry;
  __asm__ volatile("syscall\n\tsetc %1"
                   : "+a"(num), "=qm"(carry), "+D"(a), "+S"(b), "+d"(c), "+r"(r10)
                   :
                   : "rcx", "r11", "memory", "cc");
  if (carry) {
    errno = (int)num;
    return -1;
  }
  return num;
}

static int sh_ptrace(int op, pid_t pid, caddr_t addr, int data) {
  return (int)sh_syscall4(SYS_ptrace, (long)op, (long)pid,
                          (long)(uintptr_t)addr, (long)data);
}

static pid_t sh_waitpid(pid_t pid, int *status, int options) {
  return (pid_t)sh_syscall4(SYS_wait4, (long)pid, (long)(uintptr_t)status,
                            (long)options, 0L);
}

static int sh_ensure_debug_creds(struct sh_creds *s) {
  memset(s, 0, sizeof(*s));
  s->self = getpid();
  s->authid = kernel_get_ucred_authid(s->self);
  if (!s->authid || kernel_get_ucred_caps(s->self, s->caps)) {
    return -1;
  }
  uint8_t full[16];
  memset(full, 0xff, sizeof(full));
  if (s->authid == SH_DEBUG_AUTHID &&
      memcmp(s->caps, full, sizeof(full)) == 0) {
    return 0;
  }
  s->modified = 1;
  if (kernel_set_ucred_authid(s->self, SH_DEBUG_AUTHID) ||
      kernel_set_ucred_caps(s->self, full)) {
    return -1;
  }
  return 0;
}

static void sh_restore_debug_creds(struct sh_creds *s) {
  if (!s->modified) {
    return;
  }
  (void)kernel_set_ucred_caps(s->self, s->caps);
  (void)kernel_set_ucred_authid(s->self, s->authid);
  s->modified = 0;
}

static int64_t sh_now_ms(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return -1;
  }
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int sh_wait_stop(pid_t pid, int *status, int timeout_ms) {
  int64_t st = sh_now_ms();
  if (st < 0) {
    return -1;
  }
  for (;;) {
    pid_t r = sh_waitpid(pid, status, WNOHANG);
    if (r == pid) {
      if (WIFSTOPPED(*status)) {
        return 0;
      }
      errno = ESRCH;
      return -1;
    }
    if (r < 0 && errno != EINTR) {
      return -1;
    }
    int64_t now = sh_now_ms();
    if (now < 0 || now - st >= timeout_ms) {
      errno = ETIMEDOUT;
      return -1;
    }
    usleep(200);
  }
}

static int sh_pt_attach(pid_t pid) {
  int st = 0;
  if (sh_ptrace(PT_ATTACH, pid, 0, 0) != 0) {
    return -1;
  }
  if (sh_wait_stop(pid, &st, 500) != 0) {
    int saved_errno = errno;
    (void)sh_ptrace(PT_DETACH, pid, (caddr_t)1, 0);
    errno = saved_errno;
    return -1;
  }
  return 0;
}

static int sh_pt_detach(pid_t pid) {
  return sh_ptrace(PT_DETACH, pid, (caddr_t)1, 0);
}

static int sh_pt_copyin(pid_t pid, const void *buf, uintptr_t addr, size_t len) {
  struct ptrace_io_desc iod;
  iod.piod_op = PIOD_WRITE_D;
  iod.piod_offs = (void *)addr;
  iod.piod_addr = (void *)buf;
  iod.piod_len = len;
  return sh_ptrace(PT_IO, pid, (caddr_t)&iod, 0);
}

static int sh_pt_step(pid_t pid) {
  int st = 0;
  if (sh_ptrace(PT_STEP, pid, (caddr_t)1, 0) != 0) {
    return -1;
  }
  if (sh_wait_stop(pid, &st, 500) != 0) {
    if (kill(pid, SIGSTOP) == 0) {
      (void)sh_wait_stop(pid, &st, 500);
    }
    return -1;
  }
  return WSTOPSIG(st) == SIGTRAP ? 0 : -1;
}

static long sh_remote_syscall(pid_t pid, intptr_t sysc_insn, int sysno,
                              uint64_t a0, uint64_t a1, uint64_t a2,
                              uint64_t a3, uint64_t a4, uint64_t a5) {
  struct reg bak, cur;
  if (sh_ptrace(PT_GETREGS, pid, (caddr_t)&bak, 0) != 0) {
    return -1;
  }
  cur = bak;
  cur.r_rip = sysc_insn;
  cur.r_rax = (uint64_t)sysno;
  cur.r_rdi = a0;
  cur.r_rsi = a1;
  cur.r_rdx = a2;
  cur.r_r10 = a3;
  cur.r_r8 = a4;
  cur.r_r9 = a5;
  if (sh_ptrace(PT_SETREGS, pid, (caddr_t)&cur, 0) != 0) {
    return -1;
  }

  int steps = 0;
  while (cur.r_rsp <= bak.r_rsp) {
    if (++steps > 64 || sh_pt_step(pid) != 0 ||
        sh_ptrace(PT_GETREGS, pid, (caddr_t)&cur, 0) != 0) {
      (void)sh_ptrace(PT_SETREGS, pid, (caddr_t)&bak, 0);
      return -1;
    }
  }
  if (sh_ptrace(PT_SETREGS, pid, (caddr_t)&bak, 0) != 0) {
    return -1;
  }
  return (long)cur.r_rax;
}

static uint8_t *sh_sysctl_alloc(const int *mib, u_int miblen, size_t *out_sz) {
  *out_sz = 0;
  size_t cap = 0;
  for (int attempt = 0; attempt < 8; attempt++) {
    if (cap == 0) {
      size_t probe = 0;
      if (sysctl(mib, miblen, NULL, &probe, NULL, 0) != 0) {
        if (errno == EINTR) {
          continue;
        }
        return NULL;
      }
      if (probe == 0) {
        return NULL;
      }
      cap = wkal_sh_next_sysctl_cap(0, probe);
      if (cap == 0) {
        return NULL;
      }
    }

    uint8_t *buf = malloc(cap);
    if (!buf) {
      return NULL;
    }
    size_t got = cap;
    if (sysctl(mib, miblen, buf, &got, NULL, 0) == 0 && got > 0) {
      *out_sz = got;
      return buf;
    }
    int err = errno;
    free(buf);
    if (err == ENOMEM) {
      cap = wkal_sh_next_sysctl_cap(cap, 0);
      if (cap == 0) {
        return NULL;
      }
      continue;
    }
    if (err == EINTR) {
      continue;
    }
    return NULL;
  }
  return NULL;
}

static pid_t sh_find_shellui_pid(void) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t sz = 0;
  uint8_t *buf = sh_sysctl_alloc(mib, 4, &sz);
  if (!buf) {
    return -1;
  }

  struct wkal_sh_pid_cand cands[16];
  size_t cand_count = 0;
  pid_t self = getpid();
  for (size_t off = 0; off + sizeof(struct kinfo_proc) <= sz;) {
    struct kinfo_proc p;
    memcpy(&p, buf + off, sizeof(p));
    if (p.ki_structsize <= 0 ||
        (size_t)p.ki_structsize < sizeof(p) ||
        off + (size_t)p.ki_structsize > sz) {
      cand_count = 0;
      break;
    }
    if (strcmp(p.ki_comm, "SceShellUI") == 0 && p.ki_pid != self &&
        cand_count < (sizeof(cands) / sizeof(cands[0]))) {
      cands[cand_count].pid = (int32_t)p.ki_pid;
      cands[cand_count].has_home_modules = 0;
      cand_count++;
    }
    off += (size_t)p.ki_structsize;
  }
  free(buf);

  if (cand_count > 1u) {
    for (size_t i = 0; i < cand_count; i++) {
      uint32_t h_db = 0, h_rn = 0;
      if (kernel_dynlib_handle((pid_t)cands[i].pid,
                               "Sce.Vsh.Accessor.Db.dll.sprx", &h_db) == 0 &&
          kernel_dynlib_handle((pid_t)cands[i].pid,
                               "ReactNative.Vsh.Common.dll.sprx", &h_rn) == 0) {
        cands[i].has_home_modules = 1;
      }
    }
  }
  pid_t picked = (pid_t)wkal_sh_select_shellui_pid(cands, cand_count);
  if (cand_count > 1u && picked > 0) {
    klog_printf("shellui-hide: multiple SceShellUI instances (%zu); selected pid %d\n",
                cand_count, (int)picked);
  }
  return picked;
}

static int sh_find_module_ranges(pid_t pid, uintptr_t base,
                                 struct sh_module_ranges *out) {
  memset(out, 0, sizeof(*out));

  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid};
  size_t sz = 0;
  uint8_t *vbuf = sh_sysctl_alloc(mib, 4, &sz);
  if (!vbuf) {
    return -1;
  }

  uintptr_t mod_end = base;
  int started = 0;
  for (size_t off = 0; off + sizeof(struct kinfo_vmentry) <= sz;) {
    struct kinfo_vmentry v;
    memcpy(&v, vbuf + off, sizeof(v));
    if (v.kve_structsize <= 0 ||
        (size_t)v.kve_structsize < sizeof(v) ||
        off + (size_t)v.kve_structsize > sz) {
      break;
    }
    uintptr_t s = (uintptr_t)v.kve_start;
    uintptr_t e = (uintptr_t)v.kve_end;
    if (e <= s) {
      off += (size_t)v.kve_structsize;
      continue;
    }
    if (!started && s <= base && base < e) {
      started = 1;
      mod_end = e;
    } else if (started) {
      if (e >= base && (e - base) <= 0x4000000u &&
          (s <= mod_end || (s - mod_end) <= 0x20000u)) {
        if (e > mod_end) {
          mod_end = e;
        }
      } else {
        break;
      }
    }
    if (started) {
      if (!out->exec_start && (v.kve_protection & KVME_PROT_EXEC)) {
        out->exec_start = s;
        out->exec_end = e;
      } else if (v.kve_protection == KVME_PROT_READ &&
                 (e - s) >= 0x4000 && (e - s) <= SH_MAX_RO_SCAN_SZ &&
                 out->ro_count < SH_MAX_RO_SEGS) {
        out->ro[out->ro_count].start = s;
        out->ro[out->ro_count].end = e;
        out->ro_count++;
      }
    }
    off += (size_t)v.kve_structsize;
  }
  free(vbuf);
  return (out->exec_start && out->ro_count > 0) ? 0 : -1;
}

struct sh_aot_module {
  const char *name;
  struct sh_module_ranges mr;
  uint64_t words[32];
  uint8_t *ro_buf[SH_MAX_RO_SEGS];
  size_t ro_len[SH_MAX_RO_SEGS];
};

static void sh_aot_module_close(struct sh_aot_module *mod) {
  if (!mod) {
    return;
  }
  for (int i = 0; i < SH_MAX_RO_SEGS; i++) {
    free(mod->ro_buf[i]);
    mod->ro_buf[i] = NULL;
    mod->ro_len[i] = 0;
  }
}

static int sh_aot_module_open(pid_t pid, const char *modname,
                              struct sh_aot_module *mod) {
  memset(mod, 0, sizeof(*mod));
  mod->name = modname;

  uint32_t h = 0;
  if (kernel_dynlib_handle(pid, modname, &h) != 0) {
    return -1;
  }
  uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, h);
  intptr_t aot_info = kernel_dynlib_dlsym(pid, h, "mono_aot_file_info");
  if (!base || !aot_info) {
    return -1;
  }
  if (sh_find_module_ranges(pid, base, &mod->mr) != 0) {
    return -1;
  }
  if (kernel_proc_copyout(pid, aot_info, mod->words, sizeof(mod->words)) != 0) {
    return -1;
  }

  int copied = 0;
  for (int i = 0; i < mod->mr.ro_count; i++) {
    size_t rlen = (size_t)(mod->mr.ro[i].end - mod->mr.ro[i].start);
    uint8_t *rbuf = malloc(rlen);
    if (!rbuf) {
      continue;
    }
    if (kernel_proc_copyout(pid, (intptr_t)mod->mr.ro[i].start, rbuf, rlen) == 0) {
      mod->ro_buf[i] = rbuf;
      mod->ro_len[i] = rlen;
      copied++;
    } else {
      free(rbuf);
    }
  }
  if (copied == 0) {
    sh_aot_module_close(mod);
    return -1;
  }
  return 0;
}

static uintptr_t sh_aot_module_resolve(const struct sh_aot_module *mod,
                                       const struct wkal_sh_cli_method_spec *spec,
                                       const char *sql_alias,
                                       const char *sql_col) {
  if (!mod || !spec) {
    return 0;
  }

  struct wkal_sh_cli_method_info minfo;
  memset(&minfo, 0, sizeof(minfo));
  int cli_seg = -1;

  for (int i = 0; i < mod->mr.ro_count; i++) {
    if (!mod->ro_buf[i]) {
      continue;
    }
    if (wkal_sh_find_cli_method(mod->ro_buf[i], mod->ro_len[i], spec, &minfo) == 0) {
      cli_seg = i;
      break;
    }
  }
  if (cli_seg < 0) {
    return 0;
  }

  if (sql_alias && sql_col &&
      !wkal_sh_verify_cli_us_sql_alias(mod->ro_buf[cli_seg], mod->ro_len[cli_seg],
                                       sql_alias, sql_col)) {
    klog_printf("shellui-hide: SQL alias '%s.%s' not confirmed in %s #US; skipping hook\n",
                sql_alias, sql_col, mod->name);
    return 0;
  }

  uintptr_t maddrs = 0;
  uintptr_t fn = 0;
  if (wkal_sh_find_aot_method_table(mod->words,
                                    sizeof(mod->words) / sizeof(mod->words[0]),
                                    mod->mr.ro[cli_seg].start,
                                    mod->ro_buf[cli_seg], mod->ro_len[cli_seg],
                                    mod->mr.exec_start, mod->mr.exec_end,
                                    minfo.method_count, minfo.method_index,
                                    &maddrs, &fn) == 0) {
    return fn;
  }

  /* If method_addresses lives in a sibling RO segment, check those too. */
  for (int i = 0; i < mod->mr.ro_count; i++) {
    if (i == cli_seg || !mod->ro_buf[i]) {
      continue;
    }
    if (wkal_sh_find_aot_method_table(mod->words,
                                      sizeof(mod->words) / sizeof(mod->words[0]),
                                      mod->mr.ro[i].start,
                                      mod->ro_buf[i], mod->ro_len[i],
                                      mod->mr.exec_start, mod->mr.exec_end,
                                      minfo.method_count, minfo.method_index,
                                      &maddrs, &fn) == 0) {
      return fn;
    }
  }
  return 0;
}

static int sh_resolve_evf_site_for_handle(pid_t pid, uint32_t khandle,
                                          struct sh_evf_site *out) {
  memset(out, 0, sizeof(*out));
  intptr_t kbase = kernel_dynlib_mapbase_addr(pid, khandle);
  intptr_t wait_fn = kernel_dynlib_resolve(pid, khandle, "JTvBflhYazQ");
  intptr_t sysc_fn = kernel_dynlib_resolve(pid, khandle, "HoLVWNanBBc");
  if (!kbase || !wait_fn || !sysc_fn) {
    return -1;
  }

  uint8_t sbuf[16] = {0};
  if (kernel_proc_copyout(pid, sysc_fn, sbuf, sizeof(sbuf)) != 0) {
    return -1;
  }
  size_t sysc_off = wkal_sh_find_syscall_insn(sbuf);
  if (sysc_off == 0) {
    return -1;
  }
  out->sysc_insn = sysc_fn + (intptr_t)sysc_off;

  uint8_t wrap[256] = {0};
  if (kernel_proc_copyout(pid, wait_fn, wrap, sizeof(wrap)) != 0) {
    return -1;
  }

  int found = 0;
  for (size_t i = 0; i + 5 <= sizeof(wrap); i++) {
    if (wrap[i] != 0xe8) {
      continue;
    }
    int32_t disp = 0;
    memcpy(&disp, wrap + i + 1, sizeof(disp));
    intptr_t caller = wait_fn + (intptr_t)i + 5;
    intptr_t target = caller + disp;
    if (target < kbase || target - kbase >= 0x1000000) {
      continue;
    }
    uint8_t stub[32] = {0};
    if (kernel_proc_copyout(pid, target, stub, sizeof(stub)) == 0) {
      size_t off = wkal_sh_match_evf_stub(stub);
      if (off) {
        if (found) {
          return -1;
        }
        out->syscall_ret = target + (intptr_t)off;
        out->caller_ret = caller;
        found = 1;
      }
    }
  }
  return found ? 0 : -1;
}

static int sh_resolve_evf_site(pid_t pid, struct sh_evf_site *out) {
  if (sh_resolve_evf_site_for_handle(pid, 0x2001, out) == 0) {
    return 0;
  }
  return sh_resolve_evf_site_for_handle(pid, 0x1, out);
}

static int sh_attach_at_evf_wait(pid_t pid, const struct sh_evf_site *site,
                                 int timeout_ms, struct reg *out_reg) {
  int64_t start = sh_now_ms();
  if (start < 0) {
    return -1;
  }
  for (;;) {
    if (sh_pt_attach(pid) != 0) {
      if (errno == ESRCH || errno == EPERM) {
        return -1;
      }
      int64_t now = sh_now_ms();
      if (now < 0 || now - start >= timeout_ms) {
        return -1;
      }
      usleep(25000);
      continue;
    }
    struct reg r;
    int ok = 0;
    if (sh_ptrace(PT_GETREGS, pid, (caddr_t)&r, 0) == 0 &&
        r.r_rip == site->syscall_ret) {
      intptr_t caller = 0;
      if (kernel_proc_copyout(pid, (intptr_t)r.r_rsp, &caller,
                              sizeof(caller)) == 0 &&
          caller == site->caller_ret) {
        ok = 1;
      }
    }
    if (ok) {
      *out_reg = r;
      return 0;
    }
    (void)sh_pt_detach(pid);
    int64_t now = sh_now_ms();
    if (now < 0 || now - start >= timeout_ms) {
      return -1;
    }
    usleep(5000);
  }
}

static int sh_threads_clear(pid_t pid, const struct sh_hook_site sites[SH_NUM_SITES]) {
  int n = sh_ptrace(PT_GETNUMLWPS, pid, 0, 0);
  if (n <= 0 || n > 4096) {
    return -1;
  }
  lwpid_t *lwps = calloc((size_t)n, sizeof(*lwps));
  if (!lwps) {
    return -1;
  }
  if (sh_ptrace(PT_GETLWPLIST, pid, (caddr_t)lwps, n) != n) {
    free(lwps);
    return -1;
  }

  int rc = 0;
  for (int i = 0; i < n; i++) {
    struct reg r;
    if (sh_ptrace(PT_GETREGS, lwps[i], (caddr_t)&r, 0) != 0) {
      rc = -1;
      break;
    }
    uintptr_t rip = (uintptr_t)r.r_rip;
    for (int k = 0; k < SH_NUM_SITES; k++) {
      if (sites[k].enabled && rip >= sites[k].fn &&
          rip < sites[k].fn + sites[k].orig_len) {
        rc = 1;
        break;
      }
    }
    if (rc != 0) {
      break;
    }
  }
  free(lwps);
  return rc;
}

static uintptr_t sh_detect_existing_mapping(pid_t pid, uintptr_t fn_app) {
  uint8_t cur[12] = {0};
  if (kernel_proc_copyout(pid, (intptr_t)fn_app, cur, sizeof(cur)) != 0) {
    return 0;
  }
  if (cur[0] != 0x48 || cur[1] != 0xb8 || cur[10] != 0xff || cur[11] != 0xe0) {
    return 0;
  }
  uint64_t target = 0;
  memcpy(&target, cur + 2, sizeof(target));
  uintptr_t mapping =
      (uintptr_t)(target & ~(uint64_t)(WKAL_SH_PS5_PAGE_SIZE - 1u));
  if (!mapping ||
      mapping > UINTPTR_MAX - WKAL_SH_SHARED_OFF - sizeof(struct wkal_sh_shared)) {
    return 0;
  }
  uint64_t magic = 0;
  uintptr_t magic_addr =
      mapping + WKAL_SH_SHARED_OFF + offsetof(struct wkal_sh_shared, magic);
  if (kernel_proc_copyout(pid, (intptr_t)magic_addr, &magic, sizeof(magic)) == 0 &&
      magic == WKAL_SH_MAGIC) {
    return mapping;
  }
  return 0;
}

static int sh_write_and_verify(pid_t pid, uintptr_t addr, const uint8_t *bytes,
                               size_t len, const uint8_t *rollback) {
  uint8_t check[32] = {0};
  if (kernel_proc_copyin(pid, bytes, (intptr_t)addr, len) != 0 ||
      kernel_proc_copyout(pid, (intptr_t)addr, check, len) != 0 ||
      memcmp(check, bytes, len) != 0) {
    if (rollback) {
      (void)kernel_proc_copyin(pid, rollback, (intptr_t)addr, len);
    }
    return -1;
  }
  return 0;
}

#define SH_BOOT_STATUS_PENDING 0x7fffffff

/* Returns:
 *   0  if ReloadApp ran and returned 0 (mapping idle after brief settle),
 *   1  if ReloadApp ran and returned non-zero (mapping idle after brief settle),
 *  -2  if injection failed before jumping to the stub (mapping never entered),
 *  -1  if detach failed or ReloadApp did not finish before timeout (do NOT unmap). */
static int sh_trigger_reload_attached(pid_t pid, uintptr_t mapping,
                                      const struct wkal_sh_stub_header *hdr,
                                      const struct reg *orig_reg) {
  uintptr_t shared_addr = mapping + WKAL_SH_SHARED_OFF;
  struct wkal_sh_boot_state bs;
  memset(&bs, 0, sizeof(bs));
  bs.r15 = orig_reg->r_r15;
  bs.r14 = orig_reg->r_r14;
  bs.r13 = orig_reg->r_r13;
  bs.r12 = orig_reg->r_r12;
  bs.r11 = orig_reg->r_r11;
  bs.r10 = orig_reg->r_r10;
  bs.r9 = orig_reg->r_r9;
  bs.r8 = orig_reg->r_r8;
  bs.rdi = orig_reg->r_rdi;
  bs.rsi = orig_reg->r_rsi;
  bs.rbp = orig_reg->r_rbp;
  bs.rbx = orig_reg->r_rbx;
  bs.rdx = orig_reg->r_rdx;
  bs.rcx = orig_reg->r_rcx;
  bs.rax = orig_reg->r_rax;
  bs.rsp = orig_reg->r_rsp;
  bs.rflags = orig_reg->r_rflags;
  bs.entry = mapping + hdr->off_do_reload;
  bs.args = shared_addr;
  bs.orig_rip = orig_reg->r_rip;
  bs.self_addr = shared_addr;
  bs.status = SH_BOOT_STATUS_PENDING;

  if (sh_pt_copyin(pid, &bs, shared_addr, sizeof(bs)) != 0) {
    (void)sh_pt_detach(pid);
    return -2;
  }

  struct reg launch = *orig_reg;
  launch.r_rip = mapping + hdr->off_boot;
  launch.r_rdi = shared_addr;
  if (sh_ptrace(PT_SETREGS, pid, (caddr_t)&launch, 0) != 0) {
    (void)sh_pt_detach(pid);
    return -2;
  }
  if (sh_pt_detach(pid) != 0) {
    return -1;
  }

  int32_t st = SH_BOOT_STATUS_PENDING;
  for (int i = 0; i < 100; i++) {
    if (kernel_proc_copyout(pid, (intptr_t)(shared_addr + WKAL_SH_BOOT_STATUS),
                            &st, sizeof(st)) != 0) {
      return -1;
    }
    if (st != SH_BOOT_STATUS_PENDING) {
      break;
    }
    usleep(50000);
  }
  if (st == 0) {
    return 0;
  }
  return (st == SH_BOOT_STATUS_PENDING) ? -1 : 1;
}

static int sh_read_remote_reload_stub(pid_t pid, uintptr_t mapping,
                                      struct wkal_sh_stub_header *out_hdr);

enum wkal_shellui_hide_status wkal_shellui_hide_apply(const char *title_id) {
  if (!wkal_sh_validate_title_id(title_id)) {
    klog_puts("shellui-hide: invalid title ID; skipping");
    return WKAL_SH_SKIPPED;
  }

  if (wkal_sh_stub_bin_size < sizeof(struct wkal_sh_stub_header) ||
      wkal_sh_stub_bin_size > 0x1000) {
    klog_puts("shellui-hide: invalid embedded stub size; skipping");
    return WKAL_SH_ERROR;
  }
  const struct wkal_sh_stub_header *hdr =
      (const struct wkal_sh_stub_header *)wkal_sh_stub_bin;
  if (hdr->magic != WKAL_SH_MAGIC) {
    klog_puts("shellui-hide: bad stub header magic; skipping");
    return WKAL_SH_ERROR;
  }

  pid_t pid = sh_find_shellui_pid();
  if (pid <= 0 || pid == getpid()) {
    klog_puts("shellui-hide: SceShellUI not found; skipping");
    return WKAL_SH_SKIPPED;
  }

  struct sh_evf_site evf;
  if (sh_resolve_evf_site(pid, &evf) != 0) {
    klog_puts("shellui-hide: event-wait site unsupported; skipping");
    return WKAL_SH_SKIPPED;
  }

  static const struct wkal_sh_cli_method_spec spec_app = {
      "AppBrowseItemAccessor", "BuildWhereClause", 0, 1};
  static const struct wkal_sh_cli_method_spec spec_con = {
      "ConceptBrowseItemAccessor", "BuildWhereClause", 0, 1};
  static const struct wkal_sh_cli_method_spec spec_mix = {
      "AppBrowseMixedItemAccessor", "BuildWhereClause", 0, 0};
  static const struct wkal_sh_cli_method_spec spec_asi_set = {
      "AsyncStorageNativeImpl", "SetKeyValue", 0, 2};
  static const struct wkal_sh_cli_method_spec spec_asi_rem = {
      "AsyncStorageNativeImpl", "RemoveKey", 0, 1};
  static const struct wkal_sh_cli_method_spec spec_asi_get = {
      "AsyncStorageNativeImpl", "GetValue", 0, 1};
  static const struct wkal_sh_cli_method_spec spec_reload = {
      "ReactApplicationSceneManager", "ReloadApp", 1, 1};

  uint32_t h_pui = 0;
  int has_rn_pui = (kernel_dynlib_handle(pid, "ReactNative.PUI.dll.sprx", &h_pui) == 0);

  uintptr_t fn_app = 0, fn_con = 0, fn_mix = 0;
  uintptr_t fn_asi_set = 0, fn_asi_rem = 0, fn_asi_get = 0;
  uintptr_t fn_reload = 0;

  struct sh_aot_module mod;
  if (sh_aot_module_open(pid, "Sce.Vsh.Accessor.Db.dll.sprx", &mod) == 0) {
    fn_app = sh_aot_module_resolve(&mod, &spec_app, "icon", "titleId");
    fn_con = sh_aot_module_resolve(&mod, &spec_con, "cicon", "primaryTitleId");
    fn_mix = sh_aot_module_resolve(&mod, &spec_mix, "grp", "itemId");
    sh_aot_module_close(&mod);
  }
  if (has_rn_pui &&
      sh_aot_module_open(pid, "ReactNative.PUI.dll.sprx", &mod) == 0) {
    fn_asi_set = sh_aot_module_resolve(&mod, &spec_asi_set, NULL, NULL);
    fn_asi_rem = sh_aot_module_resolve(&mod, &spec_asi_rem, NULL, NULL);
    fn_asi_get = sh_aot_module_resolve(&mod, &spec_asi_get, NULL, NULL);
    sh_aot_module_close(&mod);
  }
  if (sh_aot_module_open(pid, "ReactNative.Vsh.Common.dll.sprx", &mod) == 0) {
    fn_reload = sh_aot_module_resolve(&mod, &spec_reload, NULL, NULL);
    sh_aot_module_close(&mod);
  }

  if (!fn_app || !fn_reload) {
    klog_printf("shellui-hide: required Mono AOT methods unavailable (app=%d reload=%d); skipping\n",
                fn_app != 0, fn_reload != 0);
    return WKAL_SH_SKIPPED;
  }
  if (has_rn_pui && (!fn_asi_set || !fn_asi_get)) {
    klog_printf("shellui-hide: AsyncStorage cache-freeze hooks unavailable (set=%d get=%d); skipping to protect fast-boot cache\n",
                fn_asi_set != 0, fn_asi_get != 0);
    return WKAL_SH_SKIPPED;
  }

  uint32_t hm = 0;
  if (kernel_dynlib_handle(pid, "libmonosgen-2.0.sprx", &hm) != 0) {
    klog_puts("shellui-hide: libmonosgen-2.0.sprx not found; skipping");
    return WKAL_SH_SKIPPED;
  }
  uint64_t m_get_dom = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_get_root_domain");
  uint64_t m_attach = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_thread_attach");
  uint64_t m_snew = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_string_new");
  uint64_t m_slen = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_string_length");
  uint64_t m_schars = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_string_chars");
  if (!m_get_dom || !m_attach || !m_snew || !m_slen || !m_schars) {
    klog_puts("shellui-hide: required Mono exports unavailable; skipping");
    return WKAL_SH_SKIPPED;
  }

  /* If already installed, ensure title_id matches and active=1, then return. */
  uintptr_t existing = sh_detect_existing_mapping(pid, fn_app);
  if (existing) {
    uint32_t cur_active = 0;
    char cur_tid[16];
    memset(cur_tid, 0, sizeof(cur_tid));
    uintptr_t act_addr =
        existing + WKAL_SH_SHARED_OFF + offsetof(struct wkal_sh_shared, active);
    uintptr_t tid_addr =
        existing + WKAL_SH_SHARED_OFF + offsetof(struct wkal_sh_shared, title_id);
    (void)kernel_proc_copyout(pid, (intptr_t)act_addr, &cur_active,
                              sizeof(cur_active));
    (void)kernel_proc_copyout(pid, (intptr_t)tid_addr, cur_tid, 10u);
    cur_tid[9] = '\0';
    if (cur_active == 1u && strcmp(cur_tid, title_id) == 0) {
      klog_printf("shellui-hide: already active for %s\n", title_id);
      return WKAL_SH_ALREADY_ACTIVE;
    }
    struct wkal_sh_stub_header remote_hdr;
    if (sh_read_remote_reload_stub(pid, existing, &remote_hdr) != 0) {
      klog_puts("shellui-hide: existing remote stub header invalid; skipping");
      return WKAL_SH_ERROR;
    }
    struct sh_creds creds;
    if (sh_ensure_debug_creds(&creds) != 0) {
      sh_restore_debug_creds(&creds);
      return WKAL_SH_ERROR;
    }
    uint32_t one = 1u;
    enum wkal_shellui_hide_status res = WKAL_SH_ERROR;
    struct reg orig_reg;
    if (sh_attach_at_evf_wait(pid, &evf, 5000, &orig_reg) == 0) {
      /* Update title_id and active while SceShellUI is stopped so concurrent
       * threads cannot observe a half-written title_id during BuildWhereClause. */
      if (kernel_proc_copyin(pid, title_id, (intptr_t)tid_addr, 10u) == 0 &&
          kernel_proc_copyin(pid, &one, (intptr_t)act_addr, sizeof(one)) == 0) {
        if (sh_trigger_reload_attached(pid, existing, &remote_hdr, &orig_reg) == 0) {
          res = WKAL_SH_ALREADY_ACTIVE;
        }
      } else {
        (void)sh_pt_detach(pid);
      }
    }
    sh_restore_debug_creds(&creds);
    return res;
  }

  /* Validate prologues passively before attaching to SceShellUI. */
  struct sh_hook_site sites[SH_NUM_SITES];
  memset(sites, 0, sizeof(sites));
  uintptr_t cand_fns[SH_NUM_SITES] = {
      fn_app, fn_con, fn_mix, fn_asi_set, fn_asi_rem, fn_asi_get,
  };
  for (int i = 0; i < SH_NUM_SITES; i++) {
    if (!cand_fns[i]) {
      continue;
    }
    if (kernel_proc_copyout(pid, (intptr_t)cand_fns[i],
                            sites[i].orig_bytes, 32) != 0) {
      if (i == 0) {
        return WKAL_SH_SKIPPED;
      }
      continue;
    }
    size_t plen = wkal_sh_measure_safe_prologue(sites[i].orig_bytes, 32);
    if (plen == 0) {
      if (i == 0) {
        klog_puts("shellui-hide: unsupported AppBrowse prologue; skipping");
        return WKAL_SH_SKIPPED;
      }
      continue;
    }
    sites[i].fn = cand_fns[i];
    sites[i].orig_len = plen;
    sites[i].enabled = 1;
  }

  if (has_rn_pui && (!sites[3].enabled || !sites[5].enabled)) {
    klog_puts("shellui-hide: unsupported AsyncStorage prologue; skipping to protect fast-boot cache");
    return WKAL_SH_SKIPPED;
  }

  struct sh_creds creds;
  if (sh_ensure_debug_creds(&creds) != 0) {
    klog_puts("shellui-hide: unable to enable tracing credentials");
    sh_restore_debug_creds(&creds);
    return WKAL_SH_ERROR;
  }

  enum wkal_shellui_hide_status result = WKAL_SH_ERROR;
  const char *last_stage = "init";
  int last_errno = 0;

  for (int attempt = 0; attempt < SH_MAX_ATTEMPTS; attempt++) {
    struct reg orig_reg;
    if (sh_attach_at_evf_wait(pid, &evf, 3000, &orig_reg) != 0) {
      last_stage = "attach_evf";
      last_errno = errno;
      usleep(SH_RETRY_DELAY_US);
      continue;
    }

    int clr = sh_threads_clear(pid, sites);
    if (clr != 0) {
      last_stage = (clr > 0) ? "threads_busy" : "threads_err";
      last_errno = errno;
      (void)sh_pt_detach(pid);
      if (clr > 0) {
        usleep(SH_RETRY_DELAY_US);
        continue;
      }
      break;
    }

    long map = sh_remote_syscall(pid, evf.sysc_insn, SYS_mmap,
                                 0, 2 * WKAL_SH_PS5_PAGE_SIZE,
                                 PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS,
                                 (uint64_t)-1, 0);
    if (map == -1 || map == 0) {
      last_stage = "mmap";
      last_errno = errno;
      (void)sh_pt_detach(pid);
      usleep(SH_RETRY_DELAY_US);
      continue;
    }
    uintptr_t mapping = (uintptr_t)map;

    uint8_t tramp_page[0x1000];
    memset(tramp_page, 0xcc, sizeof(tramp_page));
    static const size_t tramp_offs[SH_NUM_SITES] = {
        0x00, 0x40, 0x80, 0xC0, 0x100, 0x140,
    };
    const uint64_t hook_offs[SH_NUM_SITES] = {
        hdr->off_hook_app,     hdr->off_hook_con,     hdr->off_hook_mix,
        hdr->off_hook_asi_set, hdr->off_hook_asi_rem, hdr->off_hook_asi_get,
    };
    for (int i = 0; i < SH_NUM_SITES; i++) {
      if (!sites[i].enabled) {
        continue;
      }
      if (wkal_sh_build_trampoline_reloc(tramp_page + tramp_offs[i],
                                         sites[i].fn, sites[i].orig_bytes,
                                         sites[i].orig_len,
                                         sites[i].fn + sites[i].orig_len) != 0) {
        sites[i].enabled = 0;
        continue;
      }
      wkal_sh_build_xom_jump(sites[i].jmp_bytes, sites[i].orig_len,
                             mapping + hook_offs[i]);
    }
    if (!sites[0].enabled ||
        (has_rn_pui && (!sites[3].enabled || !sites[5].enabled))) {
      (void)sh_remote_syscall(pid, evf.sysc_insn, SYS_munmap,
                              mapping, 2 * WKAL_SH_PS5_PAGE_SIZE, 0, 0, 0, 0);
      (void)sh_pt_detach(pid);
      klog_puts("shellui-hide: required trampoline relocation failed; skipping");
      result = WKAL_SH_SKIPPED;
      break;
    }

    struct wkal_sh_shared sh;
    memset(&sh, 0, sizeof(sh));
    sh.magic = WKAL_SH_MAGIC;
    sh.active = 1u;
    sh.title_id_len = 9u;
    memcpy(sh.title_id, title_id, 10u);
    sh.mono_get_root_domain = m_get_dom;
    sh.mono_thread_attach = m_attach;
    sh.mono_string_new = m_snew;
    sh.mono_string_length = m_slen;
    sh.mono_string_chars = m_schars;
    sh.fn_reload_app = fn_reload;

    if (sh_pt_copyin(pid, wkal_sh_stub_bin, mapping, wkal_sh_stub_bin_size) != 0 ||
        sh_pt_copyin(pid, tramp_page, mapping + WKAL_SH_TRAMP_APP_OFF,
                     sizeof(tramp_page)) != 0 ||
        sh_pt_copyin(pid, &sh, mapping + WKAL_SH_SHARED_OFF, sizeof(sh)) != 0) {
      last_stage = "copyin";
      last_errno = errno;
      (void)sh_remote_syscall(pid, evf.sysc_insn, SYS_munmap,
                              mapping, 2 * WKAL_SH_PS5_PAGE_SIZE, 0, 0, 0, 0);
      (void)sh_pt_detach(pid);
      usleep(SH_RETRY_DELAY_US);
      continue;
    }

    /* Split VMA so page 0 (16 KiB) is RX and page 1 (16 KiB) stays RW. */
    long mp = sh_remote_syscall(pid, evf.sysc_insn, SYS_mprotect,
                                mapping, WKAL_SH_PS5_PAGE_SIZE, PROT_READ,
                                0, 0, 0);
    if (mp != 0 ||
        kernel_mprotect(pid, (intptr_t)mapping, WKAL_SH_PS5_PAGE_SIZE,
                        PROT_READ | PROT_EXEC) != 0 ||
        kernel_get_vmem_protection(pid, (intptr_t)mapping,
                                   WKAL_SH_PS5_PAGE_SIZE) != (PROT_READ | PROT_EXEC) ||
        kernel_get_vmem_protection(pid, (intptr_t)(mapping + WKAL_SH_SHARED_OFF),
                                   WKAL_SH_PS5_PAGE_SIZE) != (PROT_READ | PROT_WRITE)) {
      last_stage = "mprotect";
      last_errno = errno;
      (void)sh_remote_syscall(pid, evf.sysc_insn, SYS_munmap,
                              mapping, 2 * WKAL_SH_PS5_PAGE_SIZE, 0, 0, 0, 0);
      (void)sh_pt_detach(pid);
      usleep(SH_RETRY_DELAY_US);
      continue;
    }

    int patched_cnt = 0;
    int write_ok = 1;
    for (int i = 0; i < SH_NUM_SITES; i++) {
      if (!sites[i].enabled) {
        continue;
      }
      if (sh_write_and_verify(pid, sites[i].fn, sites[i].jmp_bytes,
                              sites[i].orig_len, sites[i].orig_bytes) != 0) {
        write_ok = 0;
        break;
      }
      patched_cnt++;
    }
    if (!write_ok) {
      last_stage = "write_verify";
      last_errno = errno;
      for (int i = 0; i < SH_NUM_SITES; i++) {
        if (sites[i].enabled) {
          (void)kernel_proc_copyin(pid, sites[i].orig_bytes,
                                   (intptr_t)sites[i].fn, sites[i].orig_len);
        }
      }
      (void)sh_remote_syscall(pid, evf.sysc_insn, SYS_munmap,
                              mapping, 2 * WKAL_SH_PS5_PAGE_SIZE, 0, 0, 0, 0);
      (void)sh_pt_detach(pid);
      klog_puts("shellui-hide: detour write verification failed; rolled back");
      break;
    }

    /* Detaches SceShellUI and triggers ReactApplicationSceneManager.ReloadApp. */
    if (sh_trigger_reload_attached(pid, mapping, hdr, &orig_reg) == 0) {
      klog_printf("shellui-hide: hid %s in RAM (%d hooks) and reloaded NPXS40002\n",
                  title_id, patched_cnt);
      result = WKAL_SH_APPLIED;
    } else {
      klog_printf("shellui-hide: hooks active for %s (%d hooks), reload returned non-zero\n",
                  title_id, patched_cnt);
      result = WKAL_SH_APPLIED;
    }
    break;
  }

  if (result == WKAL_SH_ERROR) {
    klog_printf("shellui-hide: aborted after retries (stage=%s errno=%d)\n",
                last_stage, last_errno);
  }

  sh_restore_debug_creds(&creds);
  return result;
}

static int sh_threads_outside_range(pid_t pid, uintptr_t start, uintptr_t end) {
  int n = sh_ptrace(PT_GETNUMLWPS, pid, 0, 0);
  if (n <= 0 || n > 4096) {
    return -1;
  }
  lwpid_t *lwps = calloc((size_t)n, sizeof(*lwps));
  if (!lwps) {
    return -1;
  }
  if (sh_ptrace(PT_GETLWPLIST, pid, (caddr_t)lwps, n) != n) {
    free(lwps);
    return -1;
  }

  int rc = 0;
  for (int i = 0; i < n; i++) {
    struct reg r;
    if (sh_ptrace(PT_GETREGS, lwps[i], (caddr_t)&r, 0) != 0) {
      rc = -1;
      break;
    }
    uintptr_t rip = (uintptr_t)r.r_rip;
    if (rip >= start && rip < end) {
      rc = 1;
      break;
    }
  }
  free(lwps);
  return rc;
}

static void sh_unmap_if_idle(pid_t pid, const struct sh_evf_site *evf,
                             uintptr_t mapping, size_t size) {
  struct reg orig_reg;
  if (sh_attach_at_evf_wait(pid, evf, 1500, &orig_reg) != 0) {
    return;
  }
  if (sh_threads_outside_range(pid, mapping, mapping + size) == 0) {
    (void)sh_remote_syscall(pid, evf->sysc_insn, SYS_munmap,
                            mapping, (uint64_t)size, 0, 0, 0, 0);
  }
  (void)sh_pt_detach(pid);
}

static int sh_read_remote_reload_stub(pid_t pid, uintptr_t mapping,
                                      struct wkal_sh_stub_header *out_hdr) {
  struct wkal_sh_stub_header rhdr;
  memset(&rhdr, 0, sizeof(rhdr));
  if (kernel_proc_copyout(pid, (intptr_t)mapping, &rhdr, sizeof(rhdr)) != 0) {
    return -1;
  }
  if (rhdr.magic != WKAL_SH_MAGIC ||
      rhdr.off_boot < sizeof(rhdr) || rhdr.off_boot >= 0x1000u ||
      rhdr.off_do_reload < sizeof(rhdr) || rhdr.off_do_reload >= 0x1000u) {
    return -1;
  }

  struct wkal_sh_shared rsh;
  memset(&rsh, 0, sizeof(rsh));
  if (kernel_proc_copyout(pid, (intptr_t)(mapping + WKAL_SH_SHARED_OFF),
                          &rsh, sizeof(rsh)) != 0) {
    return -1;
  }
  if (rsh.magic != WKAL_SH_MAGIC ||
      !rsh.mono_get_root_domain || !rsh.mono_thread_attach ||
      !rsh.mono_string_new || !rsh.fn_reload_app) {
    return -1;
  }

  *out_hdr = rhdr;
  return 0;
}

enum wkal_shellui_hide_status wkal_shellui_reload_home(void) {
  if (wkal_sh_stub_bin_size < sizeof(struct wkal_sh_stub_header) ||
      wkal_sh_stub_bin_size > 0x1000) {
    klog_puts("shellui-reload: invalid embedded stub size; skipping");
    return WKAL_SH_ERROR;
  }
  const struct wkal_sh_stub_header *hdr =
      (const struct wkal_sh_stub_header *)wkal_sh_stub_bin;
  if (hdr->magic != WKAL_SH_MAGIC) {
    klog_puts("shellui-reload: bad stub header magic; skipping");
    return WKAL_SH_ERROR;
  }

  pid_t pid = sh_find_shellui_pid();
  if (pid <= 0 || pid == getpid()) {
    klog_puts("shellui-reload: SceShellUI not found; skipping");
    return WKAL_SH_SKIPPED;
  }

  struct sh_evf_site evf;
  if (sh_resolve_evf_site(pid, &evf) != 0) {
    klog_puts("shellui-reload: event-wait site unsupported; skipping");
    return WKAL_SH_SKIPPED;
  }

  static const struct wkal_sh_cli_method_spec spec_reload = {
      "ReactApplicationSceneManager", "ReloadApp", 1, 1};
  static const struct wkal_sh_cli_method_spec spec_app = {
      "AppBrowseItemAccessor", "BuildWhereClause", 0, 1};

  uintptr_t fn_reload = 0;
  uintptr_t fn_app = 0;
  struct sh_aot_module mod;
  if (sh_aot_module_open(pid, "ReactNative.Vsh.Common.dll.sprx", &mod) == 0) {
    fn_reload = sh_aot_module_resolve(&mod, &spec_reload, NULL, NULL);
    sh_aot_module_close(&mod);
  }
  if (!fn_reload) {
    klog_puts("shellui-reload: ReloadApp method unavailable; skipping");
    return WKAL_SH_SKIPPED;
  }

  uint32_t hm = 0;
  if (kernel_dynlib_handle(pid, "libmonosgen-2.0.sprx", &hm) != 0) {
    klog_puts("shellui-reload: libmonosgen-2.0.sprx not found; skipping");
    return WKAL_SH_SKIPPED;
  }
  uint64_t m_get_dom = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_get_root_domain");
  uint64_t m_attach = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_thread_attach");
  uint64_t m_snew = (uint64_t)kernel_dynlib_dlsym(pid, hm, "mono_string_new");
  if (!m_get_dom || !m_attach || !m_snew) {
    klog_puts("shellui-reload: required Mono exports unavailable; skipping");
    return WKAL_SH_SKIPPED;
  }

  /* Reuse an already-mapped shellui_hide stub (for example installed by Nano JB)
   * without touching its active flag or installed hooks. */
  if (sh_aot_module_open(pid, "Sce.Vsh.Accessor.Db.dll.sprx", &mod) == 0) {
    fn_app = sh_aot_module_resolve(&mod, &spec_app, NULL, NULL);
    sh_aot_module_close(&mod);
  }
  uintptr_t existing = fn_app ? sh_detect_existing_mapping(pid, fn_app) : 0;
  struct wkal_sh_stub_header remote_hdr;
  int reuse_existing =
      existing && sh_read_remote_reload_stub(pid, existing, &remote_hdr) == 0;

  struct sh_creds creds;
  if (sh_ensure_debug_creds(&creds) != 0) {
    klog_puts("shellui-reload: unable to enable tracing credentials");
    sh_restore_debug_creds(&creds);
    return WKAL_SH_ERROR;
  }

  enum wkal_shellui_hide_status result = WKAL_SH_ERROR;

  if (reuse_existing) {
    for (int attempt = 0; attempt < 3; attempt++) {
      struct reg orig_reg;
      if (sh_attach_at_evf_wait(pid, &evf, 3000, &orig_reg) != 0) {
        usleep(SH_RETRY_DELAY_US);
        continue;
      }
      if (sh_trigger_reload_attached(pid, existing, &remote_hdr, &orig_reg) == 0) {
        klog_puts("shellui-reload: reloaded NPXS40002 via existing stub");
        result = WKAL_SH_APPLIED;
      } else {
        klog_puts("shellui-reload: ReloadApp via existing stub did not complete cleanly");
      }
      break;
    }
    sh_restore_debug_creds(&creds);
    return result;
  }

  for (int attempt = 0; attempt < 6; attempt++) {
    struct reg orig_reg;
    if (sh_attach_at_evf_wait(pid, &evf, 2500, &orig_reg) != 0) {
      usleep(SH_RETRY_DELAY_US);
      continue;
    }

    long map = sh_remote_syscall(pid, evf.sysc_insn, SYS_mmap,
                                 0, 2 * WKAL_SH_PS5_PAGE_SIZE,
                                 PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS,
                                 (uint64_t)-1, 0);
    if (map == -1 || map == 0) {
      (void)sh_pt_detach(pid);
      usleep(SH_RETRY_DELAY_US);
      continue;
    }
    uintptr_t mapping = (uintptr_t)map;

    struct wkal_sh_shared sh;
    memset(&sh, 0, sizeof(sh));
    sh.magic = WKAL_SH_MAGIC;
    sh.active = 0u;
    sh.mono_get_root_domain = m_get_dom;
    sh.mono_thread_attach = m_attach;
    sh.mono_string_new = m_snew;
    sh.fn_reload_app = fn_reload;

    if (sh_pt_copyin(pid, wkal_sh_stub_bin, mapping, wkal_sh_stub_bin_size) != 0 ||
        sh_pt_copyin(pid, &sh, mapping + WKAL_SH_SHARED_OFF, sizeof(sh)) != 0) {
      (void)sh_remote_syscall(pid, evf.sysc_insn, SYS_munmap,
                              mapping, 2 * WKAL_SH_PS5_PAGE_SIZE, 0, 0, 0, 0);
      (void)sh_pt_detach(pid);
      usleep(SH_RETRY_DELAY_US);
      continue;
    }

    long mp = sh_remote_syscall(pid, evf.sysc_insn, SYS_mprotect,
                                mapping, WKAL_SH_PS5_PAGE_SIZE, PROT_READ,
                                0, 0, 0);
    if (mp != 0 ||
        kernel_mprotect(pid, (intptr_t)mapping, WKAL_SH_PS5_PAGE_SIZE,
                        PROT_READ | PROT_EXEC) != 0 ||
        kernel_get_vmem_protection(pid, (intptr_t)mapping,
                                   WKAL_SH_PS5_PAGE_SIZE) != (PROT_READ | PROT_EXEC) ||
        kernel_get_vmem_protection(pid, (intptr_t)(mapping + WKAL_SH_SHARED_OFF),
                                   WKAL_SH_PS5_PAGE_SIZE) != (PROT_READ | PROT_WRITE)) {
      (void)sh_remote_syscall(pid, evf.sysc_insn, SYS_munmap,
                              mapping, 2 * WKAL_SH_PS5_PAGE_SIZE, 0, 0, 0, 0);
      (void)sh_pt_detach(pid);
      usleep(SH_RETRY_DELAY_US);
      continue;
    }

    int trig_rc = sh_trigger_reload_attached(pid, mapping, hdr, &orig_reg);
    if (trig_rc == 0) {
      usleep(100000);
      sh_unmap_if_idle(pid, &evf, mapping, 2 * WKAL_SH_PS5_PAGE_SIZE);
      klog_puts("shellui-reload: reloaded NPXS40002 in place");
      result = WKAL_SH_APPLIED;
      break;
    }

    /* Only unmap if ReloadApp returned or was never entered; if ReloadApp timed
     * out it may still have a return frame pointing into this stub page. */
    if (trig_rc == 1 || trig_rc == -2) {
      usleep(100000);
      sh_unmap_if_idle(pid, &evf, mapping, 2 * WKAL_SH_PS5_PAGE_SIZE);
    }
    klog_puts("shellui-reload: ReloadApp call did not complete cleanly");
    break;
  }

  sh_restore_debug_creds(&creds);
  return result;
}

#endif /* WKAL_SHELLUI_HIDE_HOST_TEST */
