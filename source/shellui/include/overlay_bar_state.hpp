/* Copyright (C) 2026 OnionHEN
 *
 * GCHandle-rooted widget cache and zero-allocation differential layout/text
 * planner for the ShellUI performance monitor bar.
 */
#pragma once

#include "monodef.h"
#include "overlay_layout.hpp"
#include "overlay_text_metrics.hpp"

#include <onion/settings.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace onion::shellui {

/** Pinned Mono reference handle (same lifetime contract as plugin_progress). */
struct BoundWidget {
  MonoObject *object = nullptr;
  uint32_t handle = 0;
};

enum class OverlaySlot : uint8_t {
  FpsLabel = 0,
  FpsValue,
  FpsSep,
  CpuLabel,
  CpuTempValue,
  CpuUsageValue,
  CpuSep,
  GpuLabel,
  GpuTempValue,
  GpuUsageValue,
  GpuSep,
  RamLabel,
  RamValue,
  RamSep,
  IpLabel,
  IpValue,
  IpSep,
  FanLabel,
  FanValue,
  FanSep,
  Count
};

inline constexpr std::size_t kOverlaySlotCount =
    static_cast<std::size_t>(OverlaySlot::Count);

struct OverlaySlotMeta {
  OverlaySlot slot;
  const char *label_name;
  const char *cell_name;
};

inline constexpr std::array<OverlaySlotMeta, kOverlaySlotCount>
    kOverlaySlotTable = {{
        {OverlaySlot::FpsLabel, "id_fps_label", "id_fps_label_cell"},
        {OverlaySlot::FpsValue, "id_fps_value", "id_fps_value_cell"},
        {OverlaySlot::FpsSep, "id_fps_sep", "id_fps_sep_cell"},
        {OverlaySlot::CpuLabel, "id_cpu_label", "id_cpu_label_cell"},
        {OverlaySlot::CpuTempValue, "id_cpu_temp_value",
         "id_cpu_temp_value_cell"},
        {OverlaySlot::CpuUsageValue, "id_cpu_usage_value",
         "id_cpu_usage_value_cell"},
        {OverlaySlot::CpuSep, "id_cpu_sep", "id_cpu_sep_cell"},
        {OverlaySlot::GpuLabel, "id_gpu_label", "id_gpu_label_cell"},
        {OverlaySlot::GpuTempValue, "id_gpu_temp_value",
         "id_gpu_temp_value_cell"},
        {OverlaySlot::GpuUsageValue, "id_gpu_usage_value",
         "id_gpu_usage_value_cell"},
        {OverlaySlot::GpuSep, "id_gpu_sep", "id_gpu_sep_cell"},
        {OverlaySlot::RamLabel, "id_ram_label", "id_ram_label_cell"},
        {OverlaySlot::RamValue, "id_ram_value", "id_ram_value_cell"},
        {OverlaySlot::RamSep, "id_ram_sep", "id_ram_sep_cell"},
        {OverlaySlot::IpLabel, "id_ip_label", "id_ip_label_cell"},
        {OverlaySlot::IpValue, "id_ip_value", "id_ip_value_cell"},
        {OverlaySlot::IpSep, "id_ip_sep", "id_ip_sep_cell"},
        {OverlaySlot::FanLabel, "id_fan_label", "id_fan_label_cell"},
        {OverlaySlot::FanValue, "id_fan_value", "id_fan_value_cell"},
        {OverlaySlot::FanSep, "id_fan_sep", "id_fan_sep_cell"},
    }};

inline constexpr const char *overlay_slot_label_name(OverlaySlot slot) {
  const auto idx = static_cast<std::size_t>(slot);
  return idx < kOverlaySlotCount ? kOverlaySlotTable[idx].label_name : "";
}

inline constexpr const char *overlay_slot_cell_name(OverlaySlot slot) {
  const auto idx = static_cast<std::size_t>(slot);
  return idx < kOverlaySlotCount ? kOverlaySlotTable[idx].cell_name : "";
}

inline bool overlay_slot_from_name(std::string_view name, OverlaySlot *out) {
  for (const auto &meta : kOverlaySlotTable) {
    if (name == meta.label_name) {
      if (out)
        *out = meta.slot;
      return true;
    }
  }
  return false;
}

struct OverlaySlotLayout {
  float x = onion::overlay::kOffscreen;
  float y = 0.0f;
  float width = 0.0f;
  float height = 0.0f;
  float margin_top = 0.0f;

  bool operator==(const OverlaySlotLayout &) const = default;
};

struct OverlayBarMetricsInput {
  const char *fps = nullptr;
  const char *cpu_temp = nullptr;
  const char *cpu_usage = nullptr;
  const char *gpu_temp = nullptr;
  const char *gpu_usage = nullptr;
  const char *ram = nullptr;
  const char *ip = nullptr;
  const char *fan = nullptr;
};

struct OverlaySlotEntry {
  BoundWidget cell{};
  BoundWidget label{};
  bool bound = false;
  bool has_layout = false;
  OverlaySlotLayout applied_layout{};
  bool has_text = false;
  char applied_text[128] = {};
};

class OverlayBarCache {
public:
  template <typename Ops>
  bool bind_root(MonoObject *root, Ops &ops) {
    if (!root)
      return false;
    if (root_widget_.object == root && root_widget_.handle != 0)
      return true;
    release_handle(root_widget_, ops);
    return pin_handle(root_widget_, root, ops);
  }

  MonoObject *root_object() const { return root_widget_.object; }

  bool has_bg_panel() const { return bg_panel_.object != nullptr; }
  MonoObject *bg_panel_object() const { return bg_panel_.object; }

  template <typename Ops>
  bool bind_bg_panel(MonoObject *panel, Ops &ops) {
    if (!panel)
      return false;
    if (bg_panel_.object == panel && bg_panel_.handle != 0)
      return true;
    release_bg_panel(ops);
    return pin_handle(bg_panel_, panel, ops);
  }

  template <typename Ops>
  void release_bg_panel(Ops &ops) {
    if (bg_panel_.object)
      ops.remove_from_parent(bg_panel_.object);
    release_handle(bg_panel_, ops);
  }

  template <typename Ops>
  bool bind_slot(OverlaySlot slot, MonoObject *cell, MonoObject *label,
                 const char *initial_text, Ops &ops) {
    const auto idx = static_cast<std::size_t>(slot);
    if (idx >= kOverlaySlotCount || !cell || !label)
      return false;

    release_slot(slot, ops);
    OverlaySlotEntry &entry = slots_[idx];
    if (!pin_handle(entry.cell, cell, ops) ||
        !pin_handle(entry.label, label, ops)) {
      release_handle(entry.label, ops);
      release_handle(entry.cell, ops);
      return false;
    }

    entry.bound = true;
    entry.has_layout = false;
    entry.applied_layout = {};
    if (initial_text) {
      std::snprintf(entry.applied_text, sizeof(entry.applied_text), "%s",
                    initial_text);
      entry.has_text = true;
    } else {
      entry.applied_text[0] = '\0';
      entry.has_text = false;
    }
    return true;
  }

  bool is_slot_bound(OverlaySlot slot) const {
    const auto idx = static_cast<std::size_t>(slot);
    return idx < kOverlaySlotCount && slots_[idx].bound;
  }

  const OverlaySlotEntry *slot_entry(OverlaySlot slot) const {
    const auto idx = static_cast<std::size_t>(slot);
    return idx < kOverlaySlotCount ? &slots_[idx] : nullptr;
  }

  template <typename Ops>
  void release_slot(OverlaySlot slot, Ops &ops) {
    const auto idx = static_cast<std::size_t>(slot);
    if (idx >= kOverlaySlotCount)
      return;
    OverlaySlotEntry &entry = slots_[idx];
    if (entry.cell.object) {
      ops.remove_from_parent(entry.cell.object);
    } else if (entry.label.object) {
      ops.remove_from_parent(entry.label.object);
    }
    release_handle(entry.label, ops);
    release_handle(entry.cell, ops);
    entry = OverlaySlotEntry{};
  }

  template <typename Ops>
  void release_all_widgets(Ops &ops) {
    for (std::size_t i = 0; i < kOverlaySlotCount; ++i)
      release_slot(static_cast<OverlaySlot>(i), ops);
    release_bg_panel(ops);
  }

  template <typename Ops>
  void teardown(Ops &ops) {
    release_all_widgets(ops);
    release_handle(root_widget_, ops);
    cold_swept_ = false;
  }

  bool consume_cold_sweep_needed() {
    if (cold_swept_)
      return false;
    cold_swept_ = true;
    return true;
  }

  /**
   * Pack active metric pieces horizontally and push only changed geometry/text
   * to pinned UI2 Panel/Label objects. Steady-state frames allocate 0 bytes on
   * both the native heap and the Mono managed heap.
   */
  template <typename Ops>
  void apply_frame(const onion::Settings &cfg,
                   const onion::overlay::Layout &layout,
                   const OverlayBarMetricsInput &metrics, Ops &ops) {
    if (layout.bar_w <= 1.0f)
      return;

    const float font_pt =
        static_cast<float>(onion::overlay_font_pt(cfg.overlay_font_size));
    const float scale = font_pt / onion::overlay::kRefFontSize;
    const float pair_gap = 8.0f * scale;
    const float val_gap = 10.0f * scale;
    const float sep_gap = 10.0f * scale;
    const float after_sep = 16.0f * scale;

    struct GroupSpec {
      bool on = false;
      OverlaySlot slot_l = OverlaySlot::Count;
      const char *lab = nullptr;
      OverlaySlot slot_v0 = OverlaySlot::Count;
      const char *v0 = nullptr;
      OverlaySlot slot_v1 = OverlaySlot::Count;
      const char *v1 = nullptr;
      OverlaySlot slot_sep = OverlaySlot::Count;
    };

    auto non_empty = [](const char *s) { return s && s[0] != '\0'; };

    GroupSpec specs[onion::kOverlayMetricCount]{};
    specs[onion::kOverlayMetricFps] = {
        cfg.overlay_enabled && cfg.overlay_fps && non_empty(metrics.fps),
        OverlaySlot::FpsLabel,
        "FPS",
        OverlaySlot::FpsValue,
        metrics.fps,
        OverlaySlot::Count,
        nullptr,
        OverlaySlot::FpsSep,
    };
    specs[onion::kOverlayMetricCpu] = {
        cfg.overlay_enabled && (cfg.overlay_cpu || cfg.all_cpu_usage) &&
            non_empty(metrics.cpu_temp),
        OverlaySlot::CpuLabel,
        "CPU",
        OverlaySlot::CpuTempValue,
        metrics.cpu_temp,
        OverlaySlot::CpuUsageValue,
        metrics.cpu_usage,
        OverlaySlot::CpuSep,
    };
    specs[onion::kOverlayMetricGpu] = {
        cfg.overlay_enabled && cfg.overlay_gpu && non_empty(metrics.gpu_temp),
        OverlaySlot::GpuLabel,
        "GPU",
        OverlaySlot::GpuTempValue,
        metrics.gpu_temp,
        OverlaySlot::GpuUsageValue,
        metrics.gpu_usage,
        OverlaySlot::GpuSep,
    };
    specs[onion::kOverlayMetricMemory] = {
        cfg.overlay_enabled && cfg.overlay_ram && non_empty(metrics.ram),
        OverlaySlot::RamLabel,
        "RAM",
        OverlaySlot::RamValue,
        metrics.ram,
        OverlaySlot::Count,
        nullptr,
        OverlaySlot::RamSep,
    };
    specs[onion::kOverlayMetricIp] = {
        cfg.overlay_enabled && cfg.overlay_ip && non_empty(metrics.ip),
        OverlaySlot::IpLabel,
        "IP",
        OverlaySlot::IpValue,
        metrics.ip,
        OverlaySlot::Count,
        nullptr,
        OverlaySlot::IpSep,
    };
    specs[onion::kOverlayMetricFan] = {
        cfg.overlay_enabled && cfg.overlay_fan && non_empty(metrics.fan),
        OverlaySlot::FanLabel,
        "FAN",
        OverlaySlot::FanValue,
        metrics.fan,
        OverlaySlot::Count,
        nullptr,
        OverlaySlot::FanSep,
    };

    auto order = cfg.overlay_order;
    onion::overlay_normalize_order(order);

    GroupSpec groups[onion::kOverlayMetricCount]{};
    int ng = 0;
    for (int metric : order) {
      if (metric < 0 || metric >= onion::kOverlayMetricCount)
        continue;
      if (!specs[metric].on)
        continue;
      groups[ng++] = specs[metric];
    }

    struct Piece {
      OverlaySlot slot = OverlaySlot::Count;
      const char *text = nullptr;
      float width = 0.0f;
      bool is_label = false;
      bool is_sep = false;
    };

    std::array<Piece, kOverlaySlotCount> pieces{};
    std::size_t piece_count = 0;

    for (int g = 0; g < ng; ++g) {
      const GroupSpec &gs = groups[g];
      pieces[piece_count++] = {
          gs.slot_l, gs.lab,
          onion::overlay::estimate_text_width(gs.lab, font_pt), true, false};
      pieces[piece_count++] = {
          gs.slot_v0, gs.v0,
          onion::overlay::estimate_text_width(gs.v0, font_pt), false, false};
      if (gs.slot_v1 != OverlaySlot::Count && non_empty(gs.v1)) {
        pieces[piece_count++] = {
            gs.slot_v1, gs.v1,
            onion::overlay::estimate_text_width(gs.v1, font_pt), false, false};
      }
      if (g + 1 < ng) {
        pieces[piece_count++] = {
            gs.slot_sep, "|",
            onion::overlay::estimate_text_width("|", font_pt), false, true};
      }
    }

    auto gap_after = [&](std::size_t i) -> float {
      if (i + 1 >= piece_count)
        return 0.0f;
      if (pieces[i].is_label)
        return pair_gap;
      if (pieces[i].is_sep)
        return after_sep;
      if (pieces[i + 1].is_sep)
        return sep_gap;
      if (pieces[i + 1].is_label)
        return after_sep;
      return val_gap;
    };

    std::array<OverlaySlotLayout, kOverlaySlotCount> desired_layouts{};
    std::array<const char *, kOverlaySlotCount> desired_texts{};
    for (std::size_t i = 0; i < kOverlaySlotCount; ++i) {
      desired_layouts[i] = {
          onion::overlay::kOffscreen, layout.bar_y, 0.0f, layout.bar_h,
          layout.label_margin_top,
      };
      desired_texts[i] = nullptr;
    }

    if (piece_count > 0) {
      float total = 0.0f;
      for (std::size_t i = 0; i < piece_count; ++i) {
        total += pieces[i].width;
        total += gap_after(i);
      }

      float x = onion::overlay::pack_origin(
          layout.bar_w, total,
          onion::overlay::bar_align_from_value(cfg.overlay_align)) +
          static_cast<float>(cfg.overlay_offset_x);
      for (std::size_t i = 0; i < piece_count; ++i) {
        const auto slot_idx = static_cast<std::size_t>(pieces[i].slot);
        if (slot_idx < kOverlaySlotCount) {
          desired_layouts[slot_idx] = {
              x,
              layout.bar_y,
              pieces[i].width,
              layout.bar_h,
              layout.label_margin_top,
          };
          desired_texts[slot_idx] = pieces[i].text;
        }
        x += pieces[i].width + gap_after(i);
      }
    }

    for (std::size_t i = 0; i < kOverlaySlotCount; ++i) {
      OverlaySlotEntry &entry = slots_[i];
      if (!entry.bound)
        continue;

      const OverlaySlotLayout &target = desired_layouts[i];
      if (!entry.has_layout || entry.applied_layout != target) {
        apply_slot_layout(entry, target, ops);
        entry.applied_layout = target;
        entry.has_layout = true;
      }

      const char *text = desired_texts[i];
      if (text && (!entry.has_text ||
                   std::strcmp(entry.applied_text, text) != 0)) {
        if (ops.set_label_text(entry.label.object, text)) {
          std::snprintf(entry.applied_text, sizeof(entry.applied_text), "%s",
                        text);
          entry.has_text = true;
        }
      }
    }
  }

private:
  template <typename Ops>
  static bool pin_handle(BoundWidget &bound, MonoObject *object, Ops &ops) {
    if (!object)
      return false;
    const uint32_t handle = ops.pin_gchandle(object);
    if (!handle)
      return false;
    bound.object = object;
    bound.handle = handle;
    return true;
  }

  template <typename Ops>
  static void release_handle(BoundWidget &bound, Ops &ops) {
    if (bound.handle)
      ops.free_gchandle(bound.handle);
    bound = {};
  }

  template <typename Ops>
  static void apply_slot_layout(OverlaySlotEntry &entry,
                                const OverlaySlotLayout &target, Ops &ops) {
    const bool first = !entry.has_layout;
    if (entry.cell.object) {
      if (first || entry.applied_layout.x != target.x)
        ops.set_panel_x(entry.cell.object, target.x);
      if (first || entry.applied_layout.y != target.y)
        ops.set_panel_y(entry.cell.object, target.y);
      if (first || entry.applied_layout.width != target.width)
        ops.set_panel_width(entry.cell.object, target.width);
      if (first || entry.applied_layout.height != target.height)
        ops.set_panel_height(entry.cell.object, target.height);
    }
    if (entry.label.object) {
      if (first || entry.applied_layout.margin_top != target.margin_top)
        ops.set_label_margin_top(entry.label.object, target.margin_top);
      if (first || entry.applied_layout.width != target.width)
        ops.set_label_width(entry.label.object, target.width);
    }
  }

  BoundWidget root_widget_{};
  BoundWidget bg_panel_{};
  std::array<OverlaySlotEntry, kOverlaySlotCount> slots_{};
  bool cold_swept_ = false;
};

} // namespace onion::shellui
