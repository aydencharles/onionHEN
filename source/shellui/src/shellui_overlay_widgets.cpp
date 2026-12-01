/* Copyright (C) 2025 OnionHEN / LightningMods — P0 split.
 *
 * Horizontal monitor bar widget factory and UI2 compiled-setter cache:
 *   font_size from overlay.font_size (14/18/24), font_style=1 (Bold), font_weight=900
 *   per-metric label colors; values white
 *   bg_color=000000B4 (~70% black Panel)
 *   EnableThemedTextShadow, UI2.Panel Background*
 *
 * All created Panel/Label instances are rooted with mono_gchandle_new in
 * OverlayBarCache so steady-state OnRender updates never call FindWidgetByName.
 */

#include "external_symbols.hpp"
#include "hooked_funcs.hpp"
#include "ipc.hpp"
#include "overlay_runtime.hpp"
#include "shellui_runtime.hpp"
#include "shellui_state.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

bool resolve_root_dimensions(MonoObject *root, float *screen_w,
                             float *screen_h) {
  if (!root || !screen_w || !screen_h)
    return false;

  const OverlayLayout cached = shellui_overlay_snapshot().layout;
  if (std::isfinite(cached.screen_w) && std::isfinite(cached.screen_h) &&
      cached.screen_w > 1.0f && cached.screen_h > 1.0f) {
    *screen_w = cached.screen_w;
    *screen_h = cached.screen_h;
    return true;
  }

  MonoImage *pui = onion::shellui::runtime().mono.pui_img;
  MonoClass *widgetClass =
      pui ? mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Widget")
          : nullptr;
  if (!widgetClass)
    return false;

  const float width = Get_Property<float>(widgetClass, root, "Width");
  const float height = Get_Property<float>(widgetClass, root, "Height");
  if (!std::isfinite(width) || !std::isfinite(height) || width <= 1.0f ||
      height <= 1.0f)
    return false;

  LOG_DEBUG("overlay: RootWidget logical size %.1f x %.1f", width, height);
  *screen_w = width;
  *screen_h = height;
  return true;
}

namespace {

constexpr const char *kBgPanelName = "id_onion_overlay_bg";

constexpr int kFontStyle = 1;    /* 1 = Bold bit */
constexpr int kFontWeight = 900; /* CSS black */

/* Intra-segment X offsets from the segment origin. */
constexpr float kLbl = 0.0f;
constexpr float kVal0 = 46.0f;
constexpr float kVal1 = 102.0f;
constexpr float kIpVal = 34.0f;

/*
 * Per-group colors (RRGGBBAA -> linear 0..1).
 * Labels use group color; all values use white.
 */
constexpr float kCpuR = 102.0f / 255.0f, kCpuG = 1.0f, kCpuB = 102.0f / 255.0f;
constexpr float kGpuR = 179.0f / 255.0f, kGpuG = 102.0f / 255.0f, kGpuB = 1.0f;
constexpr float kMemR = 1.0f, kMemG = 179.0f / 255.0f, kMemB = 77.0f / 255.0f;
constexpr float kNetR = 128.0f / 255.0f, kNetG = 179.0f / 255.0f, kNetB = 1.0f;
constexpr float kFanR = 51.0f / 255.0f, kFanG = 224.0f / 255.0f, kFanB = 1.0f;
constexpr float kFpsR = 1.0f, kFpsG = 230.0f / 255.0f, kFpsB = 0.0f;
constexpr float kValR = 1.0f, kValG = 1.0f, kValB = 1.0f;
constexpr float kSepR = 0.75f, kSepG = 0.75f, kSepB = 0.75f;
constexpr float kBgR = 0.0f, kBgG = 0.0f, kBgB = 0.0f, kBgA = 180.0f / 255.0f;
constexpr float kA = 1.0f;

constexpr int kAlignLeft = 0;
constexpr int kAlignTop = 0;
constexpr float kInitialLabelWidth = 500.0f;

struct CachedUi2Thunks {
  using SetFloatFn = void (*)(MonoObject *, float);
  using SetStringFn = void (*)(MonoObject *, MonoString *);
  using RemoveFn = void (*)(MonoObject *);

  MonoImage *bound_pui = nullptr;
  SetFloatFn panel_x = nullptr;
  SetFloatFn panel_y = nullptr;
  SetFloatFn panel_w = nullptr;
  SetFloatFn panel_h = nullptr;
  SetFloatFn label_margin_top = nullptr;
  SetFloatFn label_w = nullptr;
  SetStringFn label_text = nullptr;
  RemoveFn widget_remove = nullptr;
};

CachedUi2Thunks g_ui2_thunks{};
onion::shellui::OverlayBarCache g_overlay_bar_cache{};
onion::shellui::OverlayMonoOps g_overlay_mono_ops{};

MonoDomain *current_domain() {
  MonoDomain *dom = mono_domain_get ? mono_domain_get() : nullptr;
  return dom ? dom : Root_Domain;
}

template <typename Fn>
Fn compile_property_setter(MonoClass *klass, const char *prop_name) {
  if (!klass || !mono_class_get_property_from_name ||
      !mono_property_get_set_method || !mono_compile_method)
    return nullptr;
  MonoProperty *prop = mono_class_get_property_from_name(klass, prop_name);
  MonoMethod *setter = prop ? mono_property_get_set_method(prop) : nullptr;
  const uint64_t addr = setter ? mono_compile_method(setter) : 0;
  return reinterpret_cast<Fn>(addr);
}

CachedUi2Thunks &ensure_ui2_thunks() {
  MonoImage *pui = onion::shellui::runtime().mono.pui_img;
  if (!pui || !mono_class_from_name)
    return g_ui2_thunks;

  if (g_ui2_thunks.bound_pui != pui) {
    g_ui2_thunks = {};
    g_ui2_thunks.bound_pui = pui;
  }

  if (!g_ui2_thunks.panel_x) {
    MonoClass *panel_cls =
        mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Panel");
    g_ui2_thunks.panel_x =
        compile_property_setter<CachedUi2Thunks::SetFloatFn>(panel_cls, "X");
    g_ui2_thunks.panel_y =
        compile_property_setter<CachedUi2Thunks::SetFloatFn>(panel_cls, "Y");
    g_ui2_thunks.panel_w =
        compile_property_setter<CachedUi2Thunks::SetFloatFn>(panel_cls,
                                                             "Width");
    g_ui2_thunks.panel_h =
        compile_property_setter<CachedUi2Thunks::SetFloatFn>(panel_cls,
                                                             "Height");
  }

  if (!g_ui2_thunks.label_text) {
    MonoClass *label_cls =
        mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Label");
    g_ui2_thunks.label_margin_top =
        compile_property_setter<CachedUi2Thunks::SetFloatFn>(label_cls,
                                                             "MarginTop");
    g_ui2_thunks.label_w =
        compile_property_setter<CachedUi2Thunks::SetFloatFn>(label_cls,
                                                             "Width");
    g_ui2_thunks.label_text =
        compile_property_setter<CachedUi2Thunks::SetStringFn>(label_cls,
                                                              "Text");
  }

  if (!g_ui2_thunks.widget_remove) {
    MonoClass *widget_cls =
        mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Widget");
    const uint64_t addr =
        Get_Address_of_Method(pui, widget_cls, "RemoveFromParent", 0);
    g_ui2_thunks.widget_remove =
        reinterpret_cast<CachedUi2Thunks::RemoveFn>(addr);
  }

  return g_ui2_thunks;
}

void push_label(std::vector<WidgetConfig> &out, const char *id, float x,
                float y, const char *text, float r, float g, float b) {
  out.push_back({id, x, y, text, kAlignLeft, r, g, b, kA});
}

void append_sep(std::vector<WidgetConfig> &out, const char *id, float x,
                float y) {
  push_label(out, id, x, y, "|", kSepR, kSepG, kSepB);
}

void append_fps(std::vector<WidgetConfig> &out, const OverlayLayout &layout) {
  const float x = layout.overlay_fps_x;
  const float y = layout.overlay_fps_y;
  push_label(out, "id_fps_label", x + kLbl, y, "FPS", kFpsR, kFpsG, kFpsB);
  push_label(out, "id_fps_value", x + kVal0, y, "--", kValR, kValG, kValB);
  append_sep(out, "id_fps_sep", x + kVal0 + 56.0f, y);
}

void append_cpu(std::vector<WidgetConfig> &out, const OverlayLayout &layout) {
  const float x = layout.overlay_cpu_x;
  const float y = layout.overlay_cpu_y;
  push_label(out, "id_cpu_label", x + kLbl, y, "CPU", kCpuR, kCpuG, kCpuB);
  push_label(out, "id_cpu_temp_value", x + kVal0, y, "--C", kValR, kValG,
             kValB);
  push_label(out, "id_cpu_usage_value", x + kVal1, y, "--%", kValR, kValG,
             kValB);
  append_sep(out, "id_cpu_sep", x + kVal1 + 56.0f, y);
}

void append_gpu(std::vector<WidgetConfig> &out, const OverlayLayout &layout) {
  const float x = layout.overlay_gpu_x;
  const float y = layout.overlay_gpu_y;
  push_label(out, "id_gpu_label", x + kLbl, y, "GPU", kGpuR, kGpuG, kGpuB);
  push_label(out, "id_gpu_temp_value", x + kVal0, y, "--C", kValR, kValG,
             kValB);
  push_label(out, "id_gpu_usage_value", x + kVal1, y, "--%", kValR, kValG,
             kValB);
  append_sep(out, "id_gpu_sep", x + kVal1 + 56.0f, y);
}

void append_ram(std::vector<WidgetConfig> &out, const OverlayLayout &layout) {
  const float x = layout.overlay_ram_x;
  const float y = layout.overlay_ram_y;
  push_label(out, "id_ram_label", x + kLbl, y, "RAM", kMemR, kMemG, kMemB);
  push_label(out, "id_ram_value", x + kVal0, y, "---- MB", kValR, kValG, kValB);
  append_sep(out, "id_ram_sep", x + kVal0 + 80.0f, y);
}

void append_ip(std::vector<WidgetConfig> &out, const OverlayLayout &layout) {
  const float x = layout.overlay_ip_x;
  const float y = layout.overlay_ip_y;
  push_label(out, "id_ip_label", x + kLbl, y, "IP", kNetR, kNetG, kNetB);
  push_label(out, "id_ip_value", x + kIpVal, y, "---.---.---.---", kValR, kValG,
             kValB);
  append_sep(out, "id_ip_sep", x + kIpVal + 160.0f, y);
}

void append_fan(std::vector<WidgetConfig> &out, const OverlayLayout &layout) {
  const float x = layout.overlay_fan_x;
  const float y = layout.overlay_fan_y;
  push_label(out, "id_fan_label", x + kLbl, y, "FAN", kFanR, kFanG, kFanB);
  push_label(out, "id_fan_value", x + kVal0, y, "--%", kValR, kValG, kValB);
  append_sep(out, "id_fan_sep", x + kVal0 + 56.0f, y);
}

MonoObject *find_root_widget() {
  auto &rt = onion::shellui::runtime();
  if (!rt.mono.pui_img || !rt.game_scene())
    return nullptr;
  return Get_Property<MonoObject *>(rt.mono.pui_img, "Sce.PlayStation.PUI.UI2",
                                    "Scene", rt.game_scene(), "RootWidget");
}

void remove_orphan_by_name(MonoObject *root, const char *name) {
  MonoImage *pui = onion::shellui::runtime().mono.pui_img;
  MonoDomain *dom = current_domain();
  if (!root || !name || !pui || !dom || !mono_string_new)
    return;
  MonoClass *widgetClass =
      mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Widget");
  MonoObject *child = Invoke<MonoObject *>(
      pui, widgetClass, root, "FindWidgetByName", mono_string_new(dom, name));
  if (child)
    g_overlay_mono_ops.remove_from_parent(child);
}

void cold_sweep_orphan_widgets() {
  MonoObject *root = find_root_widget();
  if (!root)
    return;
  remove_orphan_by_name(root, kBgPanelName);
  for (const auto &meta : onion::shellui::kOverlaySlotTable) {
    remove_orphan_by_name(root, meta.cell_name);
    remove_orphan_by_name(root, meta.label_name);
  }
}

MonoObject *create_metric_cell(MonoObject *root, const char *cell_name, float x,
                               const OverlayLayout &layout) {
  MonoImage *pui = onion::shellui::runtime().mono.pui_img;
  MonoDomain *dom = current_domain();
  if (!pui || !dom || !mono_string_new)
    return nullptr;

  MonoClass *panelClass =
      mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Panel");
  if (!panelClass)
    return nullptr;

  MonoObject *cell = New_Object(panelClass);
  if (!cell)
    return nullptr;
  mono_runtime_object_init(cell);

  Set_Property(panelClass, cell, "Name", mono_string_new(dom, cell_name));
  Set_Property(panelClass, cell, "X", x);
  Set_Property(panelClass, cell, "Y", layout.bar_y);
  Set_Property(panelClass, cell, "Width", kInitialLabelWidth);
  Set_Property(panelClass, cell, "Height", layout.bar_h);
  Set_Property(panelClass, cell, "BackgroundVisibility", false);
  Widget_Append_Child(root, cell);
  return cell;
}

void ensure_bg_panel(MonoObject *root, const ShelluiOverlaySnapshot &snap) {
  if (!root)
    return;

  const onion::Settings &cfg = snap.settings;
  const OverlayLayout &layout = snap.layout;
  const bool any =
      cfg.overlay_enabled && cfg.overlay_background &&
      (cfg.overlay_cpu || cfg.all_cpu_usage || cfg.overlay_gpu ||
       cfg.overlay_ram || cfg.overlay_ip || cfg.overlay_fps || cfg.overlay_fan);
  if (!any) {
    g_overlay_bar_cache.release_bg_panel(g_overlay_mono_ops);
    return;
  }

  if (g_overlay_bar_cache.has_bg_panel()) {
    MonoObject *existing = g_overlay_bar_cache.bg_panel_object();
    g_overlay_mono_ops.set_panel_x(existing, 0.0f);
    g_overlay_mono_ops.set_panel_y(existing, layout.bar_y);
    g_overlay_mono_ops.set_panel_width(existing, layout.bar_w);
    g_overlay_mono_ops.set_panel_height(existing, layout.bar_h);
    return;
  }

  MonoImage *pui = onion::shellui::runtime().mono.pui_img;
  MonoDomain *dom = current_domain();
  MonoClass *panelClass =
      pui ? mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Panel")
          : nullptr;
  if (!panelClass || !dom || !mono_string_new) {
    LOG_ERROR("overlay: UI2.Panel class missing — no bg bar");
    return;
  }

  MonoObject *panel = New_Object(panelClass);
  if (!panel) {
    LOG_ERROR("overlay: failed to alloc Panel");
    return;
  }
  mono_runtime_object_init(panel);

  Set_Property(panelClass, panel, "Name", mono_string_new(dom, kBgPanelName));
  Set_Property(panelClass, panel, "X", 0.0f);
  Set_Property(panelClass, panel, "Y", layout.bar_y);
  Set_Property(panelClass, panel, "Width", layout.bar_w);
  Set_Property(panelClass, panel, "Height", layout.bar_h);

  MonoObject *bg = CreateUIColor(kBgR, kBgG, kBgB, kBgA);
  if (bg)
    Set_Property_Invoke(panelClass, panel, "BackgroundColor", bg);

  Set_Property(panelClass, panel, "BackgroundVisibility", true);
  Set_Property(panelClass, panel, "BackgroundOpacity", 1.0f);
  Set_Property(panelClass, panel, "BackgroundStyle", 1);

  Widget_Append_Child(root, panel);
  if (!g_overlay_bar_cache.bind_bg_panel(panel, g_overlay_mono_ops)) {
    g_overlay_mono_ops.remove_from_parent(panel);
  }
}

bool create_configs_on_root(MonoObject *root,
                            const ShelluiOverlaySnapshot &snap,
                            const std::vector<WidgetConfig> &configs) {
  if (!root || !g_overlay_bar_cache.bind_root(root, g_overlay_mono_ops))
    return false;

  ensure_bg_panel(root, snap);
  if (configs.empty())
    return true;

  MonoImage *pui = onion::shellui::runtime().mono.pui_img;
  MonoClass *labelClass =
      pui ? mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Label")
          : nullptr;
  if (!labelClass)
    return false;

  MonoObject *bar_font = CreateUIFont(
      onion::overlay_font_pt(snap.settings.overlay_font_size), kFontStyle,
      kFontWeight);
  if (!bar_font)
    return false;

  bool created_all = true;
  for (const auto &config : configs) {
    onion::shellui::OverlaySlot slot = onion::shellui::OverlaySlot::Count;
    if (!onion::shellui::overlay_slot_from_name(config.id, &slot)) {
      created_all = false;
      continue;
    }

    MonoObject *cell = create_metric_cell(
        root, onion::shellui::overlay_slot_cell_name(slot), config.x,
        snap.layout);
    if (!cell) {
      created_all = false;
      continue;
    }

    MonoObject *label =
        CreateLabel(config.id, 0.0f, snap.layout.label_margin_top, config.text,
                    bar_font, config.bold, kAlignTop, config.r, config.g,
                    config.b, config.a);
    if (!label) {
      g_overlay_mono_ops.remove_from_parent(cell);
      created_all = false;
      continue;
    }

    Set_Property(labelClass, label, "Width", kInitialLabelWidth);
    Widget_Append_Child(cell, label);

    if (!g_overlay_bar_cache.bind_slot(slot, cell, label, config.text,
                                       g_overlay_mono_ops)) {
      g_overlay_mono_ops.remove_from_parent(cell);
      created_all = false;
    }
  }
  return created_all;
}

} // namespace

namespace onion::shellui {

uint32_t OverlayMonoOps::pin_gchandle(MonoObject *obj) {
  return (obj && mono_gchandle_new) ? mono_gchandle_new(obj, /*pinned=*/1) : 0;
}

void OverlayMonoOps::free_gchandle(uint32_t handle) {
  if (handle && mono_gchandle_free)
    mono_gchandle_free(handle);
}

void OverlayMonoOps::remove_from_parent(MonoObject *widget) {
  if (!widget)
    return;
  auto &thunks = ensure_ui2_thunks();
  if (thunks.widget_remove)
    thunks.widget_remove(widget);
}

void OverlayMonoOps::set_panel_x(MonoObject *panel, float value) {
  auto &thunks = ensure_ui2_thunks();
  if (panel && thunks.panel_x)
    thunks.panel_x(panel, value);
}

void OverlayMonoOps::set_panel_y(MonoObject *panel, float value) {
  auto &thunks = ensure_ui2_thunks();
  if (panel && thunks.panel_y)
    thunks.panel_y(panel, value);
}

void OverlayMonoOps::set_panel_width(MonoObject *panel, float value) {
  auto &thunks = ensure_ui2_thunks();
  if (panel && thunks.panel_w)
    thunks.panel_w(panel, value);
}

void OverlayMonoOps::set_panel_height(MonoObject *panel, float value) {
  auto &thunks = ensure_ui2_thunks();
  if (panel && thunks.panel_h)
    thunks.panel_h(panel, value);
}

void OverlayMonoOps::set_label_margin_top(MonoObject *label, float value) {
  auto &thunks = ensure_ui2_thunks();
  if (label && thunks.label_margin_top)
    thunks.label_margin_top(label, value);
}

void OverlayMonoOps::set_label_width(MonoObject *label, float value) {
  auto &thunks = ensure_ui2_thunks();
  if (label && thunks.label_w)
    thunks.label_w(label, value);
}

bool OverlayMonoOps::set_label_text(MonoObject *label, const char *text) {
  if (!label || !text || !mono_string_new)
    return false;
  auto &thunks = ensure_ui2_thunks();
  if (!thunks.label_text)
    return false;
  MonoDomain *dom = current_domain();
  if (!dom)
    return false;
  MonoString *str = mono_string_new(dom, text);
  if (!str)
    return false;
  thunks.label_text(label, str);
  return true;
}

void OverlayMonoOps::reset_cached_thunks() { g_ui2_thunks = {}; }

OverlayBarCache &shellui_overlay_bar_cache() { return g_overlay_bar_cache; }

OverlayMonoOps &shellui_overlay_mono_ops() { return g_overlay_mono_ops; }

bool shellui_create_enabled_overlay_widgets(
    const ShelluiOverlaySnapshot &snap) {
  const onion::Settings &cfg = snap.settings;
  if (!cfg.overlay_enabled)
    return true;

  MonoObject *root = find_root_widget();
  float screen_w = 0.0f;
  float screen_h = 0.0f;
  if (!resolve_root_dimensions(root, &screen_w, &screen_h))
    return false;

  apply_overlay_layout(screen_w, screen_h);
  const ShelluiOverlaySnapshot refreshed = shellui_overlay_snapshot();
  if (!refreshed.settings.overlay_enabled)
    return true;

  std::vector<WidgetConfig> configs;
  configs.reserve(kOverlaySlotCount);
  if (refreshed.settings.overlay_fps)
    append_fps(configs, refreshed.layout);
  if (refreshed.settings.overlay_cpu || refreshed.settings.all_cpu_usage)
    append_cpu(configs, refreshed.layout);
  if (refreshed.settings.overlay_gpu)
    append_gpu(configs, refreshed.layout);
  if (refreshed.settings.overlay_ram)
    append_ram(configs, refreshed.layout);
  if (refreshed.settings.overlay_ip)
    append_ip(configs, refreshed.layout);
  if (refreshed.settings.overlay_fan)
    append_fan(configs, refreshed.layout);

  return create_configs_on_root(root, refreshed, configs);
}

} // namespace onion::shellui

void RemoveGameWidget(RemoveWidget widget) {
  using onion::shellui::OverlaySlot;
  auto release_list = [](std::initializer_list<OverlaySlot> list) {
    for (OverlaySlot s : list)
      g_overlay_bar_cache.release_slot(s, g_overlay_mono_ops);
  };

  switch (widget) {
  case REMOVE_GPU_OVERLAY:
    release_list({OverlaySlot::GpuTempValue, OverlaySlot::GpuUsageValue,
                  OverlaySlot::GpuLabel, OverlaySlot::GpuSep});
    break;
  case REMOVE_CPU_OVERLAY:
    release_list({OverlaySlot::CpuLabel, OverlaySlot::CpuTempValue,
                  OverlaySlot::CpuUsageValue, OverlaySlot::CpuSep});
    break;
  case REMOVE_RAM_OVERLAY:
    release_list(
        {OverlaySlot::RamLabel, OverlaySlot::RamValue, OverlaySlot::RamSep});
    break;
  case REMOVE_IP_OVERLAY:
    release_list(
        {OverlaySlot::IpLabel, OverlaySlot::IpValue, OverlaySlot::IpSep});
    break;
  case REMOVE_FAN_OVERLAY:
    release_list(
        {OverlaySlot::FanLabel, OverlaySlot::FanValue, OverlaySlot::FanSep});
    break;
  case REMOVE_FPS_OVERLAY:
    release_list(
        {OverlaySlot::FpsLabel, OverlaySlot::FpsValue, OverlaySlot::FpsSep});
    break;
  case REMOVE_ALL_OVERLAYS:
    g_overlay_bar_cache.release_all_widgets(g_overlay_mono_ops);
    if (g_overlay_bar_cache.consume_cold_sweep_needed())
      cold_sweep_orphan_widgets();
    break;
  }
}

bool CreateGameWidget(CreateWidget widget) {
  if (!shellui_settings().overlay_enabled)
    return true;

  MonoObject *root = find_root_widget();
  float screen_w = 0.0f;
  float screen_h = 0.0f;
  if (!resolve_root_dimensions(root, &screen_w, &screen_h))
    return false;

  apply_overlay_layout(screen_w, screen_h);
  const ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  if (!snap.settings.overlay_enabled)
    return true;

  std::vector<WidgetConfig> configs;
  configs.reserve(onion::shellui::kOverlaySlotCount);
  switch (widget) {
  case CREATE_GPU_OVERLAY:
    append_gpu(configs, snap.layout);
    break;
  case CREATE_CPU_OVERLAY:
    append_cpu(configs, snap.layout);
    break;
  case CREATE_RAM_OVERLAY:
    append_ram(configs, snap.layout);
    break;
  case CREATE_IP_OVERLAY:
    append_ip(configs, snap.layout);
    break;
  case CREATE_FAN_OVERLAY:
    append_fan(configs, snap.layout);
    break;
  case CREATE_FPS_OVERLAY:
    append_fps(configs, snap.layout);
    break;
  case CREATE_ALL_OVERLAYS:
    append_fps(configs, snap.layout);
    append_cpu(configs, snap.layout);
    append_gpu(configs, snap.layout);
    append_ram(configs, snap.layout);
    append_ip(configs, snap.layout);
    append_fan(configs, snap.layout);
    break;
  }

  return create_configs_on_root(root, snap, configs);
}
