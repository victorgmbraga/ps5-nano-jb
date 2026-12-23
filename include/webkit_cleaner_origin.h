#pragma once

/*
 * Surgically remove HTML5 AppCache rows belonging ONLY to the given loopback
 * port (http_127.0.0.1_<port> / http_localhost_<port>) from
 * <shell_path>/appcache/ApplicationCache.db without affecting other origins,
 * cookies, or browsing data.
 *
 * Returns 0 on success (including when no AppCache DB exists yet), -1 on error.
 */
int installer_clear_origin_appcache(const char *shell_path, int port);
