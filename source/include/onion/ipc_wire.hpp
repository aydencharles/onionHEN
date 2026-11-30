/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Unified 24-byte Little-Endian variable-length wire frame header shared across
 * all OnionHEN Unix domain stream channels:
 *   - crit_service / util_service (Channel::DaemonRpc)
 *   - plugin_service              (Channel::PluginSession)
 *   - shellui_plugin_bridge       (Channel::PluginBridge)
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace onion::wire {

inline constexpr uint32_t kMagic = 0x50494E4Fu; /* 'ONIP' (LE) */
inline constexpr uint16_t kVersion = 1;
inline constexpr size_t kHeaderSize = 24;
inline constexpr uint32_t kMaxDaemonPayloadSize = 16u * 1024u * 1024u;
inline constexpr uint32_t kMaxPluginPayloadSize = 512u * 1024u;
inline constexpr uint32_t kMaxBridgePayloadSize = 16u * 1024u * 1024u;

enum class Channel : uint16_t {
  DaemonRpc = 1,
  PluginSession = 2,
  PluginBridge = 3,
};

struct FrameHeader {
  uint32_t magic = kMagic;
  uint16_t version = kVersion;
  Channel channel = Channel::DaemonRpc;
  uint32_t command = 0;
  uint32_t request_id = 0;
  int32_t status = 0;
  uint32_t payload_size = 0;
};

inline void write_le_u16(uint8_t *dst, uint16_t v) noexcept {
  dst[0] = static_cast<uint8_t>(v);
  dst[1] = static_cast<uint8_t>(v >> 8);
}

inline void write_le_u32(uint8_t *dst, uint32_t v) noexcept {
  dst[0] = static_cast<uint8_t>(v);
  dst[1] = static_cast<uint8_t>(v >> 8);
  dst[2] = static_cast<uint8_t>(v >> 16);
  dst[3] = static_cast<uint8_t>(v >> 24);
}

inline uint16_t read_le_u16(const uint8_t *src) noexcept {
  return static_cast<uint16_t>(src[0]) |
         (static_cast<uint16_t>(src[1]) << 8);
}

inline uint32_t read_le_u32(const uint8_t *src) noexcept {
  return static_cast<uint32_t>(src[0]) |
         (static_cast<uint32_t>(src[1]) << 8) |
         (static_cast<uint32_t>(src[2]) << 16) |
         (static_cast<uint32_t>(src[3]) << 24);
}

inline bool valid_channel(uint16_t raw) noexcept {
  return raw == static_cast<uint16_t>(Channel::DaemonRpc) ||
         raw == static_cast<uint16_t>(Channel::PluginSession) ||
         raw == static_cast<uint16_t>(Channel::PluginBridge);
}

inline bool encode_header(
    const FrameHeader &hdr, std::span<uint8_t, kHeaderSize> out,
    uint32_t max_payload_size = kMaxDaemonPayloadSize) noexcept {
  if (hdr.magic != kMagic || hdr.version != kVersion ||
      !valid_channel(static_cast<uint16_t>(hdr.channel)) ||
      hdr.payload_size > max_payload_size) {
    return false;
  }
  write_le_u32(out.data() + 0, hdr.magic);
  write_le_u16(out.data() + 4, hdr.version);
  write_le_u16(out.data() + 6, static_cast<uint16_t>(hdr.channel));
  write_le_u32(out.data() + 8, hdr.command);
  write_le_u32(out.data() + 12, hdr.request_id);
  write_le_u32(out.data() + 16, static_cast<uint32_t>(hdr.status));
  write_le_u32(out.data() + 20, hdr.payload_size);
  return true;
}

inline bool decode_header(std::span<const uint8_t, kHeaderSize> encoded,
                          Channel expected_channel, uint32_t max_payload_size,
                          FrameHeader &out) noexcept {
  const uint32_t magic = read_le_u32(encoded.data() + 0);
  const uint16_t version = read_le_u16(encoded.data() + 4);
  const uint16_t channel = read_le_u16(encoded.data() + 6);
  const uint32_t command = read_le_u32(encoded.data() + 8);
  const uint32_t request_id = read_le_u32(encoded.data() + 12);
  const int32_t status =
      static_cast<int32_t>(read_le_u32(encoded.data() + 16));
  const uint32_t payload_size = read_le_u32(encoded.data() + 20);

  if (magic != kMagic || version != kVersion || !valid_channel(channel) ||
      static_cast<Channel>(channel) != expected_channel ||
      payload_size > max_payload_size) {
    return false;
  }
  out.magic = magic;
  out.version = version;
  out.channel = static_cast<Channel>(channel);
  out.command = command;
  out.request_id = request_id;
  out.status = status;
  out.payload_size = payload_size;
  return true;
}

} // namespace onion::wire
