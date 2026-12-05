/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Extracted from mono_utils.cpp for module locality.
 */

#include "hooked_funcs.hpp"
#include "ipc.hpp" // shellui_log + IPC_Client
#include "toolbox_i18n.hpp"
#include <onion/log_settings.hpp>
#include <onion/platform.h>
#include <onion/ready.h>
#include <onion/settings.hpp>

#include <cmath>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

namespace {

struct OverlayLayoutCache {
  float screen_w = 0.0f;
  float screen_h = 0.0f;
  uint64_t generation = 0;
  bool initialized = false;
  onion::Settings settings{};
  OverlayLayout layout{};
};

std::mutex g_overlay_mutex;
OverlayLayoutCache g_overlay_cache;

OverlayLayout compute_layout_for(float screen_w, float screen_h,
                                 const onion::Settings &s) {
  onion::overlay::Metrics metrics{};
  metrics.enabled = s.overlay_enabled;
  metrics.show_fps = s.overlay_fps;
  metrics.show_cpu = s.overlay_cpu;
  metrics.show_gpu = s.overlay_gpu;
  metrics.show_ram = s.overlay_ram;
  metrics.show_ip = s.overlay_ip;
  metrics.show_fan = s.overlay_fan;
  metrics.per_core_cpu = s.all_cpu_usage;
  metrics.font_size_pt = onion::overlay_font_pt(s.overlay_font_size);
  metrics.order = s.overlay_order;
  OverlayLayout out = onion::overlay::compute_overlay_layout(
      screen_w, screen_h, onion::overlay::bar_edge_from_pos(s.overlay_pos),
      onion::overlay::bar_align_from_value(s.overlay_align), metrics);
  out.bar_x += static_cast<float>(s.overlay_offset_x);
  out.bar_y += static_cast<float>(s.overlay_offset_y);
  out.screen_w = screen_w;
  out.screen_h = screen_h;
  return out;
}

} // namespace

onion::Settings shellui_settings(uint64_t *generation_out) {
  return onion::settings_current(generation_out);
}

ShelluiOverlaySnapshot shellui_overlay_snapshot() {
  uint64_t gen = 0;
  const onion::Settings live = onion::settings_current(&gen);

  std::lock_guard<std::mutex> lock(g_overlay_mutex);
  const bool settings_changed =
      !g_overlay_cache.initialized || g_overlay_cache.generation != gen ||
      (gen == 0 && std::memcmp(&g_overlay_cache.settings, &live, sizeof(live)) != 0);
  if (settings_changed) {
    g_overlay_cache.settings = live;
    g_overlay_cache.generation = gen;
    g_overlay_cache.layout = compute_layout_for(
        g_overlay_cache.screen_w, g_overlay_cache.screen_h, live);
    g_overlay_cache.initialized = true;
  }
  return ShelluiOverlaySnapshot{g_overlay_cache.settings, g_overlay_cache.layout,
                                g_overlay_cache.generation};
}

void apply_overlay_layout() {
  uint64_t gen = 0;
  const onion::Settings live = onion::settings_current(&gen);
  std::lock_guard<std::mutex> lock(g_overlay_mutex);
  g_overlay_cache.settings = live;
  g_overlay_cache.generation = gen;
  g_overlay_cache.layout =
      compute_layout_for(g_overlay_cache.screen_w, g_overlay_cache.screen_h, live);
  g_overlay_cache.initialized = true;
}

void apply_overlay_layout(float screen_w, float screen_h) {
  uint64_t gen = 0;
  const onion::Settings live = onion::settings_current(&gen);
  std::lock_guard<std::mutex> lock(g_overlay_mutex);
  if (std::isfinite(screen_w) && std::isfinite(screen_h) && screen_w > 1.0f &&
      screen_h > 1.0f) {
    g_overlay_cache.screen_w = screen_w;
    g_overlay_cache.screen_h = screen_h;
  }
  g_overlay_cache.settings = live;
  g_overlay_cache.generation = gen;
  g_overlay_cache.layout =
      compute_layout_for(g_overlay_cache.screen_w, g_overlay_cache.screen_h, live);
  g_overlay_cache.initialized = true;
}

void shellui_sync_runtime_settings(const onion::Settings &s) {
  toolbox_i18n::apply_system_or_ui_lang(s.ui_lang);
  (void)onion::apply_log_settings(s);
}

bool load_settings() {
  onion::Settings s{};
  uint64_t gen = 0;
  const bool from_shm = onion::settings_shm_read(&s, &gen);
  const onion_log_level effective = onion::apply_log_settings(s);
  if (!from_shm) {
    LOG_WARN("settings_snapshot unavailable at ShellUI boot; using defaults");
    onion::settings_set_fallback(s);
  } else {
    LOG_DEBUG("Loaded ShellUI settings from shared memory (gen=%llu)",
              static_cast<unsigned long long>(gen));
  }
  if (effective != static_cast<onion_log_level>(s.log_level)) {
    LOG_WARN("ShellUI log level '%s' unavailable in this build; using '%s'",
             onion_log_level_name(static_cast<onion_log_level>(s.log_level)),
             onion_log_level_name(effective));
  }

  toolbox_i18n::apply_system_or_ui_lang(s.ui_lang);
  onion_ready_clear(ONION_FLAG_FPS_OVERLAY);
  apply_overlay_layout();
  return true;
}

bool settings_commit(const onion::Settings &baseline,
                     const onion::Settings &pending) {
  const auto diff = onion::settings_diff_kv(baseline, pending);
  if (diff.empty()) {
    return true;
  }

  std::vector<std::pair<std::string, std::string>> pairs;
  pairs.reserve(diff.size());
  for (const auto &kv : diff) {
    pairs.emplace_back(kv.key, kv.value);
  }

  if (!IPC_Client::get_instance(false).update_settings(pairs)) {
    LOG_ERROR("Failed to commit settings update to daemon");
    return false;
  }

  const onion::Settings authoritative = shellui_settings();
  apply_overlay_layout();
  shellui_sync_runtime_settings(authoritative);
  return true;
}
