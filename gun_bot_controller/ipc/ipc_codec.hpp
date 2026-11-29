// A55 side of the A55 <-> M33 IPC frame format (../../IPC.md).
// Mirrors gun_bot/m33_firmware/gun_controller/src/ipc.{h,c} and
// gun_bot_controller/tools/ipc_tool.py. Header-only, no dependencies.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace mobturret::ipc {

constexpr uint8_t kVersion = 1;
constexpr uint8_t kFlagAck = 0x01;
constexpr size_t kHeader = 12;
constexpr size_t kMaxPayload = 256;

enum Msg : uint16_t {
  SET_TARGET = 0x0001, FIRE = 0x0002, MODE = 0x0003, HEARTBEAT = 0x0004,
  CONFIG = 0x0005, EMERGENCY_STOP = 0x0006, PING = 0x0007,
  SERVO_JOG = 0x0010, SET_RATE = 0x0011,
  TELEMETRY = 0x0081, ACK = 0x0082, ALERT = 0x0083, PONG = 0x0084,
  SERVO_DIAG = 0x0085,
};
enum ModeVal : uint8_t { MODE_MANUAL = 0, MODE_AUTO = 1, MODE_SAFE = 2 };
enum Alert : uint16_t { ALERT_STALL = 0x0004, ALERT_SEQ_GAP = 0x0005, ALERT_WATCHDOG = 0x0006 };

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF.
inline uint16_t crc16(const uint8_t* d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= static_cast<uint16_t>(d[i]) << 8;
    for (int b = 0; b < 8; b++)
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}

inline void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
inline void put32(uint8_t* p, uint32_t v) { put16(p, uint16_t(v)); put16(p + 2, uint16_t(v >> 16)); }
inline uint16_t get16(const uint8_t* p) { return uint16_t(p[0] | (uint16_t(p[1]) << 8)); }
inline uint32_t get32(const uint8_t* p) { return get16(p) | (uint32_t(get16(p + 2)) << 16); }

inline std::vector<uint8_t> build(uint16_t id, uint32_t seq, const uint8_t* payload = nullptr,
                                  uint16_t len = 0, uint8_t flags = 0) {
  std::vector<uint8_t> f(kHeader + len + 2, 0);
  put16(&f[0], id);
  f[2] = kVersion;
  f[3] = flags;
  put16(&f[4], len);
  put32(&f[8], seq);
  if (len) std::memcpy(&f[kHeader], payload, len);
  put16(&f[kHeader + len], crc16(f.data(), kHeader + len));
  while (f.size() % 4) f.push_back(0);
  return f;
}

struct Frame {
  uint16_t id = 0;
  uint8_t ver = 0, flags = 0;
  uint32_t seq = 0;
  std::vector<uint8_t> payload;
};

inline std::optional<Frame> parse(const uint8_t* b, size_t n) {
  if (n < kHeader + 2) return std::nullopt;
  const uint16_t len = get16(b + 4);
  if (len > kMaxPayload || kHeader + len + 2 > n) return std::nullopt;
  if (get16(b + kHeader + len) != crc16(b, kHeader + len)) return std::nullopt;
  Frame f;
  f.id = get16(b);
  f.ver = b[2];
  f.flags = b[3];
  f.seq = get32(b + 8);
  f.payload.assign(b + kHeader, b + kHeader + len);
  return f;
}

}  // namespace mobturret::ipc
