/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * ShellUI AudioOut bridge: receives 48kHz stereo S16 PCM frames from daemon
 * over 127.0.0.1:9082 and plays them on SceShellUI's foreground MAIN port.
 */
#pragma once

namespace onion::shellui::audio_bridge {

void start();

} // namespace onion::shellui::audio_bridge
