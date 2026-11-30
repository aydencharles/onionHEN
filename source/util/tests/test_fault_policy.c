/* Host tests for shared daemon/util fault-handler lifecycle policy. */
#include "test_harness.h"

#include <onion/fault_policy.h>

#include <signal.h>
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

int test_fault_policy_suite(void) {
  int failures = 0;
  failures += onion_test_run("fault_policy.fatal_signal_list",
                             test_fatal_signal_list_excludes_zero_and_sigkill);
  failures += onion_test_run("fault_policy.disarm_and_no_recursion",
                             test_fault_state_disarms_and_prevents_cleanup_recursion);
  failures += onion_test_run("fault_policy.disabled_sigsegv_exits",
                             test_disabled_handler_exits_instead_of_spinning);
  return failures;
}
