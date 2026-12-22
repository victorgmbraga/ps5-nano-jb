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
  wkal_sh_build_trampoline(tramp, app_pro, 15, (uintptr_t)0x81ee5cd2fULL);
  assert(memcmp(tramp, app_pro, 15) == 0);
  assert(tramp[15] == 0x48 && tramp[16] == 0xb8);
  assert(tramp[25] == 0xff && tramp[26] == 0xe0);
  assert(tramp[27] == 0xcc);
  memcpy(&decoded, tramp + 17, 8);
  assert(decoded == 0x81ee5cd2fULL);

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
  assert(tramp[20] == 0x48 && tramp[21] == 0xb8 && tramp[30] == 0xff && tramp[31] == 0xe0);
  memcpy(&decoded, tramp + 22, 8);
  assert(decoded == 0x826ebe9cdULL);
  assert(tramp[32] == 0xcc);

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
  assert(tramp[13] == 0x48 && tramp[14] == 0xb8 && tramp[23] == 0xff && tramp[24] == 0xe0);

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
  assert(tramp[25] == 0x48 && tramp[26] == 0xb8 && tramp[35] == 0xff && tramp[36] == 0xe0);
  memcpy(&decoded, tramp + 27, 8);
  assert(decoded == 0x826ebe912ULL);
  assert(tramp[37] == 0xcc);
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

int main(void) {
  test_title_id_validation();
  test_where_rewriter();
  test_prologues_and_trampolines();
  test_asi_key_matcher();
  test_evf_and_aot_slot();
  test_cli_metadata_parser();
  puts("shellui_hide host unit tests passed.");
  return 0;
}
