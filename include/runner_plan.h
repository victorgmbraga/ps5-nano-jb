#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct {
  const char *name;
  const char *process_name;
  const uint8_t *data;
  size_t stored_size;
  size_t orig_size;
  int compressed;
  int deduplicate;
  int retry_on_early_exit;
  unsigned int verify_ms;
  unsigned int delay_after_ms;
  int required;
} wkal_payload_asset_t;

typedef struct {
  pid_t (*find_pid)(const char *process_name);
  int (*sanity_check)(const uint8_t *elf, size_t elf_size);
  pid_t (*spawn)(const char *process_name, const uint8_t *elf, size_t elf_size);
  int (*is_alive)(pid_t pid, const char *process_name);
  void (*sleep_ms)(unsigned int ms);
  void (*log_msg)(const char *msg);
} wkal_runner_ops_t;

/* Returns 1 if every payload in the plan has deduplicate enabled and is
 * already running; returns 0 otherwise. */
int wkal_runner_all_running(const wkal_payload_asset_t *payloads,
                            size_t count,
                            const wkal_runner_ops_t *ops);

/* Execute one or more embedded payloads sequentially.
 * Compressed payloads are inflated one at a time via puff() and freed before
 * moving to the next entry. Returns 1 if every required payload succeeded (or
 * was already running), 0 if any required payload failed. */
int wkal_runner_execute(const wkal_payload_asset_t *payloads,
                        size_t count,
                        const wkal_runner_ops_t *ops);

/* Variant of wkal_runner_execute() that also reports the label of the first
 * failing required payload via out_failed_name (if non-NULL). */
int wkal_runner_execute_ex(const wkal_payload_asset_t *payloads,
                           size_t count,
                           const wkal_runner_ops_t *ops,
                           const char **out_failed_name);
