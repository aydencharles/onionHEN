/* Copyright (C) 2025 OnionHEN / LightningMods — P0 split. */

#include "external_symbols.hpp"
#include "hooked_funcs.hpp"
#include "ipc.hpp"
#include "overlay_runtime.hpp"
#include "overlay_text_metrics.hpp"
#include "plugin_progress.hpp"
#include "shellui_runtime.hpp"
#include "shellui_state.hpp"
#include "startup_guard.hpp"

#include <onion/fps_sample.h>
#include <onion/net.h>
#include <onion/settings.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

struct OrbisKernelTimespec {
  int64_t tv_sec;
  int64_t tv_nsec;
};

struct ProcStats {
  int32_t lo_data;                         // 0x00
  uint32_t td_tid;                         // 0x04
  OrbisKernelTimespec user_cpu_usage_time; // 0x08
  OrbisKernelTimespec system_cpu_usage_time; // 0x18
}; // 0x28

extern "C" {
int sceKernelGetSocSensorTemperature(int sensorId, int *soctime);
int get_page_table_stats(int vm, int type, int *total, int *free);
int sceKernelGetCpuUsage(struct ProcStats *out, int32_t *size);
int sceKernelGetThreadName(uint32_t id, char *out);
int sceKernelGetCpuTemperature(int *cputemp);
int sceKernelClockGettime(int clockId, OrbisKernelTimespec *tp);
int sceLncUtilKillAppWithReason(int appId, int reason);
}

int KillAppWithReason_Hook(int appId, int reason) {
  return sceLncUtilKillAppWithReason(appId, reason);
}

namespace {

constexpr int kMaxProcThreads = 3072;
constexpr int kCpuCores = 8;
constexpr int kOverlayInitDelayFrames = 30;
constexpr int kOverlayUpdateIntervalFrames = 60;
constexpr int kFpsUpdateIntervalFrames = 2;

constexpr int kClockIdRealtime = 4;
constexpr int kVmSystem = 1;
constexpr int kPageTableRam = 1;
constexpr int kPageTableVram = 2;

struct PageTableMemory {
  int used = 0;
  int free = 0;
  int total = 0;
};

struct ThreadUsageBank {
  OrbisKernelTimespec current_time{};
  int thread_count = 0;
  ProcStats threads[kMaxProcThreads]{};
};

/**
 * Heap-allocated on demand only while CPU usage monitoring is active; freed as
 * soon as CPU monitoring is disabled or ShellUI tears down (eliminates ~360 KB
 * of permanent static .bss inside SceShellUI).
 */
struct CpuUsageSampler {
  unsigned int idle_tid[kCpuCores] = {};
  bool idle_discovered = false;
  int current_bank = 0;
  ThreadUsageBank banks[2]{};
};

struct OverlaySessionState {
  bool inited = false;
  int frames_until_init = kOverlayInitDelayFrames;
  int frames_until_update = 0;
  int frames_until_fps = 0;
  uint64_t last_gen = 0;
  onion::Settings last_cfg{};
  uint64_t built_gen = 0;
  onion::Settings built_cfg{};
  bool has_built_cfg = false;

  char gpu_temp[32] = {};
  char gpu_usage[32] = {};
  char cpu_temp[32] = {};
  char cpu_usage[120] = {};
  char ram_str[32] = {};
  char ip_address[64] = {};
  char fan_str[32] = "--%";
  char fps_str[16] = "--";

  std::unique_ptr<CpuUsageSampler> cpu_sampler;
};

OverlaySessionState g_overlay{};

bool read_page_table_stats(int vm, int type, PageTableMemory *out) {
  int total = 0;
  int free_mem = 0;
  if (get_page_table_stats(vm, type, &total, &free_mem) == -1) {
    LOG_ERROR("get_page_table_stats() Failed.");
    return false;
  }
  if (out) {
    out->total = total;
    out->free = free_mem;
    out->used = total - free_mem;
  }
  return true;
}

void calc_cpu_usage(const unsigned int idle_tid[kCpuCores],
                    const ThreadUsageBank *cur, const ThreadUsageBank *prev,
                    float usage_out[kCpuCores]) {
  if (!cur || !prev || cur->thread_count <= 0 || prev->thread_count <= 0)
    return;

  const float current_time_total =
      ((prev->current_time.tv_sec +
        (prev->current_time.tv_nsec / 1000000000.0f)) -
       (cur->current_time.tv_sec +
        (cur->current_time.tv_nsec / 1000000000.0f)));
  if (!std::isfinite(current_time_total) ||
      std::fabs(current_time_total) < 1e-6f) {
    return;
  }

  struct IdlePair {
    const ProcStats *cur = nullptr;
    const ProcStats *prev = nullptr;
  };
  IdlePair data[kCpuCores]{};

  for (int i = 0; i < cur->thread_count && i < kMaxProcThreads; ++i) {
    for (int j = 0; j < kCpuCores; ++j) {
      if (idle_tid[j] != 0 && idle_tid[j] == cur->threads[i].td_tid)
        data[j].cur = &cur->threads[i];
    }
  }

  for (int i = 0; i < prev->thread_count && i < kMaxProcThreads; ++i) {
    for (int j = 0; j < kCpuCores; ++j) {
      if (idle_tid[j] != 0 && idle_tid[j] == prev->threads[i].td_tid)
        data[j].prev = &prev->threads[i];
    }
  }

  for (int i = 0; i < kCpuCores; ++i) {
    if (!data[i].cur || !data[i].prev) {
      usage_out[i] = 0.0f;
      continue;
    }

    float prev_usage_time =
        (data[i].prev->system_cpu_usage_time.tv_sec +
         (data[i].prev->system_cpu_usage_time.tv_nsec / 1000000.0f));
    prev_usage_time +=
        (data[i].prev->user_cpu_usage_time.tv_sec +
         (data[i].prev->user_cpu_usage_time.tv_nsec / 1000000.0f));

    float cur_usage_time =
        (data[i].cur->system_cpu_usage_time.tv_sec +
         (data[i].cur->system_cpu_usage_time.tv_nsec / 1000000.0f));
    cur_usage_time +=
        (data[i].cur->user_cpu_usage_time.tv_sec +
         (data[i].cur->user_cpu_usage_time.tv_nsec / 1000000.0f));

    float idle_usage = (prev_usage_time - cur_usage_time) / current_time_total;
    if (idle_usage > 1.0f)
      idle_usage = 1.0f;
    if (idle_usage < 0.0f)
      idle_usage = 0.0f;

    usage_out[i] = (1.0f - idle_usage) * 100.0f;
  }
}

void discover_idle_thread_ids(CpuUsageSampler &sampler) {
  int32_t count = kMaxProcThreads;
  ProcStats *scratch = sampler.banks[0].threads;
  if (sceKernelGetCpuUsage(scratch, &count) || count <= 0)
    return;

  char thread_name[0x40];
  int core = 0;
  const int limit = count < kMaxProcThreads ? count : kMaxProcThreads;
  for (int i = 0; i < limit; ++i) {
    if (!sceKernelGetThreadName(scratch[i].td_tid, thread_name) &&
        std::sscanf(thread_name, "SceIdleCpu%d", &core) == 1 && core >= 0 &&
        core < kCpuCores) {
      sampler.idle_tid[core] = scratch[i].td_tid;
    }
  }
  sampler.idle_discovered = true;
}

CpuUsageSampler *ensure_cpu_sampler(const onion::Settings &cfg) {
  const bool need_cpu =
      cfg.overlay_enabled && (cfg.overlay_cpu || cfg.all_cpu_usage);
  if (!need_cpu) {
    g_overlay.cpu_sampler.reset();
    return nullptr;
  }
  if (!g_overlay.cpu_sampler)
    g_overlay.cpu_sampler = std::make_unique<CpuUsageSampler>();
  if (!g_overlay.cpu_sampler->idle_discovered)
    discover_idle_thread_ids(*g_overlay.cpu_sampler);
  return g_overlay.cpu_sampler.get();
}

bool init_overlay_once() {
  auto &rt = onion::shellui::runtime();
  if (!rt.mono.pui_img || !rt.game_scene())
    return false;

  MonoObject *root = Get_Property<MonoObject *>(
      rt.mono.pui_img, "Sce.PlayStation.PUI.UI2", "Scene", rt.game_scene(),
      "RootWidget");
  if (!root)
    return false;

  float screen_w = 0.0f;
  float screen_h = 0.0f;
  if (!resolve_root_dimensions(root, &screen_w, &screen_h))
    return false;

  apply_overlay_layout(screen_w, screen_h);
  const ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  const onion::Settings &cfg = snap.settings;

  RemoveGameWidget(REMOVE_ALL_OVERLAYS);
  (void)ensure_cpu_sampler(cfg);

  if (!cfg.overlay_enabled) {
    onion::shellui::shellui_overlay_notify_rebuilt(snap);
    return true;
  }

  if (!onion::shellui::shellui_create_enabled_overlay_widgets(snap)) {
    RemoveGameWidget(REMOVE_ALL_OVERLAYS);
    return false;
  }

  const ShelluiOverlaySnapshot built_snap = shellui_overlay_snapshot();
  onion::shellui::shellui_overlay_notify_rebuilt(built_snap);

  const onion::shellui::OverlayBarMetricsInput placeholders{
      .fps = cfg.overlay_fps ? "--" : nullptr,
      .cpu_temp = (cfg.overlay_cpu || cfg.all_cpu_usage) ? "--C" : nullptr,
      .cpu_usage = (cfg.overlay_cpu || cfg.all_cpu_usage) ? "--%" : nullptr,
      .gpu_temp = cfg.overlay_gpu ? "--C" : nullptr,
      .gpu_usage = cfg.overlay_gpu ? "--%" : nullptr,
      .ram = cfg.overlay_ram ? "---- MB" : nullptr,
      .ip = cfg.overlay_ip ? "---.---.---.---" : nullptr,
      .fan = cfg.overlay_fan ? "--%" : nullptr,
  };
  onion::shellui::shellui_overlay_bar_cache().apply_frame(
      built_snap.settings, built_snap.layout, placeholders,
      onion::shellui::shellui_overlay_mono_ops());
  return true;
}

bool sample_cpu_usage(const onion::Settings &cfg, char *cpu_usage,
                      size_t cpu_usage_sz) {
  CpuUsageSampler *sampler = ensure_cpu_sampler(cfg);
  if (!sampler)
    return false;

  float usage[kCpuCores] = {};
  constexpr int kMaxAttempts = 4;
  for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
    ThreadUsageBank &bank = sampler->banks[sampler->current_bank];
    bank.thread_count = kMaxProcThreads;
    if (sceKernelGetCpuUsage(bank.threads, &bank.thread_count))
      continue;

    sceKernelClockGettime(kClockIdRealtime, &bank.current_time);
    sampler->current_bank = !sampler->current_bank;

    if (sampler->banks[sampler->current_bank].thread_count <= 0)
      continue;

    calc_cpu_usage(sampler->idle_tid, &sampler->banks[!sampler->current_bank],
                   &sampler->banks[sampler->current_bank], usage);

    if (cfg.all_cpu_usage) {
      std::snprintf(
          cpu_usage, cpu_usage_sz,
          "%2.0f%% %2.0f%% %2.0f%% %2.0f%% %2.0f%% %2.0f%% %2.0f%% %2.0f%%",
          usage[0], usage[1], usage[2], usage[3], usage[4], usage[5], usage[6],
          usage[7]);
    } else {
      float avg = 0.0f;
      for (int i = 0; i < kCpuCores; ++i)
        avg += usage[i];
      avg /= static_cast<float>(kCpuCores);
      std::snprintf(cpu_usage, cpu_usage_sz, "%.0f%%", avg);
    }
    return true;
  }
  std::snprintf(cpu_usage, cpu_usage_sz, "--%%");
  return false;
}

void format_fps_text(char *buf, size_t buf_sz) {
  if (!buf || buf_sz == 0)
    return;
  OnionFpsSample sample{};
  if (onion_fps_read(&sample) == 0 && sample.valid && sample.fps >= 1.0f) {
    if (sample.fps >= 100.0f)
      std::snprintf(buf, buf_sz, "%.0f", sample.fps);
    else
      std::snprintf(buf, buf_sz, "%.1f", sample.fps);
  } else {
    std::snprintf(buf, buf_sz, "--");
  }
}

void update_overlay_metrics(const onion::Settings &cfg) {
  if (!cfg.overlay_enabled) {
    g_overlay.cpu_sampler.reset();
    return;
  }

  (void)sample_cpu_usage(cfg, g_overlay.cpu_usage, sizeof(g_overlay.cpu_usage));

  if (cfg.overlay_ram) {
    PageTableMemory ram{};
    if (read_page_table_stats(kVmSystem, kPageTableRam, &ram)) {
      std::snprintf(g_overlay.ram_str, sizeof(g_overlay.ram_str), "%u MB",
                    static_cast<unsigned>(ram.used));
    }
  }

  if (cfg.overlay_gpu) {
    int soc_temp = 0;
    sceKernelGetSocSensorTemperature(0, &soc_temp);
    std::snprintf(g_overlay.gpu_temp, sizeof(g_overlay.gpu_temp), "%dC",
                  soc_temp);
    PageTableMemory vram{};
    if (read_page_table_stats(kVmSystem, kPageTableVram, &vram)) {
      const float pct =
          (vram.total > 0)
              ? (static_cast<float>(vram.used) /
                 static_cast<float>(vram.total)) *
                    100.0f
              : 0.0f;
      std::snprintf(g_overlay.gpu_usage, sizeof(g_overlay.gpu_usage), "%.0f%%",
                    pct);
    }
  }

  if (cfg.overlay_ip)
    (void)onion_net_get_ip_address(g_overlay.ip_address,
                                   sizeof(g_overlay.ip_address));

  if (cfg.overlay_cpu || cfg.all_cpu_usage) {
    int cpu_t = 0;
    sceKernelGetCpuTemperature(&cpu_t);
    std::snprintf(g_overlay.cpu_temp, sizeof(g_overlay.cpu_temp), "%dC", cpu_t);
  }

  if (cfg.overlay_fan) {
    uint16_t duty = 0;
    uint64_t chassis = 0;
    if (sceKernelGetCurrentFanDuty &&
        sceKernelGetCurrentFanDuty(&duty, &chassis) == 0) {
      std::snprintf(g_overlay.fan_str, sizeof(g_overlay.fan_str), "%.0f%%",
                    static_cast<double>(duty) * 100.0 / 1024.0);
    } else {
      std::snprintf(g_overlay.fan_str, sizeof(g_overlay.fan_str), "--%%");
    }
  }
}

bool overlay_structure_changed(const onion::Settings &a,
                               const onion::Settings &b) {
  return a.overlay_enabled != b.overlay_enabled ||
         a.overlay_background != b.overlay_background ||
         a.overlay_fps != b.overlay_fps || a.overlay_cpu != b.overlay_cpu ||
         a.all_cpu_usage != b.all_cpu_usage ||
         a.overlay_gpu != b.overlay_gpu || a.overlay_ram != b.overlay_ram ||
         a.overlay_ip != b.overlay_ip || a.overlay_fan != b.overlay_fan ||
         a.overlay_font_size != b.overlay_font_size ||
         a.overlay_pos != b.overlay_pos;
}

} // namespace

namespace onion::shellui {

void shellui_overlay_notify_rebuilt(const ShelluiOverlaySnapshot &snap) {
  g_overlay.built_gen = snap.generation;
  g_overlay.built_cfg = snap.settings;
  g_overlay.has_built_cfg = true;
  g_overlay.frames_until_update = 0;
  g_overlay.frames_until_fps = 0;
  if (!snap.settings.overlay_enabled ||
      (!snap.settings.overlay_cpu && !snap.settings.all_cpu_usage)) {
    g_overlay.cpu_sampler.reset();
  }
}

void shellui_overlay_teardown() {
  auto &ops = shellui_overlay_mono_ops();
  shellui_overlay_bar_cache().teardown(ops);
  ops.reset_cached_thunks();
  g_overlay = OverlaySessionState{};
}

} // namespace onion::shellui

void OnRender_Hook(MonoObject *instance) {
  auto &rt = onion::shellui::runtime();
  shellui_startup_on_render_tick();

  if (!shellui_hooks_are_ready() ||
      !onion::shellui::global_startup_coordinator().is_completed()) {
    if (rt.hooks.on_render)
      rt.hooks.on_render(instance);
    return;
  }

  /* Steady-state UI thread HomeUI reload (e.g. display-TID toggle). */
  (void)shellui_poll_home_reload();

  if (!g_overlay.inited) {
    if (g_overlay.frames_until_init > 0) {
      --g_overlay.frames_until_init;
    } else if (init_overlay_once()) {
      const ShelluiOverlaySnapshot init_snap = shellui_overlay_snapshot();
      g_overlay.last_gen = init_snap.generation;
      g_overlay.last_cfg = init_snap.settings;
      g_overlay.inited = true;
    }
    if (!g_overlay.inited) {
      if (rt.hooks.on_render)
        rt.hooks.on_render(instance);
      return;
    }
  }

  ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  if (snap.generation != 0 && snap.generation != g_overlay.last_gen) {
    shellui_sync_runtime_settings(snap.settings);
    if (g_overlay.last_cfg.display_tids != snap.settings.display_tids) {
      shellui_request_home_reload();
    }
    const onion::Settings &compare_cfg =
        g_overlay.has_built_cfg ? g_overlay.built_cfg : g_overlay.last_cfg;
    if (!g_overlay.has_built_cfg ||
        overlay_structure_changed(compare_cfg, snap.settings)) {
      rebuild_overlay_bar();
      snap = shellui_overlay_snapshot();
    } else {
      /* Alignment or order changed without recreating widgets; repack now. */
      g_overlay.frames_until_fps = 0;
    }
    g_overlay.last_gen = snap.generation;
    g_overlay.last_cfg = snap.settings;
  }

  const onion::Settings &cfg = snap.settings;
  if (cfg.overlay_enabled) {
    if (g_overlay.frames_until_update <= 0) {
      update_overlay_metrics(cfg);
      g_overlay.frames_until_update = kOverlayUpdateIntervalFrames;
    } else {
      --g_overlay.frames_until_update;
    }

    if (g_overlay.frames_until_fps <= 0) {
      if (cfg.overlay_fps)
        format_fps_text(g_overlay.fps_str, sizeof(g_overlay.fps_str));
      else
        g_overlay.fps_str[0] = '\0';

      const onion::shellui::OverlayBarMetricsInput metrics{
          .fps = cfg.overlay_fps ? g_overlay.fps_str : nullptr,
          .cpu_temp = (cfg.overlay_cpu || cfg.all_cpu_usage)
                          ? g_overlay.cpu_temp
                          : nullptr,
          .cpu_usage = (cfg.overlay_cpu || cfg.all_cpu_usage)
                           ? g_overlay.cpu_usage
                           : nullptr,
          .gpu_temp = cfg.overlay_gpu ? g_overlay.gpu_temp : nullptr,
          .gpu_usage = cfg.overlay_gpu ? g_overlay.gpu_usage : nullptr,
          .ram = cfg.overlay_ram ? g_overlay.ram_str : nullptr,
          .ip = cfg.overlay_ip ? g_overlay.ip_address : nullptr,
          .fan = cfg.overlay_fan ? g_overlay.fan_str : nullptr,
      };
      onion::shellui::shellui_overlay_bar_cache().apply_frame(
          cfg, snap.layout, metrics, onion::shellui::shellui_overlay_mono_ops());
      g_overlay.frames_until_fps = kFpsUpdateIntervalFrames;
    } else {
      --g_overlay.frames_until_fps;
    }
  } else {
    g_overlay.cpu_sampler.reset();
  }

  if (rt.hooks.on_render)
    rt.hooks.on_render(instance);

  /*
   * Application.Update lays out UI3.ProgressBar before it returns. The polls
   * write Progress plus a deepened OuterBarColor and InnerBarColor, then
   * Widget.LayoutIfNeeded so the fill width matches the percentage before present.
   * UpdateProgressPanel has no per-frame Progress writer of its own.
   */
  shellui_poll_cheat_progress();
  shellui_poll_plugin_progress();
}
