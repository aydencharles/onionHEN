/* Copyright (C) 2026 OnionHEN
 *
 * Internal ShellUI overlay runtime interface shared across widget factory,
 * OnRender tick, OnPress rebuild, and module teardown.
 */
#pragma once

#include "overlay_bar_state.hpp"
#include "shellui_types.hpp"

namespace onion::shellui {

/** Shared UI2 Mono adapter backed by cached compiled property setter thunks. */
struct OverlayMonoOps {
  uint32_t pin_gchandle(MonoObject *obj);
  void free_gchandle(uint32_t handle);
  void remove_from_parent(MonoObject *widget);
  void set_panel_x(MonoObject *panel, float value);
  void set_panel_y(MonoObject *panel, float value);
  void set_panel_width(MonoObject *panel, float value);
  void set_panel_height(MonoObject *panel, float value);
  void set_label_margin_top(MonoObject *label, float value);
  void set_label_width(MonoObject *label, float value);
  bool set_label_text(MonoObject *label, const char *text);
  void reset_cached_thunks();
};

OverlayBarCache &shellui_overlay_bar_cache();
OverlayMonoOps &shellui_overlay_mono_ops();

/** Create all currently enabled overlay segments in one pass (single UIFont). */
bool shellui_create_enabled_overlay_widgets(const ShelluiOverlaySnapshot &snap);

/** Notify the render loop that widgets were rebuilt for `snap`. */
void shellui_overlay_notify_rebuilt(const ShelluiOverlaySnapshot &snap);

/** Remove all overlay widgets, release GCHandles, and free heap sample banks. */
void shellui_overlay_teardown();

} // namespace onion::shellui
