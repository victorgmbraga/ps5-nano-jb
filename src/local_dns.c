// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Configure PS5 DNS to 127.0.0.1 for local nanoDNS filtering:
 *   1. Persistent: updates active NET_01_10 profile in SceRegMgr only when
 *      dns_flag/primary_dns/secondary_dns differ (avoiding redundant NVS writes).
 *   2. Immediate (no reboot / no Wi-Fi reconnect): pushes (127.0.0.1, 0.0.0.0)
 *      to the kernel resolver via sceNetSetDnsInfoToKernel + sceNetClearDnsCache.
 */

#include <arpa/inet.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "local_dns.h"

#define LOCAL_DNS_PRIMARY_STR "127.0.0.1"
#define LOCAL_DNS_MANUAL_FLAG 1

static int secondary_dns_is_safe(const char *s) {
    return s[0] == '\0' ||
           strcmp(s, "0.0.0.0") == 0 ||
           strcmp(s, LOCAL_DNS_PRIMARY_STR) == 0;
}

static uint32_t loopback_ipv4_nbo(void) {
    return htonl(0x7f000001u);
}

int wkal_local_dns_apply_with_ops(const wkal_local_dns_ops_t *ops,
                                  wkal_local_dns_result_t *out) {
    wkal_local_dns_result_t res;
    memset(&res, 0, sizeof(res));
    res.regmgr_status = WKAL_LOCAL_DNS_ERR;
    res.kernel_status = WKAL_LOCAL_DNS_ERR;

    if (!ops) {
        if (out) *out = res;
        return WKAL_LOCAL_DNS_ERR;
    }

    /* 1. Persistent update in SceRegMgr (active NET_01_10 profile). */
    if (ops->reg_get_int && ops->reg_set_int &&
        ops->reg_get_str && ops->reg_set_str) {
        int slot = 0;
        int rc_slot = ops->reg_get_int(WKAL_REGMGR_KEY_NET_COMMON_CURRENT_PROFILE, &slot);
        if (rc_slot != 0) {
            res.regmgr_err = rc_slot;
        } else if (slot < WKAL_REGMGR_NET_PROFILE_MIN ||
                   slot > WKAL_REGMGR_NET_PROFILE_MAX) {
            res.regmgr_err = -1;
        } else {
            res.slot = slot;
            long key_flag = WKAL_REGMGR_KEY_NET_DNS_FLAG(slot);
            long key_pdns = WKAL_REGMGR_KEY_NET_PRIMARY_DNS(slot);
            long key_sdns = WKAL_REGMGR_KEY_NET_SECONDARY_DNS(slot);

            int cur_flag = -1;
            char cur_pdns[WKAL_REGMGR_NET_DNS_STR_SIZE];
            char cur_sdns[WKAL_REGMGR_NET_DNS_STR_SIZE];
            memset(cur_pdns, 0, sizeof(cur_pdns));
            memset(cur_sdns, 0, sizeof(cur_sdns));

            int rc_df = ops->reg_get_int(key_flag, &cur_flag);
            int rc_p  = ops->reg_get_str(key_pdns, cur_pdns, (int)sizeof(cur_pdns));
            int rc_s  = ops->reg_get_str(key_sdns, cur_sdns, (int)sizeof(cur_sdns));
            cur_pdns[sizeof(cur_pdns) - 1] = '\0';
            cur_sdns[sizeof(cur_sdns) - 1] = '\0';

            int need_flag = (rc_df != 0 || cur_flag != LOCAL_DNS_MANUAL_FLAG);
            int need_pdns = (rc_p != 0 || strcmp(cur_pdns, LOCAL_DNS_PRIMARY_STR) != 0);
            int need_sdns = (rc_s != 0 || !secondary_dns_is_safe(cur_sdns));

            if (!need_flag && !need_pdns && !need_sdns) {
                res.regmgr_status = WKAL_LOCAL_DNS_UNCHANGED;
            } else {
                int write_err = 0;
                if (need_flag) {
                    int rc = ops->reg_set_int(key_flag, LOCAL_DNS_MANUAL_FLAG);
                    if (rc != 0 && write_err == 0) write_err = rc;
                }
                if (need_pdns) {
                    char pdns_buf[WKAL_REGMGR_NET_DNS_STR_SIZE];
                    memset(pdns_buf, 0, sizeof(pdns_buf));
                    memcpy(pdns_buf, LOCAL_DNS_PRIMARY_STR, sizeof(LOCAL_DNS_PRIMARY_STR));
                    int rc = ops->reg_set_str(key_pdns, pdns_buf, (int)sizeof(pdns_buf));
                    if (rc != 0 && write_err == 0) write_err = rc;
                }
                if (need_sdns) {
                    char sdns_buf[WKAL_REGMGR_NET_DNS_STR_SIZE];
                    memset(sdns_buf, 0, sizeof(sdns_buf));
                    int rc = ops->reg_set_str(key_sdns, sdns_buf, (int)sizeof(sdns_buf));
                    if (rc != 0 && write_err == 0) write_err = rc;
                }

                if (write_err == 0) {
                    res.regmgr_status = WKAL_LOCAL_DNS_APPLIED;
                } else {
                    res.regmgr_status = WKAL_LOCAL_DNS_ERR;
                    res.regmgr_err = write_err;
                }
            }
        }
    }

    /* 2. Immediate system-wide kernel DNS update (no reboot or reconnect). */
    if (ops->net_set_dns_info_to_kernel) {
        if (ops->net_init) {
            (void)ops->net_init();
        }

        uint32_t loopback = loopback_ipv4_nbo();
        int already_ok = 0;
        if (ops->net_get_dns_info) {
            uint32_t cur[16];
            memset(cur, 0, sizeof(cur));
            int rc_get = ops->net_get_dns_info(cur, 0);
            if (rc_get >= 1 && cur[0] == loopback &&
                (rc_get == 1 || cur[1] == 0u || cur[1] == loopback)) {
                already_ok = 1;
            }
        }

        if (already_ok) {
            res.kernel_status = WKAL_LOCAL_DNS_UNCHANGED;
        } else {
            uint32_t next[2];
            next[0] = loopback;
            next[1] = 0u;
            int rc_set = ops->net_set_dns_info_to_kernel(next, 0);
            if (rc_set == 0) {
                if (ops->net_clear_dns_cache) {
                    (void)ops->net_clear_dns_cache(0);
                }
                res.kernel_status = WKAL_LOCAL_DNS_APPLIED;
            } else {
                res.kernel_status = WKAL_LOCAL_DNS_ERR;
                res.kernel_err = rc_set;
            }
        }
    }

    if (out) *out = res;

    int reg_ok  = (res.regmgr_status != WKAL_LOCAL_DNS_ERR);
    int kern_ok = (res.kernel_status != WKAL_LOCAL_DNS_ERR);
    if (!reg_ok && !kern_ok) {
        return WKAL_LOCAL_DNS_ERR;
    }
    if (!reg_ok || !kern_ok) {
        return WKAL_LOCAL_DNS_PARTIAL;
    }
    if (res.regmgr_status == WKAL_LOCAL_DNS_APPLIED ||
        res.kernel_status == WKAL_LOCAL_DNS_APPLIED) {
        return WKAL_LOCAL_DNS_APPLIED;
    }
    return WKAL_LOCAL_DNS_UNCHANGED;
}

#if defined(__PROSPERO__) && !defined(WKAL_LOCAL_DNS_HOST_TEST)
extern int sceRegMgrGetInt(long key, int *val);
extern int sceRegMgrSetInt(long key, int val);
extern int sceRegMgrGetStr(long key, char *val, int size);
extern int sceRegMgrSetStr(long key, const char *val, int size);
extern int sceNetInit(void);
extern int sceNetGetDnsInfo(void *info, int flags);
extern int sceNetSetDnsInfoToKernel(const void *info, int flags);
extern int sceNetClearDnsCache(int flags);

int wkal_local_dns_apply(wkal_local_dns_result_t *out) {
    static const wkal_local_dns_ops_t ps5_ops = {
        .reg_get_int = sceRegMgrGetInt,
        .reg_set_int = sceRegMgrSetInt,
        .reg_get_str = sceRegMgrGetStr,
        .reg_set_str = sceRegMgrSetStr,
        .net_init = sceNetInit,
        .net_get_dns_info = sceNetGetDnsInfo,
        .net_set_dns_info_to_kernel = sceNetSetDnsInfoToKernel,
        .net_clear_dns_cache = sceNetClearDnsCache,
    };
    return wkal_local_dns_apply_with_ops(&ps5_ops, out);
}
#else
int wkal_local_dns_apply(wkal_local_dns_result_t *out) {
    return wkal_local_dns_apply_with_ops(NULL, out);
}
#endif
