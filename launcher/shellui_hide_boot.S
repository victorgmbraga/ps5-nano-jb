// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Preserved-context bootstrap for running ReactApplicationSceneManager.ReloadApp
 * on SceShellUI's idle sceKernelWaitEventFlag thread (modeled after
 * owendswang/ps5-syslang's thread_bootstrap.S, GPL-3.0-or-later).
 */
#include "shellui_hide_shared.h"
.intel_syntax noprefix

.section .wkal_sh_header,"a",@progbits
.balign 8
.global wkal_sh_stub_hdr
wkal_sh_stub_hdr:
  .quad WKAL_SH_MAGIC
  .quad wkal_sh_boot_start - wkal_sh_stub_hdr
  .quad wkal_sh_do_reload - wkal_sh_stub_hdr
  .quad wkal_sh_hook_app - wkal_sh_stub_hdr
  .quad wkal_sh_hook_con - wkal_sh_stub_hdr
  .quad wkal_sh_hook_mix - wkal_sh_stub_hdr
  .quad wkal_sh_hook_asi_set - wkal_sh_stub_hdr
  .quad wkal_sh_hook_asi_rem - wkal_sh_stub_hdr
  .quad wkal_sh_hook_asi_get - wkal_sh_stub_hdr

.text
.global wkal_sh_boot_start
wkal_sh_boot_start:
  mov rbx, rdi
  xor ecx, ecx
  xgetbv
  and eax, 7
  xor edx, edx
  mov [rbx + WKAL_SH_BOOT_XMASK], rax
  xsave64 [rbx + WKAL_SH_BOOT_XSTATE]
  cld

  /* Stay inside Mono's registered original thread stack; reserve 128-byte red zone. */
  mov rsp, [rbx + 120]
  sub rsp, 128
  and rsp, -16
  mov rdi, [rbx + WKAL_SH_BOOT_ARGS]
  call [rbx + WKAL_SH_BOOT_ENTRY]

  lea rbx, [rip + g_wkal_sh_shared]
  mov [rbx + WKAL_SH_BOOT_STATUS], eax

  mov eax, [rbx + WKAL_SH_BOOT_XMASK]
  xor edx, edx
  xrstor64 [rbx + WKAL_SH_BOOT_XSTATE]
  push qword ptr [rbx + 128]
  popfq
  mov r15, [rbx + 0]
  mov r14, [rbx + 8]
  mov r13, [rbx + 16]
  mov r12, [rbx + 24]
  mov r11, [rbx + 32]
  mov r10, [rbx + 40]
  mov r9,  [rbx + 48]
  mov r8,  [rbx + 56]
  mov rdi, [rbx + 64]
  mov rsi, [rbx + 72]
  mov rbp, [rbx + 80]
  mov rdx, [rbx + 96]
  mov rcx, [rbx + 104]
  mov rax, [rbx + 112]
  mov rsp, [rbx + 120]
  mov rbx, [rbx + 88]
  jmp qword ptr [rip + g_wkal_sh_shared + WKAL_SH_BOOT_RIP]

.section .note.GNU-stack,"",@progbits
