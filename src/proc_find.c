// SPDX-License-Identifier: GPL-3.0-or-later
/* Hardened KERN_PROC_PROC process lookup with ENOMEM/EINTR retry loops. */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef WKAL_BROWSER_CLOSE_HOST_TEST
#include "browser_close_test_stubs.h"
#else
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>
#endif

#include "proc_find.h"

#define WKAL_PROC_SYSCTL_MAX_CAP (32u * 1024u * 1024u)

uint8_t *wkal_sysctl_alloc(int *mib, unsigned int miblen, size_t *out_sz) {
    if (!mib || miblen == 0 || !out_sz)
        return NULL;
    *out_sz = 0;

    size_t cap = 0;
    for (int attempt = 0; attempt < 6; attempt++) {
        if (cap == 0) {
            size_t probe = 0;
            if (sysctl(mib, miblen, NULL, &probe, NULL, 0) != 0) {
                if (errno == EINTR)
                    continue;
                return NULL;
            }
            if (probe == 0 || probe > WKAL_PROC_SYSCTL_MAX_CAP)
                return NULL;
            size_t extra = (probe / 2u) + 65536u;
            cap = (extra > WKAL_PROC_SYSCTL_MAX_CAP - probe)
                      ? WKAL_PROC_SYSCTL_MAX_CAP
                      : (probe + extra);
        }

        uint8_t *buf = (uint8_t *)malloc(cap);
        if (!buf)
            return NULL;

        size_t got = cap;
        if (sysctl(mib, miblen, buf, &got, NULL, 0) == 0) {
            *out_sz = got;
            return buf;
        }

        int err = errno;
        free(buf);
        if (err == ENOMEM) {
            if (cap >= WKAL_PROC_SYSCTL_MAX_CAP)
                return NULL;
            size_t bump = (cap / 2u) + 65536u;
            cap = (bump > WKAL_PROC_SYSCTL_MAX_CAP - cap)
                      ? WKAL_PROC_SYSCTL_MAX_CAP
                      : (cap + bump);
            continue;
        }
        if (err == EINTR)
            continue;
        return NULL;
    }

    return NULL;
}

uint8_t *wkal_sysctl_procs(size_t *out_sz) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    return wkal_sysctl_alloc(mib, 4u, out_sz);
}

pid_t wkal_find_pid(const char *name) {
    if (!name || name[0] == '\0')
        return -1;

    size_t buf_size = 0;
    uint8_t *buf = wkal_sysctl_procs(&buf_size);
    if (!buf)
        return -1;

    pid_t mypid = getpid();
    pid_t found = 0;
    size_t off = 0;

    while (off + sizeof(struct kinfo_proc) <= buf_size) {
        struct kinfo_proc ki;
        memcpy(&ki, buf + off, sizeof(ki));
        if (ki.ki_structsize < (int)sizeof(struct kinfo_proc) ||
            off + (size_t)ki.ki_structsize > buf_size) {
            break;
        }
        if (ki.ki_pid > 0 && ki.ki_pid != mypid &&
            (strncmp(ki.ki_tdname, name, sizeof(ki.ki_tdname)) == 0 ||
             strncmp(ki.ki_comm, name, sizeof(ki.ki_comm)) == 0)) {
            found = ki.ki_pid;
        }
        off += (size_t)ki.ki_structsize;
    }

    free(buf);
    return found;
}
