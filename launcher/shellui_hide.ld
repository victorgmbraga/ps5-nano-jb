/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Linker script for the 2-page (2 * 16 KiB) SceShellUI RAM-only hide stub. */
SECTIONS {
  . = 0x0000;
  .text : {
    KEEP(*(.wkal_sh_header))
    *(.text .text.*)
    *(.rodata .rodata.*)
  }
  ASSERT(. <= 0x1000, "shellui_hide stub code exceeds 4 KiB")

  /* Stub must be strictly RIP-relative PIC with zero GOT/PLT/data dependencies. */
  .got : { *(.got .got.*) }
  ASSERT(SIZEOF(.got) == 0, "shellui_hide stub must not require a GOT")

  . = 0x1000;
  .tramp (NOLOAD) : {
    g_wkal_sh_tramp_app = .;
    . = 0x1040;
    g_wkal_sh_tramp_con = .;
    . = 0x1080;
    g_wkal_sh_tramp_mix = .;
    . = 0x10C0;
    g_wkal_sh_tramp_asi_set = .;
    . = 0x1100;
    g_wkal_sh_tramp_asi_rem = .;
    . = 0x1140;
    g_wkal_sh_tramp_asi_get = .;
    . = 0x4000;
  }

  . = 0x4000;
  .shared (NOLOAD) : {
    *(.shared)
    . = 0x8000;
  }
  ASSERT(g_wkal_sh_shared == 0x4000, "g_wkal_sh_shared must sit at 0x4000")

  /DISCARD/ : {
    *(.eh_frame*)
    *(.comment*)
    *(.note*)
  }
}
