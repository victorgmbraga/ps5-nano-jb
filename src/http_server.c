/*
 * HTTP Server - serves the cached frontend files from the generated file
 * registry and handles the /install route (installs the homescreen app once
 * the cache is complete and shuts the server down).
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <microhttpd.h>

#include "wkali.h"
#include "http_server.h"
#include "http_policy.h"
#include "file_registry.h"
#include "inflate.h"
#include "app_installer.h"
#include "home_placement.h"
#include "local_dns.h"
#if WKAL_HAS_SHELL_ICON
#include "shell_icon_sync.h"
#endif
#include "simulate_corrupt.h"

/* Cross-origin access is limited to the loopback installer page. Action routes
 * also require POST plus X-WKALI-Request; a random website cannot set that
 * header without a successful CORS preflight. */

/* Shared flag — set to 0 by a successful /install or /exit, read by the main loop.
 * atomic so the store in a connection thread is visible to the main loop. */
atomic_int http_keep_running = 1;

/* Set to 1 only when /install succeeds so shutdown knows to notify success. */
atomic_int install_completed = 0;

/* Set to 1 by /clear-webkit-data, read by the main loop to close the browser,
 * surgically clear only WKALI_PORT's AppCache origin, and re-launch with
 * ?retry=1. atomic so the store in a connection thread is visible to main. */
atomic_int webkit_data_cleared = 0;

/* Guard so duplicate /clear-webkit-data requests cannot re-trigger cleanup. */
static atomic_int webkit_clear_scheduled = 0;

/* Guard so concurrent /install requests execute strictly single-flight. */
static atomic_int install_in_progress = 0;

/* Monotonic timestamp (ms) of the last HTTP request received by MHD. */
static atomic_int_fast64_t http_last_activity_ms = 0;

/* Serializes filesystem/SQLite/EUID-sensitive actions between MHD worker
 * threads (/install) and the main thread (self-heal AppCache cleanup). */
static pthread_mutex_t action_mutex = PTHREAD_MUTEX_INITIALIZER;

int64_t wkal_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

int64_t wkal_http_last_activity_ms(void) {
    return (int64_t)atomic_load(&http_last_activity_ms);
}

int wkal_install_in_progress(void) {
    return atomic_load(&install_in_progress) != 0;
}

void wkal_action_lock(void) {
    pthread_mutex_lock(&action_mutex);
}

void wkal_action_unlock(void) {
    pthread_mutex_unlock(&action_mutex);
}

/* Wobkot supports PS5 3.00 through 13.60. Read the firmware from the
 * User-Agent, or a ?fw= argument for desktop testing. */
static int firmware_supported(struct MHD_Connection *conn) {
    const char *ua = MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "User-Agent");
    const char *ps5 = ua ? strstr(ua, "PlayStation 5/") : NULL;
    const char *fw_arg = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "fw");
    const char *raw = ps5 ? (ps5 + 14) : fw_arg;
    if (!raw) return 1; /* desktop preview */
    char *end = NULL;
    double fw = strtod(raw, &end);
    if (end == raw) return 0; /* malformed firmware string */
    return fw >= 3.00 && fw <= 13.60;
}

static const char *request_origin(struct MHD_Connection *conn) {
    return MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Origin");
}

static void add_cors_headers(struct MHD_Response *resp, const char *origin) {
    if (origin != NULL && origin[0] != '\0' &&
        wkal_origin_allowed(origin)) {
        MHD_add_response_header(resp, "Access-Control-Allow-Origin", origin);
        MHD_add_response_header(resp, "Vary", "Origin");
    }
}

static int action_route(const char *url) {
    return strcmp(url, ROUTE_INSTALL) == 0 ||
           strcmp(url, ROUTE_EXIT) == 0 ||
           strcmp(url, ROUTE_CLEAR_WEBKIT_DATA) == 0;
}

static void write_nano_install_meta(void) {
    char path[256];
    char tmp_path[272];
    int n1 = snprintf(path, sizeof(path), "/user/app/%s/sce_sys/nano_meta.txt", WKAL_TITLE_ID);
    int n2 = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (n1 <= 0 || (size_t)n1 >= sizeof(path) || n2 <= 0 || (size_t)n2 >= sizeof(tmp_path)) {
        installer_log("[WKALI] Warning: nano_meta.txt path too long.\n");
        return;
    }

    struct stat st;
    if ((lstat(path, &st) == 0 && !S_ISREG(st.st_mode)) ||
        (lstat(tmp_path, &st) == 0 && !S_ISREG(st.st_mode))) {
        installer_log("[WKALI] Warning: refusing to overwrite non-regular %s.\n", path);
        return;
    }

    int open_flags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_NOFOLLOW
    open_flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int fd = open(tmp_path, open_flags, 0644);
    if (fd < 0) {
        installer_log("[WKALI] Warning: failed to open %s for writing.\n", tmp_path);
        return;
    }
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        (void)unlink(tmp_path);
        installer_log("[WKALI] Warning: failed to wrap %s for writing.\n", tmp_path);
        return;
    }

    int ok = fprintf(f, "profile=%s\nversion=%s\ntitle_id=%s\napp_name=%s\nrepo=victorgmbraga/ps5-nano-jb\n",
                     WKAL_PROFILE_ID, WKAL_FULL_VERSION, WKAL_TITLE_ID, WKAL_APP_NAME) > 0;
    if (ok && (ferror(f) != 0 || fflush(f) != 0))
        ok = 0;
    if (ok && fsync(fileno(f)) != 0 &&
        errno != EINVAL && errno != ENOTSUP && errno != EROFS)
        ok = 0;
    if (fclose(f) != 0)
        ok = 0;

    if (!ok || rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        installer_log("[WKALI] Warning: failed to write %s atomically.\n", path);
    }
}

static struct MHD_Response *make_text_response(const char *body) {
    struct MHD_Response *r = MHD_create_response_from_buffer(
        strlen(body), (void *)body, MHD_RESPMEM_PERSISTENT);
    if (r)
        MHD_add_response_header(r, "Content-Type", "text/plain");
    return r;
}

static const FileEntry *registry_lookup(const char *url) {
    if (strcmp(url, ROUTE_INDEX) == 0)
        return file_registry_find(ROUTE_INDEX_HTML);
    return file_registry_find(url);
}

enum MHD_Result http_on_request(void *cls, struct MHD_Connection *conn,
                                const char *url, const char *method,
                                const char *version, const char *upload_data,
                                size_t *upload_data_size, void **con_cls) {

    (void)cls;
    (void)version;
    (void)upload_data;

    if (!url || !method)
        return MHD_NO;

    int64_t now_ms = wkal_monotonic_ms();
    if (now_ms > 0)
        atomic_store(&http_last_activity_ms, now_ms);

    const char *origin = request_origin(conn);
    const char *requested =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "X-WKALI-Request");

    /* Handle CORS Preflight (OPTIONS) */
    if (strcmp(method, "OPTIONS") == 0) {
        if (origin != NULL && origin[0] != '\0' &&
            !wkal_origin_allowed(origin)) {
            const char *denied = "Forbidden\n";
            struct MHD_Response *resp = MHD_create_response_from_buffer(
                strlen(denied), (void *)denied, MHD_RESPMEM_PERSISTENT);
            if (resp == NULL)
                return MHD_NO;
            MHD_add_response_header(resp, "Content-Type", "text/plain");
            enum MHD_Result ret =
                MHD_queue_response(conn, MHD_HTTP_FORBIDDEN, resp);
            MHD_destroy_response(resp);
            return ret;
        }

        struct MHD_Response *resp =
            MHD_create_response_from_buffer(0, NULL, MHD_RESPMEM_PERSISTENT);
        if (resp == NULL)
            return MHD_NO;
        add_cors_headers(resp, origin);
        MHD_add_response_header(resp, "Access-Control-Allow-Methods",
                                "GET, POST, OPTIONS");
        MHD_add_response_header(resp, "Access-Control-Allow-Headers",
                                "Content-Type, X-WKALI-Request");
        enum MHD_Result ret = MHD_queue_response(conn, MHD_HTTP_OK, resp);
        MHD_destroy_response(resp);
        return ret;
    }

    /* ── Initial call for a new request ────────────────────── */
    if (*con_cls == NULL) {
        *con_cls = (void *)(uintptr_t)1u;
        return MHD_YES;
    }

    /* Action routes never expect a request body; discard small accidental
     * payloads and drop oversized uploads immediately (cumulative cap). */
    if (upload_data_size != NULL && *upload_data_size != 0) {
        uintptr_t seen = (uintptr_t)*con_cls - 1u;
        if (*upload_data_size > 4096u || seen > 4096u - *upload_data_size)
            return MHD_NO;
        *con_cls = (void *)(uintptr_t)(1u + seen + *upload_data_size);
        *upload_data_size = 0;
        return MHD_YES;
    }

    struct MHD_Response *resp = NULL;
    int http_status = MHD_HTTP_OK;
    /* Whether this request may start caching. Decided from the request alone --
     * the User-Agent -- so nothing is remembered between requests. The entry page
     * is served without its manifest attribute on unsupported firmwares, stopping
     * AppCache before it begins. Supported firmwares cache the autoloader page
     * immediately without requiring manual user selection.
     */
    int cache_allowed = firmware_supported(conn);
    int entry_page = strcmp(url, ROUTE_INDEX) == 0 || strcmp(url, ROUTE_INDEX_HTML) == 0;

    if (action_route(url) && !wkal_action_allowed(method, origin, requested)) {
        int wrong_method = method == NULL || strcmp(method, "POST") != 0;
        const char *message = wrong_method ? "Method Not Allowed\n" : "Forbidden\n";
        resp = MHD_create_response_from_buffer(strlen(message), (void *)message,
                                               MHD_RESPMEM_PERSISTENT);
        if (resp == NULL)
            return MHD_NO;
        MHD_add_response_header(resp, "Content-Type", "text/plain");
        if (wrong_method) {
            MHD_add_response_header(resp, "Allow", "POST");
            http_status = MHD_HTTP_METHOD_NOT_ALLOWED;
        } else {
            http_status = MHD_HTTP_FORBIDDEN;
        }
    } else if (strcmp(url, ROUTE_INSTALL) == 0) {
        /* Called by the installer page once the AppCache is fully cached. The
         * homescreen app is only installed/updated now — never on startup —
         * so a shortcut is never created for a partial cache. Enforce
         * single-flight execution and serialize against self-heal cleanup. */
        if (atomic_load(&install_completed)) {
            resp = MHD_create_response_from_buffer(2, (void *)"OK",
                                                   MHD_RESPMEM_PERSISTENT);
            if (resp)
                MHD_add_response_header(resp, "Content-Type", "text/plain");
            http_status = MHD_HTTP_OK;
        } else if (!atomic_load(&http_keep_running)) {
            const char *closing = "Installer shutting down";
            resp = make_text_response(closing);
            http_status = MHD_HTTP_SERVICE_UNAVAILABLE;
        } else if (atomic_exchange(&install_in_progress, 1) != 0) {
            installer_log("[WKALI] Duplicate /install request rejected while install is in progress.\n");
            const char *busy = "Install already in progress";
            resp = MHD_create_response_from_buffer(strlen(busy), (void *)busy,
                                                   MHD_RESPMEM_PERSISTENT);
            if (resp)
                MHD_add_response_header(resp, "Content-Type", "text/plain");
            http_status = MHD_HTTP_CONFLICT;
        } else {
            wkal_action_lock();
            int err = 0;
            int aborted_shutdown = 0;
            if (!atomic_load(&install_completed)) {
                if (!atomic_load(&http_keep_running)) {
                    aborted_shutdown = 1;
                } else {
                    err = installer_install_app_if_needed();
                }
                if (!aborted_shutdown && err == 0) {
#if WKAL_HAS_SHELL_ICON
                    /* Sync the bundled payload icon BEFORE homescreen placement
                     * so a fallback sceAppInstUtilAppInstallAll() cannot reset
                     * sortPriority/dispLocation in app.db. */
                    int si_rc = wkal_shell_icon_sync();
                    if (si_rc == WKAL_SHELL_ICON_UPDATED) {
                        installer_log("[WKALI] Synchronized %s homescreen/notification icon.\n",
                                      WKAL_SHELL_ICON_TITLE_ID);
                    } else if (si_rc == WKAL_SHELL_ICON_UNCHANGED) {
                        installer_log("[WKALI] %s icon already up to date (or not yet installed).\n",
                                      WKAL_SHELL_ICON_TITLE_ID);
                    } else {
                        installer_log("[WKALI] Warning: failed to sync %s icon (%d); app still installed.\n",
                                      WKAL_SHELL_ICON_TITLE_ID, si_rc);
                    }
#endif
#if (WKAL_DISPLAY_LOCATION > 0 || WKAL_SORT_PRIORITY > 0)
                    int hp_rc = wkal_home_placement_apply(WKAL_TITLE_ID,
                                                          WKAL_DISPLAY_LOCATION,
                                                          WKAL_SORT_PRIORITY);
                    if (hp_rc == WKAL_HP_APPLIED) {
                        installer_log("[WKALI] Homescreen placement applied (dispLocation=%d, sortPriority=%d).\n",
                                      WKAL_DISPLAY_LOCATION, WKAL_SORT_PRIORITY);
                    } else if (hp_rc == WKAL_HP_UNCHANGED) {
                        installer_log("[WKALI] Homescreen placement already up to date.\n");
                    } else {
                        installer_log("[WKALI] Warning: homescreen placement update failed (%d); app still installed.\n",
                                      hp_rc);
                    }
#endif
                    write_nano_install_meta();
#if WKAL_CONFIGURE_LOCAL_DNS
                    wkal_local_dns_result_t dns_res;
                    int dns_rc = wkal_local_dns_apply(&dns_res);
                    if (dns_rc == WKAL_LOCAL_DNS_APPLIED) {
                        installer_log("[WKALI] Configured PS5 DNS to 127.0.0.1 (slot=%d, reg=%d, kern=%d).\n",
                                      dns_res.slot, dns_res.regmgr_status, dns_res.kernel_status);
                    } else if (dns_rc == WKAL_LOCAL_DNS_UNCHANGED) {
                        installer_log("[WKALI] PS5 DNS already set to 127.0.0.1 (slot=%d).\n", dns_res.slot);
                    } else {
                        installer_log("[WKALI] Warning: local DNS update returned %d (slot=%d, reg_err=0x%x, kern_err=0x%x).\n",
                                      dns_rc, dns_res.slot,
                                      (unsigned)dns_res.regmgr_err, (unsigned)dns_res.kernel_err);
                    }
#endif
                    installer_log("[WKALI] App installed. Stopping server...\n");
                    atomic_store(&install_completed, 1);
                    atomic_store(&http_keep_running, 0);
                } else if (!aborted_shutdown) {
                    installer_log("[WKALI] App install failed (%d). Staying up.\n", err);
                }
            }
            wkal_action_unlock();
            atomic_store(&install_in_progress, 0);

            if (aborted_shutdown) {
                resp = make_text_response("Installer shutting down");
                http_status = MHD_HTTP_SERVICE_UNAVAILABLE;
            } else if (err == 0) {
                resp = MHD_create_response_from_buffer(2, (void *)"OK",
                                                       MHD_RESPMEM_PERSISTENT);
                if (resp)
                    MHD_add_response_header(resp, "Content-Type", "text/plain");
                http_status = MHD_HTTP_OK;
            } else {
                const char *fail = "Install failed";
                resp = MHD_create_response_from_buffer(strlen(fail), (void *)fail,
                                                       MHD_RESPMEM_PERSISTENT);
                if (resp)
                    MHD_add_response_header(resp, "Content-Type", "text/plain");
                http_status = MHD_HTTP_INTERNAL_SERVER_ERROR;
            }
        }
    } else if (strcmp(url, ROUTE_EXIT) == 0) {
        if (atomic_load(&install_in_progress)) {
            installer_log("[WKALI] Exit rejected while install is in progress.\n");
            resp = make_text_response("Install in progress");
            http_status = MHD_HTTP_CONFLICT;
        } else {
            installer_log("[WKALI] Exit requested by client. Stopping server...\n");
            resp = MHD_create_response_from_buffer(2, (void *)"OK",
                                                   MHD_RESPMEM_PERSISTENT);
            if (resp)
                MHD_add_response_header(resp, "Content-Type", "text/plain");
            http_status = MHD_HTTP_OK;
            atomic_store(&http_keep_running, 0);
        }
    } else if (strcmp(url, ROUTE_CLEAR_WEBKIT_DATA) == 0) {
        if (atomic_load(&install_completed) || atomic_load(&install_in_progress)) {
            installer_log("[WKALI] Origin cache clear ignored while install is active or completed.\n");
            const char *done = "Install active or completed";
            resp = MHD_create_response_from_buffer(strlen(done), (void *)done,
                                                   MHD_RESPMEM_PERSISTENT);
            if (resp)
                MHD_add_response_header(resp, "Content-Type", "text/plain");
            http_status = MHD_HTTP_CONFLICT;
        } else if (atomic_exchange(&webkit_clear_scheduled, 1) == 0) {
            installer_log("[WKALI] Origin cache clear requested for port %d. Scheduling browser close and retry.\n",
                          WKALI_PORT);
            resp = MHD_create_response_from_buffer(2, (void *)"OK",
                                                   MHD_RESPMEM_PERSISTENT);
            if (resp)
                MHD_add_response_header(resp, "Content-Type", "text/plain");
            http_status = MHD_HTTP_OK;
            atomic_store(&webkit_data_cleared, 1);
        } else {
            installer_log("[WKALI] Duplicate origin cache clear request rejected.\n");
            const char *fail = "Clear already requested";
            resp = MHD_create_response_from_buffer(strlen(fail), (void *)fail,
                                                   MHD_RESPMEM_PERSISTENT);
            if (resp)
                MHD_add_response_header(resp, "Content-Type", "text/plain");
            http_status = MHD_HTTP_CONFLICT;
        }
    } else if (method == NULL ||
               (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0)) {
        resp = make_text_response("Method Not Allowed\n");
        if (!resp)
            return MHD_NO;
        MHD_add_response_header(resp, "Allow", "GET, HEAD");
        http_status = MHD_HTTP_METHOD_NOT_ALLOWED;
    } else {
        const FileEntry *entry = registry_lookup(url);
        if (entry) {
            if (strcmp(url, ROUTE_INDEX) != 0) {
                installer_log("[HTTP] Serving %s (size: %u)\n", url, entry->size);
            }
            void *payload = (void *)entry->data;
            size_t payload_size = entry->size;
            enum MHD_ResponseMemoryMode mem_mode = MHD_RESPMEM_PERSISTENT;
            unsigned char *decompressed = NULL;

            if (entry->compressed) {
                /* Inflate the raw-DEFLATE blob (installer/common/inflate.c, vendored puff)
                 * into a fresh heap buffer; MHD frees it with MUST_FREE. */
                decompressed = malloc(entry->orig_size + 1);
                if (!decompressed) {
                    resp = make_text_response("503 Out of Memory\n");
                    if (!resp)
                        return MHD_NO;
                    http_status = MHD_HTTP_SERVICE_UNAVAILABLE;
                    MHD_add_response_header(resp, "X-Content-Type-Options", "nosniff");
                    MHD_add_response_header(resp, "Cache-Control", "no-store");
                    add_cors_headers(resp, origin);
                    enum MHD_Result ret = MHD_queue_response(conn, http_status, resp);
                    MHD_destroy_response(resp);
                    return ret;
                }
                unsigned long destlen = entry->orig_size;
                unsigned long sourcelen = entry->size;
                int err = puff(decompressed, &destlen, entry->data, &sourcelen);
                if (err != 0 || destlen != entry->orig_size || sourcelen != entry->size) {
                    installer_log("[HTTP] Inflate failed for %s (err=%d, got=%lu, exp=%u)\n",
                                  url, err, destlen, entry->orig_size);
                    free(decompressed);
                    resp = make_text_response("500 Inflate Error\n");
                    if (!resp)
                        return MHD_NO;
                    http_status = MHD_HTTP_INTERNAL_SERVER_ERROR;
                    MHD_add_response_header(resp, "X-Content-Type-Options", "nosniff");
                    MHD_add_response_header(resp, "Cache-Control", "no-store");
                    add_cors_headers(resp, origin);
                    enum MHD_Result ret = MHD_queue_response(conn, http_status, resp);
                    MHD_destroy_response(resp);
                    return ret;
                }
                decompressed[destlen] = '\0';
                payload = decompressed;
                payload_size = destlen;
                mem_mode = MHD_RESPMEM_MUST_FREE;
            }


            /* Test simulation hook (no-op unless compiled with SIMULATE=1|2) */
            simulate_corrupt_manifest(url, &payload, &payload_size, &mem_mode);

            /* Removing the manifest attribute stops AppCache from starting
             * on unsupported firmwares. */
            if (entry_page && !cache_allowed) {
                char *copy = malloc(payload_size + 64);
                if (!copy) {
                    if (mem_mode == MHD_RESPMEM_MUST_FREE) free(payload);
                    return MHD_NO;
                }
                memcpy(copy, payload, payload_size);
                copy[payload_size] = '\0';
                if (mem_mode == MHD_RESPMEM_MUST_FREE) free(payload);
                payload = copy;
                mem_mode = MHD_RESPMEM_MUST_FREE;
                char *attribute = strstr(copy, " manifest=\"/cache.appcache\"");
                if (attribute) memset(attribute, ' ', strlen(" manifest=\"/cache.appcache\""));
            }

            resp = MHD_create_response_from_buffer(payload_size, payload,
                                                   mem_mode);
            if (!resp) {
                if (mem_mode == MHD_RESPMEM_MUST_FREE) free(payload);
                return MHD_NO;
            }
            MHD_add_response_header(resp, "Content-Type", entry->content_type);
            if (strcmp(url, ROUTE_CACHE_MANIFEST) == 0 ||
                strstr(entry->content_type, "text/html") != NULL) {
                MHD_add_response_header(resp, "Cache-Control",
                                        "no-cache, must-revalidate");
            }
        } else {
            resp = make_text_response("404 Not Found\n");
            http_status = MHD_HTTP_NOT_FOUND;
        }
    }

    if (!resp)
        return MHD_NO;

    MHD_add_response_header(resp, "X-Content-Type-Options", "nosniff");
    if (action_route(url)) {
        MHD_add_response_header(resp, "Cache-Control", "no-store");
    }

    add_cors_headers(resp, origin);
    enum MHD_Result ret = MHD_queue_response(conn, http_status, resp);
    MHD_destroy_response(resp);

    return ret;
}
