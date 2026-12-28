// SPDX-License-Identifier: GPL-3.0-or-later
/* Host unit tests for launcher/shellui_hide.c and include/shellui_hide_shared.h. */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "shellui_hide.h"

static int ascii_to_u16(const char *s, uint16_t *out, int cap) {
  int n = 0;
  while (s[n] && n < cap) {
    out[n] = (uint16_t)(unsigned char)s[n];
    n++;
  }
  return n;
}

static void test_title_id_validation(void) {
  assert(wkal_sh_validate_title_id("WKKS00001") == 1);
  assert(wkal_sh_validate_title_id("PPSA01650") == 1);
  assert(wkal_sh_validate_title_id("012345678") == 1);

  assert(wkal_sh_validate_title_id(NULL) == 0);
  assert(wkal_sh_validate_title_id("") == 0);
  assert(wkal_sh_validate_title_id("WKKS0001") == 0);
  assert(wkal_sh_validate_title_id("WKKS000011") == 0);
  assert(wkal_sh_validate_title_id("wkks00001") == 0);
  assert(wkal_sh_validate_title_id("WKKS'OR1=") == 0);
  assert(wkal_sh_validate_title_id("WKKS0000;") == 0);
}

static void test_where_rewriter(void) {
  uint16_t u16[512];
  char out[512];

  /* Empty / NULL / whitespace-only clauses */
  int n = wkal_sh_rewrite_where_u16(NULL, 0, "icon.titleId", "WKKS00001", out, sizeof(out));
  assert(n > 0);
  assert(strcmp(out, " WHERE (icon.titleId IS NULL OR icon.titleId <> 'WKKS00001') ") == 0);

  int ulen = ascii_to_u16("   \t  ", u16, 512);
  n = wkal_sh_rewrite_where_u16(u16, ulen, "grp.itemId", "WKKS00001", out, sizeof(out));
  assert(n > 0);
  assert(strcmp(out, " WHERE (grp.itemId IS NULL OR grp.itemId <> 'WKKS00001') ") == 0);

  /* Real FW 11.60 AppBrowseItemAccessor query */
  ulen = ascii_to_u16("WHERE (icon.visible = 1 )  AND (icon.titleId IN (?,?,?) ) ", u16, 512);
  n = wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out));
  assert(n > 0);
  assert(strcmp(out,
                " WHERE (icon.titleId IS NULL OR icon.titleId <> 'WKKS00001') "
                "AND ((icon.visible = 1 )  AND (icon.titleId IN (?,?,?) )) ") == 0);

  /* Lowercase and no space before '(' */
  ulen = ascii_to_u16("  where(cicon.validFlag = 1)  ", u16, 512);
  n = wkal_sh_rewrite_where_u16(u16, ulen, "cicon.primaryTitleId", "WKKS00001", out, sizeof(out));
  assert(n > 0);
  assert(strcmp(out,
                " WHERE (cicon.primaryTitleId IS NULL OR cicon.primaryTitleId <> 'WKKS00001') "
                "AND ((cicon.validFlag = 1)) ") == 0);

  /* Unrecognized clause without WHERE prefix must be left untouched */
  ulen = ascii_to_u16("ORDER BY icon.lastAccessTime DESC", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);

  /* Bare WHERE with nothing after it */
  ulen = ascii_to_u16("WHERE   ", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);

  /* Non-ASCII UTF-16 character must fall back cleanly */
  ulen = ascii_to_u16("WHERE (icon.titleName = 'x')", u16, 512);
  u16[25] = 0x3042;
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);

  /* Small output buffer must reject without truncating */
  ulen = ascii_to_u16("WHERE (icon.visible = 1)", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, 70) == -1);

  /* Post-WHERE clauses or semicolons must be left untouched */
  ulen = ascii_to_u16("WHERE icon.visible = 1 ORDER BY icon.lastAccessIndex DESC", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);
  ulen = ascii_to_u16("WHERE icon.visible = 1 GROUP BY icon.titleId", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);
  ulen = ascii_to_u16("WHERE icon.visible = 1 LIMIT 10", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);
  ulen = ascii_to_u16("WHERE icon.visible = 1 UNION SELECT 1", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);
  ulen = ascii_to_u16("WHERE icon.visible = 1; DROP TABLE x", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);
  ulen = ascii_to_u16("WHERE icon.visible = 1 -- comment", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);
  ulen = ascii_to_u16("WHERE icon.visible = 1 /* comment */", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out)) == -1);
  /* Invalid title_id rejected directly inside rewriter */
  ulen = ascii_to_u16("WHERE (icon.visible = 1)", u16, 512);
  assert(wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS'0001", out, sizeof(out)) == -1);

  /* Identifiers merely containing keyword substrings (orderIndex, groupId) remain valid */
  ulen = ascii_to_u16("WHERE (icon.orderIndex > 0 AND icon.groupId = 2)", u16, 512);
  n = wkal_sh_rewrite_where_u16(u16, ulen, "icon.titleId", "WKKS00001", out, sizeof(out));
  assert(n > 0);
  assert(strstr(out, "icon.orderIndex > 0 AND icon.groupId = 2") != NULL);
}

static void test_prologues_and_trampolines(void) {
  /* Verified FW 11.60 AppBrowseItemAccessor::BuildWhereClause (15 bytes) */
  static const uint8_t app_pro[20] = {
      0x55, 0x48, 0x8b, 0xec, 0x48, 0x81, 0xec, 0xc0,
      0x04, 0x00, 0x00, 0x48, 0x89, 0x5d, 0xd8, 0x4c,
      0x89, 0x65, 0xe0, 0x4c,
  };
  assert(wkal_sh_measure_safe_prologue(app_pro, sizeof(app_pro)) == 15);

  /* Verified FW 11.60 ConceptBrowseItemAccessor::BuildWhereClause (15 bytes) */
  static const uint8_t con_pro[20] = {
      0x55, 0x48, 0x8b, 0xec, 0x48, 0x81, 0xec, 0x60,
      0x03, 0x00, 0x00, 0x48, 0x89, 0x5d, 0xd8, 0x4c,
      0x89, 0x65, 0xe0, 0x4c,
  };
  assert(wkal_sh_measure_safe_prologue(con_pro, sizeof(con_pro)) == 15);

  /* Verified FW 11.60 AppBrowseMixedItemAccessor::BuildWhereClause:
   * push rbp (1) + mov rbp,rsp (3) + push r15..r12 (8) = exact 12-byte boundary */
  static const uint8_t mix_pro[24] = {
      0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
      0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
      0x18, 0x48, 0x8b, 0x05, 0xf8, 0xf9, 0x18, 0x00,
  };
  size_t mix_len = wkal_sh_measure_safe_prologue(mix_pro, sizeof(mix_pro));
  assert(mix_len == 12);

  /* RIP-relative load inside first 12 bytes must be rejected */
  static const uint8_t rip_rel[16] = {
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x05, 0x10,
      0x20, 0x00, 0x00, 0x48, 0x83, 0xec, 0x10, 0xc3,
  };
  assert(wkal_sh_measure_safe_prologue(rip_rel, sizeof(rip_rel)) == 0);

  /* Already patched XOM jump must be rejected as an original prologue */
  uint8_t jmp[32];
  wkal_sh_build_xom_jump(jmp, 15, (uintptr_t)0x2c64d40d4ULL);
  assert(jmp[0] == 0x48 && jmp[1] == 0xb8);
  assert(jmp[10] == 0xff && jmp[11] == 0xe0);
  assert(jmp[12] == 0x90 && jmp[13] == 0x90 && jmp[14] == 0x90);
  uint64_t decoded = 0;
  memcpy(&decoded, jmp + 2, 8);
  assert(decoded == 0x2c64d40d4ULL);
  assert(wkal_sh_measure_safe_prologue(jmp, 15) == 0);

  uint8_t tramp[64];
  /* NULL orig_bytes must fail safely without UB (all int3 fill) */
  wkal_sh_build_trampoline(tramp, NULL, 15, (uintptr_t)0x81ee5cd2fULL);
  assert(tramp[0] == 0xcc && tramp[63] == 0xcc);

  wkal_sh_build_trampoline(tramp, app_pro, 15, (uintptr_t)0x81ee5cd2fULL);
  assert(memcmp(tramp, app_pro, 15) == 0);
  assert(tramp[15] == 0xff && tramp[16] == 0x25 &&
         tramp[17] == 0x00 && tramp[18] == 0x00 &&
         tramp[19] == 0x00 && tramp[20] == 0x00);
  memcpy(&decoded, tramp + 21, 8);
  assert(decoded == 0x81ee5cd2fULL);
  assert(tramp[29] == 0xcc);

  /* Verified FW 11.60 AsyncStorageNativeImpl::SetKeyValue (13 bytes, RIP cmpb) */
  static const uint8_t asi_set_pro[16] = {
      0x55, 0x48, 0x89, 0xe5, 0x53, 0x50,
      0x80, 0x3d, 0x68, 0x37, 0x74, 0x00, 0x00,
      0x48, 0x89, 0xf3,
  };
  assert(wkal_sh_measure_safe_prologue(asi_set_pro, sizeof(asi_set_pro)) == 13);
  assert(wkal_sh_build_trampoline_reloc(tramp, (uintptr_t)0x826ebe9c0ULL,
                                        asi_set_pro, 13,
                                        (uintptr_t)0x826ebe9cdULL) == 0);
  assert(memcmp(tramp, asi_set_pro, 6) == 0);
  assert(tramp[6] == 0x49 && tramp[7] == 0xbb);
  memcpy(&decoded, tramp + 8, 8);
  assert(decoded == 0x827602135ULL);
  assert(tramp[16] == 0x41 && tramp[17] == 0x80 && tramp[18] == 0x3b && tramp[19] == 0x00);
  assert(tramp[20] == 0xff && tramp[21] == 0x25 &&
         tramp[22] == 0x00 && tramp[23] == 0x00 &&
         tramp[24] == 0x00 && tramp[25] == 0x00);
  memcpy(&decoded, tramp + 26, 8);
  assert(decoded == 0x826ebe9cdULL);
  assert(tramp[34] == 0xcc);

  /* Verified FW 11.60 AsyncStorageNativeImpl::RemoveKey (13 bytes, non-RIP) */
  static const uint8_t asi_rem_pro[16] = {
      0x55, 0x48, 0x89, 0xe5, 0x53, 0x50,
      0x48, 0x8b, 0x7f, 0x10, 0x48, 0x89, 0xf3,
      0xe8, 0x4a, 0xf3,
  };
  assert(wkal_sh_measure_safe_prologue(asi_rem_pro, sizeof(asi_rem_pro)) == 13);
  assert(wkal_sh_build_trampoline_reloc(tramp, (uintptr_t)0x826ebe990ULL,
                                        asi_rem_pro, 13,
                                        (uintptr_t)0x826ebe99dULL) == 0);
  assert(memcmp(tramp, asi_rem_pro, 13) == 0);
  assert(tramp[13] == 0xff && tramp[14] == 0x25 &&
         tramp[15] == 0x00 && tramp[16] == 0x00 &&
         tramp[17] == 0x00 && tramp[18] == 0x00);
  memcpy(&decoded, tramp + 19, 8);
  assert(decoded == 0x826ebe99dULL);

  /* Verified FW 11.60 AsyncStorageNativeImpl::GetValue (18 bytes, RIP cmpb) */
  static const uint8_t asi_get_pro[20] = {
      0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53,
      0x80, 0x3d, 0x21, 0x38, 0x74, 0x00, 0x00,
      0x49, 0x89,
  };
  assert(wkal_sh_measure_safe_prologue(asi_get_pro, sizeof(asi_get_pro)) == 18);
  assert(wkal_sh_build_trampoline_reloc(tramp, (uintptr_t)0x826ebe900ULL,
                                        asi_get_pro, 18,
                                        (uintptr_t)0x826ebe912ULL) == 0);
  assert(memcmp(tramp, asi_get_pro, 11) == 0);
  assert(tramp[11] == 0x49 && tramp[12] == 0xbb);
  memcpy(&decoded, tramp + 13, 8);
  assert(decoded == 0x827602133ULL);
  assert(tramp[21] == 0x41 && tramp[22] == 0x80 && tramp[23] == 0x3b && tramp[24] == 0x00);
  assert(tramp[25] == 0xff && tramp[26] == 0x25 &&
         tramp[27] == 0x00 && tramp[28] == 0x00 &&
         tramp[29] == 0x00 && tramp[30] == 0x00);
  memcpy(&decoded, tramp + 31, 8);
  assert(decoded == 0x826ebe912ULL);
  assert(tramp[39] == 0xcc);

  /* Extended safe prologues across different Mono AOT compiler versions:
   * push rbp (1) + mov rbp,rsp (3) + mov [rbp-0x120],rbx (7) + xor eax,eax (2) = 13 bytes.
   * Trampoline tail jump must NOT clobber RAX initialized by xor eax,eax. */
  static const uint8_t ext_pro1[16] = {
      0x55, 0x48, 0x89, 0xe5,
      0x48, 0x89, 0x9d, 0xe0, 0xfe, 0xff, 0xff,
      0x31, 0xc0,
      0x48, 0x85, 0xff,
  };
  assert(wkal_sh_measure_safe_prologue(ext_pro1, sizeof(ext_pro1)) == 13);
  assert(wkal_sh_build_trampoline_reloc(tramp, (uintptr_t)0x81ee5d000ULL,
                                        ext_pro1, 13,
                                        (uintptr_t)0x81ee5d00dULL) == 0);
  assert(memcmp(tramp, ext_pro1, 13) == 0);
  assert(tramp[13] == 0xff && tramp[14] == 0x25 &&
         tramp[15] == 0x00 && tramp[16] == 0x00 &&
         tramp[17] == 0x00 && tramp[18] == 0x00);
  memcpy(&decoded, tramp + 19, 8);
  assert(decoded == 0x81ee5d00dULL);
  assert(tramp[27] == 0xcc);

  /* push rbp (1) + mov rbp,rsp (3) + mov [rsp+0x8],rdi (5) + test rdi,rdi (3) = 12 bytes */
  static const uint8_t ext_pro2[16] = {
      0x55, 0x48, 0x89, 0xe5,
      0x48, 0x89, 0x7c, 0x24, 0x08,
      0x48, 0x85, 0xff,
      0x0f, 0x1f, 0x00, 0x90,
  };
  assert(wkal_sh_measure_safe_prologue(ext_pro2, sizeof(ext_pro2)) == 12);
}

static void test_asi_key_matcher(void) {
  uint16_t u[128];
  int n = ascii_to_u16("@@.rnps-home-ui:query-cache:cached:experiences:395971800:7658.0", u, 128);
  assert(wkal_sh_u16_contains_ascii(u, n, "rnps-home-ui:query-cache:") == 1);

  n = ascii_to_u16("@@.rnps-home-ui:query-cache:_lru.0", u, 128);
  assert(wkal_sh_u16_contains_ascii(u, n, "rnps-home-ui:query-cache:") == 1);

  n = ascii_to_u16("@@.rnps-home-ui:other-setting", u, 128);
  assert(wkal_sh_u16_contains_ascii(u, n, "rnps-home-ui:query-cache:") == 0);

  n = ascii_to_u16("rnps-home-ui:query-cache", u, 128);
  assert(wkal_sh_u16_contains_ascii(u, n, "rnps-home-ui:query-cache:") == 0);

  assert(wkal_sh_u16_contains_ascii(NULL, 10, "rnps-home-ui:query-cache:") == 0);
  assert(wkal_sh_u16_contains_ascii(u, 0, "rnps-home-ui:query-cache:") == 0);
}

static void test_evf_and_aot_slot(void) {
  uint8_t stub32[32];
  memset(stub32, 0x90, sizeof(stub32));
  static const uint8_t s1[] = {0xb8, 0x1e, 0x02, 0x00, 0x00, 0x49, 0x89, 0xca, 0x0f, 0x05, 0x72, 0x01, 0xc3};
  memcpy(stub32, s1, sizeof(s1));
  assert(wkal_sh_match_evf_stub(stub32) == 10);

  static const uint8_t s2[] = {0x48, 0xc7, 0xc0, 0x1e, 0x02, 0x00, 0x00, 0x4c, 0x8b, 0xd1, 0x0f, 0x05, 0x72, 0x01, 0xc3};
  memcpy(stub32, s2, sizeof(s2));
  assert(wkal_sh_match_evf_stub(stub32) == 12);

  /* Wrong syscall number (541 instead of 542) */
  stub32[3] = 0x1d;
  assert(wkal_sh_match_evf_stub(stub32) == 0);

  /* Verified FW 11.60 Mono AOT 5-byte call slot with negative displacement */
  uint8_t slot[5] = {0xe8, 0x63, 0x6b, 0xeb, 0xff};
  uintptr_t target = 0;
  assert(wkal_sh_decode_aot_call_slot(slot, (uintptr_t)0x81ef61bc8ULL, &target) == 0);
  assert(target == (uintptr_t)(0x81ef61bc8ULL + 5 - 0x14949dULL));

  uint8_t bad_slot[5] = {0xe9, 0x00, 0x00, 0x00, 0x00};
  assert(wkal_sh_decode_aot_call_slot(bad_slot, 0x1000, &target) == -1);

  /* Syscall instruction locator (standard +0xa and shifted +0x8 layouts) */
  uint8_t sc_std[16] = {0x48, 0xc7, 0xc0, 0x14, 0x00, 0x00, 0x00,
                        0x49, 0x89, 0xca, 0x0f, 0x05, 0x72, 0x01, 0xc3, 0x90};
  assert(wkal_sh_find_syscall_insn(sc_std) == 0xa);

  uint8_t sc_alt[16] = {0xb8, 0x14, 0x00, 0x00, 0x00,
                        0x49, 0x89, 0xca, 0x0f, 0x05, 0x72, 0x01, 0xc3, 0x90, 0x90, 0x90};
  assert(wkal_sh_find_syscall_insn(sc_alt) == 0x8);

  uint8_t sc_bad[16];
  memset(sc_bad, 0x90, sizeof(sc_bad));
  assert(wkal_sh_find_syscall_insn(sc_bad) == 0);
}

static void wr16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xff);
  p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void wr32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xff);
  p[1] = (uint8_t)((v >> 8) & 0xff);
  p[2] = (uint8_t)((v >> 16) & 0xff);
  p[3] = (uint8_t)((v >> 24) & 0xff);
}

static void test_cli_metadata_parser(void) {
  /* Build a synthetic minimal ECMA-335 metadata image with 2 classes and 3 methods. */
  uint8_t img[512];
  memset(img, 0, sizeof(img));

  size_t bsjb = 16;
  memcpy(img + bsjb, "BSJB", 4);
  wr32(img + bsjb + 12, 4); /* ver_len = 4 ("v4.0") */
  memcpy(img + bsjb + 16, "v4.0", 4);
  wr16(img + bsjb + 22, 2); /* 2 streams: #~ and #Strings */

  /* Stream headers at bsjb + 24 */
  /* Stream 0: #~ at md+64, size 128 */
  wr32(img + bsjb + 24, 64);
  wr32(img + bsjb + 28, 128);
  memcpy(img + bsjb + 32, "#~\0\0", 4);
  /* Stream 1: #Strings at md+192, size 128 */
  wr32(img + bsjb + 36, 192);
  wr32(img + bsjb + 40, 128);
  memcpy(img + bsjb + 44, "#Strings\0\0\0\0", 12);

  /* #Strings heap at md + 192 */
  uint8_t *str = img + bsjb + 192;
  /* off 0 = "" */
  /* off 1 = "AppBrowseItemAccessor" (len 21 + NUL -> next 23) */
  memcpy(str + 1, "AppBrowseItemAccessor", 22);
  /* off 23 = "OtherClass" (len 10 + NUL -> next 34) */
  memcpy(str + 23, "OtherClass", 11);
  /* off 34 = "BuildFromClause" (len 15 + NUL -> next 50) */
  memcpy(str + 34, "BuildFromClause", 16);
  /* off 50 = "BuildWhereClause" (len 16 + NUL -> next 67) */
  memcpy(str + 50, "BuildWhereClause", 17);
  /* off 67 = "Foo" */
  memcpy(str + 67, "Foo", 4);

  /* #~ stream at md + 64 */
  uint8_t *td = img + bsjb + 64;
  td[6] = 0; /* 2-byte heap indexes */
  /* Valid tables: TypeDef (bit 2) and MethodDef (bit 6) */
  uint64_t valid = (1ULL << 2) | (1ULL << 6);
  wr32(td + 8, (uint32_t)(valid & 0xffffffffu));
  wr32(td + 12, (uint32_t)(valid >> 32));
  wr32(td + 24, 2); /* rows[2] = 2 TypeDefs */
  wr32(td + 28, 3); /* rows[6] = 3 MethodDefs */

  /* TypeDef row size = 4 + 2 + 2 + 2 + 2 + 2 = 14 bytes; starts at td + 32 */
  uint8_t *tdef = td + 32;
  /* Row 0: AppBrowseItemAccessor, mlist = 1 */
  wr16(tdef + 4, 1);
  wr16(tdef + 10, 1);
  wr16(tdef + 12, 1);
  /* Row 1: OtherClass, mlist = 3 */
  wr16(tdef + 14 + 4, 23);
  wr16(tdef + 14 + 10, 1);
  wr16(tdef + 14 + 12, 3);

  /* MethodDef row size = 4 + 2 + 2 + 2 + 2 + 2 = 14 bytes; starts at td + 32 + 28 = td + 60 */
  uint8_t *mdef = td + 60;
  /* Method 1 (idx 0): BuildFromClause */
  wr16(mdef + 0 * 14 + 8, 34);
  /* Method 2 (idx 1): BuildWhereClause */
  wr16(mdef + 1 * 14 + 8, 50);
  /* Method 3 (idx 2): Foo (belongs to OtherClass) */
  wr16(mdef + 2 * 14 + 8, 67);

  uint32_t idx = 999;
  assert(wkal_sh_find_cli_method_index(img, sizeof(img),
                                       "AppBrowseItemAccessor",
                                       "BuildWhereClause", &idx) == 0);
  assert(idx == 1);

  assert(wkal_sh_find_cli_method_index(img, sizeof(img),
                                       "OtherClass", "Foo", &idx) == 0);
  assert(idx == 2);

  /* Method belonging to another class must not match */
  assert(wkal_sh_find_cli_method_index(img, sizeof(img),
                                       "OtherClass", "BuildWhereClause", &idx) == -1);
  assert(wkal_sh_find_cli_method_index(img, sizeof(img),
                                       "MissingClass", "Foo", &idx) == -1);

  /* Truncated buffer must fail cleanly */
  assert(wkal_sh_find_cli_method_index(img, 40,
                                       "AppBrowseItemAccessor",
                                       "BuildWhereClause", &idx) == -1);

  /* Duplicate method in same class must be rejected as ambiguous */
  wr16(mdef + 0 * 14 + 8, 50);
  assert(wkal_sh_find_cli_method_index(img, sizeof(img),
                                       "AppBrowseItemAccessor",
                                       "BuildWhereClause", &idx) == -1);
}

static size_t append_us_entry(uint8_t *us, size_t pos, const char *ascii) {
  size_t n = strlen(ascii);
  size_t byte_len = n * 2u + 1u;
  assert(byte_len < 128u);
  us[pos++] = (uint8_t)byte_len;
  for (size_t i = 0; i < n; i++) {
    us[pos++] = (uint8_t)ascii[i];
    us[pos++] = 0;
  }
  us[pos++] = 0; /* trailing terminal byte */
  return pos;
}

static void test_cli_blob_sig_us_and_aot_table(void) {
  /* Build a synthetic ECMA-335 metadata image with #~, #Strings, #Blob, #US. */
  uint8_t img[1024];
  memset(img, 0, sizeof(img));

  size_t bsjb = 16;
  memcpy(img + bsjb, "BSJB", 4);
  wr32(img + bsjb + 12, 4);
  memcpy(img + bsjb + 16, "v4.0", 4);
  wr16(img + bsjb + 22, 4); /* #~, #Strings, #Blob, #US */

  /* Stream headers start at bsjb + 24:
   *  0: "#~"       (12 bytes) at md + 96,  size 160
   *  1: "#Strings" (20 bytes) at md + 256, size 128
   *  2: "#Blob"    (16 bytes) at md + 384, size 128
   *  3: "#US"      (12 bytes) at md + 512, size 256 */
  size_t sp = bsjb + 24;
  wr32(img + sp, 96);  wr32(img + sp + 4, 160); memcpy(img + sp + 8, "#~\0\0", 4); sp += 12;
  wr32(img + sp, 256); wr32(img + sp + 4, 128); memcpy(img + sp + 8, "#Strings\0\0\0\0", 12); sp += 20;
  wr32(img + sp, 384); wr32(img + sp + 4, 128); memcpy(img + sp + 8, "#Blob\0\0\0", 8); sp += 16;
  wr32(img + sp, 512); wr32(img + sp + 4, 256); memcpy(img + sp + 8, "#US\0", 4); sp += 12;

  /* #Strings */
  uint8_t *str = img + bsjb + 256;
  memcpy(str + 1, "AppBrowseItemAccessor", 22);
  memcpy(str + 23, "ReactApplicationSceneManager", 29);
  memcpy(str + 52, "BuildWhereClause", 17);
  memcpy(str + 69, "ReloadApp", 10);

  /* #Blob MethodDefSigs:
   *  off 1: len=4, HASTHIS(0x20), params=1, ret=STRING(0x0e), arg0=OBJECT(0x1c)
   *  off 6: len=3, HASTHIS(0x20), params=0, ret=STRING(0x0e) (0-arg overload)
   *  off 10: len=4, DEFAULT(0x00, static), params=1, ret=VOID(0x01), arg0=STRING(0x0e)
   *  off 15: len=5, HASTHIS|GENERIC(0x30), gen=1, params=1, ret=VOID(0x01) */
  uint8_t *blob = img + bsjb + 384;
  blob[1] = 4; blob[2] = 0x20; blob[3] = 1; blob[4] = 0x0e; blob[5] = 0x1c;
  blob[6] = 3; blob[7] = 0x20; blob[8] = 0; blob[9] = 0x0e;
  blob[10] = 4; blob[11] = 0x00; blob[12] = 1; blob[13] = 0x01; blob[14] = 0x0e;
  blob[15] = 5; blob[16] = 0x30; blob[17] = 1; blob[18] = 1; blob[19] = 0x01;

  /* #US */
  uint8_t *us = img + bsjb + 512;
  size_t up = 1;
  up = append_us_entry(us, up, "SELECT icon.titleId FROM tbl_iconinfo AS icon");
  up = append_us_entry(us, up, "WHERE icon.visible = 1");
  up = append_us_entry(us, up, "FROM tbl_mixed AS grp WHERE grp.itemId = ?");
  (void)up;

  /* #~ stream */
  uint8_t *td = img + bsjb + 96;
  td[6] = 0; /* 2-byte heap indexes */
  uint64_t valid = (1ULL << 2) | (1ULL << 6);
  wr32(td + 8, (uint32_t)(valid & 0xffffffffu));
  wr32(td + 12, (uint32_t)(valid >> 32));
  wr32(td + 24, 2); /* 2 TypeDefs */
  wr32(td + 28, 4); /* 4 MethodDefs */

  uint8_t *tdef = td + 32;
  /* Class 0: AppBrowseItemAccessor, methods 1..3 (indices 0,1,2) */
  wr16(tdef + 4, 1);
  wr16(tdef + 10, 1);
  wr16(tdef + 12, 1);
  /* Class 1: ReactApplicationSceneManager, method 4 (index 3) */
  wr16(tdef + 14 + 4, 23);
  wr16(tdef + 14 + 10, 1);
  wr16(tdef + 14 + 12, 4);

  uint8_t *mdef = td + 32 + 28;
  /* idx 0: instance BuildWhereClause() (0 args, overload) */
  wr16(mdef + 0 * 14 + 6, 0x0006); /* Public, non-static */
  wr16(mdef + 0 * 14 + 8, 52);
  wr16(mdef + 0 * 14 + 10, 6);
  /* idx 1: instance BuildWhereClause(bind_values) (1 arg) */
  wr16(mdef + 1 * 14 + 6, 0x0006);
  wr16(mdef + 1 * 14 + 8, 52);
  wr16(mdef + 1 * 14 + 10, 1);
  /* idx 2: generic BuildWhereClause<T>(x) (must be rejected) */
  wr16(mdef + 2 * 14 + 6, 0x0006);
  wr16(mdef + 2 * 14 + 8, 52);
  wr16(mdef + 2 * 14 + 10, 15);
  /* idx 3: static ReloadApp(titleId) (1 arg) */
  wr16(mdef + 3 * 14 + 6, 0x0016); /* Public | mdStatic */
  wr16(mdef + 3 * 14 + 8, 69);
  wr16(mdef + 3 * 14 + 10, 10);

  /* Disambiguates overload by exact arity & static flag */
  struct wkal_sh_cli_method_spec sp_app = {"AppBrowseItemAccessor", "BuildWhereClause", 0, 1};
  struct wkal_sh_cli_method_info info;
  assert(wkal_sh_find_cli_method(img, sizeof(img), &sp_app, &info) == 0);
  assert(info.method_index == 1);
  assert(info.method_count == 4);

  /* Wrong arity or wrong static flag fails cleanly */
  struct wkal_sh_cli_method_spec sp_bad_arity = {"AppBrowseItemAccessor", "BuildWhereClause", 0, 2};
  assert(wkal_sh_find_cli_method(img, sizeof(img), &sp_bad_arity, &info) == -1);
  struct wkal_sh_cli_method_spec sp_bad_static = {"AppBrowseItemAccessor", "BuildWhereClause", 1, 1};
  assert(wkal_sh_find_cli_method(img, sizeof(img), &sp_bad_static, &info) == -1);

  /* Static ReloadApp(1 arg) matches; instance ReloadApp fails */
  struct wkal_sh_cli_method_spec sp_reload = {"ReactApplicationSceneManager", "ReloadApp", 1, 1};
  assert(wkal_sh_find_cli_method(img, sizeof(img), &sp_reload, &info) == 0);
  assert(info.method_index == 3);
  struct wkal_sh_cli_method_spec sp_reload_inst = {"ReactApplicationSceneManager", "ReloadApp", 0, 1};
  assert(wkal_sh_find_cli_method(img, sizeof(img), &sp_reload_inst, &info) == -1);

  /* #US SQL alias verification */
  assert(wkal_sh_verify_cli_us_sql_alias(img, sizeof(img), "icon", "titleId") == 1);
  assert(wkal_sh_verify_cli_us_sql_alias(img, sizeof(img), "grp", "itemId") == 1);
  assert(wkal_sh_verify_cli_us_sql_alias(img, sizeof(img), "cicon", "primaryTitleId") == 0);
  assert(wkal_sh_verify_cli_us_sql_alias(img, sizeof(img), "icon", "nonexistentCol") == 0);
  assert(wkal_sh_verify_cli_us_sql_alias(img, sizeof(img), "other", "titleId") == 0);

  /* Mono AOT method_addresses discovery (canonical words[8] and shifted words[11]) */
  const uintptr_t exec_s = 0x800000000ULL;
  const uintptr_t exec_e = 0x800100000ULL;
  const uintptr_t ro_s   = 0x800200000ULL;
  uint8_t ro_page[256];
  memset(ro_page, 0, sizeof(ro_page));

  /* Populate a valid 4-slot call table at ro_s + 0x40 */
  const size_t tbl_off = 0x40;
  const uintptr_t tbl_addr = ro_s + tbl_off;
  for (uint32_t i = 0; i < 4; i++) {
    uintptr_t slot_a = tbl_addr + i * 5u;
    uintptr_t fn_a = exec_s + 0x1000u + i * 0x100u;
    int32_t rel = (int32_t)((intptr_t)fn_a - ((intptr_t)slot_a + 5));
    ro_page[tbl_off + i * 5u] = 0xe8;
    memcpy(ro_page + tbl_off + i * 5u + 1u, &rel, sizeof(rel));
  }

  uint64_t words[32];
  memset(words, 0, sizeof(words));
  words[8] = tbl_addr;
  uintptr_t out_maddrs = 0, out_fn = 0;
  assert(wkal_sh_find_aot_method_table(words, 32, ro_s, ro_page, sizeof(ro_page),
                                       exec_s, exec_e, 4, 1,
                                       &out_maddrs, &out_fn) == 0);
  assert(out_maddrs == tbl_addr);
  assert(out_fn == exec_s + 0x1100u);

  /* Shifted layout: words[8] is unrelated, words[11] points to method_addresses */
  memset(words, 0, sizeof(words));
  words[8] = ro_s + 0x08;
  words[11] = tbl_addr;
  assert(wkal_sh_find_aot_method_table(words, 32, ro_s, ro_page, sizeof(ro_page),
                                       exec_s, exec_e, 4, 2,
                                       &out_maddrs, &out_fn) == 0);
  assert(out_maddrs == tbl_addr);
  assert(out_fn == exec_s + 0x1200u);

  /* Ambiguous shifted tables (two distinct valid tables, neither at index 8) -> reject */
  const size_t tbl2_off = 0x80;
  const uintptr_t tbl2_addr = ro_s + tbl2_off;
  for (uint32_t i = 0; i < 4; i++) {
    uintptr_t slot_a = tbl2_addr + i * 5u;
    uintptr_t fn_a = exec_s + 0x2000u + i * 0x100u;
    int32_t rel = (int32_t)((intptr_t)fn_a - ((intptr_t)slot_a + 5));
    ro_page[tbl2_off + i * 5u] = 0xe8;
    memcpy(ro_page + tbl2_off + i * 5u + 1u, &rel, sizeof(rel));
  }
  words[15] = tbl2_addr;
  assert(wkal_sh_find_aot_method_table(words, 32, ro_s, ro_page, sizeof(ro_page),
                                       exec_s, exec_e, 4, 2,
                                       &out_maddrs, &out_fn) == -1);
}

static void test_sysctl_cap_and_pid_selection(void) {
  /* Initial padded sizing and ENOMEM growth with hard cap */
  size_t cap1 = wkal_sh_next_sysctl_cap(0, 100000);
  assert(cap1 == 100000 + 50000 + 65536);
  size_t cap2 = wkal_sh_next_sysctl_cap(cap1, 0);
  assert(cap2 > cap1);
  assert(wkal_sh_next_sysctl_cap(0, 0) == 0);
  assert(wkal_sh_next_sysctl_cap(32u * 1024u * 1024u, 0) == 0);
  assert(wkal_sh_next_sysctl_cap(28u * 1024u * 1024u, 0) == 32u * 1024u * 1024u);

  /* Single SceShellUI instance */
  struct wkal_sh_pid_cand single[1] = {{60, 0}};
  assert(wkal_sh_select_shellui_pid(single, 1) == 60);
  assert(wkal_sh_select_shellui_pid(NULL, 0) == -1);

  /* Transient secondary SceShellUI (pid 87) alongside primary (pid 60) */
  struct wkal_sh_pid_cand multi[2] = {{87, 0}, {60, 1}};
  assert(wkal_sh_select_shellui_pid(multi, 2) == 60);

  /* Tie-break by lowest PID if multiple have HomeUI modules */
  struct wkal_sh_pid_cand both[2] = {{87, 1}, {60, 1}};
  assert(wkal_sh_select_shellui_pid(both, 2) == 60);

  /* Multiple instances with neither having HomeUI modules -> reject */
  struct wkal_sh_pid_cand none[2] = {{87, 0}, {60, 0}};
  assert(wkal_sh_select_shellui_pid(none, 2) == -1);
}

int main(void) {
  test_title_id_validation();
  test_where_rewriter();
  test_prologues_and_trampolines();
  test_asi_key_matcher();
  test_evf_and_aot_slot();
  test_cli_metadata_parser();
  test_cli_blob_sig_us_and_aot_table();
  test_sysctl_cap_and_pid_selection();
  puts("shellui_hide host unit tests passed.");
  return 0;
}
