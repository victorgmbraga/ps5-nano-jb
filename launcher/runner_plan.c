// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Sequential single- and multi-payload runner orchestration with on-demand
 * raw-DEFLATE decompression (puff.c).
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "inflate.h"
#include "runner_plan.h"

#define WKAL_RETRY_SETTLE_MS 2000u
#define WKAL_DEFAULT_VERIFY_MS 1500u

static __attribute__((format(printf, 2, 3))) void
runner_logf(const wkal_runner_ops_t *ops, const char *fmt, ...) {
  char buf[256];
  va_list ap;

  if (!ops || !ops->log_msg) {
    return;
  }

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  ops->log_msg(buf);
}

int wkal_runner_all_running(const wkal_payload_asset_t *payloads,
                            size_t count,
                            const wkal_runner_ops_t *ops) {
  if (!payloads || count == 0 || !ops || !ops->find_pid) {
    return 0;
  }

  for (size_t i = 0; i < count; i++) {
    const wkal_payload_asset_t *p = &payloads[i];
    if (!p->deduplicate || !p->process_name || !p->process_name[0]) {
      return 0;
    }
    if (ops->find_pid(p->process_name) <= 0) {
      return 0;
    }
  }
  return 1;
}

static int prepare_payload_buffer(const wkal_payload_asset_t *p,
                                  const wkal_runner_ops_t *ops,
                                  const uint8_t **out_elf,
                                  size_t *out_size,
                                  uint8_t **out_owned) {
  *out_elf = NULL;
  *out_size = 0;
  *out_owned = NULL;

  const char *label = p->name ? p->name : (p->process_name ? p->process_name : "payload");

  if (!p->data || p->stored_size == 0 || p->orig_size == 0) {
    runner_logf(ops, "runner: %s payload asset is empty", label);
    return 0;
  }

  if (!p->compressed) {
    if (p->stored_size < p->orig_size) {
      runner_logf(ops, "runner: %s uncompressed size mismatch (stored=%zu, orig=%zu)",
                  label, p->stored_size, p->orig_size);
      return 0;
    }
    *out_elf = p->data;
    *out_size = p->orig_size;
    return 1;
  }

  uint8_t *buf = (uint8_t *)malloc(p->orig_size);
  if (!buf) {
    runner_logf(ops, "runner: out of memory inflating %s (%zu bytes)",
                label, p->orig_size);
    return 0;
  }

  unsigned long destlen = (unsigned long)p->orig_size;
  unsigned long sourcelen = (unsigned long)p->stored_size;
  int err = puff(buf, &destlen, p->data, &sourcelen);
  if (err != 0 || destlen != (unsigned long)p->orig_size ||
      sourcelen != (unsigned long)p->stored_size) {
    runner_logf(ops, "runner: inflate failed for %s (err=%d, got=%lu, exp=%zu)",
                label, err, destlen, p->orig_size);
    free(buf);
    return 0;
  }

  *out_elf = buf;
  *out_size = p->orig_size;
  *out_owned = buf;
  return 1;
}

int wkal_runner_execute_ex(const wkal_payload_asset_t *payloads,
                           size_t count,
                           const wkal_runner_ops_t *ops,
                           const char **out_failed_name) {
  if (out_failed_name) {
    *out_failed_name = NULL;
  }
  if (!payloads || count == 0 || !ops || !ops->spawn || !ops->sanity_check) {
    return 0;
  }

  int all_required_ok = 1;

  for (size_t i = 0; i < count; i++) {
    const wkal_payload_asset_t *p = &payloads[i];
    const char *label = p->name ? p->name : (p->process_name ? p->process_name : "payload");

    if (p->deduplicate && ops->find_pid && p->process_name &&
        ops->find_pid(p->process_name) > 0) {
      runner_logf(ops, "%s is already running", label);
      continue;
    }

    const uint8_t *elf = NULL;
    size_t elf_size = 0;
    uint8_t *owned_buf = NULL;
    int step_ok = 1;

    if (!p->process_name || !p->process_name[0]) {
      runner_logf(ops, "runner: %s missing process_name", label);
      step_ok = 0;
    } else if (!prepare_payload_buffer(p, ops, &elf, &elf_size, &owned_buf)) {
      step_ok = 0;
    } else if (ops->sanity_check(elf, elf_size) != 0) {
      runner_logf(ops, "%s is corrupted",
                  p->process_name ? p->process_name : label);
      step_ok = 0;
    } else {
      runner_logf(ops, "Launching %s...", label);
      pid_t child = ops->spawn(p->process_name, elf, elf_size);
      if (child <= 0) {
        runner_logf(ops, "runner: failed to spawn %s", label);
        step_ok = 0;
      } else if ((p->retry_on_early_exit || p->verify_ms > 0) &&
                 ops->is_alive && ops->sleep_ms) {
        unsigned int verify_ms =
            p->verify_ms > 0 ? p->verify_ms : WKAL_DEFAULT_VERIFY_MS;
        ops->sleep_ms(verify_ms);
        if (!ops->is_alive(child, p->process_name)) {
          if (!p->retry_on_early_exit) {
            runner_logf(ops, "%s exited early during verification", label);
            step_ok = 0;
          } else {
            runner_logf(ops, "%s exited early; retrying once after settle...", label);
            ops->sleep_ms(WKAL_RETRY_SETTLE_MS);
            child = ops->spawn(p->process_name, elf, elf_size);
            if (child <= 0) {
              runner_logf(ops, "runner: retry spawn failed for %s", label);
              step_ok = 0;
            } else {
              ops->sleep_ms(verify_ms);
              if (!ops->is_alive(child, p->process_name)) {
                runner_logf(ops, "%s exited early again after retry", label);
                step_ok = 0;
              }
            }
          }
        }
      }
    }

    if (owned_buf) {
      free(owned_buf);
      owned_buf = NULL;
    }

    if (!step_ok) {
      if (p->required) {
        if (out_failed_name) {
          *out_failed_name = label;
        }
        all_required_ok = 0;
        break;
      }
      runner_logf(ops, "runner: optional payload %s failed; continuing", label);
      continue;
    }

    if (i + 1 < count && p->delay_after_ms > 0 && ops->sleep_ms) {
      ops->sleep_ms(p->delay_after_ms);
    }
  }

  return all_required_ok;
}

int wkal_runner_execute(const wkal_payload_asset_t *payloads,
                        size_t count,
                        const wkal_runner_ops_t *ops) {
  return wkal_runner_execute_ex(payloads, count, ops, NULL);
}
