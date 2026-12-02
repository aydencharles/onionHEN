#include "test_harness.h"

#include "overlay_cpu_usage.hpp"
#include "overlay_layout.hpp"

#include <memory>

namespace {

using onion::overlay::BarAlign;
using onion::overlay::BarEdge;
using onion::overlay::compute_overlay_layout;
using onion::overlay::kCpuAllWidth;
using onion::overlay::kCpuAvgWidth;
using onion::overlay::kEdgeInset;
using onion::overlay::kFpsWidth;
using onion::overlay::kFanWidth;
using onion::overlay::kGap;
using onion::overlay::kGpuWidth;
using onion::overlay::kIpWidth;
using onion::overlay::kOffscreen;
using onion::overlay::kRamWidth;
using onion::overlay::Layout;
using onion::overlay::Metrics;

constexpr float kW = 1920.0f;
constexpr float kH = 1080.0f;

int as_int(float value) { return static_cast<int>(value); }

Metrics fps_only() {
  Metrics m{};
  m.enabled = true;
  m.show_fps = true;
  m.show_cpu = false;
  m.show_gpu = false;
  m.show_ram = false;
  m.show_ip = false;
  m.per_core_cpu = false;
  return m;
}

Metrics all_average() {
  Metrics m{};
  m.enabled = true;
  m.show_fps = true;
  m.show_cpu = true;
  m.show_gpu = true;
  m.show_ram = true;
  m.show_ip = true;
  m.per_core_cpu = false;
  return m;
}

int test_invalid_screen_hides_metrics() {
  const Layout layout =
      compute_overlay_layout(0.0f, 0.0f, BarEdge::Top, BarAlign::Center,
                             all_average());
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_cpu_x));
  TEST_ASSERT_EQ_INT(0, as_int(layout.screen_w));
  return 0;
}

int test_disabled_bar_hides_metrics() {
  Metrics m = all_average();
  m.enabled = false;
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, m);
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_ip_x));
  TEST_ASSERT_EQ_INT(0, as_int(layout.bar_y));
  TEST_ASSERT_EQ_INT(as_int(kW), as_int(layout.bar_w));
  return 0;
}

int test_top_left_packs_from_inset() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, fps_only());
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset), as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(0, as_int(layout.bar_y));
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_cpu_x));
  return 0;
}

int test_top_center_packs_mid_screen() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Center,
                             fps_only());
  TEST_ASSERT_EQ_INT(as_int((kW - kFpsWidth) * 0.5f),
                     as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(0, as_int(layout.bar_y));
  TEST_ASSERT_TRUE(layout.overlay_fps_x > kEdgeInset);
  return 0;
}

int test_top_right_packs_to_right_inset() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Right,
                             fps_only());
  TEST_ASSERT_EQ_INT(as_int(kW - kEdgeInset - kFpsWidth),
                     as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(0, as_int(layout.bar_y));
  return 0;
}

int test_bottom_left_uses_bottom_edge() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Bottom, BarAlign::Left,
                             fps_only());
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset), as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(as_int(kH - layout.bar_h), as_int(layout.bar_y));
  TEST_ASSERT_EQ_INT(as_int(layout.bar_y), as_int(layout.overlay_fps_y));
  return 0;
}

int test_bottom_center_packs_mid_screen() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Bottom, BarAlign::Center,
                             fps_only());
  TEST_ASSERT_EQ_INT(as_int((kW - kFpsWidth) * 0.5f),
                     as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(as_int(kH - layout.bar_h), as_int(layout.bar_y));
  return 0;
}

int test_bottom_right_packs_right_and_bottom() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Bottom, BarAlign::Right,
                             fps_only());
  TEST_ASSERT_EQ_INT(as_int(kW - kEdgeInset - kFpsWidth),
                     as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(as_int(kH - layout.bar_h), as_int(layout.bar_y));
  return 0;
}

int test_visible_order_is_fps_cpu_gpu_ram_ip() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left,
                             all_average());
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset), as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset + kFpsWidth + kGap),
                     as_int(layout.overlay_cpu_x));
  TEST_ASSERT_EQ_INT(
      as_int(kEdgeInset + kFpsWidth + kGap + kCpuAvgWidth + kGap),
      as_int(layout.overlay_gpu_x));
  TEST_ASSERT_TRUE(layout.overlay_ram_x > layout.overlay_gpu_x);
  TEST_ASSERT_TRUE(layout.overlay_ip_x > layout.overlay_ram_x);
  return 0;
}

int test_right_pack_keeps_left_to_right_order() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Right,
                             all_average());
  const float content_w = kFpsWidth + kGap + kCpuAvgWidth + kGap + kGpuWidth +
                          kGap + kRamWidth + kGap + kIpWidth;
  const float start = kW - kEdgeInset - content_w;
  TEST_ASSERT_EQ_INT(as_int(start), as_int(layout.overlay_fps_x));
  TEST_ASSERT_TRUE(layout.overlay_fps_x < layout.overlay_cpu_x);
  TEST_ASSERT_TRUE(layout.overlay_cpu_x < layout.overlay_gpu_x);
  TEST_ASSERT_TRUE(layout.overlay_ip_x + kIpWidth <= kW - kEdgeInset + 0.1f);
  return 0;
}

int test_per_core_cpu_uses_wider_slot() {
  Metrics m = fps_only();
  m.show_cpu = true;
  m.per_core_cpu = true;
  const Layout avg =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, fps_only());
  Metrics cpu_avg = fps_only();
  cpu_avg.show_cpu = true;
  const Layout with_avg =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, cpu_avg);
  const Layout with_all = compute_overlay_layout(kW, kH, BarEdge::Top,
                                                 BarAlign::Left, m);
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(avg.overlay_cpu_x));
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset + kFpsWidth + kGap + kCpuAvgWidth),
                     as_int(with_avg.overlay_cpu_x + kCpuAvgWidth));
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset + kFpsWidth + kGap + kCpuAllWidth),
                     as_int(with_all.overlay_cpu_x + kCpuAllWidth));
  TEST_ASSERT_TRUE(with_all.overlay_cpu_x + kCpuAllWidth >
                   with_avg.overlay_cpu_x + kCpuAvgWidth);
  return 0;
}

int test_hidden_metric_is_offscreen_between_neighbors() {
  Metrics m = all_average();
  m.show_gpu = false;
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, m);
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_gpu_x));
  TEST_ASSERT_EQ_INT(
      as_int(layout.overlay_cpu_x + kCpuAvgWidth + kGap),
      as_int(layout.overlay_ram_x));
  return 0;
}

int test_fan_slot_packs_after_ip() {
  Metrics m = all_average();
  m.show_fan = true;
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, m);
  TEST_ASSERT_TRUE(layout.overlay_fan_x > layout.overlay_ip_x);
  TEST_ASSERT_EQ_INT(as_int(layout.overlay_ip_x + kIpWidth + kGap),
                     as_int(layout.overlay_fan_x));
  TEST_ASSERT_TRUE(layout.overlay_fan_x + kFanWidth <= kW - kEdgeInset + 0.1f);
  return 0;
}

int test_fan_hidden_when_disabled() {
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left,
                             all_average());
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_fan_x));
  return 0;
}

int test_pack_origin_left_center_right() {
  constexpr float content = 200.0f;
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset),
                     as_int(onion::overlay::pack_origin(kW, content,
                                                        BarAlign::Left)));
  TEST_ASSERT_EQ_INT(
      as_int((kW - content) * 0.5f),
      as_int(onion::overlay::pack_origin(kW, content, BarAlign::Center)));
  TEST_ASSERT_EQ_INT(as_int(kW - kEdgeInset - content),
                     as_int(onion::overlay::pack_origin(kW, content,
                                                        BarAlign::Right)));
  TEST_ASSERT_EQ_INT(
      as_int(kOffscreen),
      as_int(onion::overlay::pack_origin(kW, 0.0f, BarAlign::Left)));
  return 0;
}

int test_custom_order_packs_requested_sequence() {
  Metrics m = fps_only();
  m.show_cpu = true;
  m.show_gpu = true;
  m.order = {onion::overlay::kMetricGpu, onion::overlay::kMetricFps,
             onion::overlay::kMetricCpu, onion::overlay::kMetricMemory,
             onion::overlay::kMetricIp, onion::overlay::kMetricFan};
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, m);
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset), as_int(layout.overlay_gpu_x));
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset + kGpuWidth + kGap),
                     as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(
      as_int(kEdgeInset + kGpuWidth + kGap + kFpsWidth + kGap),
      as_int(layout.overlay_cpu_x));
  TEST_ASSERT_EQ_INT(as_int(kOffscreen), as_int(layout.overlay_ram_x));
  return 0;
}

int test_large_font_scales_slot_widths() {
  Metrics m = fps_only();
  m.font_size_pt = 24;
  const Layout layout =
      compute_overlay_layout(kW, kH, BarEdge::Top, BarAlign::Left, m);
  const float scale = 24.0f / onion::overlay::kFontH;
  TEST_ASSERT_EQ_INT(as_int(kEdgeInset), as_int(layout.overlay_fps_x));
  TEST_ASSERT_EQ_INT(as_int(24.0f + onion::overlay::kBarExtra),
                     as_int(layout.bar_h));
  TEST_ASSERT_TRUE(layout.overlay_fps_x + kFpsWidth * scale >
                   layout.overlay_fps_x + kFpsWidth);
  return 0;
}

int test_edge_and_align_mapping() {
  TEST_ASSERT_TRUE(onion::overlay::bar_edge_from_pos(0) == BarEdge::Top);
  TEST_ASSERT_TRUE(onion::overlay::bar_edge_from_pos(1) == BarEdge::Top);
  TEST_ASSERT_TRUE(onion::overlay::bar_edge_from_pos(2) == BarEdge::Bottom);
  TEST_ASSERT_TRUE(onion::overlay::bar_edge_from_pos(3) == BarEdge::Bottom);
  TEST_ASSERT_TRUE(onion::overlay::bar_align_from_value(0) == BarAlign::Left);
  TEST_ASSERT_TRUE(onion::overlay::bar_align_from_value(1) == BarAlign::Center);
  TEST_ASSERT_TRUE(onion::overlay::bar_align_from_value(2) == BarAlign::Right);
  TEST_ASSERT_TRUE(onion::overlay::bar_align_from_value(99) ==
                   BarAlign::Center);
  return 0;
}

int test_cpu_usage_nsec_units_and_epoch_precision() {
  using onion::overlay::calc_cpu_usage;
  using onion::overlay::kCpuCores;
  using onion::overlay::ThreadUsageBank;

  auto prev = std::make_unique<ThreadUsageBank>();
  auto cur = std::make_unique<ThreadUsageBank>();
  unsigned int idle_tid[kCpuCores] = {101, 102, 103, 104, 105, 106, 107, 108};

  /* Epoch-scale timestamps (~1.796e9 s) previously lost precision in float32. */
  prev->current_time = {1796200000, 900000000};
  cur->current_time = {1796200001, 900000000}; /* +1.0 s elapsed */
  prev->thread_count = kCpuCores;
  cur->thread_count = kCpuCores;

  for (int i = 0; i < kCpuCores; ++i) {
    prev->threads[i].td_tid = idle_tid[i];
    cur->threads[i].td_tid = idle_tid[i];
  }

  /* Core 0: +0.5s idle across second rollover -> 50% busy. */
  prev->threads[0].user_cpu_usage_time = {10, 900000000};
  cur->threads[0].user_cpu_usage_time = {11, 400000000};
  /* Core 1: +0.25s user + +0.25s sys = +0.5s idle across rollover -> 50% busy. */
  prev->threads[1].user_cpu_usage_time = {20, 800000000};
  cur->threads[1].user_cpu_usage_time = {21, 50000000};
  prev->threads[1].system_cpu_usage_time = {1, 800000000};
  cur->threads[1].system_cpu_usage_time = {2, 50000000};
  /* Core 2: 0s idle -> 100% busy. */
  prev->threads[2].user_cpu_usage_time = {5, 100000000};
  cur->threads[2].user_cpu_usage_time = {5, 100000000};
  /* Core 3: >= 1.0s idle -> clamped to 0% busy. */
  prev->threads[3].user_cpu_usage_time = {30, 0};
  cur->threads[3].user_cpu_usage_time = {31, 200000000};

  float usage[kCpuCores] = {};
  calc_cpu_usage(idle_tid, cur.get(), prev.get(), usage);

  TEST_ASSERT_TRUE(usage[0] > 49.5f && usage[0] < 50.5f);
  TEST_ASSERT_TRUE(usage[1] > 49.5f && usage[1] < 50.5f);
  TEST_ASSERT_TRUE(usage[2] > 99.5f && usage[2] <= 100.0f);
  TEST_ASSERT_TRUE(usage[3] >= 0.0f && usage[3] < 0.5f);
  return 0;
}

} // namespace

extern "C" int test_overlay_layout_suite(void) {
  int failures = 0;
  failures += onion_test_run("overlay_layout.invalid_screen",
                             test_invalid_screen_hides_metrics);
  failures += onion_test_run("overlay_layout.disabled",
                             test_disabled_bar_hides_metrics);
  failures += onion_test_run("overlay_layout.top_left",
                             test_top_left_packs_from_inset);
  failures += onion_test_run("overlay_layout.top_center",
                             test_top_center_packs_mid_screen);
  failures += onion_test_run("overlay_layout.top_right",
                             test_top_right_packs_to_right_inset);
  failures += onion_test_run("overlay_layout.bottom_left",
                             test_bottom_left_uses_bottom_edge);
  failures += onion_test_run("overlay_layout.bottom_center",
                             test_bottom_center_packs_mid_screen);
  failures += onion_test_run("overlay_layout.bottom_right",
                             test_bottom_right_packs_right_and_bottom);
  failures += onion_test_run("overlay_layout.order",
                             test_visible_order_is_fps_cpu_gpu_ram_ip);
  failures += onion_test_run("overlay_layout.right_keeps_ltr",
                             test_right_pack_keeps_left_to_right_order);
  failures += onion_test_run("overlay_layout.per_core_width",
                             test_per_core_cpu_uses_wider_slot);
  failures += onion_test_run("overlay_layout.hidden_gap",
                             test_hidden_metric_is_offscreen_between_neighbors);
  failures += onion_test_run("overlay_layout.fan_after_ip",
                             test_fan_slot_packs_after_ip);
  failures += onion_test_run("overlay_layout.fan_hidden",
                             test_fan_hidden_when_disabled);
  failures += onion_test_run("overlay_layout.pack_origin",
                             test_pack_origin_left_center_right);
  failures += onion_test_run("overlay_layout.edge_align_mapping",
                             test_edge_and_align_mapping);
  failures += onion_test_run("overlay_layout.custom_order",
                             test_custom_order_packs_requested_sequence);
  failures += onion_test_run("overlay_layout.large_font",
                             test_large_font_scales_slot_widths);
  failures += onion_test_run("overlay_cpu_usage.nsec_and_epoch",
                             test_cpu_usage_nsec_units_and_epoch_precision);
  return failures;
}
