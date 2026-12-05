/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * ShellUI AudioOut bridge: plays 48kHz stereo S16 PCM frames on SceShellUI's
 * active MAIN audio bus so Remote Music is audible on TV/headset.
 */
#include "shellui_audio.hpp"

#include <onion/log.h>

#include <arpa/inet.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

extern "C" {
int sceAudioOutInit(void);
int sceAudioOutOpen(int userId, int type, int index, uint32_t len,
                    uint32_t freq, uint32_t param);
int sceAudioOutOutput(int handle, const void *ptr);
int sceAudioOutSetVolume(int handle, int flag, int *vol);
int sceAudioOutClose(int handle);
int sceUserServiceGetForegroundUser(int32_t *userId);
}

namespace onion::shellui::audio_bridge {
namespace {

constexpr uint16_t kAudioPort = 9082;
constexpr uint32_t kFrameSamples = 1024;
constexpr size_t kFrameBytes = kFrameSamples * 4;

std::atomic<bool> g_started{false};

bool recv_exact(int fd, uint8_t *buf, size_t n) {
  size_t got = 0;
  while (got < n) {
    const ssize_t r = ::recv(fd, buf + got, n - got, 0);
    if (r <= 0)
      return false;
    got += static_cast<size_t>(r);
  }
  return true;
}

int open_shellui_audio() {
  static bool inited = false;
  if (!inited) {
    (void)sceAudioOutInit();
    inited = true;
  }

  int32_t fg = 0xff;
  if (sceUserServiceGetForegroundUser(&fg) != 0 || fg < 0)
    fg = 0xff;

  const struct {
    int uid;
    int type;
  } attempts[] = {
      {fg, 0},
      {0xff, 0},
      {fg, 1},
      {0xff, 1},
  };
  for (const auto &a : attempts) {
    const int h = sceAudioOutOpen(a.uid, a.type, 0, kFrameSamples, 48000, 1);
    if (h >= 0) {
      int vol[8] = {32768, 32768, 32768, 32768, 32768, 32768, 32768, 32768};
      (void)sceAudioOutSetVolume(h, 0x3, vol);
      LOG_INFO("shellui_audio: opened AudioOut handle=%d uid=%d type=%d", h,
               a.uid, a.type);
      return h;
    }
  }
  LOG_WARN("shellui_audio: sceAudioOutOpen failed");
  return -1;
}

void server_thread() {
  const int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (lfd < 0)
    return;
  int opt = 1;
  (void)::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(kAudioPort);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (::bind(lfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
      ::listen(lfd, 2) != 0) {
    ::close(lfd);
    return;
  }

  uint8_t frame[kFrameBytes];
  for (;;) {
    const int cfd = ::accept(lfd, nullptr, nullptr);
    if (cfd < 0) {
      ::usleep(100 * 1000);
      continue;
    }
    const int ah = open_shellui_audio();
    if (ah < 0) {
      ::close(cfd);
      continue;
    }
    while (recv_exact(cfd, frame, kFrameBytes)) {
      (void)sceAudioOutOutput(ah, frame);
    }
    (void)sceAudioOutClose(ah);
    ::close(cfd);
  }
}

} // namespace

void start() {
  if (g_started.exchange(true))
    return;
  std::thread(server_thread).detach();
}

} // namespace onion::shellui::audio_bridge
