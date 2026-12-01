/* Copyright (C) 2026 OnionHEN */

#include "shellui_runtime.hpp"

#include "dynamic_ui_runtime.hpp"
#include "external_symbols.hpp"
#include "hook_lifecycle.hpp"
#include "hooked_funcs.hpp"
#include "overlay_runtime.hpp"
#include "plugin_progress.hpp"
#include "plugin_ui_bridge_client.hpp"
#include "progress_dialog.hpp"
#include "remote_play.hpp"
#include "settings_page_refresh.hpp"
#include "shellui_state.hpp"

#include <onion/log.h>
#include <onion/ready.h>

namespace onion::shellui {
namespace {

ShelluiRuntime g_runtime{};

} // namespace

void ResourceNames::reset() { *this = ResourceNames{}; }

void MonoRefs::release_handles() {
  if (game_scene.handle && mono_gchandle_free)
    mono_gchandle_free(game_scene.handle);
  game_scene = {};
}

void MonoRefs::reset() {
  release_handles();
  pui_img = nullptr;
  app_system_img = nullptr;
  react_common_img = nullptr;
  memory_stream_io = nullptr;
  set_value_method = nullptr;
}

bool ShelluiRuntime::bind_game_scene(MonoObject *scene) {
  if (!scene)
    return false;
  if (mono.game_scene.object == scene && mono.game_scene.handle != 0)
    return true;
  mono.release_handles();
  if (mono_gchandle_new) {
    mono.game_scene.handle = mono_gchandle_new(scene, /*pinned=*/1);
    if (!mono.game_scene.handle) {
      LOG_ERROR("ShelluiRuntime: failed to pin Game ContainerScene");
      return false;
    }
  }
  mono.game_scene.object = scene;
  return true;
}

void ShelluiRuntime::record_detour(const char *name,
                                   const DetourHandle &handle) {
  if (!handle.committed || !handle.target)
    return;
  std::lock_guard<std::mutex> lock(detour_mu_);
  detours_.push_back({name, handle});
}

std::size_t ShelluiRuntime::revert_all_detours() {
  std::lock_guard<std::mutex> lock(detour_mu_);
  std::size_t reverted = 0;
  for (auto it = detours_.rbegin(); it != detours_.rend(); ++it) {
    if (RevertDetour(&it->handle, /*log_failure=*/false)) {
      ++reverted;
    } else {
      LOG_WARN("ShelluiRuntime: failed to revert detour %s (%#02lx)",
               it->name ? it->name : "?", it->handle.target);
    }
  }
  detours_.clear();
  detours_.shrink_to_fit();
  return reverted;
}

std::size_t ShelluiRuntime::recorded_detour_count() const {
  std::lock_guard<std::mutex> lock(detour_mu_);
  return detours_.size();
}

void ShelluiRuntime::prepare_for_start() {
  std::lock_guard<std::mutex> lock(shutdown_mu_);
  shutdown_requested_.store(false, std::memory_order_release);
}

void ShelluiRuntime::request_shutdown() {
  {
    std::lock_guard<std::mutex> lock(shutdown_mu_);
    shutdown_requested_.store(true, std::memory_order_release);
  }
  shutdown_cv_.notify_all();
}

bool ShelluiRuntime::is_shutdown_requested() const {
  return shutdown_requested_.load(std::memory_order_acquire);
}

void ShelluiRuntime::wait_for_shutdown() {
  std::unique_lock<std::mutex> lock(shutdown_mu_);
  shutdown_cv_.wait(lock, [this] {
    return shutdown_requested_.load(std::memory_order_acquire);
  });
}

void ShelluiRuntime::teardown() {
  LOG_INFO("ShelluiRuntime: beginning module teardown");

  /* 1. Gate all hook callbacks into pass-through mode first. */
  shellui_hooks_publish_failed();

  /* 2. Stop and join background worker threads before releasing state. */
  plugin_ui_bridge::stop();
  remote_play_teardown();

  /* 3. Revert installed detours in reverse order (trampolines stay valid). */
  const std::size_t reverted = revert_all_detours();
  LOG_INFO("ShelluiRuntime: reverted %zu detours", reverted);

  /* 4. Release UI widgets, pinned Mono GCHandles, and heap allocations. */
  shellui_overlay_teardown();
  plugin_progress_teardown();
  cheat_progress_teardown();
  settings::clear();
  shellui_release_xml_stream_handles();
  dynamic_ui::replace_snapshot({});

  mono.reset();
  names.reset();
  g_ui.reset();
  app_launched = false;
  hooked.store(false, std::memory_order_release);

  onion_ready_clear(ONION_READY_TOOLBOX);
}

ShelluiRuntime &runtime() { return g_runtime; }

void request_shutdown() { g_runtime.request_shutdown(); }

} // namespace onion::shellui
