#include "test_harness.h"

#include <onion/big_app_collect_policy.hpp>

namespace {

using onion::lifecycle::BigAppCollectAction;
using onion::lifecycle::BigAppCollectReason;
using onion::lifecycle::decide_big_app_started;
using onion::lifecycle::ExecSnapshot;
using onion::lifecycle::RunningBigAppSnapshot;

int test_publish_when_exec_is_running_big_app(void) {
  ExecSnapshot exec;
  exec.pid = 179;
  exec.app_info_rc = 0;
  exec.app_id = 32792;
  exec.title_id = "LAPY20011";

  RunningBigAppSnapshot running;
  running.query_ok = true;
  running.pid = 179;
  running.app_id = 32792;
  running.title_id = "LAPY20011";

  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::PublishStarted);
  TEST_ASSERT_TRUE(decision.reason == BigAppCollectReason::PublishFromExec);
  TEST_ASSERT_EQ_INT(179, static_cast<int>(decision.pid));
  TEST_ASSERT_EQ_INT(32792, static_cast<int>(decision.app_id));
  TEST_ASSERT_TRUE(decision.title_id == "LAPY20011");
  return 0;
}

int test_reconcile_cdlg_exec_to_running_homebrew(void) {
  ExecSnapshot exec;
  exec.pid = 180;
  exec.app_info_rc = 0;
  exec.app_id = 32793;
  exec.title_id = "NPXS40093";

  RunningBigAppSnapshot running;
  running.query_ok = true;
  running.pid = 179;
  running.app_id = 32792;
  running.title_id = "LAPY20011";

  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::PublishStarted);
  TEST_ASSERT_TRUE(decision.reason == BigAppCollectReason::PublishFromRunning);
  TEST_ASSERT_EQ_INT(179, static_cast<int>(decision.pid));
  TEST_ASSERT_TRUE(decision.title_id == "LAPY20011");
  return 0;
}

int test_reconcile_when_exec_identity_not_ready(void) {
  ExecSnapshot exec;
  exec.pid = 179;
  exec.app_info_rc = -1;

  RunningBigAppSnapshot running;
  running.query_ok = true;
  running.pid = 179;
  running.app_id = 32792;
  running.title_id = "LAPY20011";

  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::PublishStarted);
  TEST_ASSERT_TRUE(decision.reason == BigAppCollectReason::PublishFromRunning);
  TEST_ASSERT_EQ_INT(179, static_cast<int>(decision.pid));
  return 0;
}

int test_ignore_already_tracked_running_pid(void) {
  ExecSnapshot exec;
  exec.pid = 179;
  exec.app_info_rc = 0;
  exec.app_id = 32792;
  exec.title_id = "LAPY20011";

  RunningBigAppSnapshot running;
  running.query_ok = true;
  running.pid = 179;
  running.app_id = 32792;
  running.title_id = "LAPY20011";

  const auto decision = decide_big_app_started(exec, running, true);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::Ignore);
  TEST_ASSERT_TRUE(decision.reason == BigAppCollectReason::AlreadyTracked);
  TEST_ASSERT_EQ_INT(179, static_cast<int>(decision.pid));
  return 0;
}

int test_publish_exec_when_running_query_not_ready(void) {
  ExecSnapshot exec;
  exec.pid = 99;
  exec.app_info_rc = 0;
  exec.app_id = 24;
  exec.title_id = "LAPY20011";

  RunningBigAppSnapshot running;
  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::PublishStarted);
  TEST_ASSERT_TRUE(decision.reason == BigAppCollectReason::PublishFromExec);
  TEST_ASSERT_EQ_INT(99, static_cast<int>(decision.pid));
  TEST_ASSERT_TRUE(decision.title_id == "LAPY20011");
  return 0;
}

int test_skip_fork_until_identity_or_running_query(void) {
  ExecSnapshot exec;
  exec.pid = 99;

  RunningBigAppSnapshot running;
  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::Ignore);
  TEST_ASSERT_TRUE(decision.reason ==
                   BigAppCollectReason::RunningQueryNotReady);
  return 0;
}

int test_skip_system_exec_until_running_query(void) {
  ExecSnapshot exec;
  exec.pid = 100;
  exec.app_info_rc = 0;
  exec.app_id = 25;
  exec.title_id = "NPXS40093";

  RunningBigAppSnapshot running;
  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::Ignore);
  TEST_ASSERT_TRUE(decision.reason ==
                   BigAppCollectReason::ExecNotRunningBigApp);
  return 0;
}

int test_skip_when_running_pid_invalid(void) {
  ExecSnapshot exec;
  RunningBigAppSnapshot running;
  running.query_ok = true;
  running.pid = -1;
  running.app_id = 32792;
  running.title_id = "LAPY20011";

  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::Ignore);
  TEST_ASSERT_TRUE(decision.reason == BigAppCollectReason::RunningPidInvalid);
  return 0;
}

int test_reconcile_retry_delays(void) {
  TEST_ASSERT_EQ_INT(3, onion::lifecycle::kBigAppReconcileBurstCount);
  TEST_ASSERT_EQ_INT(100, onion::lifecycle::kBigAppReconcileBurstMs[0]);
  TEST_ASSERT_EQ_INT(300, onion::lifecycle::kBigAppReconcileBurstMs[1]);
  TEST_ASSERT_EQ_INT(1000, onion::lifecycle::kBigAppReconcileBurstMs[2]);
  TEST_ASSERT_EQ_INT(2000, onion::lifecycle::kBigAppReconcileFallbackMs);
  TEST_ASSERT_STREQ("running", onion::lifecycle::big_app_collect_reason_name(
                                   BigAppCollectReason::PublishFromRunning));
  TEST_ASSERT_STREQ("exec", onion::lifecycle::big_app_collect_reason_name(
                                BigAppCollectReason::PublishFromExec));
  return 0;
}

int test_syscore_watch_flags_and_exit_detection(void) {
  constexpr uint32_t kFork = 0x10000000u;
  constexpr uint32_t kExec = 0x20000000u;
  constexpr uint32_t kExit = 0x80000000u;
  constexpr uint32_t kTrack = 0x00000001u;
  constexpr uint16_t kEof = 0x8000u;

  const uint32_t watch =
      onion::lifecycle::syscore_proc_watch_fflags(kFork, kExec, kExit, kTrack);
  TEST_ASSERT_TRUE((watch & kFork) != 0);
  TEST_ASSERT_TRUE((watch & kExec) != 0);
  TEST_ASSERT_TRUE((watch & kExit) != 0);
  TEST_ASSERT_TRUE((watch & kTrack) != 0);

  TEST_ASSERT_TRUE(
      onion::lifecycle::proc_event_indicates_exit(kExit, kExit, 0, kEof));
  TEST_ASSERT_TRUE(
      onion::lifecycle::proc_event_indicates_exit(0, kExit, kEof, kEof));
  TEST_ASSERT_TRUE(
      !onion::lifecycle::proc_event_indicates_exit(kExec, kExit, 0, kEof));
  return 0;
}

int test_big_app_tracker_exit_prune_and_pid_reuse(void) {
  onion::lifecycle::BigAppTracker tracker;
  TEST_ASSERT_TRUE(tracker.empty());

  tracker.track(179, 32792, "CUSA00001");
  TEST_ASSERT_TRUE(!tracker.empty());
  TEST_ASSERT_TRUE(tracker.contains(179));

  /* Normal exit removes the entry so burst timer can arm for the next game. */
  onion::lifecycle::TrackedBigApp exited;
  TEST_ASSERT_TRUE(tracker.take_exited(179, &exited));
  TEST_ASSERT_EQ_INT(32792, static_cast<int>(exited.app_id));
  TEST_ASSERT_STREQ("CUSA00001", exited.title_id.c_str());
  TEST_ASSERT_TRUE(tracker.empty());
  TEST_ASSERT_TRUE(!tracker.contains(179));

  /* Missed exit on a timer-discovered PID is caught by prune_dead(). */
  tracker.track(200, 11, "PPSA11111");
  tracker.track(201, 22, "PPSA22222");
  const auto pruned =
      tracker.prune_dead([](pid_t pid) { return pid == 201; });
  TEST_ASSERT_EQ_INT(1, static_cast<int>(pruned.size()));
  TEST_ASSERT_EQ_INT(200, static_cast<int>(pruned[0].first));
  TEST_ASSERT_STREQ("PPSA11111", pruned[0].second.title_id.c_str());
  TEST_ASSERT_TRUE(!tracker.contains(200));
  TEST_ASSERT_TRUE(tracker.contains(201));

  /* Reusing PID 200 for a new game is no longer blocked as AlreadyTracked. */
  ExecSnapshot exec;
  exec.pid = 200;
  exec.app_info_rc = 0;
  exec.app_id = 33;
  exec.title_id = "PPSA33333";
  exec.already_tracked = tracker.contains(200);
  RunningBigAppSnapshot running;
  const auto decision = decide_big_app_started(exec, running, false);
  TEST_ASSERT_TRUE(decision.action == BigAppCollectAction::PublishStarted);
  TEST_ASSERT_EQ_INT(200, static_cast<int>(decision.pid));
  TEST_ASSERT_TRUE(decision.title_id == "PPSA33333");
  return 0;
}

} // namespace

extern "C" int test_big_app_collect_policy_suite(void) {
  int failures = 0;
  failures += onion_test_run("big_app_collect.exec_matches_running",
                             test_publish_when_exec_is_running_big_app);
  failures += onion_test_run("big_app_collect.cdlg_reconciles_homebrew",
                             test_reconcile_cdlg_exec_to_running_homebrew);
  failures += onion_test_run("big_app_collect.exec_identity_not_ready",
                             test_reconcile_when_exec_identity_not_ready);
  failures += onion_test_run("big_app_collect.already_tracked",
                             test_ignore_already_tracked_running_pid);
  failures += onion_test_run("big_app_collect.exec_before_running_query",
                             test_publish_exec_when_running_query_not_ready);
  failures += onion_test_run("big_app_collect.fork_without_identity",
                             test_skip_fork_until_identity_or_running_query);
  failures += onion_test_run("big_app_collect.system_exec_without_running",
                             test_skip_system_exec_until_running_query);
  failures += onion_test_run("big_app_collect.running_pid_invalid",
                             test_skip_when_running_pid_invalid);
  failures += onion_test_run("big_app_collect.retry_delays",
                             test_reconcile_retry_delays);
  failures += onion_test_run("big_app_collect.syscore_note_exit_watch",
                             test_syscore_watch_flags_and_exit_detection);
  failures += onion_test_run("big_app_collect.tracker_exit_prune_pid_reuse",
                             test_big_app_tracker_exit_prune_and_pid_reuse);
  return failures;
}
