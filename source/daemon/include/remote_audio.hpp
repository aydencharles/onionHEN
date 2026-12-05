/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Remote Music Player: streams 48kHz stereo S16 PCM from browser (mobile/PC)
 * straight to PS5 libSceAudioOut in RAM — zero disk copying.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace onion::daemon::remote_audio {

struct Status {
  bool ready = false;
  bool playing = false;
  bool paused = false;
  uint64_t gen = 0;
  uint64_t buffered_ms = 0;
  uint64_t played_ms = 0;
  int volume = 85;
  std::string title;
  std::string error;
};

void start(uint64_t gen, const std::string &title);
void pause();
void resume();
void stop();
void seek_reset(uint64_t new_gen);
void set_volume(int vol_0_100);
bool push_pcm(uint64_t gen, const uint8_t *data, size_t len_bytes);
Status status();

} // namespace onion::daemon::remote_audio
