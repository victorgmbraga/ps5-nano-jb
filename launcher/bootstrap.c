/*
 * Minimal SceRedisServer bootstrapper.
 *
 * Copyright (C) 2024 John Törnblom
 * Copyright (C) 2026 itsPLK
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 3, or (at your option) any
 * later version.
 */

#include <signal.h>
#include <stdio.h>

#include <ps5/kernel.h>

#include "asset.h"
#include "elfldr.h"
#include "log.h"
#include "proc_find.h"

INCASSET(runner_elf, "runner.elf");

static char* const runner_argv[] = {"wkal-runner.elf", 0};

/**
 * Runs briefly inside SceRedisServer: spawns the disposable runner.elf child
 * process and immediately restores SceRedisServer's privileges so Redis never
 * blocks on browser teardown, SceShellCore scanning, or payload startup.
 **/
int main(void) {
  pid_t mypid = getpid();
  uint8_t caps[16];
  uint64_t authid;
  intptr_t jaildir;
  intptr_t vnode;
  int ret;

  if(elfldr_sanity_check(runner_elf, runner_elf_size)) {
    LOG_PUTS("runner.elf is corrupted");
    return -1;
  }

  // backup my privileges
  jaildir = kernel_get_proc_jaildir(mypid);
  if(!(vnode=kernel_get_proc_rootdir(mypid))) {
    LOG_PUTS("kernel_get_proc_rootdir failed");
    return -1;
  }
  if(kernel_get_ucred_caps(mypid, caps)) {
    LOG_PUTS("kernel_get_ucred_caps failed");
    return -1;
  }
  if(!(authid=kernel_get_ucred_authid(mypid))) {
    LOG_PUTS("kernel_get_ucred_authid failed");
    return -1;
  }

  if(elfldr_raise_privileges(mypid)) {
    LOG_PUTS("Unable to raise privileges");
    ret = -1;
  } else if(wkal_find_pid("wkal-runner.elf") > 0) {
    LOG_PUTS("wkal-runner.elf is already running");
    ret = 0;
  } else {
    signal(SIGCHLD, SIG_IGN);
    pid_t child = elfldr_spawn(-1, runner_argv, runner_elf, runner_elf_size);
    ret = (child > 0) ? 0 : -1;
  }

  // restore my privileges
  if(kernel_set_proc_jaildir(mypid, jaildir)) {
    LOG_PUTS("kernel_set_proc_jaildir failed");
    ret = -1;
  }
  if(kernel_set_proc_rootdir(mypid, vnode)) {
    LOG_PUTS("kernel_set_proc_rootdir failed");
    ret = -1;
  }
  if(kernel_set_ucred_caps(mypid, caps)) {
    LOG_PUTS("kernel_set_ucred_caps failed");
    ret = -1;
  }
  if(kernel_set_ucred_authid(mypid, authid)) {
    LOG_PUTS("kernel_set_ucred_authid failed");
    ret = -1;
  }

  return ret < 0 ? -1 : 0;
}
