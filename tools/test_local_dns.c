// SPDX-License-Identifier: GPL-3.0-or-later
/* Host unit tests for src/local_dns.c. */

#include <arpa/inet.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "local_dns.h"

typedef struct {
    int current_profile;
    int current_profile_rc;
    int dns_flag[11];
    char pdns[11][16];
    char sdns[11][16];
    int legacy_net_ip_enabled;
    int legacy_dns_flag;
    char legacy_pdns[16];
    char legacy_sdns[16];
    int set_int_rc;
    int set_str_rc;
    int set_int_calls;
    int set_str_calls;
    long last_set_int_key;
    int last_set_int_val;

    int net_init_calls;
    uint32_t kernel_dns[2];
    int kernel_dns_count;
    int kernel_set_rc;
    int kernel_set_calls;
    int kernel_clear_calls;
} mock_state_t;

static mock_state_t g;

static void reset_mock(void) {
    memset(&g, 0, sizeof(g));
    g.current_profile = 1;
}

static int find_slot_for_key(long key, long base) {
    for (int s = 1; s <= 10; s++) {
        if (WKAL_REGMGR_ENT_NUM(s, 10U, 65536U, (unsigned long)base, 0U) == key) {
            return s;
        }
    }
    return -1;
}

static int mock_reg_get_int(long key, int *val) {
    if (key == WKAL_REGMGR_KEY_NET_COMMON_CURRENT_PROFILE) {
        if (g.current_profile_rc != 0) return g.current_profile_rc;
        *val = g.current_profile;
        return 0;
    }
    if (key == WKAL_REGMGR_KEY_NET_IP_DNS_FLAG) {
        if (!g.legacy_net_ip_enabled) return -1;
        *val = g.legacy_dns_flag;
        return 0;
    }
    int slot = find_slot_for_key(key, 339494920L);
    assert(slot >= 1 && slot <= 10);
    *val = g.dns_flag[slot];
    return 0;
}

static int mock_reg_set_int(long key, int val) {
    g.set_int_calls++;
    g.last_set_int_key = key;
    g.last_set_int_val = val;
    if (g.set_int_rc != 0) return g.set_int_rc;
    if (key == WKAL_REGMGR_KEY_NET_IP_DNS_FLAG) {
        assert(g.legacy_net_ip_enabled);
        g.legacy_dns_flag = val;
        return 0;
    }
    int slot = find_slot_for_key(key, 339494920L);
    assert(slot >= 1 && slot <= 10);
    g.dns_flag[slot] = val;
    return 0;
}

static int mock_reg_get_str(long key, char *val, int size) {
    assert(size == 16);
    if (key == WKAL_REGMGR_KEY_NET_IP_PRIMARY_DNS) {
        if (!g.legacy_net_ip_enabled) return -1;
        memcpy(val, g.legacy_pdns, 16);
        return 0;
    }
    if (key == WKAL_REGMGR_KEY_NET_IP_SECONDARY_DNS) {
        if (!g.legacy_net_ip_enabled) return -1;
        memcpy(val, g.legacy_sdns, 16);
        return 0;
    }
    int slot = find_slot_for_key(key, 339494921L);
    if (slot >= 1) {
        memcpy(val, g.pdns[slot], 16);
        return 0;
    }
    slot = find_slot_for_key(key, 339494922L);
    assert(slot >= 1 && slot <= 10);
    memcpy(val, g.sdns[slot], 16);
    return 0;
}

static int mock_reg_set_str(long key, const char *val, int size) {
    assert(size == 16);
    g.set_str_calls++;
    if (g.set_str_rc != 0) return g.set_str_rc;
    if (key == WKAL_REGMGR_KEY_NET_IP_PRIMARY_DNS) {
        assert(g.legacy_net_ip_enabled);
        memcpy(g.legacy_pdns, val, 16);
        return 0;
    }
    if (key == WKAL_REGMGR_KEY_NET_IP_SECONDARY_DNS) {
        assert(g.legacy_net_ip_enabled);
        memcpy(g.legacy_sdns, val, 16);
        return 0;
    }
    int slot = find_slot_for_key(key, 339494921L);
    if (slot >= 1) {
        memcpy(g.pdns[slot], val, 16);
        return 0;
    }
    slot = find_slot_for_key(key, 339494922L);
    assert(slot >= 1 && slot <= 10);
    memcpy(g.sdns[slot], val, 16);
    return 0;
}

static int mock_net_init(void) {
    g.net_init_calls++;
    return 0;
}

static int mock_net_get_dns_info(void *info, int flags) {
    assert(flags == 0);
    uint32_t *w = (uint32_t *)info;
    w[0] = g.kernel_dns[0];
    w[1] = g.kernel_dns[1];
    return g.kernel_dns_count;
}

static int mock_net_set_dns_info_to_kernel(const void *info, int flags) {
    assert(flags == 0);
    g.kernel_set_calls++;
    if (g.kernel_set_rc != 0) return g.kernel_set_rc;
    const uint32_t *w = (const uint32_t *)info;
    /* Verify the full 64-byte buffer is initialized (trailing words zeroed). */
    for (int i = 2; i < 16; i++) {
        assert(w[i] == 0u);
    }
    g.kernel_dns[0] = w[0];
    g.kernel_dns[1] = w[1];
    g.kernel_dns_count = w[0] == 0 ? 0 : (w[1] == 0 ? 1 : 2);
    return 0;
}

static int mock_net_clear_dns_cache(int flags) {
    assert(flags == 0);
    g.kernel_clear_calls++;
    return 0;
}

static const wkal_local_dns_ops_t mock_ops = {
    .reg_get_int = mock_reg_get_int,
    .reg_set_int = mock_reg_set_int,
    .reg_get_str = mock_reg_get_str,
    .reg_set_str = mock_reg_set_str,
    .net_init = mock_net_init,
    .net_get_dns_info = mock_net_get_dns_info,
    .net_set_dns_info_to_kernel = mock_net_set_dns_info_to_kernel,
    .net_clear_dns_cache = mock_net_clear_dns_cache,
};

int main(void) {
    const uint32_t loopback = htonl(0x7f000001u);
    const uint32_t ext_dns  = htonl(0x93e0da39u); /* 147.224.218.57 */
    const uint32_t google   = htonl(0x08080808u); /* 8.8.8.8 */

    /* 1. Key math matches PS5 regmgr.h for slots 1..10. */
    assert(WKAL_REGMGR_KEY_NET_DNS_FLAG(1) == 339494920L);
    assert(WKAL_REGMGR_KEY_NET_PRIMARY_DNS(1) == 339494921L);
    assert(WKAL_REGMGR_KEY_NET_SECONDARY_DNS(1) == 339494922L);
    assert(WKAL_REGMGR_KEY_NET_PRIMARY_DNS(2) == 339494921L + 65536L);
    assert(WKAL_REGMGR_KEY_NET_PRIMARY_DNS(10) == 339494921L + 9L * 65536L);

    /* 2. Already configured (slot 1: 127.0.0.1 / "", kernel: 127.0.0.1 / 0) -> no-op. */
    reset_mock();
    g.current_profile = 1;
    g.dns_flag[1] = 1;
    strcpy(g.pdns[1], "127.0.0.1");
    strcpy(g.sdns[1], "");
    g.kernel_dns[0] = loopback;
    g.kernel_dns[1] = 0;
    g.kernel_dns_count = 1;

    wkal_local_dns_result_t res;
    int rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_UNCHANGED);
    assert(res.slot == 1);
    assert(res.regmgr_status == WKAL_LOCAL_DNS_UNCHANGED);
    assert(res.kernel_status == WKAL_LOCAL_DNS_UNCHANGED);
    assert(g.set_int_calls == 0 && g.set_str_calls == 0);
    assert(g.kernel_set_calls == 0 && g.kernel_clear_calls == 0);

    /* 3. Public DNS (147.224.218.57, auto flag=0) on slot 3 -> updates both RegMgr & kernel. */
    reset_mock();
    g.current_profile = 3;
    g.dns_flag[3] = 0;
    strcpy(g.pdns[3], "147.224.218.57");
    strcpy(g.sdns[3], "8.8.8.8");
    g.kernel_dns[0] = ext_dns;
    g.kernel_dns[1] = google;
    g.kernel_dns_count = 2;

    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_APPLIED);
    assert(res.slot == 3);
    assert(res.regmgr_status == WKAL_LOCAL_DNS_APPLIED);
    assert(res.kernel_status == WKAL_LOCAL_DNS_APPLIED);
    assert(g.dns_flag[3] == 1);
    assert(strcmp(g.pdns[3], "127.0.0.1") == 0);
    assert(strcmp(g.sdns[3], "") == 0);
    assert(g.set_int_calls == 1 && g.set_str_calls == 2);
    assert(g.kernel_set_calls == 1 && g.kernel_clear_calls == 1);
    assert(g.kernel_dns[0] == loopback && g.kernel_dns[1] == 0);

    /* 4. Primary already 127.0.0.1, but secondary leaks 8.8.8.8 -> only clears secondary + updates kernel. */
    reset_mock();
    g.current_profile = 2;
    g.dns_flag[2] = 1;
    strcpy(g.pdns[2], "127.0.0.1");
    strcpy(g.sdns[2], "8.8.8.8");
    g.kernel_dns[0] = loopback;
    g.kernel_dns[1] = google;
    g.kernel_dns_count = 2;

    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_APPLIED);
    assert(g.set_int_calls == 0 && g.set_str_calls == 1);
    assert(strcmp(g.sdns[2], "") == 0);
    assert(g.kernel_set_calls == 1 && g.kernel_clear_calls == 1);
    assert(g.kernel_dns[0] == loopback && g.kernel_dns[1] == 0);

    /* 5. Secondary "0.0.0.0" or "127.0.0.1" is treated as safe -> no-op. */
    reset_mock();
    g.current_profile = 1;
    g.dns_flag[1] = 1;
    strcpy(g.pdns[1], "127.0.0.1");
    strcpy(g.sdns[1], "0.0.0.0");
    g.kernel_dns[0] = loopback;
    g.kernel_dns[1] = loopback;
    g.kernel_dns_count = 2;

    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_UNCHANGED);
    assert(g.set_int_calls == 0 && g.set_str_calls == 0 && g.kernel_set_calls == 0);

    /* 6. Invalid current_profile slot -> RegMgr fails, kernel update still succeeds (PARTIAL). */
    reset_mock();
    g.current_profile = 99;
    g.kernel_dns[0] = ext_dns;
    g.kernel_dns_count = 1;

    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_PARTIAL);
    assert(res.regmgr_status == WKAL_LOCAL_DNS_ERR);
    assert(res.kernel_status == WKAL_LOCAL_DNS_APPLIED);
    assert(g.kernel_dns[0] == loopback && g.kernel_dns[1] == 0);

    /* 7. Kernel update fails -> RegMgr still succeeds (PARTIAL). */
    reset_mock();
    g.current_profile = 1;
    g.dns_flag[1] = 0;
    g.kernel_dns[0] = ext_dns;
    g.kernel_dns_count = 1;
    g.kernel_set_rc = -5;

    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_PARTIAL);
    assert(res.regmgr_status == WKAL_LOCAL_DNS_APPLIED);
    assert(res.kernel_status == WKAL_LOCAL_DNS_ERR);
    assert(res.kernel_err == -5);
    assert(g.kernel_clear_calls == 0);

    /* 8. Both fail -> ERR; NULL out pointer is safe. */
    reset_mock();
    g.current_profile_rc = -2;
    g.kernel_dns[0] = ext_dns;
    g.kernel_dns_count = 1;
    g.kernel_set_rc = -3;

    rc = wkal_local_dns_apply_with_ops(&mock_ops, NULL);
    assert(rc == WKAL_LOCAL_DNS_ERR);

    /* 9. Default host wkal_local_dns_apply(NULL) fails safely, and NULL ops
     *    populates non-zero regmgr_err/kernel_err so logs are unambiguous. */
    assert(wkal_local_dns_apply(NULL) == WKAL_LOCAL_DNS_ERR);
    memset(&res, 0, sizeof(res));
    assert(wkal_local_dns_apply_with_ops(NULL, &res) == WKAL_LOCAL_DNS_ERR);
    assert(res.regmgr_err == -1 && res.kernel_err == -1);

    /* 10. Partial dlsym resolution (e.g. sceNetSetDnsInfoToKernel missing on old FW)
     *     still updates RegMgr cleanly and reports PARTIAL with kernel_err=-1. */
    reset_mock();
    g.current_profile = 1;
    g.dns_flag[1] = 0;
    wkal_local_dns_ops_t reg_only_ops = mock_ops;
    reg_only_ops.net_set_dns_info_to_kernel = NULL;
    rc = wkal_local_dns_apply_with_ops(&reg_only_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_PARTIAL);
    assert(res.regmgr_status == WKAL_LOCAL_DNS_APPLIED);
    assert(res.kernel_status == WKAL_LOCAL_DNS_ERR);
    assert(res.kernel_err == -1);

    /* 11. Fallback to legacy NET_IP_* keys when NET_COMMON_current_profile is
     *     missing or 0. */
    reset_mock();
    g.current_profile_rc = -2;
    g.legacy_net_ip_enabled = 1;
    g.legacy_dns_flag = 0;
    strcpy(g.legacy_pdns, "147.224.218.57");
    strcpy(g.legacy_sdns, "8.8.8.8");
    g.kernel_dns[0] = ext_dns;
    g.kernel_dns_count = 1;

    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_APPLIED);
    assert(res.slot == 0);
    assert(res.regmgr_status == WKAL_LOCAL_DNS_APPLIED);
    assert(res.kernel_status == WKAL_LOCAL_DNS_APPLIED);
    assert(g.legacy_dns_flag == 1);
    assert(strcmp(g.legacy_pdns, "127.0.0.1") == 0);
    assert(strcmp(g.legacy_sdns, "") == 0);

    /* Re-applying on legacy NET_IP_* is an idempotent no-op. */
    g.set_int_calls = 0;
    g.set_str_calls = 0;
    g.kernel_set_calls = 0;
    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_UNCHANGED);
    assert(g.set_int_calls == 0 && g.set_str_calls == 0 && g.kernel_set_calls == 0);

    /* 12. If primary_dns string write fails, manual dns_flag=1 must NOT be enabled. */
    reset_mock();
    g.current_profile = 1;
    g.dns_flag[1] = 0;
    strcpy(g.pdns[1], "");
    g.set_str_rc = -9;
    g.kernel_dns[0] = loopback;
    g.kernel_dns_count = 1;
    rc = wkal_local_dns_apply_with_ops(&mock_ops, &res);
    assert(rc == WKAL_LOCAL_DNS_PARTIAL);
    assert(res.regmgr_status == WKAL_LOCAL_DNS_ERR);
    assert(g.dns_flag[1] == 0);
    assert(g.set_int_calls == 0);

    puts("local_dns host unit tests passed.");
    return 0;
}
