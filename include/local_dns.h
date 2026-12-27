/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>

/* PS5 SceRegMgr NET_COMMON / NET_01_10 keys (verified on retail PS5 hardware
 * and ps5-payload-dev/regdump). */
#define WKAL_REGMGR_KEY_NET_COMMON_CURRENT_PROFILE 337185536L
#define WKAL_REGMGR_NET_PROFILE_MIN                1
#define WKAL_REGMGR_NET_PROFILE_MAX                10
#define WKAL_REGMGR_NET_PROFILE_STEP               65536U
#define WKAL_REGMGR_NET_DNS_STR_SIZE               16

#define WKAL_REGMGR_ENT_NUM(a, b, c, d, e) \
    (((a) < 1 || (unsigned long)(a) > (unsigned long)(b)) ? (long)(e) : (long)((unsigned long)((a) - 1) * (c) + (d)))

#define WKAL_REGMGR_KEY_NET_DNS_FLAG(slot) \
    WKAL_REGMGR_ENT_NUM((slot), 10U, 65536U, 339494920U, 340150280U)
#define WKAL_REGMGR_KEY_NET_PRIMARY_DNS(slot) \
    WKAL_REGMGR_ENT_NUM((slot), 10U, 65536U, 339494921U, 340150281U)
#define WKAL_REGMGR_KEY_NET_SECONDARY_DNS(slot) \
    WKAL_REGMGR_ENT_NUM((slot), 10U, 65536U, 339494922U, 340150282U)

/* Legacy single-profile NET_IP_* keys (from ps5-payload-dev/regdump), used as a
 * fallback only if NET_COMMON_current_profile is unavailable or 0. */
#define WKAL_REGMGR_KEY_NET_IP_DNS_FLAG      336856064L
#define WKAL_REGMGR_KEY_NET_IP_PRIMARY_DNS   336856320L
#define WKAL_REGMGR_KEY_NET_IP_SECONDARY_DNS 336856576L

#define WKAL_LOCAL_DNS_ERR       (-1)
#define WKAL_LOCAL_DNS_UNCHANGED 0
#define WKAL_LOCAL_DNS_APPLIED   1
#define WKAL_LOCAL_DNS_PARTIAL   2

typedef struct {
    int slot;
    int regmgr_status;
    int regmgr_err;
    int kernel_status;
    int kernel_err;
} wkal_local_dns_result_t;

typedef struct {
    int (*reg_get_int)(long key, int *val);
    int (*reg_set_int)(long key, int val);
    int (*reg_get_str)(long key, char *val, int size);
    int (*reg_set_str)(long key, const char *val, int size);
    int (*net_init)(void);
    int (*net_get_dns_info)(void *info, int flags);
    int (*net_set_dns_info_to_kernel)(const void *info, int flags);
    int (*net_clear_dns_cache)(int flags);
} wkal_local_dns_ops_t;

int wkal_local_dns_apply_with_ops(const wkal_local_dns_ops_t *ops,
                                  wkal_local_dns_result_t *out);
int wkal_local_dns_apply(wkal_local_dns_result_t *out);
