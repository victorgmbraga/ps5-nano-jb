/* Host unit tests for launcher/runner_plan.c + puff.c decompression. */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "runner_plan.h"
#include "combo_test_fixtures.h"

#define MAX_EVENTS 32

typedef struct {
  char spawned[MAX_EVENTS][32];
  size_t spawned_sizes[MAX_EVENTS];
  uint8_t spawned_tags[MAX_EVENTS];
  size_t spawn_count;

  unsigned int sleeps[MAX_EVENTS];
  size_t sleep_count;

  const char *running[8];
  size_t running_count;

  /* Controls for is_alive() and spawn() failure injection */
  int fail_spawn_on_call;        /* 1-based call index to return -1, or 0 */
  int alive_results[MAX_EVENTS]; /* 1-based sequence for is_alive() */
  size_t alive_calls;
  size_t alive_limit;

  int next_pid;
} mock_state_t;

static mock_state_t g_state;

static void reset_state(void) {
  memset(&g_state, 0, sizeof(g_state));
  g_state.next_pid = 100;
}

static pid_t mock_find_pid(const char *process_name) {
  for (size_t i = 0; i < g_state.running_count; i++) {
    if (strcmp(g_state.running[i], process_name) == 0) {
      return (pid_t)(50 + i);
    }
  }
  return -1;
}

static int mock_sanity_check(const uint8_t *elf, size_t elf_size) {
  if (!elf || elf_size < 16) {
    return -1;
  }
  if (elf[0] != 0x7f || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') {
    return -1;
  }
  return 0;
}

static pid_t mock_spawn(const char *process_name, const uint8_t *elf, size_t elf_size) {
  size_t idx = g_state.spawn_count;
  assert(idx < MAX_EVENTS);
  strncpy(g_state.spawned[idx], process_name, sizeof(g_state.spawned[idx]) - 1);
  g_state.spawned_sizes[idx] = elf_size;
  g_state.spawned_tags[idx] = elf[elf_size - 1];
  g_state.spawn_count++;

  if (g_state.fail_spawn_on_call > 0 &&
      (int)g_state.spawn_count == g_state.fail_spawn_on_call) {
    return -1;
  }
  return (pid_t)(g_state.next_pid++);
}

static int mock_is_alive(pid_t pid, const char *process_name) {
  (void)pid;
  (void)process_name;
  size_t idx = g_state.alive_calls++;
  if (idx < g_state.alive_limit) {
    return g_state.alive_results[idx];
  }
  return 1;
}

static void mock_sleep_ms(unsigned int ms) {
  assert(g_state.sleep_count < MAX_EVENTS);
  g_state.sleeps[g_state.sleep_count++] = ms;
}

static void mock_log_msg(const char *msg) {
  (void)msg;
}

static const wkal_runner_ops_t mock_ops = {
    .find_pid = mock_find_pid,
    .sanity_check = mock_sanity_check,
    .spawn = mock_spawn,
    .is_alive = mock_is_alive,
    .sleep_ms = mock_sleep_ms,
    .log_msg = mock_log_msg,
};

static void test_three_payload_compressed_combo(void) {
  reset_state();

  const wkal_payload_asset_t plan[3] = {
      {
          .name = "kstuff-ng",
          .process_name = "kstuff.elf",
          .data = fixture_kstuff_deflate,
          .stored_size = sizeof(fixture_kstuff_deflate),
          .orig_size = FIXTURE_KSTUFF_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .retry_on_early_exit = 1,
          .verify_ms = 1500,
          .delay_after_ms = 1500,
          .required = 1,
      },
      {
          .name = "ShadowMountPlus",
          .process_name = "shadowmountplus.elf",
          .data = fixture_sm_deflate,
          .stored_size = sizeof(fixture_sm_deflate),
          .orig_size = FIXTURE_SM_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .retry_on_early_exit = 0,
          .verify_ms = 0,
          .delay_after_ms = 500,
          .required = 1,
      },
      {
          .name = "nanoDNS",
          .process_name = "nanodns.elf",
          .data = fixture_dns_raw,
          .stored_size = sizeof(fixture_dns_raw),
          .orig_size = sizeof(fixture_dns_raw),
          .compressed = 0,
          .deduplicate = 1,
          .retry_on_early_exit = 0,
          .verify_ms = 0,
          .delay_after_ms = 999, /* ignored on last payload */
          .required = 1,
      },
  };

  assert(wkal_runner_all_running(plan, 3, &mock_ops) == 0);
  int ok = wkal_runner_execute(plan, 3, &mock_ops);
  assert(ok == 1);
  assert(g_state.spawn_count == 3);
  assert(strcmp(g_state.spawned[0], "kstuff.elf") == 0);
  assert(g_state.spawned_sizes[0] == FIXTURE_KSTUFF_ORIG_SIZE);
  assert(g_state.spawned_tags[0] == 0xA1);
  assert(strcmp(g_state.spawned[1], "shadowmountplus.elf") == 0);
  assert(g_state.spawned_sizes[1] == FIXTURE_SM_ORIG_SIZE);
  assert(g_state.spawned_tags[1] == 0xB2);
  assert(strcmp(g_state.spawned[2], "nanodns.elf") == 0);
  assert(g_state.spawned_sizes[2] == sizeof(fixture_dns_raw));
  assert(g_state.spawned_tags[2] == 0xC3);

  /* Expected sleeps: 1500 (verify kstuff) -> 1500 (delay after kstuff) -> 500 (delay after SM+) */
  assert(g_state.sleep_count == 3);
  assert(g_state.sleeps[0] == 1500);
  assert(g_state.sleeps[1] == 1500);
  assert(g_state.sleeps[2] == 500);
}

static void test_dedup_skips_running_without_delay(void) {
  reset_state();
  g_state.running[0] = "kstuff.elf";
  g_state.running_count = 1;

  const wkal_payload_asset_t plan[2] = {
      {
          .name = "kstuff-ng",
          .process_name = "kstuff.elf",
          .data = fixture_kstuff_deflate,
          .stored_size = sizeof(fixture_kstuff_deflate),
          .orig_size = FIXTURE_KSTUFF_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .retry_on_early_exit = 1,
          .verify_ms = 1500,
          .delay_after_ms = 1500,
          .required = 1,
      },
      {
          .name = "ShadowMountPlus",
          .process_name = "shadowmountplus.elf",
          .data = fixture_sm_deflate,
          .stored_size = sizeof(fixture_sm_deflate),
          .orig_size = FIXTURE_SM_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .required = 1,
      },
  };

  assert(wkal_runner_all_running(plan, 2, &mock_ops) == 0);
  int ok = wkal_runner_execute(plan, 2, &mock_ops);
  assert(ok == 1);
  assert(g_state.spawn_count == 1);
  assert(strcmp(g_state.spawned[0], "shadowmountplus.elf") == 0);
  assert(g_state.sleep_count == 0);

  /* When every payload is running, wkal_runner_all_running reports 1. */
  g_state.running[1] = "shadowmountplus.elf";
  g_state.running_count = 2;
  assert(wkal_runner_all_running(plan, 2, &mock_ops) == 1);
}

static void test_early_exit_retry_succeeds_then_continues(void) {
  reset_state();
  g_state.alive_results[0] = 0; /* first spawn dies early */
  g_state.alive_results[1] = 1; /* retry stays alive */
  g_state.alive_limit = 2;

  const wkal_payload_asset_t plan[2] = {
      {
          .name = "kstuff-ng",
          .process_name = "kstuff.elf",
          .data = fixture_kstuff_deflate,
          .stored_size = sizeof(fixture_kstuff_deflate),
          .orig_size = FIXTURE_KSTUFF_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .retry_on_early_exit = 1,
          .verify_ms = 1500,
          .delay_after_ms = 1500,
          .required = 1,
      },
      {
          .name = "ShadowMountPlus",
          .process_name = "shadowmountplus.elf",
          .data = fixture_sm_deflate,
          .stored_size = sizeof(fixture_sm_deflate),
          .orig_size = FIXTURE_SM_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .required = 1,
      },
  };

  int ok = wkal_runner_execute(plan, 2, &mock_ops);
  assert(ok == 1);
  assert(g_state.spawn_count == 3);
  assert(strcmp(g_state.spawned[0], "kstuff.elf") == 0);
  assert(strcmp(g_state.spawned[1], "kstuff.elf") == 0);
  assert(strcmp(g_state.spawned[2], "shadowmountplus.elf") == 0);
  assert(g_state.sleep_count == 4);
  assert(g_state.sleeps[0] == 1500);
  assert(g_state.sleeps[1] == 2000);
  assert(g_state.sleeps[2] == 1500);
  assert(g_state.sleeps[3] == 1500);
}

static void test_required_failure_aborts_dependents(void) {
  reset_state();
  g_state.alive_results[0] = 0;
  g_state.alive_results[1] = 0;
  g_state.alive_limit = 2;

  const wkal_payload_asset_t plan[2] = {
      {
          .name = "kstuff-ng",
          .process_name = "kstuff.elf",
          .data = fixture_kstuff_deflate,
          .stored_size = sizeof(fixture_kstuff_deflate),
          .orig_size = FIXTURE_KSTUFF_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .retry_on_early_exit = 1,
          .verify_ms = 1500,
          .delay_after_ms = 1500,
          .required = 1,
      },
      {
          .name = "ShadowMountPlus",
          .process_name = "shadowmountplus.elf",
          .data = fixture_sm_deflate,
          .stored_size = sizeof(fixture_sm_deflate),
          .orig_size = FIXTURE_SM_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .required = 1,
      },
  };

  int ok = wkal_runner_execute(plan, 2, &mock_ops);
  assert(ok == 0);
  /* kstuff retried once, ShadowMountPlus was NEVER launched */
  assert(g_state.spawn_count == 2);
  assert(strcmp(g_state.spawned[0], "kstuff.elf") == 0);
  assert(strcmp(g_state.spawned[1], "kstuff.elf") == 0);
}

static void test_optional_failure_and_corrupt_inflate(void) {
  reset_state();
  const uint8_t corrupt_deflate[] = {0xff, 0xff, 0xff, 0xff, 0x00};

  const wkal_payload_asset_t plan[2] = {
      {
          .name = "broken-optional",
          .process_name = "opt.elf",
          .data = corrupt_deflate,
          .stored_size = sizeof(corrupt_deflate),
          .orig_size = 128,
          .compressed = 1,
          .deduplicate = 1,
          .required = 0,
      },
      {
          .name = "nanoDNS",
          .process_name = "nanodns.elf",
          .data = fixture_dns_raw,
          .stored_size = sizeof(fixture_dns_raw),
          .orig_size = sizeof(fixture_dns_raw),
          .compressed = 0,
          .deduplicate = 1,
          .required = 1,
      },
  };

  int ok = wkal_runner_execute(plan, 2, &mock_ops);
  assert(ok == 1);
  assert(g_state.spawn_count == 1);
  assert(strcmp(g_state.spawned[0], "nanodns.elf") == 0);

  /* Corrupt required payload fails cleanly without spawning */
  reset_state();
  const wkal_payload_asset_t bad_req[1] = {
      {
          .name = "broken-required",
          .process_name = "req.elf",
          .data = corrupt_deflate,
          .stored_size = sizeof(corrupt_deflate),
          .orig_size = 128,
          .compressed = 1,
          .deduplicate = 1,
          .required = 1,
      },
  };
  assert(wkal_runner_execute(bad_req, 1, &mock_ops) == 0);
  assert(g_state.spawn_count == 0);

  /* Uncompressed asset with stored_size < orig_size must be rejected without OOB read. */
  reset_state();
  const wkal_payload_asset_t trunc_raw[1] = {
      {
          .name = NULL,
          .process_name = "trunc.elf",
          .data = fixture_dns_raw,
          .stored_size = 8,
          .orig_size = sizeof(fixture_dns_raw),
          .compressed = 0,
          .deduplicate = 1,
          .required = 1,
      },
  };
  assert(wkal_runner_execute(trunc_raw, 1, &mock_ops) == 0);
  assert(g_state.spawn_count == 0);

  /* Missing process_name must fail safely instead of dereferencing NULL */
  reset_state();
  const wkal_payload_asset_t no_proc[1] = {
      {
          .name = "missing-proc",
          .process_name = "",
          .data = fixture_dns_raw,
          .stored_size = sizeof(fixture_dns_raw),
          .orig_size = sizeof(fixture_dns_raw),
          .compressed = 0,
          .deduplicate = 1,
          .required = 1,
      },
  };
  assert(wkal_runner_all_running(no_proc, 1, &mock_ops) == 0);
  assert(wkal_runner_execute(no_proc, 1, &mock_ops) == 0);
  assert(g_state.spawn_count == 0);
}

static void test_execute_ex_reports_failed_name_and_verify_without_retry(void) {
  reset_state();
  g_state.alive_results[0] = 1; /* kstuff stays up */
  g_state.alive_results[1] = 0; /* ShadowMountPlus dies during verify_ms (no retry) */
  g_state.alive_limit = 2;

  const wkal_payload_asset_t plan[3] = {
      {
          .name = "kstuff-ng",
          .process_name = "kstuff.elf",
          .data = fixture_kstuff_deflate,
          .stored_size = sizeof(fixture_kstuff_deflate),
          .orig_size = FIXTURE_KSTUFF_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .retry_on_early_exit = 1,
          .verify_ms = 1500,
          .delay_after_ms = 500,
          .required = 1,
      },
      {
          .name = "ShadowMountPlus",
          .process_name = "shadowmountplus.elf",
          .data = fixture_sm_deflate,
          .stored_size = sizeof(fixture_sm_deflate),
          .orig_size = FIXTURE_SM_ORIG_SIZE,
          .compressed = 1,
          .deduplicate = 1,
          .retry_on_early_exit = 0,
          .verify_ms = 1000,
          .delay_after_ms = 500,
          .required = 1,
      },
      {
          .name = "nanoDNS",
          .process_name = "nanodns.elf",
          .data = fixture_dns_raw,
          .stored_size = sizeof(fixture_dns_raw),
          .orig_size = sizeof(fixture_dns_raw),
          .compressed = 0,
          .deduplicate = 1,
          .required = 1,
      },
  };

  const char *failed_name = NULL;
  int ok = wkal_runner_execute_ex(plan, 3, &mock_ops, &failed_name);
  assert(ok == 0);
  assert(failed_name != NULL && strcmp(failed_name, "ShadowMountPlus") == 0);
  assert(g_state.spawn_count == 2); /* no retry, nanoDNS never launched */
}

int main(void) {
  test_three_payload_compressed_combo();
  test_dedup_skips_running_without_delay();
  test_early_exit_retry_succeeds_then_continues();
  test_required_failure_aborts_dependents();
  test_optional_failure_and_corrupt_inflate();
  test_execute_ex_reports_failed_name_and_verify_without_retry();
  puts("combo_runner host unit tests passed.");
  return 0;
}
