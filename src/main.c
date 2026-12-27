/*
 * PS5 Nano JB Installer - Main Entry Point
 *
 * This is a native PS5 ELF that starts a temporary HTTP server, opens the
 * browser to cache a page (or set of pages), installs the homescreen shortcut
 * once the cache is complete (via the /install route), then exits. On
 * subsequent launches from the homescreen, the cached content loads offline.
 *
 * This file handles: process init, signal setup, MHD lifecycle, shutdown.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <microhttpd.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "wkali.h"
#include "browser_close.h"
#include "proc_find.h"
#if WKAL_HAS_COMPANION_INSTALLER
#include "companion_install.h"
#endif
#include "http_server.h"
#include "ps5_launcher.h"
#include "simulate_corrupt.h"
#include "webkit_cleaner.h"

/* Bind the temporary installer server to loopback only. MHD listens on every
 * interface when MHD_OPTION_SOCK_ADDR is omitted. */
static struct sockaddr_in loopback_addr;

static void init_loopback_addr(void) {
    memset(&loopback_addr, 0, sizeof(loopback_addr));
    loopback_addr.sin_family = AF_INET;
    loopback_addr.sin_port = htons(WKALI_PORT);
    loopback_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#if defined(__FreeBSD__) || defined(__DragonFly__) || \
    defined(__APPLE__) || defined(__PROSPERO__)
    loopback_addr.sin_len = sizeof(loopback_addr);
#endif
}

#define WKALI_IDLE_TIMEOUT_MS       (120LL * 1000LL)
#define WKALI_BROWSER_GONE_GRACE_MS (15LL * 1000LL)
#define WKALI_TERM_WAIT_TICKS       50 /* 5.0 s at 100 ms ticks */
#define WKALI_MAX_KILL_ROUNDS       8

static volatile sig_atomic_t sigterm_received = 0;

static void on_sigterm(int sig) {
    (void)sig;
    sigterm_received = 1;
}

int wkal_sigterm_received(void) {
    return sigterm_received != 0;
}

static int stop_previous_instances(const char *name) {
    for (int round = 0; round < WKALI_MAX_KILL_ROUNDS; round++) {
        pid_t pid = wkal_find_pid(name);
        if (pid == 0)
            return 0;
        if (pid < 0) {
            installer_log("[WKALI] wkal_find_pid(%s) failed\n", name);
            return -1;
        }

        /* Ask the previous instance to shut down cleanly first so any active
         * SQLite or file write completes without truncation. */
        if (kill(pid, SIGTERM) != 0) {
            if (errno == ESRCH)
                continue;
            installer_log("[WKALI] SIGTERM to pid %d failed (errno=%d)\n",
                          (int)pid, errno);
            return -1;
        }

        int exited = 0;
        for (int t = 0; t < WKALI_TERM_WAIT_TICKS; t++) {
            usleep(100000);
            if (kill(pid, 0) != 0 && errno == ESRCH) {
                exited = 1;
                break;
            }
        }
        if (exited)
            continue;

        installer_log("[WKALI] Previous instance pid %d did not exit on SIGTERM; sending SIGKILL\n",
                      (int)pid);
        if (kill(pid, SIGKILL) != 0 && errno != ESRCH) {
            installer_log("[WKALI] SIGKILL to pid %d failed (errno=%d)\n",
                          (int)pid, errno);
            return -1;
        }
        usleep(500000);
    }

    if (wkal_find_pid(name) != 0) {
        installer_log("[WKALI] Previous instance still running after %d attempts\n",
                      WKALI_MAX_KILL_ROUNDS);
        return -1;
    }
    return 0;
}

/* PS5 System Calls (Internal) */
extern int sceNetCtlInit(void);
extern int sceUserServiceInitialize(void *);

__attribute__((used)) volatile const char wkali_version_sig[] =
    "WKALI_VER:" WKAL_FULL_VERSION;

int main(void) {
    struct MHD_Daemon *daemon;

    syscall(SYS_thr_set_name, -1, WKALI_THREAD_NAME);

    /* Gracefully stop any previous installer instance before binding the port. */
    if (stop_previous_instances(WKALI_THREAD_NAME) != 0) {
        return EXIT_FAILURE;
    }

    installer_log("[WKALI] %s Installer v%s (built %s) starting on port %d...\n",
                   WKAL_APP_NAME, WKAL_FULL_VERSION, WKAL_BUILD_TIME, WKALI_PORT);

    /* Initialize PS5 System Services */
    int err;
    if ((err = sceNetCtlInit()) == 0) {
        installer_log("[WKALI] Network Controller initialized.\n");
    } else {
        installer_log("[WKALI] sceNetCtlInit failed: 0x%08X\n", err);
    }

    int user_prio = 256;
    if ((err = sceUserServiceInitialize(&user_prio)) == 0) {
        installer_log("[WKALI] User Service initialized.\n");
    } else {
        installer_log("[WKALI] sceUserServiceInitialize failed: 0x%08X\n", err);
    }

    /* The homescreen app is installed/updated only AFTER the browser has
     * finished caching (via the /install route), so a shortcut is never
     * created for a partial cache. Nothing app-related happens at startup. */
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigterm;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);

    /* Start the MHD daemon on loopback only, using a thread pool to handle
     * concurrent AppCache requests. MHD_OPTION_SOCK_ADDR overrides the port
     * argument, so the address above carries WKALI_PORT too. */
    init_loopback_addr();
    daemon = MHD_start_daemon(MHD_USE_INTERNAL_POLLING_THREAD | MHD_USE_DEBUG,
                              WKALI_PORT, NULL, NULL, &http_on_request,
                              NULL,
                              MHD_OPTION_SOCK_ADDR, &loopback_addr,
                              MHD_OPTION_THREAD_POOL_SIZE, (unsigned int)8,
                              MHD_OPTION_PER_IP_CONNECTION_LIMIT, (unsigned int)32,
                              MHD_OPTION_CONNECTION_TIMEOUT, (unsigned int)15,
                              MHD_OPTION_END);

    if (NULL == daemon) {
        installer_log("[WKALI] Failed to start HTTP daemon!\n");
        installer_notify(WKAL_APP_NAME " Installer: Error\nHTTP server failed to start");
        return 1;
    }

    installer_log("[WKALI] Server running. Waiting for the browser to cache content...\n");

    /* Launch the browser at a versioned URL so the old AppCache master entry
     * for "/" is never served from the previous install. */
    char browser_url[256];
    int url_len = snprintf(browser_url, sizeof(browser_url),
                           "http://127.0.0.1:%d/?v=%s", WKALI_PORT, WKAL_FULL_VERSION);
    if (url_len <= 0 || (size_t)url_len >= sizeof(browser_url) ||
        ps5_launch_browser(browser_url) != 0) {
        installer_log("[WKALI] Browser launch failed; aborting install.\n");
        atomic_store(&http_keep_running, 0);
    }

    /* Main loop — runs until /install succeeds (which also installs the
     * homescreen app) and sets http_keep_running to 0, or until the watchdog
     * detects a stalled/closed browser. */
    int webkit_clear_attempts = 0;
    int64_t attempt_start_ms = wkal_monotonic_ms();
    int browser_seen = 0;
    int64_t browser_gone_since_ms = 0;

    while (atomic_load(&http_keep_running) && !sigterm_received) {
        /* Check if the frontend requested a one-shot origin AppCache clear */
        if (atomic_load(&webkit_data_cleared)) {
            atomic_store(&webkit_data_cleared, 0);
            webkit_clear_attempts++;

            if (webkit_clear_attempts <= 1) {
                /* Let the HTTP 200 response reach the page, then close
                 * SceNKWebProcess cleanly so no in-memory AppCache state or
                 * open WAL transaction collides with our surgical SQLite clear. */
                usleep(300000);
                (void)wkal_close_browser();
                (void)wkal_wait_browser_closed(4000u);
                usleep(300000);

                wkal_action_lock();
                int already_done = atomic_load(&install_completed);
                int clear_rc = already_done ? 0 : installer_clear_webkit_data();
                wkal_action_unlock();

                if (already_done) {
                    break;
                }
                if (clear_rc == 0) {
                    installer_log("[WKALI] Origin cache cleared for port %d. Re-launching browser (attempt %d)...\n",
                                  WKALI_PORT, webkit_clear_attempts);
                    simulate_on_clear_success();
                    char retry_url[256];
                    int rlen = snprintf(retry_url, sizeof(retry_url),
                                        "http://127.0.0.1:%d/?v=%s&retry=1",
                                        WKALI_PORT, WKAL_FULL_VERSION);
                    attempt_start_ms = wkal_monotonic_ms();
                    browser_seen = 0;
                    browser_gone_since_ms = 0;
                    if (rlen <= 0 || (size_t)rlen >= sizeof(retry_url) ||
                        ps5_launch_browser(retry_url) != 0) {
                        installer_log("[WKALI] Browser retry launch failed; stopping installer.\n");
                        atomic_store(&http_keep_running, 0);
                    }
                } else {
                    installer_log("[WKALI] Origin cache clear failed for port %d; stopping installer.\n",
                                  WKALI_PORT);
                    atomic_store(&http_keep_running, 0);
                }
            } else {
                installer_log("[WKALI] WebKit clear already attempted %d time(s), not re-launching.\n",
                              webkit_clear_attempts);
                atomic_store(&http_keep_running, 0);
            }
        }

        if (!atomic_load(&http_keep_running))
            break;

        /* Watchdog: prevent hanging indefinitely if the browser crashes, is
         * closed manually, or stalls without sending HTTP requests. */
        int64_t now_ms = wkal_monotonic_ms();
        if (now_ms > 0 && !wkal_install_in_progress() && !atomic_load(&install_completed)) {
            int64_t last_http = wkal_http_last_activity_ms();
            int64_t ref_ms = (last_http > attempt_start_ms) ? last_http : attempt_start_ms;
            if (last_http > attempt_start_ms)
                browser_seen = 1;

            int br = wkal_browser_is_running();
            if (br == 1) {
                browser_seen = 1;
                browser_gone_since_ms = 0;
            } else if (br == 0 && browser_seen && !atomic_load(&webkit_data_cleared)) {
                if (browser_gone_since_ms == 0) {
                    browser_gone_since_ms = now_ms;
                } else if (now_ms - browser_gone_since_ms >= WKALI_BROWSER_GONE_GRACE_MS) {
                    installer_log("[WKALI] Browser closed before install completed; stopping installer.\n");
                    atomic_store(&http_keep_running, 0);
                    break;
                }
            }

            if (ref_ms > 0 && now_ms - ref_ms >= WKALI_IDLE_TIMEOUT_MS) {
                installer_log("[WKALI] Installer idle timeout (%lld ms); stopping.\n",
                              (long long)(now_ms - ref_ms));
                atomic_store(&http_keep_running, 0);
                break;
            }
        }

        usleep(100000); /* 100ms sleep */
    }

    /* Signal shutdown to MHD workers first, then wait for any active /install
     * transaction (SQLite/file writes) to finish cleanly before inspecting
     * install_completed or tearing down the server. */
    atomic_store(&http_keep_running, 0);
    wkal_action_lock();
    int completed = atomic_load(&install_completed);
    wkal_action_unlock();

    int run_companion = 0;
#if WKAL_HAS_COMPANION_INSTALLER
    if (completed) {
        run_companion = wkal_companion_should_install("/user/app",
                                                      WKAL_COMPANION_TITLE_ID,
                                                      WKAL_COMPANION_PROFILE_ID,
                                                      WKAL_COMPANION_REPO,
                                                      WKAL_COMPANION_TAG);
    }
#endif
    if (completed) {
        if (run_companion) {
            installer_notify(WKAL_APP_NAME " v%s cached! Installing " WKAL_COMPANION_NAME "...",
                             WKAL_FULL_VERSION);
        } else {
            installer_notify(WKAL_APP_NAME " v%s cached successfully!", WKAL_FULL_VERSION);
        }
    } else if (!sigterm_received) {
        installer_notify(WKAL_APP_NAME " Installer: failed");
    }
    /* Give the final action response time to reach the browser. */
    usleep(500000);

    (void)wkal_close_browser();
    (void)wkal_wait_browser_closed(4000u);

    if (daemon)
        MHD_stop_daemon(daemon);

#if WKAL_HAS_COMPANION_INSTALLER
    if (completed && run_companion && !sigterm_received) {
        usleep(500000);
        if (!sigterm_received) {
            int comp_rc = wkal_companion_install_if_needed();
            if (comp_rc == WKAL_COMPANION_FAILED && !sigterm_received) {
                installer_notify(WKAL_APP_NAME " v%s cached (" WKAL_COMPANION_NAME " install failed)",
                                 WKAL_FULL_VERSION);
            }
        }
    }
#endif

    return completed ? 0 : 1;
}
