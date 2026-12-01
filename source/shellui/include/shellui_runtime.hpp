/* Copyright (C) 2026 OnionHEN
 *
 * Centralized ShellUI module state, GCHandle-pinned scene references, detour
 * registry, and cooperative shutdown/uninject coordination.
 */
#pragma once

#include "overlay_bar_state.hpp"
#include "shellui_types.hpp"

#include <onion/detour.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

namespace onion::shellui {

struct ResourceNames {
  std::string ui3_dec;
  std::string legacy_dec;
  std::string appsystem_dll;
  std::string uilib;
  std::string sysinfo;
  std::string display_info;
  std::string uilib_dll;
  std::string payloads_xml;
  std::string debug_settings_xml;
  std::string cheats_xml;

  void reset();
};

struct MonoRefs {
  MonoImage *pui_img = nullptr;
  MonoImage *app_system_img = nullptr;
  MonoImage *react_common_img = nullptr;
  MonoClass *memory_stream_io = nullptr;
  MonoMethod *set_value_method = nullptr;
  BoundWidget game_scene{};

  void release_handles();
  void reset();
};

struct HookTrampolines {
  void (*on_render)(MonoObject *instance) = nullptr;
  int (*on_press)(MonoObject *instance, MonoObject *element,
                  MonoObject *e) = nullptr;
  int (*on_pre_create)(MonoObject *instance, MonoObject *element) = nullptr;
  void (*setting_page_on_activated)(MonoObject *page, int transition) = nullptr;
  void (*setting_list_cleanup)(MonoObject *page) = nullptr;
  void (*user_custom_element_reset)(MonoObject *instance,
                                    MonoObject *item) = nullptr;
  void (*setting_page_stack_on_popping)(MonoObject *instance,
                                        MonoObject *outgoing,
                                        MonoObject *incoming) = nullptr;
  MonoString *(*cxml_uri)(MonoObject *obj, MonoString *uri) = nullptr;
  uint64_t (*get_manifest_resource_stream)(uint64_t inst,
                                           MonoString *file_name) = nullptr;
  void (*debug_settings_get_model)(MonoObject *instance, MonoObject *param,
                                   MonoObject *promise) = nullptr;
  void (*update_navigation_state)(MonoObject *instance,
                                  MonoObject *state) = nullptr;
  void (*on_share_button)(MonoObject *data) = nullptr;
  void (*capture_screen_old)(MonoObject *inst, int user_id, long device_id,
                             int cap_type, MonoObject *cap_info) = nullptr;
  void (*capture_screen_new)(MonoObject *inst, int user_id, long device_id,
                             int cap_type, MonoString *format,
                             MonoObject *cap_info) = nullptr;
  bool (*boot_3)(MonoString *uri, int opt,
                 MonoString *title_id_for_boot_action) = nullptr;
  bool (*boot_2)(MonoString *uri, int opt) = nullptr;
  GamePadData (*gamepad_get_data)(int device_index) = nullptr;
  MonoString *(*get_string)(MonoObject *instance, MonoString *str) = nullptr;
  void (*create_json)(MonoObject *inst, MonoObject *array, MonoString *id,
                      MonoString *label, MonoString *action_url,
                      MonoString *action_id, MonoString *message_id,
                      MonoObject *sub_menu, bool enable) = nullptr;
  int (*launch_app)(MonoString *title_id, uint64_t *args, int args_size,
                    LaunchAppParam *param) = nullptr;
  int (*regmgr_get_int)(long reg_id, int *out_val) = nullptr;
  void (*set_icon_source)(MonoObject *instance, MonoObject *source) = nullptr;
  void (*set_inverted_icon_source)(MonoObject *instance,
                                   MonoObject *source) = nullptr;
};

struct RecordedDetour {
  const char *name = nullptr;
  DetourHandle handle{};
};

class ShelluiRuntime {
public:
  ResourceNames names{};
  MonoRefs mono{};
  HookTrampolines hooks{};
  OrbisKernelSwVersion boot_sw{};
  bool is_3xx = false;
  bool is_6xx = false;
  bool app_launched = false;
  std::atomic<bool> hooked{false};

  bool bind_game_scene(MonoObject *scene);
  MonoObject *game_scene() const { return mono.game_scene.object; }

  void record_detour(const char *name, const DetourHandle &handle);
  std::size_t revert_all_detours();
  std::size_t recorded_detour_count() const;

  void prepare_for_start();
  void request_shutdown();
  bool is_shutdown_requested() const;
  void wait_for_shutdown();

  /** Full module teardown: stop workers, revert hooks, release GCHandles/heap. */
  void teardown();

private:
  mutable std::mutex detour_mu_;
  std::vector<RecordedDetour> detours_;

  std::mutex shutdown_mu_;
  std::condition_variable shutdown_cv_;
  std::atomic<bool> shutdown_requested_{false};
};

ShelluiRuntime &runtime();

/** Signal the injected ShellUI keep-alive loop to tear down and exit cleanly. */
void request_shutdown();

} // namespace onion::shellui
