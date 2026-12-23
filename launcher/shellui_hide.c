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
  if (orig_len > 48) {
    return;
  }
  memcpy(out, orig_bytes, orig_len);
  out[orig_len + 0] = 0x48;
  out[orig_len + 1] = 0xb8;
  uint64_t addr64 = (uint64_t)resume_addr;
  memcpy(out + orig_len + 2, &addr64, sizeof(addr64));
  out[orig_len + 10] = 0xff;
  out[orig_len + 11] = 0xe0;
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
      if (opos + 14 + 12 > 64) {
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
      if (opos + ilen + 12 > 64) {
        return -1;
      }
      memcpy(out + opos, orig_bytes + ipos, ilen);
      opos += ilen;
    }
    ipos += ilen;
  }
  out[opos + 0] = 0x48;
  out[opos + 1] = 0xb8;
  uint64_t addr64 = (uint64_t)resume_addr;
  memcpy(out + opos + 2, &addr64, sizeof(addr64));
  out[opos + 10] = 0xff;
  out[opos + 11] = 0xe0;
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

int wkal_sh_find_cli_method_index(const uint8_t *ro_buf, size_t ro_len,
                                  const char *target_class,
                                  const char *target_method,
                                  uint32_t *out_method_index) {
  if (!ro_buf || ro_len < 64 || !target_class || !target_method ||
      !out_method_index) {
    return -1;
  }

  size_t bsjb = (size_t)-1;
  for (size_t i = 0; i + 20 <= ro_len; i++) {
    if (ro_buf[i] == 'B' && ro_buf[i + 1] == 'S' &&
        ro_buf[i + 2] == 'J' && ro_buf[i + 3] == 'B') {
      bsjb = i;
      break;
    }
  }
  if (bsjb == (size_t)-1) {
    return -1;
  }

  const uint8_t *md = ro_buf + bsjb;
  size_t md_len = ro_len - bsjb;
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

  const uint8_t *tilde = NULL;
  size_t tilde_sz = 0;
  const uint8_t *strings = NULL;
  size_t strings_sz = 0;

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
    pos += 8u + ((nlen + 1u + 3u) & ~(size_t)3u);
    if ((size_t)soff > md_len || (size_t)ssz > md_len - (size_t)soff) {
      return -1;
    }
    if (strcmp(sname, "#~") == 0 || strcmp(sname, "#-") == 0) {
      tilde = md + soff;
      tilde_sz = ssz;
    } else if (strcmp(sname, "#Strings") == 0) {
      strings = md + soff;
      strings_sz = ssz;
    }
  }
  if (!tilde || !strings || tilde_sz < 24) {
    return -1;
  }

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
    if (!cname || strcmp(cname, target_class) != 0) {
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
      if (mname && strcmp(mname, target_method) == 0) {
        matches++;
        found_idx = m - 1u;
      }
    }
  }

  if (matches != 1u) {
    return -1;
  }
  *out_method_index = found_idx;
  return 0;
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
#define SH_MAX_RO_SCAN_SZ (8u * 1024u * 1024u)
#define SH_NUM_SITES      6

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
    (void)sh_ptrace(PT_DETACH, pid, (caddr_t)1, 0);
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

static pid_t sh_find_shellui_pid(void) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t sz = 0;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0) {
    return -1;
  }
  uint8_t *buf = malloc(sz);
  if (!buf) {
    return -1;
  }
  if (sysctl(mib, 4, buf, &sz, NULL, 0) != 0) {
    free(buf);
    return -1;
  }

  pid_t found = -1;
  for (size_t off = 0; off + sizeof(struct kinfo_proc) <= sz;) {
    struct kinfo_proc *p = (struct kinfo_proc *)(buf + off);
    if (p->ki_structsize <= 0 ||
        (size_t)p->ki_structsize < sizeof(*p) ||
        off + (size_t)p->ki_structsize > sz) {
      found = -1;
      break;
    }
    if (strcmp(p->ki_comm, "SceShellUI") == 0) {
      if (found != -1) {
        found = -1;
        break;
      }
      found = p->ki_pid;
    }
    off += (size_t)p->ki_structsize;
  }
  free(buf);
  return found;
}

static int sh_find_module_ranges(pid_t pid, uintptr_t base,
                                 uintptr_t *exec_start, uintptr_t *exec_end,
                                 uintptr_t *ro_start, uintptr_t *ro_end) {
  *exec_start = 0;
  *exec_end = 0;
  *ro_start = 0;
  *ro_end = 0;

  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid};
  size_t sz = 0;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0) {
    return -1;
  }
  uint8_t *vbuf = malloc(sz);
  if (!vbuf || sysctl(mib, 4, vbuf, &sz, NULL, 0) != 0) {
    free(vbuf);
    return -1;
  }

  uintptr_t mod_end = base;
  int started = 0;
  for (size_t off = 0; off + sizeof(struct kinfo_vmentry) <= sz;) {
    struct kinfo_vmentry *v = (struct kinfo_vmentry *)(vbuf + off);
    if (v->kve_structsize <= 0 || off + (size_t)v->kve_structsize > sz) {
      break;
    }
    uintptr_t s = (uintptr_t)v->kve_start;
    uintptr_t e = (uintptr_t)v->kve_end;
    if (!started && s <= base && base < e) {
      started = 1;
      mod_end = e;
    } else if (started) {
      if (s <= mod_end + 0x20000 && e - base <= 0x2000000) {
        mod_end = e;
      } else {
        break;
      }
    }
    if (started) {
      if (!*exec_start && (v->kve_protection & KVME_PROT_EXEC)) {
        *exec_start = s;
        *exec_end = e;
      } else if (!*ro_start && v->kve_protection == KVME_PROT_READ &&
                 (e - s) >= 0x8000) {
        *ro_start = s;
        *ro_end = e;
      }
    }
    off += (size_t)v->kve_structsize;
  }
  free(vbuf);
  return (*exec_start && *ro_start) ? 0 : -1;
}

static uintptr_t sh_resolve_aot_method(pid_t pid, const char *modname,
                                       const char *target_class,
                                       const char *target_method) {
  uint32_t h = 0;
  if (kernel_dynlib_handle(pid, modname, &h) != 0) {
    return 0;
  }
  uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, h);
  intptr_t aot_info = kernel_dynlib_dlsym(pid, h, "mono_aot_file_info");
  if (!base || !aot_info) {
    return 0;
  }

  uintptr_t exec_s = 0, exec_e = 0, ro_s = 0, ro_e = 0;
  if (sh_find_module_ranges(pid, base, &exec_s, &exec_e, &ro_s, &ro_e) != 0) {
    return 0;
  }
  size_t ro_len = (size_t)(ro_e - ro_s);
  if (ro_len == 0 || ro_len > SH_MAX_RO_SCAN_SZ) {
    return 0;
  }

  uint64_t words[16];
  memset(words, 0, sizeof(words));
  if (kernel_proc_copyout(pid, aot_info, words, sizeof(words)) != 0) {
    return 0;
  }
  uintptr_t maddrs = (uintptr_t)words[8];
  if (!maddrs || maddrs < ro_s || maddrs >= ro_e) {
    return 0;
  }

  uint8_t *ro_buf = malloc(ro_len);
  if (!ro_buf) {
    return 0;
  }
  if (kernel_proc_copyout(pid, (intptr_t)ro_s, ro_buf, ro_len) != 0) {
    free(ro_buf);
    return 0;
  }

  uint32_t method_idx = 0;
  int found = wkal_sh_find_cli_method_index(ro_buf, ro_len, target_class,
                                            target_method, &method_idx);
  free(ro_buf);
  if (found != 0) {
    return 0;
  }

  uintptr_t slot = maddrs + (uintptr_t)method_idx * 5u;
  if (slot + 5u > ro_e) {
    return 0;
  }
  uint8_t insn[5] = {0};
  if (kernel_proc_copyout(pid, (intptr_t)slot, insn, sizeof(insn)) != 0) {
    return 0;
  }
  uintptr_t fn = 0;
  if (wkal_sh_decode_aot_call_slot(insn, slot, &fn) != 0) {
    return 0;
  }
  if (fn < exec_s || fn + 32u > exec_e) {
    return 0;
  }
  return fn;
}

static int sh_resolve_evf_site(pid_t pid, struct sh_evf_site *out) {
  memset(out, 0, sizeof(*out));
  intptr_t kbase = kernel_dynlib_mapbase_addr(pid, 0x2001);
  intptr_t wait_fn = kernel_dynlib_resolve(pid, 0x2001, "JTvBflhYazQ");
  intptr_t sysc_fn = kernel_dynlib_resolve(pid, 0x2001, "HoLVWNanBBc");
  if (!kbase || !wait_fn || !sysc_fn) {
    return -1;
  }

  uint8_t sbuf[16] = {0};
  if (kernel_proc_copyout(pid, sysc_fn, sbuf, sizeof(sbuf)) != 0 ||
      sbuf[0xa] != 0x0f || sbuf[0xb] != 0x05) {
    return -1;
  }
  out->sysc_insn = sysc_fn + 0xa;

  uint8_t wrap[128] = {0};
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
  bs.status = -1;

  if (sh_pt_copyin(pid, &bs, shared_addr, sizeof(bs)) != 0) {
    (void)sh_pt_detach(pid);
    return -1;
  }

  struct reg launch = *orig_reg;
  launch.r_rip = mapping + hdr->off_boot;
  launch.r_rdi = shared_addr;
  if (sh_ptrace(PT_SETREGS, pid, (caddr_t)&launch, 0) != 0) {
    (void)sh_pt_detach(pid);
    return -1;
  }
  if (sh_pt_detach(pid) != 0) {
    return -1;
  }

  int32_t st = -1;
  for (int i = 0; i < 100; i++) {
    if (kernel_proc_copyout(pid, (intptr_t)(shared_addr + WKAL_SH_BOOT_STATUS),
                            &st, sizeof(st)) != 0) {
      break;
    }
    if (st != -1) {
      break;
    }
    usleep(50000);
  }
  return st == 0 ? 0 : -1;
}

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

  uintptr_t fn_app = sh_resolve_aot_method(
      pid, "Sce.Vsh.Accessor.Db.dll.sprx",
      "AppBrowseItemAccessor", "BuildWhereClause");
  uintptr_t fn_con = sh_resolve_aot_method(
      pid, "Sce.Vsh.Accessor.Db.dll.sprx",
      "ConceptBrowseItemAccessor", "BuildWhereClause");
  uintptr_t fn_mix = sh_resolve_aot_method(
      pid, "Sce.Vsh.Accessor.Db.dll.sprx",
      "AppBrowseMixedItemAccessor", "BuildWhereClause");
  uintptr_t fn_asi_set = sh_resolve_aot_method(
      pid, "ReactNative.PUI.dll.sprx",
      "AsyncStorageNativeImpl", "SetKeyValue");
  uintptr_t fn_asi_rem = sh_resolve_aot_method(
      pid, "ReactNative.PUI.dll.sprx",
      "AsyncStorageNativeImpl", "RemoveKey");
  uintptr_t fn_asi_get = sh_resolve_aot_method(
      pid, "ReactNative.PUI.dll.sprx",
      "AsyncStorageNativeImpl", "GetValue");
  uintptr_t fn_reload = sh_resolve_aot_method(
      pid, "ReactNative.Vsh.Common.dll.sprx",
      "ReactApplicationSceneManager", "ReloadApp");

  if (!fn_app || !fn_reload) {
    klog_puts("shellui-hide: required Mono AOT methods unavailable; skipping");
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

  /* If already installed, ensure active=1 and return cleanly. */
  uintptr_t existing = sh_detect_existing_mapping(pid, fn_app);
  if (existing) {
    uint32_t cur_active = 0;
    uintptr_t act_addr =
        existing + WKAL_SH_SHARED_OFF + offsetof(struct wkal_sh_shared, active);
    (void)kernel_proc_copyout(pid, (intptr_t)act_addr, &cur_active,
                              sizeof(cur_active));
    if (cur_active == 1u) {
      klog_printf("shellui-hide: already active for %s\n", title_id);
      return WKAL_SH_ALREADY_ACTIVE;
    }
    struct sh_creds creds;
    if (sh_ensure_debug_creds(&creds) != 0) {
      sh_restore_debug_creds(&creds);
      return WKAL_SH_ERROR;
    }
    uint32_t one = 1u;
    enum wkal_shellui_hide_status res = WKAL_SH_ERROR;
    if (kernel_proc_copyin(pid, &one, (intptr_t)act_addr, sizeof(one)) == 0) {
      struct reg orig_reg;
      if (sh_attach_at_evf_wait(pid, &evf, 5000, &orig_reg) == 0 &&
          sh_trigger_reload_attached(pid, existing, hdr, &orig_reg) == 0) {
        res = WKAL_SH_ALREADY_ACTIVE;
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

  struct sh_creds creds;
  if (sh_ensure_debug_creds(&creds) != 0) {
    klog_puts("shellui-hide: unable to enable tracing credentials");
    sh_restore_debug_creds(&creds);
    return WKAL_SH_ERROR;
  }

  enum wkal_shellui_hide_status result = WKAL_SH_ERROR;

  for (int attempt = 0; attempt < SH_MAX_ATTEMPTS; attempt++) {
    struct reg orig_reg;
    if (sh_attach_at_evf_wait(pid, &evf, 3000, &orig_reg) != 0) {
      usleep(SH_RETRY_DELAY_US);
      continue;
    }

    int clr = sh_threads_clear(pid, sites);
    if (clr != 0) {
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

  sh_restore_debug_creds(&creds);
  return result;
}

#endif /* WKAL_SHELLUI_HIDE_HOST_TEST */
