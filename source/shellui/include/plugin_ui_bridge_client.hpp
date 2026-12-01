#pragma once

namespace onion::shellui::plugin_ui_bridge {

/* Starts the reconnecting daemon bridge and installs the dynamic UI action sink. */
bool start();

/* Stops the bridge worker, wakes any blocking recv/backoff, and joins the thread. */
void stop();

/* Returns true while the bridge reader loop is active. */
bool is_running();

} // namespace onion::shellui::plugin_ui_bridge
