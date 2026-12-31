/**
 * @file protocol.h
 * EdgeGuard Industrial Device Monitoring & Remote O&M Binary Protocol (C++17).
 *
 * Wire format (Big-Endian):
 *   [0..1]   uint16_t magic         = 0x4547 ("EG")
 *   [2]      uint8_t  version       = 1
 *   [3]      uint8_t  msg_type      (MsgType)
 *   [4..7]   uint32_t payload_len   (0 .. kMaxPayloadLen = 262144)
 *   [8..11]  uint32_t device_id
 *   [12..15] uint32_t seq
 *   [16..23] uint64_t timestamp_us
 *   [24..24+N-1] payload
 *   [24+N..27+N] uint32_t crc32     (IEEE 802.3 over [0 .. 24+N-1])
 */

#ifndef EDGEGUARD_COMMON_PROTOCOL_H_
#define EDGEGUARD_COMMON_PROTOCOL_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace edgeguard {

static constexpr uint16_t kMagic = 0x4547;  // "EG"
static constexpr uint8_t kVersion = 1;
static constexpr size_t kHeaderSize = 24;
static constexpr size_t kCrcSize = 4;
static constexpr size_t kMinFrameSize = kHeaderSize + kCrcSize;  // 28B
static constexpr uint32_t kMaxPayloadLen = 262144;               // 256 KB max (fits JPEG + waveform alert)

enum class MsgType : uint8_t {
  kRegister = 1,      // Device or Console registers session
  kRegisterAck = 2,   // Server acks registration
  kHeartbeat = 3,     // Keepalive / RTT ping
  kHeartbeatAck = 4,  // Keepalive / RTT pong
  kTelemetry = 5,     // 200Hz attitude & sensor telemetry sample
  kVideoFrame = 6,    // Live JPEG preview frame (droppable on congestion)
  kAlertEvent = 7,    // Anomaly event with JPEG snapshot + pre/post waveform (persisted!)
  kSubscribe = 8,     // Console subscribes to device_id (0 = all)
  kControlCmd = 9,    // Console -> Server -> Device remote command
  kControlAck = 10,   // Device -> Server -> Console command execution result
  kDeviceList = 11,   // Server -> Console live device directory update
  kResolveAlert = 12, // Console -> Server mark alert RESOLVED + operator note
  kResolveAck = 13,   // Server -> Console resolve confirmation
};

enum class ClientRole : uint8_t {
  kDevice = 0,
  kConsole = 1,
};

enum class ControlCmdType : uint8_t {
  kSetTiltThreshold = 1,  // arg_i32 = threshold in centi-degrees (e.g. 4500 = 45.0 deg)
  kSnapshotNow = 2,       // trigger immediate evidence snapshot & alert capture
  kInjectTestAlert = 3,   // fault-inject tilt/impact anomaly from console
};

struct Frame {
  uint8_t version{kVersion};
  MsgType type{MsgType::kHeartbeat};
  uint32_t device_id{0};
  uint32_t seq{0};
  uint64_t timestamp_us{0};
  std::vector<uint8_t> payload;
};

enum class DecodeResult {
  kOk = 0,
  kIncomplete,
  kBadMagic,
  kBadVersion,
  kOversized,
  kBadCrc,
};

// Structured business payloads (compact fixed little-endian helpers)
struct RegisterPayload {
  ClientRole role{ClientRole::kDevice};
  int32_t tilt_threshold_cdeg{4500};  // 45.00 deg
  std::string fw_version{"v1.0.0"};
  std::string device_name{"EdgeNode"};
};

struct TelemetryPayload {
  int32_t pitch_cdeg{0};   // pitch * 100
  int32_t roll_cdeg{0};    // roll * 100
  int32_t accel_mg{1000};  // resultant acceleration in mg
  uint8_t alert_flags{0};  // bit0=TILT, bit1=SHOCK
  uint8_t temp_c{35};
  uint16_t reserved{0};
  uint32_t mcu_tick_ms{0};
};

struct AlertPayload {
  uint64_t event_id{0};
  uint8_t alert_type{1};  // 1=TILT, 2=SHOCK, 3=MANUAL_SNAPSHOT
  int32_t pitch_cdeg{0};
  int32_t roll_cdeg{0};
  int32_t threshold_cdeg{4500};
  std::vector<int16_t> pitch_wave_cdeg;  // pre/post attitude curve
  std::vector<uint8_t> jpeg_data;        //现场抓拍图
};

struct ControlCmdPayload {
  uint32_t cmd_id{0};
  uint32_t target_device_id{0};
  ControlCmdType cmd_type{ControlCmdType::kSnapshotNow};
  int32_t arg_i32{0};
};

struct ControlAckPayload {
  uint32_t cmd_id{0};
  uint32_t target_device_id{0};
  uint8_t status_code{0};  // 0=OK, 1=OFFLINE, 2=TIMEOUT, 3=INVALID
  int32_t applied_value{0};
  std::string message;
};

struct DeviceSummary {
  uint32_t device_id{0};
  uint8_t online{0};
  uint8_t in_alert{0};
  int32_t tilt_threshold_cdeg{4500};
  int32_t last_pitch_cdeg{0};
  int32_t last_roll_cdeg{0};
  uint32_t alert_count{0};
  std::string fw_version;
  std::string device_name;
};

struct ResolveAlertPayload {
  uint64_t event_id{0};
  std::string note;
};

auto ComputeCrc32(const uint8_t *data, size_t len) noexcept -> uint32_t;
void EncodeFrame(const Frame &frame, std::vector<uint8_t> &out);
auto EncodeFrameVec(const Frame &frame) -> std::vector<uint8_t>;
auto DecodeFrame(const uint8_t *data, size_t len, Frame &out, size_t &consumed) -> DecodeResult;

// Payload serializers / deserializers
auto PackRegister(const RegisterPayload &p) -> std::vector<uint8_t>;
auto UnpackRegister(const std::vector<uint8_t> &buf, RegisterPayload &out) -> bool;

auto PackTelemetry(const TelemetryPayload &p) -> std::vector<uint8_t>;
auto UnpackTelemetry(const std::vector<uint8_t> &buf, TelemetryPayload &out) -> bool;

auto PackAlert(const AlertPayload &p) -> std::vector<uint8_t>;
auto UnpackAlert(const std::vector<uint8_t> &buf, AlertPayload &out) -> bool;

auto PackControlCmd(const ControlCmdPayload &p) -> std::vector<uint8_t>;
auto UnpackControlCmd(const std::vector<uint8_t> &buf, ControlCmdPayload &out) -> bool;

auto PackControlAck(const ControlAckPayload &p) -> std::vector<uint8_t>;
auto UnpackControlAck(const std::vector<uint8_t> &buf, ControlAckPayload &out) -> bool;

auto PackDeviceList(const std::vector<DeviceSummary> &list) -> std::vector<uint8_t>;
auto UnpackDeviceList(const std::vector<uint8_t> &buf, std::vector<DeviceSummary> &out) -> bool;

auto PackResolveAlert(const ResolveAlertPayload &p) -> std::vector<uint8_t>;
auto UnpackResolveAlert(const std::vector<uint8_t> &buf, ResolveAlertPayload &out) -> bool;

auto NowMonoUs() noexcept -> uint64_t;
auto NowEpochMs() noexcept -> int64_t;

}  // namespace edgeguard

#endif  // EDGEGUARD_COMMON_PROTOCOL_H_
