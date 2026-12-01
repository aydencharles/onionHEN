/* Host unit tests for OverlayBarCache GCHandle lifecycle and 0-alloc steady state. */
#include "test_harness.h"

#include "overlay_bar_state.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace {

using onion::shellui::OverlayBarCache;
using onion::shellui::OverlayBarMetricsInput;
using onion::shellui::OverlaySlot;

struct FakeMonoObject {
  const char *tag = "";
  float x = 0.0f;
  float y = 0.0f;
  float width = 0.0f;
  float height = 0.0f;
  float margin_top = 0.0f;
  std::string text;
  bool removed = false;
};

struct RecordingOverlayOps {
  uint32_t next_handle = 100;
  std::map<uint32_t, MonoObject *> active_handles;
  int pin_calls = 0;
  int free_calls = 0;
  int remove_calls = 0;
  int panel_x_calls = 0;
  int panel_y_calls = 0;
  int panel_w_calls = 0;
  int panel_h_calls = 0;
  int label_margin_top_calls = 0;
  int label_w_calls = 0;
  int label_text_alloc_calls = 0;

  void reset_frame_counters() {
    panel_x_calls = 0;
    panel_y_calls = 0;
    panel_w_calls = 0;
    panel_h_calls = 0;
    label_margin_top_calls = 0;
    label_w_calls = 0;
    label_text_alloc_calls = 0;
  }

  int total_layout_calls() const {
    return panel_x_calls + panel_y_calls + panel_w_calls + panel_h_calls +
           label_margin_top_calls + label_w_calls;
  }

  uint32_t pin_gchandle(MonoObject *obj) {
    if (!obj)
      return 0;
    ++pin_calls;
    const uint32_t h = next_handle++;
    active_handles[h] = obj;
    return h;
  }

  void free_gchandle(uint32_t handle) {
    ++free_calls;
    active_handles.erase(handle);
  }

  void remove_from_parent(MonoObject *widget) {
    ++remove_calls;
    reinterpret_cast<FakeMonoObject *>(widget)->removed = true;
  }

  void set_panel_x(MonoObject *panel, float value) {
    ++panel_x_calls;
    reinterpret_cast<FakeMonoObject *>(panel)->x = value;
  }

  void set_panel_y(MonoObject *panel, float value) {
    ++panel_y_calls;
    reinterpret_cast<FakeMonoObject *>(panel)->y = value;
  }

  void set_panel_width(MonoObject *panel, float value) {
    ++panel_w_calls;
    reinterpret_cast<FakeMonoObject *>(panel)->width = value;
  }

  void set_panel_height(MonoObject *panel, float value) {
    ++panel_h_calls;
    reinterpret_cast<FakeMonoObject *>(panel)->height = value;
  }

  void set_label_margin_top(MonoObject *label, float value) {
    ++label_margin_top_calls;
    reinterpret_cast<FakeMonoObject *>(label)->margin_top = value;
  }

  void set_label_width(MonoObject *label, float value) {
    ++label_w_calls;
    reinterpret_cast<FakeMonoObject *>(label)->width = value;
  }

  bool set_label_text(MonoObject *label, const char *text) {
    ++label_text_alloc_calls;
    reinterpret_cast<FakeMonoObject *>(label)->text = text ? text : "";
    return true;
  }
};

MonoObject *as_mono(FakeMonoObject &obj) {
  return reinterpret_cast<MonoObject *>(&obj);
}

int test_steady_state_zero_allocs_and_incremental_diff() {
  OverlayBarCache cache;
  RecordingOverlayOps ops;

  FakeMonoObject root{};
  root.tag = "root";
  FakeMonoObject bg{};
  bg.tag = "bg";
  FakeMonoObject cells[onion::shellui::kOverlaySlotCount];
  FakeMonoObject labels[onion::shellui::kOverlaySlotCount];

  TEST_ASSERT_TRUE(cache.bind_root(as_mono(root), ops));
  TEST_ASSERT_TRUE(cache.bind_bg_panel(as_mono(bg), ops));

  auto bind = [&](OverlaySlot slot, const char *init_text) {
    const auto idx = static_cast<std::size_t>(slot);
    labels[idx].text = init_text;
    return cache.bind_slot(slot, as_mono(cells[idx]), as_mono(labels[idx]),
                           init_text, ops);
  };

  TEST_ASSERT_TRUE(bind(OverlaySlot::FpsLabel, "FPS"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::FpsValue, "--"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::FpsSep, "|"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::CpuLabel, "CPU"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::CpuTempValue, "--C"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::CpuUsageValue, "--%"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::CpuSep, "|"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::RamLabel, "RAM"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::RamValue, "---- MB"));
  TEST_ASSERT_TRUE(bind(OverlaySlot::RamSep, "|"));

  /* 1 root + 1 bg + 10 * (cell + label) = 22 GCHandles. */
  TEST_ASSERT_EQ_U64(22, ops.active_handles.size());

  onion::Settings cfg{};
  cfg.overlay_enabled = true;
  cfg.overlay_fps = true;
  cfg.overlay_cpu = true;
  cfg.overlay_ram = true;
  cfg.overlay_gpu = false;
  cfg.overlay_ip = false;
  cfg.overlay_fan = false;
  cfg.overlay_font_size = onion::kOverlayFontMedium;
  cfg.overlay_align = 1; // Center

  onion::overlay::Layout layout{};
  layout.screen_w = 1920.0f;
  layout.screen_h = 1080.0f;
  layout.bar_w = 1920.0f;
  layout.bar_h = 24.0f;
  layout.bar_y = 0.0f;
  layout.label_margin_top = 5.0f;

  ops.reset_frame_counters();
  const OverlayBarMetricsInput frame1{
      .fps = "60.0",
      .cpu_temp = "62C",
      .cpu_usage = "31%",
      .ram = "5120 MB",
  };
  cache.apply_frame(cfg, layout, frame1, ops);

  /* Static group titles ("FPS", "CPU", "RAM") and "|" separators already match
   * their initial text — only the 4 dynamic value slots allocate MonoStrings. */
  TEST_ASSERT_EQ_INT(4, ops.label_text_alloc_calls);
  TEST_ASSERT_TRUE(ops.total_layout_calls() > 0);
  /* Trailing RamSep is parked offscreen. */
  TEST_ASSERT_TRUE(
      cells[static_cast<std::size_t>(OverlaySlot::RamSep)].x <= -4000.0f);

  /* Steady-state frames: 0 MonoString allocations and 0 layout calls. */
  ops.reset_frame_counters();
  for (int tick = 0; tick < 120; ++tick) {
    cache.apply_frame(cfg, layout, frame1, ops);
  }
  TEST_ASSERT_EQ_INT(0, ops.label_text_alloc_calls);
  TEST_ASSERT_EQ_INT(0, ops.total_layout_calls());

  /* Same-width FPS update ("60.0" -> "59.8"): 1 MonoString, 0 layout calls. */
  ops.reset_frame_counters();
  OverlayBarMetricsInput frame2 = frame1;
  frame2.fps = "59.8";
  cache.apply_frame(cfg, layout, frame2, ops);
  TEST_ASSERT_EQ_INT(1, ops.label_text_alloc_calls);
  TEST_ASSERT_EQ_INT(0, ops.total_layout_calls());
  TEST_ASSERT_STREQ(
      "59.8",
      labels[static_cast<std::size_t>(OverlaySlot::FpsValue)].text.c_str());

  /* Width-changing RAM update ("5120 MB" -> "12288 MB"): 1 MonoString only,
   * vertical properties untouched, horizontal layout updated on shifted cells. */
  ops.reset_frame_counters();
  OverlayBarMetricsInput frame3 = frame2;
  frame3.ram = "12288 MB";
  cache.apply_frame(cfg, layout, frame3, ops);
  TEST_ASSERT_EQ_INT(1, ops.label_text_alloc_calls);
  TEST_ASSERT_EQ_INT(0, ops.panel_y_calls);
  TEST_ASSERT_EQ_INT(0, ops.panel_h_calls);
  TEST_ASSERT_EQ_INT(0, ops.label_margin_top_calls);
  TEST_ASSERT_TRUE(ops.panel_x_calls > 0);
  TEST_ASSERT_EQ_INT(1, ops.panel_w_calls);
  TEST_ASSERT_EQ_INT(1, ops.label_w_calls);

  /* Full teardown removes widgets from parent and frees every GCHandle. */
  cache.teardown(ops);
  TEST_ASSERT_EQ_U64(0, ops.active_handles.size());
  TEST_ASSERT_EQ_INT(ops.pin_calls, ops.free_calls);
  TEST_ASSERT_TRUE(bg.removed);
  TEST_ASSERT_TRUE(cells[static_cast<std::size_t>(OverlaySlot::FpsValue)].removed);
  return 0;
}

} // namespace

extern "C" int test_overlay_bar_cache_suite(void) {
  int fails = 0;
  fails += onion_test_run("overlay_bar_cache.steady_state_and_teardown",
                          test_steady_state_zero_allocs_and_incremental_diff);
  return fails;
}
