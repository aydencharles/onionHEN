/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * External plugin start/stop progress page backed by a Legacy Settings user_custom Panel.
 * The worker thread handles IPC and waits for dynamic UI registration.
 * UI3 widget creation and updates stay on the ShellUI thread.
 */
#pragma once

#include "monodef.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

struct AsyncProgressCallbacks {
  void (*set_progress)(uint64_t generation, int percent,
                       std::string phase_text);
  bool (*is_cancelled)(uint64_t generation);
};

using AsyncProgressWorkFn =
    std::function<bool(const AsyncProgressCallbacks &cb, uint64_t generation,
                       std::string &result_detail)>;

using AsyncProgressUiDoneFn =
    std::function<void(bool success, const std::string &detail)>;

/**
 * Start a background worker backed by plugin_progress.xml + ProgressAutoReturn,
 * and push plugin_progress.xml onto the Legacy Settings page stack.
 * `on_ui_done` executes once on the ShellUI main thread when work completes.
 */
bool async_progress_run(std::string title, std::string initial_phase,
                        AsyncProgressWorkFn work_fn,
                        AsyncProgressUiDoneFn on_ui_done = {});

/** Reset progress state and start the plugin start/stop worker. */
void plugin_progress_show(std::string_view plugin_id, bool start);

/** Push plugin_progress.xml on the active Legacy Settings page stack. */
bool plugin_progress_open_page(void);

/** Generate the dynamic plugin_progress.xml document. */
void generate_plugin_progress_xml(std::string &xml_buffer);

/** Append the UI3 Panel to the Widget created for the user_custom element. */
void plugin_progress_attach_panel(std::string_view id, MonoObject *widget);

/** Remember the managed SettingPage instance that owns the progress UI. */
void plugin_progress_bind_page(MonoObject *page);

/**
 * Invalidate and clear the progress session when its owning page is popped.
 * Returns true only when @p outgoing is the bound progress page.
 */
bool plugin_progress_handle_popping(MonoObject *outgoing);

/** Apply pending status and percentage to real UI3 widgets on the UI thread. */
void shellui_poll_plugin_progress(void);

/** Cancel active generation and release all pinned UI3 GCHandles. */
void plugin_progress_teardown(void);

/** Queue a SettingElement ID to be re-bound on the parent page upon Pop. */
void plugin_progress_queue_element_reset(std::string control_id);

/** Drain any queued SettingElement reset onto the reactivated parent page. */
std::string plugin_progress_take_element_reset(void);
