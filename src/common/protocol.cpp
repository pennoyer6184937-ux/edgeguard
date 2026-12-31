/**
 * @file protocol.cpp
 * EdgeGuard binary framing codec & compact payload serializers.
 */

#include "protocol.h"

#include <chrono>

namespace edgeguard {

namespace {

struct Crc32Table {
  uint32_t entries[256]{};
  Crc32Table() {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int bit = 0; bit < 8; ++bit) {
        c = (c & 1U) ? (0xEDB88320U ^ (c >> 1U)) : (c >> 1U);
      }
      entries[i] = c;
    }
  }
};

const Crc32Table kCrcTable{};

inline void PutBe16(uint8_t *p, uint16_t v) noexcept {
  p[0] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
  p[1] = static_cast<uint8_t>(v & 0xFFU);
}

inline void PutBe32(uint8_t *p, uint32_t v) noexcept {
  p[0] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
  p[1] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
  p[2] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
  p[3] = static_cast<uint8_t>(v & 0xFFU);
}

inline void PutBe64(uint8_t *p, uint64_t v) noexcept {
  PutBe32(p, static_cast<uint32_t>((v >> 32U) & 0xFFFFFFFFULL));
  PutBe32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
}

inline auto GetBe16(const uint8_t *p) noexcept -> uint16_t {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | static_cast<uint16_t>(p[1]));
}

inline auto GetBe32(const uint8_t *p) noexcept -> uint32_t {
  return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
         (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

inline auto GetBe64(const uint8_t *p) noexcept -> uint64_t {
  return (static_cast<uint64_t>(GetBe32(p)) << 32U) | static_cast<uint64_t>(GetBe32(p + 4));
}

class Writer {
 public:
  std::vector<uint8_t> buf;
  void U8(uint8_t v) { buf.push_back(v); }
  void U16(uint16_t v) {
    uint8_t b[2];
    PutBe16(b, v);
    buf.insert(buf.end(), b, b + 2);
  }
  void I16(int16_t v) { U16(static_cast<uint16_t>(v)); }
  void U32(uint32_t v) {
    uint8_t b[4];
    PutBe32(b, v);
    buf.insert(buf.end(), b, b + 4);
  }
  void I32(int32_t v) { U32(static_cast<uint32_t>(v)); }
  void U64(uint64_t v) {
    uint8_t b[8];
    PutBe64(b, v);
    buf.insert(buf.end(), b, b + 8);
  }
  void Str(const std::string &s) {
    U16(static_cast<uint16_t>(s.size()));
    buf.insert(buf.end(), s.begin(), s.end());
  }
  void Bytes(const std::vector<uint8_t> &v) {
    U32(static_cast<uint32_t>(v.size()));
    buf.insert(buf.end(), v.begin(), v.end());
  }
};

class Reader {
 public:
  const uint8_t *p;
  size_t len;
  size_t off{0};
  Reader(const std::vector<uint8_t> &v) : p(v.data()), len(v.size()) {}
  bool Need(size_t n) const { return off + n <= len; }
  bool U8(uint8_t &v) {
    if (!Need(1)) return false;
    v = p[off++];
    return true;
  }
  bool U16(uint16_t &v) {
    if (!Need(2)) return false;
    v = GetBe16(p + off);
    off += 2;
    return true;
  }
  bool I16(int16_t &v) {
    uint16_t u = 0;
    if (!U16(u)) return false;
    v = static_cast<int16_t>(u);
    return true;
  }
  bool U32(uint32_t &v) {
    if (!Need(4)) return false;
    v = GetBe32(p + off);
    off += 4;
    return true;
  }
  bool I32(int32_t &v) {
    uint32_t u = 0;
    if (!U32(u)) return false;
    v = static_cast<int32_t>(u);
    return true;
  }
  bool U64(uint64_t &v) {
    if (!Need(8)) return false;
    v = GetBe64(p + off);
    off += 8;
    return true;
  }
  bool Str(std::string &s) {
    uint16_t n = 0;
    if (!U16(n) || !Need(n)) return false;
    s.assign(reinterpret_cast<const char *>(p + off), n);
    off += n;
    return true;
  }
  bool Bytes(std::vector<uint8_t> &v) {
    uint32_t n = 0;
    if (!U32(n) || !Need(n)) return false;
    v.assign(p + off, p + off + n);
    off += n;
    return true;
  }
};

}  // namespace

auto ComputeCrc32(const uint8_t *data, size_t len) noexcept -> uint32_t {
  uint32_t crc = 0xFFFFFFFFU;
  for (size_t i = 0; i < len; ++i) {
    crc = kCrcTable.entries[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8U);
  }
  return crc ^ 0xFFFFFFFFU;
}

void EncodeFrame(const Frame &frame, std::vector<uint8_t> &out) {
  const uint32_t plen = static_cast<uint32_t>(frame.payload.size());
  const size_t total = kHeaderSize + plen + kCrcSize;
  const size_t base = out.size();
  out.resize(base + total);
  uint8_t *p = out.data() + base;

  PutBe16(p + 0, kMagic);
  p[2] = frame.version;
  p[3] = static_cast<uint8_t>(frame.type);
  PutBe32(p + 4, plen);
  PutBe32(p + 8, frame.device_id);
  PutBe32(p + 12, frame.seq);
  PutBe64(p + 16, frame.timestamp_us);
  if (plen > 0) {
    std::memcpy(p + kHeaderSize, frame.payload.data(), plen);
  }
  const uint32_t crc = ComputeCrc32(p, kHeaderSize + plen);
  PutBe32(p + kHeaderSize + plen, crc);
}

auto EncodeFrameVec(const Frame &frame) -> std::vector<uint8_t> {
  std::vector<uint8_t> v;
  v.reserve(kHeaderSize + frame.payload.size() + kCrcSize);
  EncodeFrame(frame, v);
  return v;
}

auto DecodeFrame(const uint8_t *data, size_t len, Frame &out, size_t &consumed) -> DecodeResult {
  consumed = 0;
  if (len < 2) return DecodeResult::kIncomplete;
  if (GetBe16(data) != kMagic) return DecodeResult::kBadMagic;
  if (len < kHeaderSize) return DecodeResult::kIncomplete;
  if (data[2] != kVersion) return DecodeResult::kBadVersion;
  const uint32_t plen = GetBe32(data + 4);
  if (plen > kMaxPayloadLen) return DecodeResult::kOversized;
  const size_t total = kHeaderSize + static_cast<size_t>(plen) + kCrcSize;
  if (len < total) return DecodeResult::kIncomplete;

  const uint32_t exp_crc = GetBe32(data + kHeaderSize + plen);
  const uint32_t act_crc = ComputeCrc32(data, kHeaderSize + plen);
  if (exp_crc != act_crc) return DecodeResult::kBadCrc;

  out.version = data[2];
  out.type = static_cast<MsgType>(data[3]);
  out.device_id = GetBe32(data + 8);
  out.seq = GetBe32(data + 12);
  out.timestamp_us = GetBe64(data + 16);
  out.payload.assign(data + kHeaderSize, data + kHeaderSize + plen);
  consumed = total;
  return DecodeResult::kOk;
}

auto PackRegister(const RegisterPayload &p) -> std::vector<uint8_t> {
  Writer w;
  w.U8(static_cast<uint8_t>(p.role));
  w.I32(p.tilt_threshold_cdeg);
  w.Str(p.fw_version);
  w.Str(p.device_name);
  return w.buf;
}

auto UnpackRegister(const std::vector<uint8_t> &buf, RegisterPayload &out) -> bool {
  Reader r(buf);
  uint8_t role = 0;
  if (!r.U8(role) || !r.I32(out.tilt_threshold_cdeg) || !r.Str(out.fw_version) || !r.Str(out.device_name)) {
    return false;
  }
  out.role = static_cast<ClientRole>(role);
  return true;
}

auto PackTelemetry(const TelemetryPayload &p) -> std::vector<uint8_t> {
  Writer w;
  w.I32(p.pitch_cdeg);
  w.I32(p.roll_cdeg);
  w.I32(p.accel_mg);
  w.U8(p.alert_flags);
  w.U8(p.temp_c);
  w.U16(p.reserved);
  w.U32(p.mcu_tick_ms);
  return w.buf;
}

auto UnpackTelemetry(const std::vector<uint8_t> &buf, TelemetryPayload &out) -> bool {
  Reader r(buf);
  return r.I32(out.pitch_cdeg) && r.I32(out.roll_cdeg) && r.I32(out.accel_mg) && r.U8(out.alert_flags) &&
         r.U8(out.temp_c) && r.U16(out.reserved) && r.U32(out.mcu_tick_ms);
}

auto PackAlert(const AlertPayload &p) -> std::vector<uint8_t> {
  Writer w;
  w.U64(p.event_id);
  w.U8(p.alert_type);
  w.I32(p.pitch_cdeg);
  w.I32(p.roll_cdeg);
  w.I32(p.threshold_cdeg);
  w.U16(static_cast<uint16_t>(p.pitch_wave_cdeg.size()));
  for (int16_t s : p.pitch_wave_cdeg) {
    w.I16(s);
  }
  w.Bytes(p.jpeg_data);
  return w.buf;
}

auto UnpackAlert(const std::vector<uint8_t> &buf, AlertPayload &out) -> bool {
  Reader r(buf);
  uint16_t wcnt = 0;
  if (!r.U64(out.event_id) || !r.U8(out.alert_type) || !r.I32(out.pitch_cdeg) || !r.I32(out.roll_cdeg) ||
      !r.I32(out.threshold_cdeg) || !r.U16(wcnt)) {
    return false;
  }
  out.pitch_wave_cdeg.resize(wcnt);
  for (uint16_t i = 0; i < wcnt; ++i) {
    if (!r.I16(out.pitch_wave_cdeg[i])) return false;
  }
  return r.Bytes(out.jpeg_data);
}

auto PackControlCmd(const ControlCmdPayload &p) -> std::vector<uint8_t> {
  Writer w;
  w.U32(p.cmd_id);
  w.U32(p.target_device_id);
  w.U8(static_cast<uint8_t>(p.cmd_type));
  w.I32(p.arg_i32);
  return w.buf;
}

auto UnpackControlCmd(const std::vector<uint8_t> &buf, ControlCmdPayload &out) -> bool {
  Reader r(buf);
  uint8_t ct = 0;
  if (!r.U32(out.cmd_id) || !r.U32(out.target_device_id) || !r.U8(ct) || !r.I32(out.arg_i32)) return false;
  out.cmd_type = static_cast<ControlCmdType>(ct);
  return true;
}

auto PackControlAck(const ControlAckPayload &p) -> std::vector<uint8_t> {
  Writer w;
  w.U32(p.cmd_id);
  w.U32(p.target_device_id);
  w.U8(p.status_code);
  w.I32(p.applied_value);
  w.Str(p.message);
  return w.buf;
}

auto UnpackControlAck(const std::vector<uint8_t> &buf, ControlAckPayload &out) -> bool {
  Reader r(buf);
  return r.U32(out.cmd_id) && r.U32(out.target_device_id) && r.U8(out.status_code) && r.I32(out.applied_value) &&
         r.Str(out.message);
}

auto PackDeviceList(const std::vector<DeviceSummary> &list) -> std::vector<uint8_t> {
  Writer w;
  w.U16(static_cast<uint16_t>(list.size()));
  for (const auto &d : list) {
    w.U32(d.device_id);
    w.U8(d.online);
    w.U8(d.in_alert);
    w.I32(d.tilt_threshold_cdeg);
    w.I32(d.last_pitch_cdeg);
    w.I32(d.last_roll_cdeg);
    w.U32(d.alert_count);
    w.Str(d.fw_version);
    w.Str(d.device_name);
  }
  return w.buf;
}

auto UnpackDeviceList(const std::vector<uint8_t> &buf, std::vector<DeviceSummary> &out) -> bool {
  Reader r(buf);
  uint16_t cnt = 0;
  if (!r.U16(cnt)) return false;
  out.clear();
  out.resize(cnt);
  for (uint16_t i = 0; i < cnt; ++i) {
    auto &d = out[i];
    if (!r.U32(d.device_id) || !r.U8(d.online) || !r.U8(d.in_alert) || !r.I32(d.tilt_threshold_cdeg) ||
        !r.I32(d.last_pitch_cdeg) || !r.I32(d.last_roll_cdeg) || !r.U32(d.alert_count) || !r.Str(d.fw_version) ||
        !r.Str(d.device_name)) {
      return false;
    }
  }
  return true;
}

auto PackResolveAlert(const ResolveAlertPayload &p) -> std::vector<uint8_t> {
  Writer w;
  w.U64(p.event_id);
  w.Str(p.note);
  return w.buf;
}

auto UnpackResolveAlert(const std::vector<uint8_t> &buf, ResolveAlertPayload &out) -> bool {
  Reader r(buf);
  return r.U64(out.event_id) && r.Str(out.note);
}

auto NowMonoUs() noexcept -> uint64_t {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

auto NowEpochMs() noexcept -> int64_t {
  return static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
}

}  // namespace edgeguard
