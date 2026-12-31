/**
 * @file edgeguard_server.cpp
 * EdgeGuard Industrial Multi-Reactor Central Server implementation.
 */

#include "edgeguard_server.h"

#include <iostream>
#include <utility>

namespace edgeguard {

EdgeGuardServer::EdgeGuardServer(ServerConfig cfg) : cfg_(std::move(cfg)) {
  if (!store_.Open(cfg_.db_path)) {
    std::cerr << "[ERROR] Failed to open SQLite event store: " << cfg_.db_path << "\n";
  }
  TURTLE_SERVER::NetAddress addr(cfg_.bind_ip.c_str(), cfg_.port);
  server_ = std::make_unique<TURTLE_SERVER::TurtleServer>(addr, cfg_.reactor_threads, cfg_.idle_timeout_ms);
  server_->SetBackpressureConfig(cfg_.backpressure);
  server_->OnAccept([this](TURTLE_SERVER::Connection *) {
    metrics_.accepted.fetch_add(1, std::memory_order_relaxed);
  });
  server_->OnHandle([this](TURTLE_SERVER::Connection *conn) { OnRead(conn); });
  server_->OnClose([this](TURTLE_SERVER::Connection *conn) { OnClose(conn); });
}

EdgeGuardServer::~EdgeGuardServer() {
  Stop();
  server_.reset();  // Join all Reactor threads before tearing down session maps & SQLite store
}

void EdgeGuardServer::Run() { server_->Begin(); }

void EdgeGuardServer::Stop() noexcept {
  if (server_) server_->Stop();
}

auto EdgeGuardServer::ActiveConnections() const noexcept -> size_t {
  return server_ ? server_->TotalConnections() : 0;
}

auto EdgeGuardServer::Metrics() const noexcept -> const ServerMetrics & { return metrics_; }

auto EdgeGuardServer::Store() -> EventStore & { return store_; }

void EdgeGuardServer::OnRead(TURTLE_SERVER::Connection *conn) {
  auto [n, peer_closed] = conn->Recv();
  (void)n;
  Frame frame;
  while (conn->GetReadBufferSize() > 0 && !conn->IsClosed()) {
    size_t consumed = 0;
    DecodeResult res = DecodeFrame(conn->Read(), conn->GetReadBufferSize(), frame, consumed);
    if (res == DecodeResult::kIncomplete) break;
    if (res != DecodeResult::kOk) {
      metrics_.proto_errors.fetch_add(1, std::memory_order_relaxed);
      conn->GetLooper()->DeleteConnectionIfId(conn->GetFd(), conn->GetConnId());
      return;
    }
    conn->ConsumeReadBuffer(consumed);
    metrics_.frames_ok.fetch_add(1, std::memory_order_relaxed);
    HandleFrame(conn, frame);
    if (conn->IsReadPaused()) break;
  }
  if (peer_closed && !conn->IsClosed()) {
    conn->GetLooper()->DeleteConnectionIfId(conn->GetFd(), conn->GetConnId());
  }
}

void EdgeGuardServer::OnClose(TURTLE_SERVER::Connection *conn) {
  metrics_.closed.fetch_add(1, std::memory_order_relaxed);
  const uint64_t cid = conn->GetConnId();
  bool device_changed = false;
  {
    std::lock_guard<std::mutex> lock(session_mtx_);
    consoles_.erase(cid);
    auto it = conn_to_device_.find(cid);
    if (it != conn_to_device_.end()) {
      uint32_t dev_id = it->second;
      conn_to_device_.erase(it);
      auto dit = devices_.find(dev_id);
      if (dit != devices_.end() && dit->second.ref.conn_id == cid) {
        dit->second.summary.online = 0;
        dit->second.ref = ConnRef{};
        device_changed = true;
      }
    }
  }
  if (device_changed) {
    BroadcastDeviceList();
  }
}

void EdgeGuardServer::HandleFrame(TURTLE_SERVER::Connection *conn, const Frame &frame) {
  const ConnRef self{conn->GetLooper(), conn->GetFd(), conn->GetConnId()};

  switch (frame.type) {
    case MsgType::kHeartbeat: {
      Frame ack;
      ack.type = MsgType::kHeartbeatAck;
      ack.device_id = frame.device_id;
      ack.seq = frame.seq;
      ack.timestamp_us = frame.timestamp_us;
      auto wire = EncodeFrameVec(ack);
      (void)conn->SendData(wire.data(), wire.size());
      break;
    }

    case MsgType::kRegister: {
      RegisterPayload reg;
      if (!UnpackRegister(frame.payload, reg)) return;
      bool kicked_old = false;
      ConnRef old_ref{};
      {
        std::lock_guard<std::mutex> lock(session_mtx_);
        if (reg.role == ClientRole::kConsole) {
          ConsoleSession cs;
          cs.ref = self;
          cs.console_id = frame.device_id;
          cs.subscribed_device_id = 0;
          consoles_[self.conn_id] = cs;
        } else {
          auto it = devices_.find(frame.device_id);
          if (it != devices_.end() && it->second.summary.online && it->second.ref.conn_id != self.conn_id) {
            // Duplicate-login eviction: kick stale session cleanly
            old_ref = it->second.ref;
            conn_to_device_.erase(old_ref.conn_id);
            kicked_old = true;
            metrics_.duplicate_kicks.fetch_add(1, std::memory_order_relaxed);
          }
          DeviceSession &ds = devices_[frame.device_id];
          ds.ref = self;
          ds.summary.device_id = frame.device_id;
          ds.summary.online = 1;
          ds.summary.tilt_threshold_cdeg = reg.tilt_threshold_cdeg;
          ds.summary.fw_version = reg.fw_version;
          ds.summary.device_name = reg.device_name;
          conn_to_device_[self.conn_id] = frame.device_id;
        }
      }
      if (kicked_old && old_ref.looper != nullptr) {
        old_ref.looper->DeleteConnectionIfId(old_ref.fd, old_ref.conn_id);
      }

      Frame ack;
      ack.type = MsgType::kRegisterAck;
      ack.device_id = frame.device_id;
      ack.seq = frame.seq;
      ack.timestamp_us = frame.timestamp_us;
      ack.payload = {static_cast<uint8_t>(0), static_cast<uint8_t>(kicked_old ? 1 : 0)};
      auto wire = EncodeFrameVec(ack);
      (void)conn->SendData(wire.data(), wire.size());

      BroadcastDeviceList();
      break;
    }

    case MsgType::kSubscribe: {
      uint32_t target = frame.device_id;
      {
        std::lock_guard<std::mutex> lock(session_mtx_);
        auto it = consoles_.find(self.conn_id);
        if (it != consoles_.end()) {
          it->second.subscribed_device_id = target;
        }
      }
      BroadcastDeviceList();
      break;
    }

    case MsgType::kTelemetry: {
      metrics_.telemetry_rx.fetch_add(1, std::memory_order_relaxed);
      TelemetryPayload tp;
      if (UnpackTelemetry(frame.payload, tp)) {
        std::lock_guard<std::mutex> lock(session_mtx_);
        auto it = devices_.find(frame.device_id);
        if (it != devices_.end()) {
          it->second.summary.last_pitch_cdeg = tp.pitch_cdeg;
          it->second.summary.last_roll_cdeg = tp.roll_cdeg;
          it->second.summary.in_alert = (tp.alert_flags != 0) ? 1 : 0;
        }
      }
      // Forward live telemetry to subscribed consoles (only if any console is connected)
      bool has_consoles = false;
      {
        std::lock_guard<std::mutex> lock(session_mtx_);
        has_consoles = !consoles_.empty();
      }
      if (has_consoles) {
        auto wire = std::make_shared<std::vector<uint8_t>>(EncodeFrameVec(frame));
        BroadcastToConsoles(wire, frame.device_id, false);
      }
      // Reply lightweight HeartbeatAck when device requests RTT tracking (seq > 0)
      if ((frame.seq & 0x80000000U) != 0U) {
        Frame ack;
        ack.type = MsgType::kHeartbeatAck;
        ack.device_id = frame.device_id;
        ack.seq = frame.seq;
        ack.timestamp_us = frame.timestamp_us;
        auto wire = EncodeFrameVec(ack);
        (void)conn->SendData(wire.data(), wire.size());
      }
      break;
    }

    case MsgType::kVideoFrame: {
      metrics_.video_rx.fetch_add(1, std::memory_order_relaxed);
      auto wire = std::make_shared<std::vector<uint8_t>>(EncodeFrameVec(frame));
      // Differentiated backpressure: drop stale video preview frames if console write_buffer >= 64KB!
      BroadcastToConsoles(wire, frame.device_id, true);
      break;
    }

    case MsgType::kAlertEvent: {
      AlertPayload alert;
      if (!UnpackAlert(frame.payload, alert)) return;
      if (alert.event_id == 0) {
        alert.event_id = next_event_id_.fetch_add(1, std::memory_order_relaxed);
      }
      std::string dev_name = "Device-" + std::to_string(frame.device_id);
      {
        std::lock_guard<std::mutex> lock(session_mtx_);
        auto it = devices_.find(frame.device_id);
        if (it != devices_.end()) {
          dev_name = it->second.summary.device_name;
          it->second.summary.alert_count++;
          it->second.summary.in_alert = 1;
        }
      }
      // Guaranteed persistence in center SQLite3 WAL store
      if (store_.InsertAlert(alert.event_id, frame.device_id, dev_name, NowEpochMs(), alert.alert_type,
                             alert.pitch_cdeg, alert.roll_cdeg, alert.threshold_cdeg, alert.pitch_wave_cdeg,
                             alert.jpeg_data)) {
        metrics_.alerts_persisted.fetch_add(1, std::memory_order_relaxed);
      }
      // Broadcast non-droppable alert event to ALL consoles
      Frame fwd = frame;
      fwd.payload = PackAlert(alert);
      auto wire = std::make_shared<std::vector<uint8_t>>(EncodeFrameVec(fwd));
      BroadcastToConsoles(wire, 0, false);
      BroadcastDeviceList();
      break;
    }

    case MsgType::kControlCmd: {
      ControlCmdPayload cmd;
      if (!UnpackControlCmd(frame.payload, cmd)) return;
      metrics_.control_cmds_routed.fetch_add(1, std::memory_order_relaxed);

      ConnRef target_ref{};
      bool target_online = false;
      {
        std::lock_guard<std::mutex> lock(session_mtx_);
        auto it = devices_.find(cmd.target_device_id);
        if (it != devices_.end() && it->second.summary.online && it->second.ref.looper != nullptr) {
          target_ref = it->second.ref;
          target_online = true;
          pending_controls_[cmd.cmd_id] = PendingControl{self, cmd.target_device_id, NowMonoUs()};
        }
      }
      if (!target_online) {
        ControlAckPayload ack_p{cmd.cmd_id, cmd.target_device_id, 1, 0, "Device offline"};
        Frame ack;
        ack.type = MsgType::kControlAck;
        ack.device_id = cmd.target_device_id;
        ack.seq = frame.seq;
        ack.timestamp_us = frame.timestamp_us;
        ack.payload = PackControlAck(ack_p);
        auto wire = EncodeFrameVec(ack);
        (void)conn->SendData(wire.data(), wire.size());
        return;
      }
      auto wire = std::make_shared<std::vector<uint8_t>>(EncodeFrameVec(frame));
      target_ref.looper->SendIfAlive(target_ref.fd, target_ref.conn_id, wire, false);
      break;
    }

    case MsgType::kControlAck: {
      ControlAckPayload ack_p;
      if (!UnpackControlAck(frame.payload, ack_p)) return;
      ConnRef console_ref{};
      bool found = false;
      {
        std::lock_guard<std::mutex> lock(session_mtx_);
        auto dit = devices_.find(ack_p.target_device_id);
        if (dit != devices_.end() && ack_p.status_code == 0 && ack_p.applied_value > 0) {
          dit->second.summary.tilt_threshold_cdeg = ack_p.applied_value;
        }
        auto pit = pending_controls_.find(ack_p.cmd_id);
        if (pit != pending_controls_.end()) {
          console_ref = pit->second.console_ref;
          pending_controls_.erase(pit);
          found = true;
        }
      }
      if (found && console_ref.looper != nullptr) {
        auto wire = std::make_shared<std::vector<uint8_t>>(EncodeFrameVec(frame));
        console_ref.looper->SendIfAlive(console_ref.fd, console_ref.conn_id, wire, false);
      }
      BroadcastDeviceList();
      break;
    }

    case MsgType::kResolveAlert: {
      ResolveAlertPayload rp;
      if (!UnpackResolveAlert(frame.payload, rp)) return;
      bool ok = store_.MarkResolved(rp.event_id, rp.note);
      Frame ack;
      ack.type = MsgType::kResolveAck;
      ack.device_id = frame.device_id;
      ack.seq = frame.seq;
      ack.timestamp_us = frame.timestamp_us;
      ack.payload = {static_cast<uint8_t>(ok ? 0 : 1)};
      auto wire = EncodeFrameVec(ack);
      (void)conn->SendData(wire.data(), wire.size());
      break;
    }

    default:
      break;
  }
}

void EdgeGuardServer::BroadcastDeviceList() {
  std::vector<DeviceSummary> list;
  std::vector<ConnRef> targets;
  {
    std::lock_guard<std::mutex> lock(session_mtx_);
    if (consoles_.empty()) return;
    list.reserve(devices_.size());
    for (const auto &kv : devices_) {
      list.push_back(kv.second.summary);
    }
    targets.reserve(consoles_.size());
    for (const auto &kv : consoles_) {
      targets.push_back(kv.second.ref);
    }
  }
  Frame f;
  f.type = MsgType::kDeviceList;
  f.timestamp_us = NowMonoUs();
  f.payload = PackDeviceList(list);
  auto wire = std::make_shared<std::vector<uint8_t>>(EncodeFrameVec(f));
  for (const auto &ref : targets) {
    if (ref.looper != nullptr) {
      ref.looper->SendIfAlive(ref.fd, ref.conn_id, wire, false);
    }
  }
}

void EdgeGuardServer::BroadcastToConsoles(const std::shared_ptr<std::vector<uint8_t>> &wire, uint32_t filter_device_id,
                                          bool is_video) {
  std::vector<ConnRef> targets;
  {
    std::lock_guard<std::mutex> lock(session_mtx_);
    for (const auto &kv : consoles_) {
      const auto &cs = kv.second;
      if (filter_device_id == 0 || cs.subscribed_device_id == 0 || cs.subscribed_device_id == filter_device_id) {
        targets.push_back(cs.ref);
      }
    }
  }
  for (const auto &ref : targets) {
    if (ref.looper != nullptr) {
      ref.looper->SendIfAlive(ref.fd, ref.conn_id, wire, is_video, cfg_.video_drop_threshold,
                              is_video ? &metrics_.video_dropped_congestion : nullptr);
    }
  }
}

}  // namespace edgeguard
