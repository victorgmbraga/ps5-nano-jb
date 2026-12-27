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

static void apply_regmgr_key_triple(const wkal_local_dns_ops_t *ops,
                                    long key_flag, long key_pdns, long key_sdns,
                                    int *out_status, int *out_err) {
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
        *out_status = WKAL_LOCAL_DNS_UNCHANGED;
        return;
    }

    /* Write primary/secondary DNS addresses BEFORE enabling manual dns_flag=1
     * so a partial RegMgr failure never leaves manual mode active with empty
     * or stale DNS servers. */
    int write_err = 0;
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
    if (need_flag && write_err == 0) {
        int rc = ops->reg_set_int(key_flag, LOCAL_DNS_MANUAL_FLAG);
        if (rc != 0 && write_err == 0) write_err = rc;
    }

    if (write_err == 0) {
        *out_status = WKAL_LOCAL_DNS_APPLIED;
    } else {
        *out_status = WKAL_LOCAL_DNS_ERR;
        *out_err = write_err;
    }
}

int wkal_local_dns_apply_with_ops(const wkal_local_dns_ops_t *ops,
                                  wkal_local_dns_result_t *out) {
    wkal_local_dns_result_t res;
    memset(&res, 0, sizeof(res));
    res.regmgr_status = WKAL_LOCAL_DNS_ERR;
    res.kernel_status = WKAL_LOCAL_DNS_ERR;

    if (!ops) {
        res.regmgr_err = -1;
        res.kernel_err = -1;
        if (out) *out = res;
        return WKAL_LOCAL_DNS_ERR;
    }

    /* 1. Persistent update in SceRegMgr (active NET_01_10 profile, with
     *    fallback to legacy single-profile NET_IP_* keys if current_profile
     *    is absent or 0). */
    if (ops->reg_get_int && ops->reg_set_int &&
        ops->reg_get_str && ops->reg_set_str) {
        int slot = 0;
        int rc_slot = ops->reg_get_int(WKAL_REGMGR_KEY_NET_COMMON_CURRENT_PROFILE, &slot);
        if (rc_slot == 0 &&
            slot >= WKAL_REGMGR_NET_PROFILE_MIN &&
            slot <= WKAL_REGMGR_NET_PROFILE_MAX) {
            res.slot = slot;
            apply_regmgr_key_triple(ops,
                                    WKAL_REGMGR_KEY_NET_DNS_FLAG(slot),
                                    WKAL_REGMGR_KEY_NET_PRIMARY_DNS(slot),
                                    WKAL_REGMGR_KEY_NET_SECONDARY_DNS(slot),
                                    &res.regmgr_status, &res.regmgr_err);
        } else if (rc_slot != 0 || slot == 0) {
            int probe_flag = -1;
            char probe_pdns[WKAL_REGMGR_NET_DNS_STR_SIZE];
            memset(probe_pdns, 0, sizeof(probe_pdns));
            if (ops->reg_get_int(WKAL_REGMGR_KEY_NET_IP_DNS_FLAG, &probe_flag) == 0 ||
                ops->reg_get_str(WKAL_REGMGR_KEY_NET_IP_PRIMARY_DNS, probe_pdns,
                                 (int)sizeof(probe_pdns)) == 0) {
                res.slot = 0;
                apply_regmgr_key_triple(ops,
                                        WKAL_REGMGR_KEY_NET_IP_DNS_FLAG,
                                        WKAL_REGMGR_KEY_NET_IP_PRIMARY_DNS,
                                        WKAL_REGMGR_KEY_NET_IP_SECONDARY_DNS,
                                        &res.regmgr_status, &res.regmgr_err);
            } else {
                res.regmgr_err = (rc_slot != 0) ? rc_slot : -1;
            }
        } else {
            res.regmgr_err = -1;
        }
    } else {
        res.regmgr_err = -1;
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
            /* Zero-fill 64 bytes (matching cur[16]) so firmware revisions whose
             * SceNetDnsInfo layout exceeds two IPv4 words never read past stack. */
            uint32_t next[16];
            memset(next, 0, sizeof(next));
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
    } else {
        res.kernel_err = -1;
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
#include <dlfcn.h>
#include <pthread.h>

/* Resolve SceRegMgr and SceNet dynamically via dlopen/dlsym instead of DT_NEEDED
 * linker imports, so installer.elf still loads cleanly on any firmware where an
 * internal symbol (e.g. sceNetSetDnsInfoToKernel) is absent or renamed. */
static pthread_once_t local_dns_ops_once = PTHREAD_ONCE_INIT;
static wkal_local_dns_ops_t local_dns_ops_cached;

static void local_dns_init_ops_once(void) {
    memset(&local_dns_ops_cached, 0, sizeof(local_dns_ops_cached));

    void *h_reg = dlopen("libSceRegMgr.sprx", RTLD_LAZY);
    if (!h_reg) {
        h_reg = dlopen("/system/common/lib/libSceRegMgr.sprx", RTLD_LAZY);
    }
    if (h_reg) {
        local_dns_ops_cached.reg_get_int = (int (*)(long, int *))dlsym(h_reg, "sceRegMgrGetInt");
        local_dns_ops_cached.reg_set_int = (int (*)(long, int))dlsym(h_reg, "sceRegMgrSetInt");
        local_dns_ops_cached.reg_get_str = (int (*)(long, char *, int))dlsym(h_reg, "sceRegMgrGetStr");
        local_dns_ops_cached.reg_set_str = (int (*)(long, const char *, int))dlsym(h_reg, "sceRegMgrSetStr");
    }

    void *h_net = dlopen("libSceNet.sprx", RTLD_LAZY);
    if (!h_net) {
        h_net = dlopen("/system/common/lib/libSceNet.sprx", RTLD_LAZY);
    }
    if (h_net) {
        local_dns_ops_cached.net_init = (int (*)(void))dlsym(h_net, "sceNetInit");
        local_dns_ops_cached.net_get_dns_info = (int (*)(void *, int))dlsym(h_net, "sceNetGetDnsInfo");
        local_dns_ops_cached.net_set_dns_info_to_kernel =
            (int (*)(const void *, int))dlsym(h_net, "sceNetSetDnsInfoToKernel");
        local_dns_ops_cached.net_clear_dns_cache = (int (*)(int))dlsym(h_net, "sceNetClearDnsCache");
    }
}

static void local_dns_resolve_ops(wkal_local_dns_ops_t *ops) {
    (void)pthread_once(&local_dns_ops_once, local_dns_init_ops_once);
    *ops = local_dns_ops_cached;
}

int wkal_local_dns_apply(wkal_local_dns_result_t *out) {
    wkal_local_dns_ops_t ps5_ops;
    local_dns_resolve_ops(&ps5_ops);
    return wkal_local_dns_apply_with_ops(&ps5_ops, out);
}
#else
int wkal_local_dns_apply(wkal_local_dns_result_t *out) {
    return wkal_local_dns_apply_with_ops(NULL, out);
}
#endif
