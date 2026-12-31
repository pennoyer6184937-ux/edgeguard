/**
 * @file edgeguard_server.h
 * EdgeGuard Industrial Multi-Reactor Central Server:
 *  - Device registration & duplicate-login eviction
 *  - 15s timerfd idle disconnect & live DeviceList broadcast
 *  - Live Pub/Sub fan-out (200Hz telemetry + JPEG preview with congestion drop)
 *  - Guaranteed SQLite3 WAL alert persistence & disposition update
 *  - Bidirectional remote control routing (Console -> Device -> Console ACK)
 */

#ifndef EDGEGUARD_SERVER_EDGEGUARD_SERVER_H_
#define EDGEGUARD_SERVER_EDGEGUARD_SERVER_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/turtle_server.h"
#include "event_store.h"
#include "protocol.h"

namespace edgeguard {

struct ServerConfig {
  std::string bind_ip{"0.0.0.0"};
  uint16_t port{20090};
  int reactor_threads{4};
  uint64_t idle_timeout_ms{15000};
  std::string db_path{"/tmp/edgeguard_events.db"};
  TURTLE_SERVER::BackpressureConfig backpressure{};
  size_t video_drop_threshold{65536};  // Drop stale video preview frames if write buffer >= 64KB
};

struct ServerMetrics {
  std::atomic<uint64_t> accepted{0};
  std::atomic<uint64_t> closed{0};
  std::atomic<uint64_t> frames_ok{0};
  std::atomic<uint64_t> telemetry_rx{0};
  std::atomic<uint64_t> video_rx{0};
  std::atomic<uint64_t> video_dropped_congestion{0};
  std::atomic<uint64_t> alerts_persisted{0};
  std::atomic<uint64_t> control_cmds_routed{0};
  std::atomic<uint64_t> duplicate_kicks{0};
  std::atomic<uint64_t> proto_errors{0};
};

class EdgeGuardServer {
 public:
  explicit EdgeGuardServer(ServerConfig cfg);
  ~EdgeGuardServer();

  void Run();
  void Stop() noexcept;

  auto ActiveConnections() const noexcept -> size_t;
  auto Metrics() const noexcept -> const ServerMetrics &;
  auto Store() -> EventStore &;

 private:
  struct ConnRef {
    TURTLE_SERVER::Looper *looper{nullptr};
    int fd{-1};
    uint64_t conn_id{0};
  };

  struct DeviceSession {
    ConnRef ref;
    DeviceSummary summary;
  };

  struct ConsoleSession {
    ConnRef ref;
    uint32_t console_id{0};
    uint32_t subscribed_device_id{0};  // 0 = all devices
  };

  struct PendingControl {
    ConnRef console_ref;
    uint32_t target_device_id{0};
    uint64_t sent_us{0};
  };

  void OnRead(TURTLE_SERVER::Connection *conn);
  void OnClose(TURTLE_SERVER::Connection *conn);

  void HandleFrame(TURTLE_SERVER::Connection *conn, const Frame &frame);
  void BroadcastDeviceList();
  void BroadcastToConsoles(const std::shared_ptr<std::vector<uint8_t>> &wire, uint32_t filter_device_id,
                           bool is_video);

  ServerConfig cfg_;
  ServerMetrics metrics_;
  EventStore store_;

  std::mutex session_mtx_;
  std::unordered_map<uint32_t, DeviceSession> devices_;           // device_id -> DeviceSession
  std::unordered_map<uint64_t, uint32_t> conn_to_device_;         // conn_id -> device_id
  std::unordered_map<uint64_t, ConsoleSession> consoles_;         // conn_id -> ConsoleSession
  std::unordered_map<uint32_t, PendingControl> pending_controls_; // cmd_id -> ConsoleRef
  std::atomic<uint64_t> next_event_id_{1};

  // Declared LAST so ~TurtleServer() stops & joins all Reactor threads BEFORE session maps/store destroy!
  std::unique_ptr<TURTLE_SERVER::TurtleServer> server_;
};

}  // namespace edgeguard

#endif  // EDGEGUARD_SERVER_EDGEGUARD_SERVER_H_
