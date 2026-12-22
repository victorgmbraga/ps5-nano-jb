#pragma once

/* Request policy for the loopback installer server.
 *
 * Kept free of libmicrohttpd so the allow-list and action checks can be
 * unit-tested on a normal Linux host.
 */
int wkal_origin_allowed(const char *origin);
int wkal_action_allowed(const char *method, const char *origin,
                        const char *request_header);
