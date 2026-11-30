/* Host unit tests for TargetCredManager, BigAppSessionCoordinator, and
 * TargetPatchEngine under full multi-feature concurrency. */
#include "test_harness.h"

#include <onion/patch_engine.hpp>
#include <onion/target_coordinator.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using onion::cheats::ICheatRuntime;
using onion::cheats::IMemoryBackend;
using onion::patch::OwnedCheatFile;
using onion::patch::SourceSignature;
using onion::patch::TargetPatchEngine;
using onion::patch::TargetProcessDesc;
using onion::target::BigAppPipelineCallbacks;
using onion::target::BigAppSessionCoordinator;
using onion::target::Force120HzStageResult;
using onion::target::ITargetKernelOps;
using onion::target::LaunchPatchProgress;
using onion::target::PipelineTimings;
using onion::target::SessionCancelToken;
using onion::target::TargetCredManager;
using onion::target::TargetCredSnapshot;
using onion::target::TargetIdentity;

struct FakeProcState {
  bool alive = false;
  uint64_t generation = 0;
  bool sandbox_escaped = false;
  TargetCredSnapshot cred{};
};

class FakeKernelOps final : public ITargetKernelOps {
public:
  mutable std::mutex mu;
  mutable std::map<pid_t, FakeProcState> procs;

  void spawn(pid_t pid, uint64_t gen, uid_t initial_uid = 1000) {
    std::lock_guard<std::mutex> lock(mu);
    FakeProcState st{};
    st.alive = true;
    st.generation = gen;
    st.sandbox_escaped = false;
    st.cred.uid = initial_uid;
    st.cred.ruid = initial_uid;
    st.cred.svuid = initial_uid;
    st.cred.rgid = initial_uid;
    st.cred.svgid = initial_uid;
    st.cred.authid = 0x3800000000000007ULL;
    procs[pid] = st;
  }

  void kill(pid_t pid) {
    std::lock_guard<std::mutex> lock(mu);
    auto it = procs.find(pid);
    if (it != procs.end())
      it->second.alive = false;
  }

  FakeProcState snapshot_proc(pid_t pid) const {
    std::lock_guard<std::mutex> lock(mu);
    const auto it = procs.find(pid);
    return it == procs.end() ? FakeProcState{} : it->second;
  }

  bool is_alive(pid_t pid) const override {
    std::lock_guard<std::mutex> lock(mu);
    const auto it = procs.find(pid);
    return it != procs.end() && it->second.alive;
  }

  uint64_t proc_generation(pid_t pid) const override {
    std::lock_guard<std::mutex> lock(mu);
    const auto it = procs.find(pid);
    return (it != procs.end() && it->second.alive) ? it->second.generation : 0;
  }

  bool read_ucred(pid_t pid, TargetCredSnapshot &out) const override {
    std::lock_guard<std::mutex> lock(mu);
    const auto it = procs.find(pid);
    if (it == procs.end() || !it->second.alive)
      return false;
    out = it->second.cred;
    return true;
  }

  bool write_ucred(pid_t pid, const TargetCredSnapshot &in) const override {
    std::lock_guard<std::mutex> lock(mu);
    auto it = procs.find(pid);
    if (it == procs.end() || !it->second.alive)
      return false;
    it->second.cred = in;
    return true;
  }

  bool apply_elevated_ucred(pid_t pid, bool clear_ngroups) const override {
    (void)clear_ngroups;
    std::lock_guard<std::mutex> lock(mu);
    auto it = procs.find(pid);
    if (it == procs.end() || !it->second.alive)
      return false;
    it->second.cred.uid = 0;
    it->second.cred.ruid = 0;
    it->second.cred.svuid = 0;
    it->second.cred.rgid = 0;
    it->second.cred.svgid = 0;
    it->second.cred.authid = 0x4801000000000013ULL;
    it->second.cred.attrs[3] = 0x80;
    return true;
  }

  bool escape_sandbox_root(pid_t pid) const override {
    std::lock_guard<std::mutex> lock(mu);
    auto it = procs.find(pid);
    if (it == procs.end() || !it->second.alive)
      return false;
    it->second.sandbox_escaped = true;
    return true;
  }
};

struct ExclusivityTracker {
  std::atomic<int> active{0};
  std::atomic<int> max_seen{0};

  void enter() {
    const int cur = active.fetch_add(1, std::memory_order_acq_rel) + 1;
    int prev = max_seen.load(std::memory_order_relaxed);
    while (cur > prev &&
           !max_seen.compare_exchange_weak(prev, cur,
                                           std::memory_order_relaxed)) {
    }
  }

  void leave() { active.fetch_sub(1, std::memory_order_acq_rel); }
};

class ScopedProbe {
public:
  explicit ScopedProbe(ExclusivityTracker &t) : t_(t) { t_.enter(); }
  ~ScopedProbe() { t_.leave(); }

private:
  ExclusivityTracker &t_;
};

int test_all_features_enabled_pipeline_strictly_serialized() {
  FakeKernelOps kernel;
  kernel.spawn(/*pid=*/410, /*gen=*/11, /*initial_uid=*/1000);
  TargetCredManager creds(kernel);
  ExclusivityTracker exclusivity;

  std::mutex events_mu;
  std::vector<std::string> events;
  auto record = [&](const std::string &ev) {
    std::lock_guard<std::mutex> lock(events_mu);
    events.push_back(ev);
  };

  std::atomic_bool videoout_mapped{false};
  std::atomic_bool videodec2_mapped{false};
  std::atomic_bool late_xml_module_mapped{false};
  std::atomic_bool early_xml_done{false};
  std::atomic_bool late_xml_done{false};
  std::atomic_bool sprx_saw_unescaped_uid0{false};
  std::atomic_bool pipeline_completed{false};

  PipelineTimings timings{};
  timings.early_poll_ms = 5;
  timings.early_window_ms = 300;
  timings.jailbreak_barrier_ms = 300;
  timings.sprx_nid_timeout_ms = 200;
  timings.sprx_nid_poll_ms = 5;
  timings.sprx_settle_ms = 20;
  timings.late_poll_ms = 5;
  timings.late_window_ms = 300;

  BigAppPipelineCallbacks cb{};
  cb.on_session_begin = [&](const TargetIdentity &) {
    record("session_begin");
  };
  cb.prepare_launch_patches = [&](const TargetIdentity &) {
    record("prepare_xml");
  };
  cb.want_force_120hz = [](const TargetIdentity &) { return true; };
  cb.is_videoout_mapped = [&](pid_t) {
    return videoout_mapped.load(std::memory_order_acquire);
  };
  cb.apply_force_120hz_locked = [&](const TargetIdentity &) {
    ScopedProbe probe(exclusivity);
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
    if (!videoout_mapped.load(std::memory_order_acquire))
      return Force120HzStageResult::WaitingForVideoOut;
    if (!videodec2_mapped.load(std::memory_order_acquire)) {
      record("force120_videoout");
      return Force120HzStageResult::WaitingForLateModule;
    }
    record("force120_videodec2");
    return Force120HzStageResult::Done;
  };
  cb.step_launch_patches = [&](const TargetIdentity &id,
                               const SessionCancelToken &) {
    LaunchPatchProgress p{};
    p.total_enabled = 2;
    if (!early_xml_done.load()) {
      (void)creds.with_exclusive_target(id.pid, id.generation, [&] {
        ScopedProbe probe(exclusivity);
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        early_xml_done.store(true);
        record("xml_early_eboot");
      });
    }
    if (early_xml_done.load())
      ++p.applied;

    if (!late_xml_done.load()) {
      if (late_xml_module_mapped.load(std::memory_order_acquire)) {
        (void)creds.with_exclusive_target(id.pid, id.generation, [&] {
          ScopedProbe probe(exclusivity);
          late_xml_done.store(true);
          record("xml_late_submod");
        });
      } else {
        ++p.pending_modules;
      }
    }
    if (late_xml_done.load()) {
      ++p.applied;
      pipeline_completed.store(true, std::memory_order_release);
    }
    return p;
  };
  cb.finalize_launch_patches = [&](const TargetIdentity &,
                                    const LaunchPatchProgress &p) {
    if (p.applied == 2 && p.failed == 0 && p.pending_modules == 0)
      record("xml_finalized_ok");
  };
  cb.expects_app_jailbreak = [](const TargetIdentity &) { return true; };
  cb.has_auto_start_sprx = [](const TargetIdentity &) { return true; };
  cb.are_sprx_nids_ready = [](pid_t) { return true; };
  cb.reconcile_auto_start_sprx = [&](const TargetIdentity &id,
                                     const SessionCancelToken &) {
    auto guard = creds.acquire_exclusive_target(id.pid, id.generation);
    if (!guard)
      return;
    {
      ScopedProbe probe(exclusivity);
      const FakeProcState before = kernel.snapshot_proc(id.pid);
      if (before.cred.uid == 0 && !before.sandbox_escaped)
        sprx_saw_unescaped_uid0.store(true);
      (void)creds.acquire_transient_elevation_locked(id.pid);
      std::this_thread::sleep_for(std::chrono::milliseconds(6));
      record("sprx_loaded");
      (void)creds.release_transient_elevation_locked(id.pid);
    }
    guard.reset();
    /* Late modules map right after SPRX startup settles. */
    videodec2_mapped.store(true, std::memory_order_release);
    late_xml_module_mapped.store(true, std::memory_order_release);
  };

  BigAppSessionCoordinator coordinator(creds, std::move(cb), timings);
  coordinator.on_big_app_started({410, 1, 11, "PPSA12345", "eboot.bin"});

  /* Concurrent events: VideoOut maps at +12ms, AppJailbreak request arrives at
   * +30ms, and a user runtime-cheat RPC hits while the pipeline is mid-flight. */
  std::thread jb_simulator([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(12));
    videoout_mapped.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(18));
    /* Before AppJailbreak runs, target MUST NOT have been elevated to uid=0! */
    const FakeProcState pre_jb = kernel.snapshot_proc(410);
    if (pre_jb.cred.uid == 0 && !pre_jb.sandbox_escaped)
      sprx_saw_unescaped_uid0.store(true);
    {
      auto guard = creds.acquire_exclusive_target(410, 11);
      if (guard) {
        ScopedProbe probe(exclusivity);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
      }
    }
    if (creds.apply_permanent_jailbreak(410, /*escape_sandbox=*/true)) {
      record("app_jailbreak_permanent");
    }
  });

  std::thread manual_cheat_rpc([&] {
    for (int i = 0; i < 4; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
      (void)creds.with_exclusive_target(410, 11, [&] {
        ScopedProbe probe(exclusivity);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      });
    }
  });

  for (int waited = 0;
       waited < 200 && !pipeline_completed.load(std::memory_order_acquire);
       ++waited) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  jb_simulator.join();
  manual_cheat_rpc.join();
  coordinator.stop();

  TEST_ASSERT_TRUE(pipeline_completed.load());
  TEST_ASSERT_EQ_INT(1, exclusivity.max_seen.load());
  TEST_ASSERT_TRUE(!sprx_saw_unescaped_uid0.load());

  /* Permanent jailbreak must survive SPRX release_transient_elevation_locked! */
  const FakeProcState final_proc = kernel.snapshot_proc(410);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(final_proc.cred.uid));
  TEST_ASSERT_TRUE(final_proc.sandbox_escaped);
  TEST_ASSERT_TRUE(creds.is_permanently_jailbroken(410));

  /* Verify deterministic stage ordering: early hooks -> JB -> SPRX -> late hooks. */
  auto index_of = [&](const std::string &name) -> int {
    for (size_t i = 0; i < events.size(); ++i) {
      if (events[i] == name)
        return static_cast<int>(i);
    }
    return -1;
  };
  const int idx_xml_early = index_of("xml_early_eboot");
  const int idx_f120_early = index_of("force120_videoout");
  const int idx_jb = index_of("app_jailbreak_permanent");
  const int idx_sprx = index_of("sprx_loaded");
  const int idx_f120_late = index_of("force120_videodec2");
  const int idx_xml_late = index_of("xml_late_submod");
  const int idx_final = index_of("xml_finalized_ok");

  TEST_ASSERT_TRUE(idx_xml_early >= 0);
  TEST_ASSERT_TRUE(idx_f120_early >= 0);
  TEST_ASSERT_TRUE(idx_jb >= 0);
  TEST_ASSERT_TRUE(idx_sprx >= 0);
  TEST_ASSERT_TRUE(idx_f120_late >= 0);
  TEST_ASSERT_TRUE(idx_xml_late >= 0);
  TEST_ASSERT_TRUE(idx_final >= 0);

  TEST_ASSERT_TRUE(idx_xml_early < idx_sprx);
  TEST_ASSERT_TRUE(idx_f120_early < idx_sprx);
  TEST_ASSERT_TRUE(idx_jb < idx_sprx);
  TEST_ASSERT_TRUE(idx_sprx < idx_f120_late);
  TEST_ASSERT_TRUE(idx_sprx < idx_xml_late);
  return 0;
}

int test_retail_transient_sprx_vs_midflight_jailbreak() {
  FakeKernelOps kernel;
  kernel.spawn(/*pid=*/520, /*gen=*/1, /*initial_uid=*/1001);
  TargetCredManager creds(kernel);
  creds.track_target(520, 1);

  /* 1. Retail game: transient lease elevates to uid=0 and restores uid=1001. */
  {
    auto guard = creds.acquire_exclusive_target(520, 1);
    TEST_ASSERT_TRUE(static_cast<bool>(guard));
    TEST_ASSERT_TRUE(creds.acquire_transient_elevation_locked(520));
    TEST_ASSERT_EQ_INT(0, static_cast<int>(kernel.snapshot_proc(520).cred.uid));
    TEST_ASSERT_TRUE(!kernel.snapshot_proc(520).sandbox_escaped);
    TEST_ASSERT_TRUE(creds.release_transient_elevation_locked(520));
  }
  TEST_ASSERT_EQ_INT(1001,
                     static_cast<int>(kernel.snapshot_proc(520).cred.uid));

  /* 2. Once permanently jailbroken, subsequent SPRX leases NEVER downgrade ucred. */
  TEST_ASSERT_TRUE(creds.apply_permanent_jailbreak(520, true));
  {
    auto guard = creds.acquire_exclusive_target(520, 1);
    TEST_ASSERT_TRUE(static_cast<bool>(guard));
    TEST_ASSERT_TRUE(creds.acquire_transient_elevation_locked(520));
    TEST_ASSERT_TRUE(creds.release_transient_elevation_locked(520));
  }
  TEST_ASSERT_EQ_INT(0, static_cast<int>(kernel.snapshot_proc(520).cred.uid));
  TEST_ASSERT_TRUE(kernel.snapshot_proc(520).sandbox_escaped);
  return 0;
}

int test_rapid_exit_cancellation_and_pid_generation_isolation() {
  FakeKernelOps kernel;
  kernel.spawn(/*pid=*/700, /*gen=*/1, /*initial_uid=*/1000);
  TargetCredManager creds(kernel);

  std::atomic_bool entered_sprx_wait{false};
  std::atomic_bool exited_called{false};

  PipelineTimings timings{};
  timings.sprx_nid_timeout_ms = 5000;
  timings.sprx_nid_poll_ms = 10;
  timings.sprx_settle_ms = 5000;

  BigAppPipelineCallbacks cb{};
  cb.has_auto_start_sprx = [](const TargetIdentity &) { return true; };
  cb.are_sprx_nids_ready = [&](pid_t) {
    entered_sprx_wait.store(true, std::memory_order_release);
    return true;
  };
  cb.on_session_exited = [&](pid_t pid, uint32_t, std::string_view) {
    if (pid == 700)
      exited_called.store(true, std::memory_order_release);
  };

  BigAppSessionCoordinator coordinator(creds, std::move(cb), timings);
  TEST_ASSERT_TRUE(creds.apply_permanent_jailbreak(700, true));
  TEST_ASSERT_TRUE(creds.is_permanently_jailbroken(700));

  coordinator.on_big_app_started({700, 1, 1, "PPSA77777", "eboot.bin"});
  for (int i = 0; i < 100 && !entered_sprx_wait.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  TEST_ASSERT_TRUE(entered_sprx_wait.load());

  /* Cancel 5000ms settle immediately on exit — must join in well under 200ms! */
  const auto t0 = std::chrono::steady_clock::now();
  kernel.kill(700);
  coordinator.on_big_app_exited(700, 1, "PPSA77777");
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
  TEST_ASSERT_TRUE(elapsed_ms < 250);
  TEST_ASSERT_TRUE(exited_called.load());

  /* PID 700 reused with generation=2 must NOT inherit permanent jailbreak! */
  kernel.spawn(/*pid=*/700, /*gen=*/2, /*initial_uid=*/1000);
  creds.track_target(700, 2);
  TEST_ASSERT_TRUE(!creds.is_permanently_jailbroken(700));
  TEST_ASSERT_TRUE(!static_cast<bool>(creds.acquire_exclusive_target(700, 1)));
  TEST_ASSERT_TRUE(static_cast<bool>(creds.acquire_exclusive_target(700, 2)));
  return 0;
}

class SimpleTestBackend final : public IMemoryBackend {
public:
  explicit SimpleTestBackend(std::map<uint64_t, uint8_t> *mem) : mem_(mem) {}

  int read(pid_t, uint64_t addr, void *buf, size_t len) override {
    auto *out = static_cast<uint8_t *>(buf);
    for (size_t i = 0; i < len; ++i) {
      const auto it = mem_->find(addr + i);
      out[i] = it == mem_->end() ? 0 : it->second;
    }
    return 0;
  }

  int write(pid_t, uint64_t addr, const void *buf, size_t len) override {
    const auto *in = static_cast<const uint8_t *>(buf);
    for (size_t i = 0; i < len; ++i)
      (*mem_)[addr + i] = in[i];
    return 0;
  }

  int map_code_cave(pid_t, uint64_t, size_t) override { return 0; }

private:
  std::map<uint64_t, uint8_t> *mem_;
};

class SimpleTestRuntime final : public ICheatRuntime {
public:
  mutable std::map<uint64_t, uint8_t> mem;
  static constexpr uint64_t kBase = 0x40000000ULL;

  uint32_t firmware_major() const override { return 0x1000; }
  std::unique_ptr<IMemoryBackend> create_backend(uint32_t) const override {
    return std::make_unique<SimpleTestBackend>(&mem);
  }
  int find_module(pid_t, const char *name,
                  util_module_info_t *out) const override {
    if (!name || std::strcmp(name, "libScePs2EmuMenuDialog.sprx") == 0)
      return -1;
    std::memset(out, 0, sizeof(*out));
    out->sections[0].vaddr = kBase;
    out->sections[0].size = 0x10000;
    out->sections[0].prot = 5;
    return 0;
  }
  int find_module_in_app(int32_t, const char *name, pid_t *pid_out,
                         util_module_info_t *out) const override {
    if (pid_out)
      *pid_out = 800;
    return find_module(800, name, out);
  }
};

int test_patch_engine_hex_codec_and_cross_source_conflict() {
  OwnedCheatFile xml_src;
  std::snprintf(xml_src.file.name, sizeof(xml_src.file.name), "Demo Game");
  std::snprintf(xml_src.file.process, sizeof(xml_src.file.process),
                "eboot.bin");
  TEST_ASSERT_EQ_INT(0, onion_cheat_file_add_author(&xml_src.file, "illusion"));
  TEST_ASSERT_EQ_INT(0, onion_cheat_file_ensure_cheat(&xml_src.file));
  onion_cheat_entry_t &xml_entry =
      xml_src.file.cheats[xml_src.file.cheat_count++];
  std::snprintf(xml_entry.name, sizeof(xml_entry.name), "60 FPS");
  std::snprintf(xml_entry.module_name, sizeof(xml_entry.module_name),
                "eboot.bin");
  TEST_ASSERT_EQ_INT(0, onion_cheat_entry_ensure_patch(&xml_entry));
  onion_patch_t &xp = xml_entry.patches[xml_entry.patch_count++];
  xp.kind = ONION_PATCH_DIRECT;
  xp.offset = 0x100;
  xp.on_len = 4;
  xp.on[0] = 0x90;
  xp.on[1] = 0x90;
  xp.on[2] = 0x90;
  xp.on[3] = 0x90;
  xp.restore_original = true;

  /* Round-trip wire codec check. */
  const std::string hex = onion::patch::encode_cheat_file_hex(xml_src.file);
  TEST_ASSERT_TRUE(!hex.empty());
  OwnedCheatFile xml_decoded;
  TEST_ASSERT_TRUE(onion::patch::decode_cheat_file_hex(hex, xml_decoded.file));
  TEST_ASSERT_STREQ("Demo Game", xml_decoded.file.name);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(xml_decoded.file.author_count));
  TEST_ASSERT_STREQ("illusion", xml_decoded.file.authors[0]);

  OwnedCheatFile cheat_src;
  TEST_ASSERT_EQ_INT(0, onion_cheat_file_ensure_cheat(&cheat_src.file));
  onion_cheat_entry_t &cheat_entry =
      cheat_src.file.cheats[cheat_src.file.cheat_count++];
  std::snprintf(cheat_entry.name, sizeof(cheat_entry.name), "Overlapping Mod");
  std::snprintf(cheat_entry.module_name, sizeof(cheat_entry.module_name),
                "eboot.bin");
  TEST_ASSERT_EQ_INT(0, onion_cheat_entry_ensure_patch(&cheat_entry));
  onion_patch_t &cp = cheat_entry.patches[cheat_entry.patch_count++];
  cp.kind = ONION_PATCH_DIRECT;
  cp.offset = 0x102; /* Overlaps 0x100..0x103! */
  cp.on_len = 4;
  cp.on[0] = 0xCC;
  cp.on[1] = 0xCC;
  cp.on[2] = 0xCC;
  cp.on[3] = 0xCC;
  cp.restore_original = true;

  SimpleTestRuntime rt;
  for (uint64_t i = 0; i < 8; ++i)
    rt.mem[SimpleTestRuntime::kBase + 0x100 + i] = static_cast<uint8_t>(0x10 + i);

  TargetPatchEngine engine(&rt, [](pid_t p) { return p == 800; });
  const TargetProcessDesc target{800, 1, 5, "PPSA88888", "01.000.000", "ps5",
                                 "eboot.bin"};
  TEST_ASSERT_TRUE(engine.upsert_source(
      target, "/patches/PPSA88888.xml", SourceSignature{1, 0, 10},
      std::move(xml_decoded)));
  TEST_ASSERT_TRUE(engine.upsert_source(
      target, "/cheats/PPSA88888.json", SourceSignature{1, 0, 20},
      std::move(cheat_src)));

  std::string status;
  TEST_ASSERT_EQ_INT(
      0, engine.toggle_entry(target, "/patches/PPSA88888.xml", 0, true, status));
  TEST_ASSERT_EQ_INT(0x90, rt.mem[SimpleTestRuntime::kBase + 0x102]);

  /* Overlapping runtime cheat from another source must be rejected! */
  TEST_ASSERT_EQ_INT(
      -1, engine.toggle_entry(target, "/cheats/PPSA88888.json", 0, true, status));
  TEST_ASSERT_EQ_INT(0x90, rt.mem[SimpleTestRuntime::kBase + 0x102]);
  TEST_ASSERT_EQ_INT(0x14, rt.mem[SimpleTestRuntime::kBase + 0x104]);

  /* Once XML patch is disabled (restoring original bytes), runtime cheat succeeds! */
  TEST_ASSERT_EQ_INT(
      0, engine.toggle_entry(target, "/patches/PPSA88888.xml", 0, false, status));
  TEST_ASSERT_EQ_INT(0x12, rt.mem[SimpleTestRuntime::kBase + 0x102]);
  TEST_ASSERT_EQ_INT(
      0, engine.toggle_entry(target, "/cheats/PPSA88888.json", 0, true, status));
  TEST_ASSERT_EQ_INT(0xCC, rt.mem[SimpleTestRuntime::kBase + 0x102]);
  return 0;
}

} // namespace

extern "C" int test_target_coordinator_suite(void) {
  int failures = 0;
  failures += onion_test_run(
      "target_coordinator.all_features_strictly_serialized",
      test_all_features_enabled_pipeline_strictly_serialized);
  failures += onion_test_run(
      "target_coordinator.transient_sprx_vs_permanent_jailbreak",
      test_retail_transient_sprx_vs_midflight_jailbreak);
  failures += onion_test_run(
      "target_coordinator.rapid_exit_and_generation_isolation",
      test_rapid_exit_cancellation_and_pid_generation_isolation);
  failures += onion_test_run(
      "target_coordinator.hex_codec_and_cross_source_conflict",
      test_patch_engine_hex_codec_and_cross_source_conflict);
  return failures;
}
