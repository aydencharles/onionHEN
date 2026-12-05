/* Copyright (C) 2026 OnionHEN
 *
 * Lightweight HTTP server (:9080) for Remote PKG Upload/Install and Web UI
 * customization from any phone or PC browser on the local network.
 */
#pragma once

namespace onion::daemon::remote_pkg_http {

inline constexpr int kDefaultPort = 9080;

bool start() noexcept;
void stop() noexcept;

} // namespace onion::daemon::remote_pkg_http
