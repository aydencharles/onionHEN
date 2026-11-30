#pragma once

#include <onion/sprx_catalog.hpp>
#include <onion/sprx_loader.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <pthread.h>
#include <string>
#include <string_view>
#include <vector>

namespace onion::sprx {

struct SprxTarget {
  pid_t pid = -1;
  std::string title_id;
};

enum class LifecycleTargetCheck {
  MatchesCurrent,
  PendingRegistration,
  Dead,
  Superseded,
};

/**
 * Classify a BigAppStarted event against the current running-Big-App query.
 *
 * BigAppStarted may be published from NOTE_EXEC before ResArbitrator registers
 * the game with sceSystemServiceGetAppIdOfRunningBigApp(). While the process is
 * still alive and no other Big App is active, treat the target as
 * PendingRegistration rather than stale so auto-start SPRX loading waits
 * instead of aborting early.
 */
inline LifecycleTargetCheck classify_lifecycle_target(
    pid_t event_pid, std::string_view event_title_id, bool event_pid_alive,
    bool has_current, const SprxTarget &current) noexcept {
  if (event_pid <= 1 || event_title_id.empty() || !event_pid_alive)
    return LifecycleTargetCheck::Dead;
  if (!has_current)
    return LifecycleTargetCheck::PendingRegistration;
  if (current.pid == event_pid && current.title_id == event_title_id)
    return LifecycleTargetCheck::MatchesCurrent;
  return LifecycleTargetCheck::Superseded;
}

class ISprxTargetProvider {
public:
  virtual ~ISprxTargetProvider() = default;
  virtual bool current(SprxTarget *out) noexcept = 0;
};

struct SprxPluginResult {
  std::string id;
  LoadResult load;
  bool skipped_dependency = false;
};

struct SprxStartupReport {
  bool catalog_loaded = false;
  std::vector<SprxCatalogIssue> issues;
  std::vector<SprxPluginResult> results;
};

/** Coordinates catalog selection and loading for one current game target. */
class SprxPluginManager final {
public:
  SprxPluginManager(IRemoteSprxRuntime &runtime,
                    ITargetAccessPolicy &access_policy,
                    ISprxTargetProvider &target_provider) noexcept;

  void set_scan_directory(std::string_view dir);
  bool load_catalog(std::string_view path,
                    std::vector<SprxCatalogIssue> *issues = nullptr);
  SprxOperationResult reload_catalog(
      std::vector<SprxCatalogIssue> *issues = nullptr);
  SprxStartupReport start();
  SprxStartupReport reconcile();
  std::vector<SprxInventoryEntry> inventory() const;
  SprxOperationResult load_now(std::string_view id);
  SprxOperationResult set_enabled(std::string_view id, bool enabled);
  SprxOperationResult set_auto_start(std::string_view id, bool auto_start);
  SprxOperationResult bind_target(std::string_view id, SprxTargetScope scope);
  SprxOperationResult remove(std::string_view id);
  void stop() noexcept;

  SprxCatalog catalog() const { return catalog_store_.snapshot(); }

private:
  struct DiscoveredFile {
    std::string id;
    std::string path;
  };

  SprxStartupReport start_locked();
  std::vector<DiscoveredFile> discover_unconfigured_locked(
      const SprxCatalog &catalog) const;

  IRemoteSprxRuntime &runtime_;
  ITargetAccessPolicy &access_policy_;
  ISprxTargetProvider &target_provider_;
  SprxCatalogStore catalog_store_;
  std::string scan_dir_;
  mutable std::mutex mutex_;
};

class SprxLifecycleWorker;

/** Cancellable execution handle passed to async SPRX lifecycle tasks. */
class SprxLifecycleContext final {
public:
  SprxLifecycleContext(pid_t pid, std::string title_id, uint64_t generation,
                       SprxLifecycleWorker &owner) noexcept
      : pid_(pid), title_id_(std::move(title_id)), generation_(generation),
        owner_(owner) {}

  pid_t pid() const noexcept { return pid_; }
  const std::string &title_id() const noexcept { return title_id_; }
  uint64_t generation() const noexcept { return generation_; }

  bool cancelled() const noexcept;
  /** Sleeps up to `ms`, waking early and returning false if cancelled. */
  bool sleep_ms(uint32_t ms) const noexcept;

private:
  pid_t pid_;
  std::string title_id_;
  uint64_t generation_;
  SprxLifecycleWorker &owner_;
};

/**
 * Single-worker latest-target executor for SPRX BigAppStarted settle/load work.
 * Keeps the lifecycle Dispatcher non-blocking and cancels in-flight waits
 * immediately on BigAppExited, target replacement, or daemon shutdown.
 */
class SprxLifecycleWorker final {
public:
  using TaskFn = std::function<void(const SprxLifecycleContext &)>;

  explicit SprxLifecycleWorker(TaskFn task = {}) noexcept;
  ~SprxLifecycleWorker();

  SprxLifecycleWorker(const SprxLifecycleWorker &) = delete;
  SprxLifecycleWorker &operator=(const SprxLifecycleWorker &) = delete;

  void set_task(TaskFn task);
  bool schedule_start(pid_t pid, std::string_view title_id);
  void cancel_target(pid_t pid) noexcept;
  void cancel_all() noexcept;
  void stop() noexcept;

private:
  friend class SprxLifecycleContext;

  static void *worker_entry(void *arg) noexcept;
  void run_loop() noexcept;
  bool is_cancelled_unlocked(uint64_t generation) const noexcept;
  bool sleep_unlocked(std::unique_lock<std::mutex> &lock, uint64_t generation,
                      uint32_t ms) noexcept;

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  TaskFn task_;
  pthread_t worker_{};
  bool started_ = false;
  bool stopping_ = false;
  uint64_t generation_ = 0;
  pid_t active_pid_ = -1;
  bool has_pending_ = false;
  pid_t pending_pid_ = -1;
  std::string pending_title_id_;
  uint64_t pending_generation_ = 0;
};

} // namespace onion::sprx
