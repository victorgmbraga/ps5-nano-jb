// SPDX-License-Identifier: GPL-3.0-or-later
/* Hardened KERN_PROC_PROC process table helpers (ENOMEM/EINTR safe). */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Read a variable-sized sysctl payload into a heap buffer with bounded
 * ENOMEM/EINTR retries. Caller must free() the returned buffer. Returns NULL
 * on error. */
uint8_t *wkal_sysctl_alloc(int *mib, unsigned int miblen, size_t *out_sz);

/* Read the kernel process table into a heap buffer with bounded ENOMEM/EINTR
 * retries. Caller must free() the returned buffer. Returns NULL on error. */
uint8_t *wkal_sysctl_procs(size_t *out_sz);

/* Find another process (excluding getpid()) whose ki_tdname or ki_comm matches
 * name. Returns PID (> 0) if found, 0 if not running, or -1 on sysctl error. */
pid_t wkal_find_pid(const char *name);
