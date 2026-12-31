#include "net_worker.h"

#include <QAbstractSocket>
#include <algorithm>

namespace edgeguard {

NetWorker::NetWorker(QString host, uint16_t port, QObject *parent)
    : QObject(parent), host_(std::move(host)), port_(port) {}

void NetWorker::start() {
  stopping_ = false;
  socket_ = new QTcpSocket(this);
  reconnect_timer_ = new QTimer(this);
  reconnect_timer_->setSingleShot(true);
  heartbeat_timer_ = new QTimer(this);
  batch_timer_ = new QTimer(this);

  connect(socket_, &QTcpSocket::connected, this, &NetWorker::onConnected);
  connect(socket_, &QTcpSocket::disconnected, this, &NetWorker::onDisconnected);
  connect(socket_, &QTcpSocket::readyRead, this, &NetWorker::onReadyRead);
  connect(socket_, &QAbstractSocket::errorOccurred, this, &NetWorker::onSocketError);
  connect(reconnect_timer_, &QTimer::timeout, this, &NetWorker::attemptConnect);
  connect(heartbeat_timer_, &QTimer::timeout, this, &NetWorker::onHeartbeatTimer);
  connect(batch_timer_, &QTimer::timeout, this, &NetWorker::onFlushBatchTimer);

  // 16ms bounded batch flush (~62.5 Hz) prevents 200Hz per-packet signal storms on UI thread
  batch_timer_->start(16);
  attemptConnect();
}

void NetWorker::stop() {
  stopping_ = true;
  if (reconnect_timer_) reconnect_timer_->stop();
  if (heartbeat_timer_) heartbeat_timer_->stop();
  if (batch_timer_) batch_timer_->stop();
  if (socket_) {
    socket_->disconnectFromHost();
    socket_->close();
  }
}

void NetWorker::attemptConnect() {
  if (stopping_ || socket_ == nullptr) return;
  if (socket_->state() != QAbstractSocket::UnconnectedState) {
    socket_->abort();
  }
  emit connectionStateChanged(false, QString("Connecting %1:%2...").arg(host_).arg(port_));
  socket_->connectToHost(host_, port_);
}

void NetWorker::onConnected() {
  rx_buf_.clear();
  backoff_ms_ = 300;
  socket_->setSocketOption(QAbstractSocket::LowDelayOption, 1);

  RegisterPayload reg;
  reg.role = ClientRole::kConsole;
  reg.fw_version = "qt5-console-1.0";
  reg.device_name = "Qt5-HMI-Console";
  Frame f{kVersion, MsgType::kRegister, 9001, seq_++, NowMonoUs(), PackRegister(reg)};
  sendFrame(f);

  Frame sub{kVersion, MsgType::kSubscribe, subscribed_dev_, seq_++, NowMonoUs(), {}};
  sendFrame(sub);

  heartbeat_timer_->start(3000);
  if (ever_connected_) {
    ++reconnect_count_;
    emit reconnectSucceeded(reconnect_count_);
  }
  ever_connected_ = true;
  emit connectionStateChanged(true, QString("Connected %1:%2").arg(host_).arg(port_));
}

void NetWorker::onDisconnected() {
  if (heartbeat_timer_) heartbeat_timer_->stop();
  emit connectionStateChanged(false, QString("Disconnected, retry in %1ms").arg(backoff_ms_));
  if (!stopping_ && reconnect_timer_) {
    reconnect_timer_->start(backoff_ms_);
    backoff_ms_ = std::min(backoff_ms_ * 2, 5000);
  }
}

void NetWorker::onSocketError(QAbstractSocket::SocketError) {
  if (stopping_) return;
  if (socket_->state() == QAbstractSocket::UnconnectedState && reconnect_timer_ && !reconnect_timer_->isActive()) {
    emit connectionStateChanged(false, QString("Retry in %1ms (%2)").arg(backoff_ms_).arg(socket_->errorString()));
    reconnect_timer_->start(backoff_ms_);
    backoff_ms_ = std::min(backoff_ms_ * 2, 5000);
  }
}

void NetWorker::onHeartbeatTimer() {
  if (socket_ && socket_->state() == QAbstractSocket::ConnectedState) {
    Frame hb{kVersion, MsgType::kHeartbeat, 9001, seq_++, NowMonoUs(), {}};
    sendFrame(hb);
  }
}

void NetWorker::onFlushBatchTimer() {
  if (!pending_batch_.isEmpty()) {
    QVector<TelemetryPoint> out;
    out.swap(pending_batch_);
    emit telemetryBatchReady(out);
  }
}

void NetWorker::subscribeDevice(uint32_t device_id) {
  subscribed_dev_ = device_id;
  if (socket_ && socket_->state() == QAbstractSocket::ConnectedState) {
    Frame sub{kVersion, MsgType::kSubscribe, device_id, seq_++, NowMonoUs(), {}};
    sendFrame(sub);
  }
}

void NetWorker::sendControlCmd(uint32_t target_device_id, uint8_t cmd_type, int32_t arg_i32) {
  if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState) return;
  ControlCmdPayload cmd;
  cmd.cmd_id = next_cmd_id_++;
  cmd.target_device_id = target_device_id;
  cmd.cmd_type = static_cast<ControlCmdType>(cmd_type);
  cmd.arg_i32 = arg_i32;
  Frame f{kVersion, MsgType::kControlCmd, target_device_id, seq_++, NowMonoUs(), PackControlCmd(cmd)};
  sendFrame(f);
}

void NetWorker::sendResolveAlert(uint64_t event_id, const QString &note) {
  if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState) return;
  ResolveAlertPayload rp{event_id, note.toStdString()};
  Frame f{kVersion, MsgType::kResolveAlert, 9001, seq_++, NowMonoUs(), PackResolveAlert(rp)};
  sendFrame(f);
}

void NetWorker::sendFrame(const Frame &f) {
  if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState) return;
  auto wire = EncodeFrameVec(f);
  socket_->write(reinterpret_cast<const char *>(wire.data()), static_cast<qint64>(wire.size()));
}

void NetWorker::onReadyRead() {
  QByteArray bytes = socket_->readAll();
  if (bytes.isEmpty()) return;
  const auto *p = reinterpret_cast<const uint8_t *>(bytes.constData());
  rx_buf_.insert(rx_buf_.end(), p, p + bytes.size());

  size_t off = 0;
  while (rx_buf_.size() - off >= kMinFrameSize) {
    Frame f;
    size_t consumed = 0;
    DecodeResult res = DecodeFrame(rx_buf_.data() + off, rx_buf_.size() - off, f, consumed);
    if (res == DecodeResult::kIncomplete) break;
    if (res != DecodeResult::kOk) {
      rx_buf_.clear();
      return;
    }
    off += consumed;
    handleIncomingFrame(f);
  }
  if (off > 0) {
    rx_buf_.erase(rx_buf_.begin(), rx_buf_.begin() + static_cast<std::ptrdiff_t>(off));
  }
}

void NetWorker::handleIncomingFrame(const Frame &f) {
  switch (f.type) {
    case MsgType::kDeviceList: {
      std::vector<DeviceSummary> list;
      if (UnpackDeviceList(f.payload, list)) {
        emit deviceListUpdated(list);
      }
      break;
    }
    case MsgType::kTelemetry: {
      TelemetryPayload tp;
      if (UnpackTelemetry(f.payload, tp)) {
        if (pending_batch_.size() >= kMaxBatchQueue) {
          pending_batch_.pop_front();  // Bounded queue drop-oldest prevents memory blowup
        }
        TelemetryPoint pt;
        pt.device_id = f.device_id;
        pt.pitch_deg = tp.pitch_cdeg / 100.0;
        pt.roll_deg = tp.roll_cdeg / 100.0;
        pt.accel_mg = tp.accel_mg;
        pt.in_alert = (tp.alert_flags != 0);
        pt.temp_c = tp.temp_c;
        pt.timestamp_us = f.timestamp_us;
        pending_batch_.push_back(pt);
      }
      break;
    }
    case MsgType::kVideoFrame: {
      // Decode JPEG off the UI thread so main GUI thread stays <5ms responsive!
      QImage img;
      if (img.loadFromData(f.payload.data(), static_cast<int>(f.payload.size()), "JPG")) {
        emit videoFrameReady(f.device_id, img);
      }
      break;
    }
    case MsgType::kAlertEvent: {
      AlertPayload alert;
      if (UnpackAlert(f.payload, alert)) {
        emit alertReceived(alert);
      }
      break;
    }
    case MsgType::kControlAck: {
      ControlAckPayload ack;
      if (UnpackControlAck(f.payload, ack)) {
        emit controlAckReceived(ack);
      }
      break;
    }
    case MsgType::kResolveAck: {
      bool ok = !f.payload.empty() && f.payload[0] == 0;
      emit resolveAckReceived(ok);
      break;
    }
    default:
      break;
  }
}

}  // namespace edgeguard
