/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Remote Music Player: lazy-loads libSceAudioOut.sprx and plays 48kHz stereo
 * S16 PCM chunks streamed from the Web Studio UI without writing to disk.
 */
#include "remote_audio.hpp"

#include <onion/log.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <vector>

extern "C" int sceKernelLoadStartModule(const char *name, size_t argc,
                                        const void *argv, uint32_t flags,
                                        void *opt, int *res);
extern "C" int sceKernelDlsym(int handle, const char *symbol, void **addrp);
extern "C" int sceUserServiceGetForegroundUser(int32_t *userId);

namespace onion::daemon::remote_audio {
namespace {

constexpr uint32_t kSampleRate = 48000;
constexpr uint32_t kFrameSamples = 1024;
constexpr size_t kFrameBytes = kFrameSamples * 4; // S16 stereo = 4 bytes/frame
constexpr size_t kRingCapacity = 48000 * 4 * 5;   // 5 seconds = 960 KB

struct AudioOutApi {
  bool attempted = false;
  bool loaded = false;
  int mod = -1;
  int (*init)(void) = nullptr;
  int (*open)(int userId, int type, int index, uint32_t len, uint32_t freq,
              uint32_t param) = nullptr;
  int (*sys_open)(int type, int index, uint32_t len, uint32_t freq,
                  uint32_t param) = nullptr;
  int (*output)(int handle, const void *ptr) = nullptr;
  int (*set_volume)(int handle, int flag, int *vol) = nullptr;
  int (*close)(int handle) = nullptr;
  int (*sys_close)(int handle) = nullptr;
  bool using_sys = false;
  std::string error;
};

AudioOutApi g_api;
std::mutex g_mtx;
std::condition_variable g_cv;
std::vector<uint8_t> g_ring(kRingCapacity);
size_t g_rpos = 0;
size_t g_wpos = 0;
size_t g_used = 0;

uint64_t g_gen = 0;
uint64_t g_played_bytes = 0;
bool g_playing = false;
bool g_paused = false;
int g_volume = 85;
std::string g_title;
bool g_thread_started = false;
int g_port_handle = -1;

bool ensure_api_locked() {
  if (g_api.attempted)
    return g_api.loaded;
  g_api.attempted = true;

  const char *paths[] = {
      "/system/common/lib/libSceAudioOut.sprx",
      "/system_ex/common_ex/lib/libSceAudioOut.sprx",
      "/system/priv/lib/libSceAudioOut.sprx",
  };
  int last_mod_rc = 0;
  for (const char *p : paths) {
    int m = sceKernelLoadStartModule(p, 0, nullptr, 0, nullptr, nullptr);
    if (m >= 0) {
      g_api.mod = m;
      break;
    }
    last_mod_rc = m;
  }
  if (g_api.mod < 0) {
    char eb[96];
    std::snprintf(eb, sizeof(eb), "libSceAudioOut.sprx load failed (0x%08x)",
                  static_cast<unsigned>(last_mod_rc));
    g_api.error = eb;
    LOG_WARN("remote_audio: %s", g_api.error.c_str());
    return false;
  }

  auto sym = [&](const char *name, auto &fn) -> bool {
    void *addr = nullptr;
    if (sceKernelDlsym(g_api.mod, name, &addr) < 0 || !addr) {
      g_api.error = std::string("Missing symbol: ") + name;
      return false;
    }
    fn = reinterpret_cast<decltype(fn)>(addr);
    return true;
  };

  if (!sym("sceAudioOutInit", g_api.init) ||
      !sym("sceAudioOutOpen", g_api.open) ||
      !sym("sceAudioOutOutput", g_api.output) ||
      !sym("sceAudioOutClose", g_api.close)) {
    LOG_WARN("remote_audio: %s", g_api.error.c_str());
    return false;
  }
  (void)sym("sceAudioOutSysOpen", g_api.sys_open);
  (void)sym("sceAudioOutSysClose", g_api.sys_close);
  (void)sym("sceAudioOutSetVolume", g_api.set_volume);

  (void)g_api.init();
  g_api.loaded = true;
  return true;
}

int open_port_locked() {
  if (g_port_handle >= 0)
    return g_port_handle;
  if (!ensure_api_locked())
    return -1;

  int32_t fg_user = 0xff;
  if (sceUserServiceGetForegroundUser(&fg_user) != 0 || fg_user < 0)
    fg_user = 0xff; // SCE_USER_SERVICE_USER_ID_SYSTEM

  // Try BGM port (1) with foreground user, then system user (0xff), then MAIN (0).
  const struct {
    int uid;
    int type;
  } attempts[] = {
      {fg_user, 1},
      {0xff, 1},
      {fg_user, 0},
      {0xff, 0},
  };
  int last_rc = -1;
  for (const auto &a : attempts) {
    const int h = g_api.open(a.uid, a.type, 0, kFrameSamples, kSampleRate, 1);
    if (h >= 0) {
      g_port_handle = h;
      g_api.using_sys = false;
      if (g_api.set_volume) {
        int vol[2] = {32768, 32768};
        (void)g_api.set_volume(h, 0x3, vol);
      }
      g_api.error.clear();
      return h;
    }
    last_rc = h;
  }
  if (g_api.sys_open) {
    for (int t : {1, 0}) {
      const int h = g_api.sys_open(t, 0, kFrameSamples, kSampleRate, 1);
      if (h >= 0) {
        g_port_handle = h;
        g_api.using_sys = true;
        g_api.error.clear();
        return h;
      }
      last_rc = h;
    }
  }
  char eb[96];
  std::snprintf(eb, sizeof(eb), "sceAudioOutOpen failed (0x%08x)",
                static_cast<unsigned>(last_rc));
  g_api.error = eb;
  LOG_WARN("remote_audio: %s", g_api.error.c_str());
  return -1;
}

void close_port_locked() {
  if (g_port_handle >= 0) {
    if (g_api.using_sys && g_api.sys_close)
      (void)g_api.sys_close(g_port_handle);
    else if (g_api.close)
      (void)g_api.close(g_port_handle);
    g_port_handle = -1;
    g_api.using_sys = false;
  }
}

void audio_worker() {
  std::vector<uint8_t> frame(kFrameBytes, 0);
  int idle_ticks = 0;

  for (;;) {
    int handle = -1;
    bool have_audio = false;
    int vol = 85;

    {
      std::unique_lock<std::mutex> lk(g_mtx);
      while (!g_playing) {
        if (g_port_handle >= 0) {
          ++idle_ticks;
          if (idle_ticks > 20)
            close_port_locked();
        }
        g_cv.wait_for(lk, std::chrono::milliseconds(200));
      }
      idle_ticks = 0;
      handle = open_port_locked();
      vol = g_volume;

      if (handle >= 0 && !g_paused && g_used >= kFrameBytes) {
        const size_t first = std::min(kFrameBytes, kRingCapacity - g_rpos);
        std::memcpy(frame.data(), g_ring.data() + g_rpos, first);
        if (first < kFrameBytes) {
          std::memcpy(frame.data() + first, g_ring.data(), kFrameBytes - first);
        }
        g_rpos = (g_rpos + kFrameBytes) % kRingCapacity;
        g_used -= kFrameBytes;
        g_played_bytes += kFrameBytes;
        have_audio = true;
      }
    }

    if (handle < 0) {
      ::usleep(50 * 1000);
      continue;
    }

    if (!have_audio) {
      std::memset(frame.data(), 0, kFrameBytes);
    } else if (vol < 100) {
      auto *pcm = reinterpret_cast<int16_t *>(frame.data());
      const int32_t scale = std::clamp(vol, 0, 100);
      const size_t n = kFrameSamples * 2;
      for (size_t i = 0; i < n; ++i) {
        pcm[i] = static_cast<int16_t>((static_cast<int32_t>(pcm[i]) * scale) / 100);
      }
    }

    (void)g_api.output(handle, frame.data());
  }
}

void ensure_thread_locked() {
  if (!g_thread_started) {
    g_thread_started = true;
    std::thread(audio_worker).detach();
  }
}

} // namespace

void start(uint64_t gen, const std::string &title) {
  std::lock_guard<std::mutex> lk(g_mtx);
  ensure_thread_locked();
  g_gen = gen;
  g_title = title;
  g_rpos = 0;
  g_wpos = 0;
  g_used = 0;
  g_played_bytes = 0;
  g_paused = false;
  g_playing = true;
  (void)open_port_locked();
  g_cv.notify_all();
}

void pause() {
  std::lock_guard<std::mutex> lk(g_mtx);
  g_paused = true;
}

void resume() {
  std::lock_guard<std::mutex> lk(g_mtx);
  g_paused = false;
  g_cv.notify_all();
}

void stop() {
  std::lock_guard<std::mutex> lk(g_mtx);
  g_playing = false;
  g_paused = false;
  g_rpos = 0;
  g_wpos = 0;
  g_used = 0;
  g_played_bytes = 0;
  g_title.clear();
  g_cv.notify_all();
}

void seek_reset(uint64_t new_gen) {
  std::lock_guard<std::mutex> lk(g_mtx);
  g_gen = new_gen;
  g_rpos = 0;
  g_wpos = 0;
  g_used = 0;
  g_cv.notify_all();
}

void set_volume(int vol_0_100) {
  std::lock_guard<std::mutex> lk(g_mtx);
  g_volume = std::clamp(vol_0_100, 0, 100);
}

bool push_pcm(uint64_t gen, const uint8_t *data, size_t len_bytes) {
  if (!data || len_bytes == 0)
    return false;
  std::lock_guard<std::mutex> lk(g_mtx);
  if (!g_playing || gen != g_gen)
    return false;
  const size_t space = kRingCapacity - g_used;
  const size_t take = std::min(len_bytes, space);
  if (take == 0)
    return false;
  const size_t first = std::min(take, kRingCapacity - g_wpos);
  std::memcpy(g_ring.data() + g_wpos, data, first);
  if (first < take) {
    std::memcpy(g_ring.data(), data + first, take - first);
  }
  g_wpos = (g_wpos + take) % kRingCapacity;
  g_used += take;
  return true;
}

Status status() {
  std::lock_guard<std::mutex> lk(g_mtx);
  Status s;
  s.ready = !g_api.attempted || g_api.loaded;
  s.playing = g_playing;
  s.paused = g_paused;
  s.gen = g_gen;
  s.buffered_ms = (g_used * 1000ULL) / (kSampleRate * 4ULL);
  s.played_ms = (g_played_bytes * 1000ULL) / (kSampleRate * 4ULL);
  s.volume = g_volume;
  s.title = g_title;
  s.error = g_api.error;
  return s;
}

} // namespace onion::daemon::remote_audio
