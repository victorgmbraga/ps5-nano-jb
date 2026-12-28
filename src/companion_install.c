// SPDX-License-Identifier: GPL-3.0-or-later
/* Conditional execution of a bundled companion shortcut installer (Nano Store). */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "companion_install.h"

static void trim_ws_end(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' ||
                       s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

unsigned long wkal_companion_parse_version_num(const char *str) {
    if (!str || !str[0])
        return 0;
    if (str[0] == 'v' || str[0] == 'V')
        str++;
    if (!isdigit((unsigned char)str[0]))
        return 0;
    unsigned long val = 0;
    while (isdigit((unsigned char)*str)) {
        unsigned long d = (unsigned long)(*str - '0');
        if (val > (1000000000ul - d) / 10ul)
            return 0;
        val = val * 10ul + d;
        str++;
    }
    if (*str != '\0' && *str != '-')
        return 0;
    return val;
}

static int version_is_prerelease(const char *str) {
    if (!str || !str[0])
        return 0;
    if (str[0] == 'v' || str[0] == 'V')
        str++;
    if (!isdigit((unsigned char)str[0]))
        return 0;
    while (isdigit((unsigned char)*str))
        str++;
    return *str == '-';
}

static int valid_title_id(const char *tid) {
    if (!tid)
        return 0;
    for (int i = 0; i < 9; i++) {
        unsigned char c = (unsigned char)tid[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return 0;
    }
    if (tid[9] != '\0')
        return 0;
    if (strncmp(tid, "NPXS", 4) == 0)
        return 0;
    return 1;
}

/* Tri-state helper:
 *  -1: invalid input or path truncation error
 *   0: companion is installed and up to date
 *   1: companion is missing, legacy, mismatched, or older and should install */
static int companion_check_state(const char *apps_root,
                                 const char *title_id,
                                 const char *expected_profile,
                                 const char *expected_repo,
                                 const char *bundled_tag) {
    if (!apps_root || !valid_title_id(title_id))
        return -1;

    char param_path[320];
    char meta_path[320];
    int n_param = snprintf(param_path, sizeof(param_path), "%s/%s/sce_sys/param.json",
                           apps_root, title_id);
    int n_meta = snprintf(meta_path, sizeof(meta_path), "%s/%s/sce_sys/nano_meta.txt",
                          apps_root, title_id);
    if (n_param <= 0 || (size_t)n_param >= sizeof(param_path) ||
        n_meta <= 0 || (size_t)n_meta >= sizeof(meta_path)) {
        return -1;
    }

    struct stat st;
    if (lstat(param_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return 1; /* Companion not installed yet or param.json is corrupt/empty */

    int open_flags = O_RDONLY;
#ifdef O_NOFOLLOW
    open_flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int fd = open(meta_path, open_flags);
    if (fd < 0)
        return 1; /* Legacy install without nano_meta.txt or symlink rejected */

    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return 1;
    }

    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return 1;
    }

    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    int io_err = ferror(f);
    fclose(f);
    if (io_err || n == 0)
        return 1;
    buf[n] = '\0';

    char inst_profile[64] = "";
    char inst_version[64] = "";
    char inst_repo[128] = "";

    char *line = buf;
    while (line && *line) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        trim_ws_end(line);
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            const char *k = line;
            const char *v = eq + 1;
            if (strcmp(k, "profile") == 0) {
                snprintf(inst_profile, sizeof(inst_profile), "%s", v);
            } else if (strcmp(k, "version") == 0) {
                snprintf(inst_version, sizeof(inst_version), "%s", v);
            } else if (strcmp(k, "repo") == 0) {
                snprintf(inst_repo, sizeof(inst_repo), "%s", v);
            }
        }
        line = next;
    }

    if (inst_profile[0] == '\0' || inst_version[0] == '\0')
        return 1;

    if (expected_profile && expected_profile[0] != '\0' &&
        strcmp(inst_profile, expected_profile) != 0)
        return 1; /* Migrate retired profile ID (e.g. nano-manager -> nano-store) */

    if (expected_repo && expected_repo[0] != '\0' &&
        strcmp(inst_repo, expected_repo) != 0)
        return 1; /* Migrate legacy repo (e.g. ps5-nano-loader -> ps5-nano-store) */

    unsigned long bundled_num = wkal_companion_parse_version_num(bundled_tag);
    unsigned long inst_num = wkal_companion_parse_version_num(inst_version);
    if (inst_num == 0)
        return 1;
    if (bundled_num > 0) {
        if (inst_num < bundled_num)
            return 1; /* Upgrade older installed companion */
        if (inst_num == bundled_num &&
            version_is_prerelease(inst_version) &&
            !version_is_prerelease(bundled_tag))
            return 1; /* Upgrade prerelease/dev/dirty build to final stable release */
    }

    return 0; /* Already installed at same or newer version */
}

int wkal_companion_should_install(const char *apps_root,
                                  const char *title_id,
                                  const char *expected_profile,
                                  const char *expected_repo,
                                  const char *bundled_tag) {
    return companion_check_state(apps_root, title_id, expected_profile,
                                 expected_repo, bundled_tag) == 1 ? 1 : 0;
}

int wkal_companion_verify_installed(const char *apps_root,
                                    const char *title_id,
                                    const char *expected_profile,
                                    const char *expected_repo,
                                    const char *bundled_tag) {
    return companion_check_state(apps_root, title_id, expected_profile,
                                 expected_repo, bundled_tag) == 0 ? 1 : 0;
}

#ifndef WKAL_COMPANION_HOST_TEST

#include <signal.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>

#include <ps5/kernel.h>

#include "browser_close.h"
#include "companion_asset.h"
#include "elfldr.h"
#include "inflate.h"
#include "installer_support.h"
#include "proc_find.h"
#include "wkali.h"

static int enable_debug_mode(void) {
    uint8_t qa_flags[16];
    uint32_t sec_flags = 0;
    uint8_t utok_flags = 0;
    uint8_t target_id = 0;

    if (kernel_get_targetid(&target_id) != 0) return -1;
    if (kernel_get_secflags(&sec_flags) != 0) return -1;
    if (kernel_get_utokflags(&utok_flags) != 0) return -1;
    if (kernel_get_qaflags(qa_flags) != 0) return -1;

    if (target_id != 0x82 && kernel_set_targetid(0x82) != 0) return -1;
    if ((utok_flags & 0x01u) != 0x01u && kernel_set_utokflags(utok_flags | 0x01u) != 0) return -1;
    if ((sec_flags & 0x14u) != 0x14u && kernel_set_secflags(sec_flags | 0x14u) != 0) return -1;
    if ((qa_flags[1] & 0x03u) != 0x03u || (qa_flags[2] & 0x01u) != 0x01u) {
        qa_flags[1] |= 0x03u;
        qa_flags[2] |= 0x01u;
        if (kernel_set_qaflags(qa_flags) != 0) return -1;
    }
    return 0;
}

int wkal_companion_install_if_needed(void) {
    if (!wkal_companion_should_install("/user/app",
                                       WKAL_COMPANION_TITLE_ID,
                                       WKAL_COMPANION_PROFILE_ID,
                                       WKAL_COMPANION_REPO,
                                       WKAL_COMPANION_TAG)) {
        installer_log("[WKALI] Companion %s (%s) already installed and up to date; skipping.\n",
                      WKAL_COMPANION_NAME, WKAL_COMPANION_TITLE_ID);
        return WKAL_COMPANION_SKIPPED;
    }

    installer_log("[WKALI] Installing companion %s (%s %s)...\n",
                  WKAL_COMPANION_NAME, WKAL_COMPANION_TITLE_ID, WKAL_COMPANION_TAG);

    if (elfldr_raise_privileges(getpid()) != 0) {
        installer_log("[WKALI] Companion install: elfldr_raise_privileges failed\n");
        return WKAL_COMPANION_FAILED;
    }
    if (enable_debug_mode() != 0) {
        installer_log("[WKALI] Companion install: warning: enable_debug_mode failed\n");
    }

    const uint8_t *elf_ptr = wkal_companion_data;
    size_t elf_size = (size_t)WKAL_COMPANION_ORIG_SIZE;
    uint8_t *inflated = NULL;

#if WKAL_COMPANION_COMPRESSED
    inflated = (uint8_t *)malloc(elf_size);
    if (!inflated) {
        installer_log("[WKALI] Companion install: out of memory (%zu bytes)\n", elf_size);
        return WKAL_COMPANION_FAILED;
    }
    unsigned long destlen = (unsigned long)elf_size;
    unsigned long sourcelen = (unsigned long)WKAL_COMPANION_STORED_SIZE;
    int zrc = puff(inflated, &destlen, wkal_companion_data, &sourcelen);
    if (zrc != 0 || destlen != (unsigned long)elf_size ||
        sourcelen != (unsigned long)WKAL_COMPANION_STORED_SIZE) {
        installer_log("[WKALI] Companion install: inflate failed (%d, got=%lu exp=%zu)\n",
                      zrc, destlen, elf_size);
        free(inflated);
        return WKAL_COMPANION_FAILED;
    }
    elf_ptr = inflated;
#endif

    if (elfldr_sanity_check(elf_ptr, elf_size) != 0) {
        installer_log("[WKALI] Companion install: embedded ELF failed sanity check\n");
        free(inflated);
        return WKAL_COMPANION_FAILED;
    }

    char *const argv[] = {(char *)WKAL_COMPANION_THREAD_NAME, 0};
    signal(SIGCHLD, SIG_DFL);

    /* Temporarily switch SIGTERM/SIGINT to SIG_DFL around elfldr_spawn() so a
     * caught signal cannot EINTR kevent()/waitpid() and trigger free(stack) UAF
     * on the RFMEM child stack, without leaving signals blocked/ignored across
     * execve() in the spawned companion process. */
    struct sigaction dfl, old_term, old_int;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    (void)sigaction(SIGTERM, &dfl, &old_term);
    (void)sigaction(SIGINT, &dfl, &old_int);
    pid_t child = -1;
    if (!wkal_sigterm_received()) {
        child = elfldr_spawn(-1, argv, elf_ptr, elf_size);
    }
    (void)sigaction(SIGTERM, &old_term, NULL);
    (void)sigaction(SIGINT, &old_int, NULL);
    free(inflated);

    if (child <= 0) {
        installer_log("[WKALI] Companion install: elfldr_spawn failed\n");
        return WKAL_COMPANION_FAILED;
    }

    installer_log("[WKALI] Spawned companion %s (pid=%d), waiting for completion...\n",
                  WKAL_COMPANION_THREAD_NAME, (int)child);

    const unsigned int max_ticks = 180u * 5u; /* 180 s at 200 ms ticks */
    int exited = 0;
    int exit_ok = 0;
    int aborted = 0;
    for (unsigned int tick = 0; tick < max_ticks; tick++) {
        int status = 0;
        pid_t w = waitpid(child, &status, WNOHANG);
        if (w == child) {
            exited = 1;
            exit_ok = (WIFEXITED(status) && WEXITSTATUS(status) == 0);
            if (!exit_ok) {
                installer_log("[WKALI] Companion %s exited abnormally (status=0x%x)\n",
                              WKAL_COMPANION_THREAD_NAME, status);
            }
            break;
        }
        if (w < 0 && errno == ECHILD) {
            if ((kill(child, 0) != 0 && errno == ESRCH) &&
                wkal_find_pid(WKAL_COMPANION_THREAD_NAME) == 0) {
                exited = 1;
                exit_ok = 1;
                break;
            }
        }
        if (wkal_sigterm_received()) {
            aborted = 1;
            break;
        }
        usleep(200000);
    }

    if (!exited) {
        int reaped = 0;
        if (aborted) {
            installer_log("[WKALI] Companion %s interrupted by shutdown signal; stopping pid %d\n",
                          WKAL_COMPANION_THREAD_NAME, (int)child);
            (void)kill(child, SIGTERM);
            for (int t = 0; t < 15; t++) {
                usleep(200000);
                if (waitpid(child, NULL, WNOHANG) == child ||
                    (kill(child, 0) != 0 && errno == ESRCH)) {
                    reaped = 1;
                    break;
                }
            }
        } else {
            installer_log("[WKALI] Companion %s timed out; killing pid %d\n",
                          WKAL_COMPANION_THREAD_NAME, (int)child);
        }
        if (!reaped) {
            (void)kill(child, SIGKILL);
            for (int t = 0; t < 10; t++) {
                usleep(100000);
                if (waitpid(child, NULL, WNOHANG) == child ||
                    (kill(child, 0) != 0 && errno == ESRCH)) {
                    break;
                }
            }
        }
        return WKAL_COMPANION_FAILED;
    }

    (void)wkal_wait_browser_closed(4000u);

    if (!exit_ok ||
        !wkal_companion_verify_installed("/user/app",
                                         WKAL_COMPANION_TITLE_ID,
                                         WKAL_COMPANION_PROFILE_ID,
                                         WKAL_COMPANION_REPO,
                                         WKAL_COMPANION_TAG)) {
        installer_log("[WKALI] Companion %s install verification failed for %s (%s)\n",
                      WKAL_COMPANION_NAME, WKAL_COMPANION_TITLE_ID, WKAL_COMPANION_TAG);
        return WKAL_COMPANION_FAILED;
    }

    installer_log("[WKALI] Companion %s (%s) installed successfully.\n",
                  WKAL_COMPANION_NAME, WKAL_COMPANION_TITLE_ID);
    return WKAL_COMPANION_INSTALLED;
}

#endif /* WKAL_COMPANION_HOST_TEST */
