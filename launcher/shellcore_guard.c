// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Signature-based SceShellCore service-ID whitespace guard.
 *
 * Addresses the malformed SERVICE_ID_ADDCONT_ADD_* ("\r\n  ") SceShellCore
 * exception independently documented by skimasklover/Relapse-RDR2-Fix
 * (GPL-3.0-or-later). Uses a dynamic position-independent opcode signature
 * rather than firmware-hardcoded offsets.
 *
 * Patches only when the collector loop and throw site both match uniquely in
 * SceShellCore.elf's executable mapping. Preserves the jump displacement byte,
 * checks every thread's RIP while stopped, verifies readback, and detaches and
 * restores credentials on every exit path.
 */

#include "shellcore_guard.h"

#include <string.h>

/*
 * Collector signature layout (103 bytes total):
 *   [0x00..0x23] 36 exact bytes: type==2, string ptr, SSO check, heap null check
 *   [0x24..0x25] eb <d1>       : short backward jump to continue_loop
 *   [0x26..0x2d]  8 exact bytes: mov r15, rax ; 5-byte NOP
 *   [0x2e..0x33]  6 bytes site : 41 80 3f {00 74 | 20 76} <d2>
 *                                with ((int8_t)d1 - (int8_t)d2) == 0x0e
 *   [0x34..0x42] 15 exact bytes: mov rdi, r15 ; vxorps xmm0 ; vmovups [rbp-0x130], ymm0
 *   [0x43..0x47] e8 ?? ?? ?? ?? : call strlen (disp32 varies by firmware)
 *   [0x48..0x50] 48 85 c0 0f 88 ?? ?? ?? ?? : test rax, rax ; js <err>
 *   [0x51..0x66] 22 exact bytes: mov r12, rax ; cmp rax, 0xf ; ja +0x34 ; lea rdi, [rbp-0x130] ; mov rsi, r15 ; mov rdx, r12
 */
static const uint8_t k_collector_pre_jmp[36] = {
    0x83, 0x78, 0x40, 0x02,
    0x49, 0x89, 0xdf,
    0x75, 0x25,
    0x48, 0x8b, 0x40, 0x48,
    0x49, 0x89, 0xdf,
    0x48, 0x85, 0xc0,
    0x74, 0x19,
    0x48, 0x83, 0x78, 0x18, 0x10,
    0x72, 0x0a,
    0x4c, 0x8b, 0x38,
    0x4d, 0x85, 0xff,
    0x75, 0x0a,
};

static const uint8_t k_collector_mid[8] = {
    0x49, 0x89, 0xc7,
    0x0f, 0x1f, 0x44, 0x00, 0x00,
};

static const uint8_t k_collector_post1[15] = {
    0x4c, 0x89, 0xff,
    0xc5, 0xf8, 0x57, 0xc0,
    0xc5, 0xfc, 0x11, 0x85, 0xd0, 0xfe, 0xff, 0xff,
};

static const uint8_t k_collector_post2[5] = {
    0x48, 0x85, 0xc0,
    0x0f, 0x88,
};

static const uint8_t k_collector_post3[22] = {
    0x49, 0x89, 0xc4,
    0x48, 0x83, 0xf8, 0x0f,
    0x77, 0x34,
    0x48, 0x8d, 0xbd, 0xd0, 0xfe, 0xff, 0xff,
    0x4c, 0x89, 0xfe,
    0x4c, 0x89, 0xe2,
};

static const uint8_t k_throw_sig[WKAL_SCG_THROW_LEN] = {
    0x49, 0x8b, 0x45, 0x10,
    0x48, 0x83, 0xf8, 0x02,
    0x0f, 0x86,
};

void wkal_scg_scan_init(struct wkal_scg_scan_state *st) {
  memset(st, 0, sizeof(*st));
}

int wkal_scg_select_exec_range(const struct wkal_scg_vma *vmas, size_t count,
                               uintptr_t base,
                               uintptr_t *out_start, uintptr_t *out_end) {
  if (!vmas || count == 0 || !base || !out_start || !out_end) {
    return -1;
  }
  *out_start = 0;
  *out_end = 0;

  uintptr_t mod_end = base;
  int started = 0;
  for (size_t i = 0; i < count; i++) {
    uintptr_t s = vmas[i].start;
    uintptr_t e = vmas[i].end;
    if (e <= s) {
      continue;
    }
    if (!started) {
      if (s <= base && base < e) {
        started = 1;
        mod_end = e;
      } else {
        continue;
      }
    } else {
      if (e >= base && (e - base) <= 0x4000000u &&
          (s <= mod_end || (s - mod_end) <= 0x20000u)) {
        if (e > mod_end) {
          mod_end = e;
        }
      } else {
        break;
      }
    }
    if (vmas[i].is_exec) {
      *out_start = s;
      *out_end = e;
      return 0;
    }
  }
  return -1;
}

int wkal_scg_match_collector(const uint8_t *buf, size_t len,
                             enum wkal_scg_site_state *out_state,
                             uint8_t *out_disp) {
  if (!buf || len < WKAL_SCG_COLLECTOR_LEN) {
    return 0;
  }
  if (memcmp(buf, k_collector_pre_jmp, sizeof(k_collector_pre_jmp)) != 0) {
    return 0;
  }
  if (buf[0x24] != 0xeb) {
    return 0;
  }
  int8_t d1 = (int8_t)buf[0x25];
  if (d1 >= 0) {
    return 0;
  }
  if (memcmp(buf + 0x26, k_collector_mid, sizeof(k_collector_mid)) != 0) {
    return 0;
  }

  const uint8_t *site = buf + WKAL_SCG_PATCH_OFFSET;
  if (site[0] != 0x41 || site[1] != 0x80 || site[2] != 0x3f) {
    return 0;
  }

  enum wkal_scg_site_state state;
  if (site[3] == 0x00 && site[4] == 0x74) {
    state = WKAL_SCG_SITE_ORIGINAL;
  } else if (site[3] == 0x20 && site[4] == 0x76) {
    state = WKAL_SCG_SITE_PATCHED;
  } else {
    return 0;
  }

  int8_t d2 = (int8_t)site[5];
  /* Both short jumps at +0x24 (len 2, end +0x26) and +0x32 (len 2, end +0x34)
   * must target the exact same loop-continue address (0x34 - 0x26 == 0x0e). */
  if ((int)d1 - (int)d2 != 0x0e) {
    return 0;
  }

  if (memcmp(buf + 0x34, k_collector_post1, sizeof(k_collector_post1)) != 0) {
    return 0;
  }
  if (buf[0x43] != 0xe8) {
    return 0;
  }
  if (memcmp(buf + 0x48, k_collector_post2, sizeof(k_collector_post2)) != 0) {
    return 0;
  }
  if (memcmp(buf + 0x51, k_collector_post3, sizeof(k_collector_post3)) != 0) {
    return 0;
  }

  if (out_state) {
    *out_state = state;
  }
  if (out_disp) {
    *out_disp = site[5];
  }
  return 1;
}

int wkal_scg_match_throw(const uint8_t *buf, size_t len) {
  if (!buf || len < WKAL_SCG_THROW_LEN) {
    return 0;
  }
  return memcmp(buf, k_throw_sig, WKAL_SCG_THROW_LEN) == 0;
}

void wkal_scg_scan_chunk(struct wkal_scg_scan_state *st,
                         uint64_t chunk_rel_offset,
                         const uint8_t *buf, size_t buf_len,
                         size_t scan_limit) {
  if (!st || !buf || buf_len == 0) {
    return;
  }
  if (scan_limit > buf_len) {
    scan_limit = buf_len;
  }

  for (size_t i = 0; i < scan_limit; i++) {
    uint8_t b = buf[i];
    if (b == k_collector_pre_jmp[0] &&
        i + WKAL_SCG_COLLECTOR_LEN <= buf_len) {
      enum wkal_scg_site_state state = WKAL_SCG_SITE_NONE;
      uint8_t disp = 0;
      if (wkal_scg_match_collector(buf + i, buf_len - i, &state, &disp)) {
        st->site_hits++;
        if (st->site_hits == 1) {
          st->site_offset = chunk_rel_offset + (uint64_t)i;
          st->site_state = state;
          st->site_disp = disp;
        }
      }
    } else if (b == k_throw_sig[0] &&
               i + WKAL_SCG_THROW_LEN <= buf_len) {
      if (wkal_scg_match_throw(buf + i, buf_len - i)) {
        st->throw_hits++;
      }
    }
  }
}

void wkal_scg_format_site_bytes(uint8_t disp, int patched, uint8_t out[6]) {
  out[0] = 0x41;
  out[1] = 0x80;
  out[2] = 0x3f;
  out[3] = patched ? 0x20 : 0x00;
  out[4] = patched ? 0x76 : 0x74;
  out[5] = disp;
}

#ifndef WKAL_SHELLCORE_GUARD_HOST_TEST

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <machine/reg.h>
#include <sys/ptrace.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>

#include <ps5/kernel.h>
#include <ps5/klog.h>

#include "proc_find.h"

#define SCG_DEBUG_AUTHID 0x4800000000010003ULL
#define SCG_SCAN_CHUNK   (256u * 1024u)
#define SCG_SCAN_OVERLAP 256u

struct scg_creds {
  pid_t self;
  uint64_t authid;
  uint8_t caps[16];
  int modified;
};

/* FreeBSD/PS5 syscalls return td_retval[0..1] in rax/rdx and error in CF.
 * Mark all argument registers read-write so the compiler never hoists rdx (or
 * any other argument register) across a syscall inside a loop. */
static __attribute__((noinline)) long scg_syscall4(long num, long a, long b, long c, long d) {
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

static int scg_ptrace(int op, pid_t pid, caddr_t addr, int data) {
  return (int)scg_syscall4(26, (long)op, (long)pid, (long)(uintptr_t)addr, (long)data);
}

static pid_t scg_waitpid(pid_t pid, int *status, int options) {
  return (pid_t)scg_syscall4(7, (long)pid, (long)(uintptr_t)status, (long)options, 0L);
}

static int scg_ensure_debug_creds(struct scg_creds *saved) {
  memset(saved, 0, sizeof(*saved));
  saved->self = getpid();
  saved->authid = kernel_get_ucred_authid(saved->self);
  if (!saved->authid || kernel_get_ucred_caps(saved->self, saved->caps)) {
    return -1;
  }

  uint8_t full_caps[16];
  memset(full_caps, 0xff, sizeof(full_caps));
  if (saved->authid == SCG_DEBUG_AUTHID &&
      memcmp(saved->caps, full_caps, sizeof(full_caps)) == 0) {
    return 0;
  }

  saved->modified = 1;
  if (kernel_set_ucred_authid(saved->self, SCG_DEBUG_AUTHID) ||
      kernel_set_ucred_caps(saved->self, full_caps)) {
    return -1;
  }
  return 0;
}

static void scg_restore_debug_creds(struct scg_creds *saved) {
  if (!saved->modified) {
    return;
  }
  (void)kernel_set_ucred_caps(saved->self, saved->caps);
  (void)kernel_set_ucred_authid(saved->self, saved->authid);
  saved->modified = 0;
}

static pid_t scg_find_shellcore_pid(void) {
  size_t sz = 0;
  uint8_t *buf = wkal_sysctl_procs(&sz);
  if (!buf) {
    return -1;
  }

  pid_t found = -1;
  for (size_t off = 0; off + sizeof(struct kinfo_proc) <= sz;) {
    struct kinfo_proc p;
    memcpy(&p, buf + off, sizeof(p));
    if (p.ki_structsize <= 0 ||
        (size_t)p.ki_structsize < sizeof(p) ||
        off + (size_t)p.ki_structsize > sz) {
      found = -1;
      break;
    }
    if (strcmp(p.ki_comm, "SceShellCore") == 0) {
      if (found != -1) {
        found = -1;
        break;
      }
      found = p.ki_pid;
    }
    off += (size_t)p.ki_structsize;
  }
  free(buf);
  return found;
}

static int scg_find_exec_range(pid_t pid, uintptr_t base,
                               uintptr_t *out_start, uintptr_t *out_end) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid};
  size_t sz = 0;
  uint8_t *buf = wkal_sysctl_alloc(mib, 4u, &sz);
  if (!buf) {
    return -1;
  }

  size_t count = 0;
  for (size_t off = 0; off + sizeof(struct kinfo_vmentry) <= sz;) {
    struct kinfo_vmentry v;
    memcpy(&v, buf + off, sizeof(v));
    if (v.kve_structsize <= 0 ||
        (size_t)v.kve_structsize < sizeof(v) ||
        off + (size_t)v.kve_structsize > sz) {
      break;
    }
    count++;
    off += (size_t)v.kve_structsize;
  }

  struct wkal_scg_vma *vmas = count ? calloc(count, sizeof(*vmas)) : NULL;
  if (!vmas) {
    free(buf);
    return -1;
  }

  size_t idx = 0;
  for (size_t off = 0; off + sizeof(struct kinfo_vmentry) <= sz && idx < count;) {
    struct kinfo_vmentry v;
    memcpy(&v, buf + off, sizeof(v));
    if (v.kve_structsize <= 0 ||
        (size_t)v.kve_structsize < sizeof(v) ||
        off + (size_t)v.kve_structsize > sz) {
      break;
    }
    vmas[idx].start = (uintptr_t)v.kve_start;
    vmas[idx].end = (uintptr_t)v.kve_end;
    vmas[idx].is_exec = (v.kve_protection & KVME_PROT_EXEC) != 0;
    idx++;
    off += (size_t)v.kve_structsize;
  }
  free(buf);

  int found = wkal_scg_select_exec_range(vmas, idx, base, out_start, out_end);
  free(vmas);
  return found;
}

static int scg_threads_clear_of_window(pid_t pid, uintptr_t site_addr, size_t len) {
  int n = scg_ptrace(PT_GETNUMLWPS, pid, 0, 0);
  if (n <= 0 || n > 4096) {
    return -1;
  }
  lwpid_t *lwps = calloc((size_t)n, sizeof(*lwps));
  if (!lwps) {
    return -1;
  }
  int got = scg_ptrace(PT_GETLWPLIST, pid, (caddr_t)lwps, n);
  if (got != n) {
    free(lwps);
    return -1;
  }

  int ok = 0;
  for (int i = 0; i < n; i++) {
    struct reg regs;
    if (scg_ptrace(PT_GETREGS, lwps[i], (caddr_t)&regs, 0) < 0) {
      ok = -1;
      break;
    }
    uintptr_t rip = (uintptr_t)regs.r_rip;
    if (rip >= site_addr && rip < site_addr + len) {
      ok = 1;
      break;
    }
  }
  free(lwps);
  return ok;
}

enum wkal_shellcore_guard_status wkal_shellcore_guard_apply(void) {
  pid_t pid = scg_find_shellcore_pid();
  if (pid <= 0 || pid == getpid()) {
    klog_puts("shellcore-guard: SceShellCore not found; skipping");
    return WKAL_SCG_SKIPPED;
  }

  uint32_t handle = 0;
  if (kernel_dynlib_handle(pid, "SceShellCore.elf", &handle) != 0) {
    klog_puts("shellcore-guard: SceShellCore.elf handle lookup failed; skipping");
    return WKAL_SCG_SKIPPED;
  }
  uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, handle);
  uintptr_t text_start = 0;
  uintptr_t text_end = 0;
  if (!base || scg_find_exec_range(pid, base, &text_start, &text_end) != 0) {
    klog_puts("shellcore-guard: executable range lookup failed; skipping");
    return WKAL_SCG_SKIPPED;
  }

  uint8_t *buf = malloc(SCG_SCAN_CHUNK + SCG_SCAN_OVERLAP);
  if (!buf) {
    return WKAL_SCG_ERROR;
  }

  struct wkal_scg_scan_state scan;
  wkal_scg_scan_init(&scan);

  uintptr_t scan_start = (text_start > base) ? text_start : base;
  for (uintptr_t cur = scan_start; cur < text_end; cur += SCG_SCAN_CHUNK) {
    size_t remaining = (size_t)(text_end - cur);
    size_t want = remaining > (SCG_SCAN_CHUNK + SCG_SCAN_OVERLAP)
                      ? (SCG_SCAN_CHUNK + SCG_SCAN_OVERLAP)
                      : remaining;
    size_t limit = remaining > SCG_SCAN_CHUNK ? SCG_SCAN_CHUNK : remaining;
    if (kernel_proc_copyout(pid, (intptr_t)cur, buf, want) != 0) {
      continue;
    }
    wkal_scg_scan_chunk(&scan, (uint64_t)(cur - base), buf, want, limit);
  }
  free(buf);

  if (scan.site_hits != 1 || scan.throw_hits < 1) {
    klog_printf("shellcore-guard: unsupported/ambiguous build (site_hits=%u throw_hits=%u); skipping\n",
                scan.site_hits, scan.throw_hits);
    return WKAL_SCG_SKIPPED;
  }

  uintptr_t collector_addr = base + (uintptr_t)scan.site_offset;
  uintptr_t patch_addr = collector_addr + WKAL_SCG_PATCH_OFFSET;

  if (scan.site_state == WKAL_SCG_SITE_PATCHED) {
    klog_printf("shellcore-guard: already active at +0x%lx\n",
                (unsigned long)(scan.site_offset + WKAL_SCG_PATCH_OFFSET));
    return WKAL_SCG_ALREADY_PATCHED;
  }

  struct scg_creds creds;
  if (scg_ensure_debug_creds(&creds) != 0) {
    klog_puts("shellcore-guard: unable to enable tracing credentials");
    scg_restore_debug_creds(&creds);
    return WKAL_SCG_ERROR;
  }

  enum wkal_shellcore_guard_status result = WKAL_SCG_ERROR;
  int attached = 0;
  int detach_sig = 0;

  if (scg_ptrace(PT_ATTACH, pid, 0, 0) != 0) {
    klog_printf("shellcore-guard: PT_ATTACH failed errno=%d\n", errno);
    goto done;
  }
  attached = 1;

  int stopped = 0;
  for (int i = 0; i < 300; i++) {
    int status = 0;
    pid_t got = scg_waitpid(pid, &status, WNOHANG);
    if (got == pid) {
      stopped = WIFSTOPPED(status);
      if (stopped) {
        int sig = WSTOPSIG(status);
        if (sig != SIGSTOP && sig != SIGTRAP) {
          detach_sig = sig;
        }
      }
      break;
    }
    if (got < 0 && errno != EINTR) {
      break;
    }
    usleep(10000);
  }
  if (!stopped) {
    klog_puts("shellcore-guard: SceShellCore stop not confirmed");
    goto done;
  }

  int win_rc = scg_threads_clear_of_window(pid, patch_addr, WKAL_SCG_PATCH_LEN);
  if (win_rc != 0) {
    klog_printf("shellcore-guard: thread window check rc=%d; skipping\n", win_rc);
    result = (win_rc > 0) ? WKAL_SCG_SKIPPED : WKAL_SCG_ERROR;
    goto done;
  }

  uint8_t verify_collector[WKAL_SCG_COLLECTOR_LEN];
  enum wkal_scg_site_state cur_state = WKAL_SCG_SITE_NONE;
  uint8_t cur_disp = 0;
  if (kernel_proc_copyout(pid, (intptr_t)collector_addr, verify_collector,
                          sizeof(verify_collector)) != 0 ||
      !wkal_scg_match_collector(verify_collector, sizeof(verify_collector),
                                &cur_state, &cur_disp)) {
    klog_puts("shellcore-guard: collector bytes changed before write; aborting");
    goto done;
  }

  if (cur_state == WKAL_SCG_SITE_PATCHED) {
    result = WKAL_SCG_ALREADY_PATCHED;
    goto done;
  }

  uint8_t orig_bytes[WKAL_SCG_PATCH_LEN];
  uint8_t want_bytes[WKAL_SCG_PATCH_LEN];
  uint8_t readback[WKAL_SCG_PATCH_LEN];
  wkal_scg_format_site_bytes(cur_disp, 0, orig_bytes);
  wkal_scg_format_site_bytes(cur_disp, 1, want_bytes);

  if (kernel_proc_copyin(pid, want_bytes, (intptr_t)patch_addr, sizeof(want_bytes)) != 0 ||
      kernel_proc_copyout(pid, (intptr_t)patch_addr, readback, sizeof(readback)) != 0 ||
      memcmp(readback, want_bytes, sizeof(want_bytes)) != 0) {
    (void)kernel_proc_copyin(pid, orig_bytes, (intptr_t)patch_addr, sizeof(orig_bytes));
    klog_puts("shellcore-guard: write verification failed; rolled back");
    goto done;
  }

  klog_printf("shellcore-guard: applied service-ID whitespace guard at +0x%lx (disp=0x%02x)\n",
              (unsigned long)(scan.site_offset + WKAL_SCG_PATCH_OFFSET), cur_disp);
  result = WKAL_SCG_APPLIED;

done:
  if (attached) {
    (void)scg_ptrace(PT_DETACH, pid, (caddr_t)1, detach_sig);
  }
  scg_restore_debug_creds(&creds);
  return result;
}

#endif /* WKAL_SHELLCORE_GUARD_HOST_TEST */
