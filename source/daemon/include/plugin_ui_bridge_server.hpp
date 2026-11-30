#pragma once

#include <onion/plugin_session.hpp>
#include <onion/plugin_ui.hpp>

namespace onion::daemon::plugin_ui_bridge {

bool start(plugin_ui::ProtocolBroker &broker, plugin_ui::Registry &registry);
void stop();
void restart();
bool is_listening();
plugin_session::EventSource &event_source();

/**
 * Serve one already-accepted ShellUI bridge socket using the same attach /
 * publish / shutdown / close lifecycle as server_thread(). Useful for host
 * concurrency tests without binding a system_tmp path.
 */
void serve_connected_client(int client, plugin_ui::ProtocolBroker &broker,
                            plugin_ui::Registry &registry);

} // namespace onion::daemon::plugin_ui_bridge
