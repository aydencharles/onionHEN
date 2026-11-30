/* Host tests for shared daemon/util fault-handler lifecycle policy. */
#include "test_harness.h"

#include "faulthandler.h"

#include <onion/fault_frame.h>
#include <onion/fault_policy.h>
#include <onion/notify.h>
#include <onion/ready.h>

#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_cleanup_calls = 0;
static onion_fault_state_t g_reentrant_state = ONION_FAULT_STATE_INIT;

static void reentrant_cleanup(void) {
  ++g_cleanup_calls;
  /* A secondary fault inside cleanup must observe cleanup == NULL and
   * begin_fault() == false rather than recursing infinitely. */
  if (onion_fault_state_begin_fault(&g_reentrant_state)) {
    ++g_cleanup_calls;
  }
  onion_fault_cleanup_fn again =
      onion_fault_state_take_cleanup(&g_reentrant_state);
  if (again != NULL) {
    again();
  }
}

static int test_fatal_signal_list_excludes_zero_and_sigkill(void) {
  int signals[16] = {0};
  const size_t count =
      onion_fault_fatal_signals(signals, sizeof(signals) / sizeof(signals[0]));
  TEST_ASSERT_TRUE(count >= 5);

  bool saw_segv = false;
  bool saw_bus = false;
  bool saw_ill = false;
  bool saw_abrt = false;
  bool saw_fpe = false;
  for (size_t i = 0; i < count; ++i) {
    TEST_ASSERT_TRUE(signals[i] > 0);
    TEST_ASSERT_TRUE(signals[i] != SIGKILL);
    if (signals[i] == SIGSEGV) saw_segv = true;
    if (signals[i] == SIGBUS) saw_bus = true;
    if (signals[i] == SIGILL) saw_ill = true;
    if (signals[i] == SIGABRT) saw_abrt = true;
    if (signals[i] == SIGFPE) saw_fpe = true;
  }
  TEST_ASSERT_TRUE(saw_segv && saw_bus && saw_ill && saw_abrt && saw_fpe);
  TEST_ASSERT_EQ_INT(128 + SIGSEGV, onion_fault_exit_code(SIGSEGV));
  TEST_ASSERT_EQ_INT(128, onion_fault_exit_code(0));
  return 0;
}

static int test_fault_state_disarms_and_prevents_cleanup_recursion(void) {
  g_cleanup_calls = 0;
  onion_fault_state_init(&g_reentrant_state, reentrant_cleanup);
  TEST_ASSERT_TRUE(onion_fault_state_is_enabled(&g_reentrant_state));

  /* First fault claims handling and immediately disarms. */
  TEST_ASSERT_TRUE(onion_fault_state_begin_fault(&g_reentrant_state));
  TEST_ASSERT_TRUE(!onion_fault_state_is_enabled(&g_reentrant_state));
  TEST_ASSERT_TRUE(!onion_fault_state_begin_fault(&g_reentrant_state));

  /* Taking cleanup clears it before invocation, so re-entrancy runs once. */
  onion_fault_cleanup_fn fn =
      onion_fault_state_take_cleanup(&g_reentrant_state);
  TEST_ASSERT_TRUE(fn != NULL);
  fn();
  TEST_ASSERT_EQ_INT(1, g_cleanup_calls);
  TEST_ASSERT_TRUE(onion_fault_state_take_cleanup(&g_reentrant_state) == NULL);

  /* Disabled state rejects fault entry immediately. */
  onion_fault_state_init(&g_reentrant_state, reentrant_cleanup);
  onion_fault_state_set_enabled(&g_reentrant_state, false);
  TEST_ASSERT_TRUE(!onion_fault_state_is_enabled(&g_reentrant_state));
  TEST_ASSERT_TRUE(!onion_fault_state_begin_fault(&g_reentrant_state));
  return 0;
}

static onion_fault_state_t g_child_fault_state = ONION_FAULT_STATE_INIT;

static void child_sig_handler(int signo) {
  if (!onion_fault_state_begin_fault(&g_child_fault_state)) {
    _exit(onion_fault_exit_code(signo));
  }
  _exit(onion_fault_exit_code(signo));
}

static int test_disabled_handler_exits_instead_of_spinning(void) {
  const pid_t pid = fork();
  TEST_ASSERT_TRUE(pid >= 0);
  if (pid == 0) {
    onion_fault_state_init(&g_child_fault_state, NULL);
    onion_fault_state_set_enabled(&g_child_fault_state, false);
    struct sigaction action;
    action.sa_handler = child_sig_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGSEGV, &action, NULL);
    raise(SIGSEGV);
    _exit(42); /* unreachable: disabled handler must terminate */
  }

  int status = 0;
  TEST_ASSERT_EQ_INT((int)pid, (int)waitpid(pid, &status, 0));
  TEST_ASSERT_TRUE(WIFEXITED(status));
  TEST_ASSERT_EQ_INT(128 + SIGSEGV, WEXITSTATUS(status));
  return 0;
}

static int test_backtrace_frame_validation_and_bounds(void) {
  onion_frame_t chain[40];
  char line[512];
  memset(chain, 0, sizeof(chain));

  /* Reject null-page and unaligned pointers. */
  TEST_ASSERT_TRUE(!onion_backtrace_frame_valid(NULL, NULL));
  TEST_ASSERT_TRUE(!onion_backtrace_frame_valid((const onion_frame_t *)0x100, NULL));
  TEST_ASSERT_TRUE(!onion_backtrace_frame_valid(
      (const onion_frame_t *)((uintptr_t)&chain[0] | 1u), NULL));

  /* Valid upward stack chain with .text-relative formatting. */
  chain[0].next = &chain[1];
  chain[0].addr = 0x401234u;
  chain[1].next = &chain[2];
  chain[1].addr = 0x402000u;
  chain[2].next = NULL;
  chain[2].addr = 0x900000u;
  TEST_ASSERT_TRUE(onion_format_backtrace_frames(&chain[0], 0x400000u,
                                                 0x500000u, line,
                                                 sizeof(line)) > 0);
  TEST_ASSERT_STREQ("0x1234 0x2000 0x900000 ", line);

  /* Self-referential / cyclic frame with addr == 0 must not loop forever. */
  chain[0].next = &chain[1];
  chain[0].addr = 0x401111u;
  chain[1].next = &chain[1];
  chain[1].addr = 0;
  (void)onion_format_backtrace_frames(&chain[0], 0x400000u, 0x500000u, line,
                                      sizeof(line));
  TEST_ASSERT_STREQ("0x1111 ", line);

  /* Backward frame jump (corrupted %rbp) stops immediately. */
  chain[1].next = &chain[0];
  chain[1].addr = 0x402222u;
  (void)onion_format_backtrace_frames(&chain[0], 0x400000u, 0x500000u, line,
                                      sizeof(line));
  TEST_ASSERT_STREQ("0x1111 0x2222 ", line);

  /* Oversized >1 MiB frame span is rejected. */
  const onion_frame_t *far =
      (const onion_frame_t *)((uintptr_t)&chain[0] +
                              ONION_BACKTRACE_MAX_FRAME_SPAN +
                              sizeof(uintptr_t));
  TEST_ASSERT_TRUE(!onion_backtrace_frame_valid(far, &chain[0]));

  /* Depth is capped at ONION_BACKTRACE_MAX_FRAMES (32) even for longer chains. */
  for (size_t i = 0; i < 40; ++i) {
    chain[i].next = (i + 1 < 40) ? &chain[i + 1] : NULL;
    chain[i].addr = 0x400100u;
  }
  (void)onion_format_backtrace_frames(&chain[0], 0x400000u, 0x500000u, line,
                                      sizeof(line));
  size_t spaces = 0;
  for (size_t i = 0; line[i] != '\0'; ++i) {
    if (line[i] == ' ') {
      ++spaces;
    }
  }
  TEST_ASSERT_EQ_INT((int)ONION_BACKTRACE_MAX_FRAMES, (int)spaces);
  return 0;
}

static void real_util_fault_cleanup(void) {
  onion_notify_emergency(1, "notify.util.crash_recovering");
  (void)onion_ready_clear("fault_cleanup_marker");
}

static int test_real_faulthandler_runs_cleanup_on_sigsegv(void) {
  const char *marker = "fault_cleanup_marker";
  TEST_ASSERT_TRUE(onion_ready_signal(marker));
  TEST_ASSERT_TRUE(onion_ready_is_set(marker));

  const pid_t pid = fork();
  TEST_ASSERT_TRUE(pid >= 0);
  if (pid == 0) {
    fault_handler_init(real_util_fault_cleanup);
    raise(SIGSEGV);
    _exit(99);
  }

  int status = 0;
  TEST_ASSERT_EQ_INT((int)pid, (int)waitpid(pid, &status, 0));
  TEST_ASSERT_TRUE(WIFEXITED(status));
  TEST_ASSERT_EQ_INT(128 + SIGSEGV, WEXITSTATUS(status));
  TEST_ASSERT_TRUE(!onion_ready_is_set(marker));
  return 0;
}

int test_fault_policy_suite(void) {
  int failures = 0;
  failures += onion_test_run("fault_policy.fatal_signal_list",
                             test_fatal_signal_list_excludes_zero_and_sigkill);
  failures += onion_test_run("fault_policy.disarm_and_no_recursion",
                             test_fault_state_disarms_and_prevents_cleanup_recursion);
  failures += onion_test_run("fault_policy.disabled_sigsegv_exits",
                             test_disabled_handler_exits_instead_of_spinning);
  failures += onion_test_run("fault_policy.backtrace_bounds_and_cycles",
                             test_backtrace_frame_validation_and_bounds);
  failures += onion_test_run("fault_policy.real_faulthandler_cleanup",
                             test_real_faulthandler_runs_cleanup_on_sigsegv);
  return failures;
}
