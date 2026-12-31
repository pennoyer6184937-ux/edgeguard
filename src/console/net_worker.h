#ifndef EDGEGUARD_CONSOLE_NET_WORKER_H_
#define EDGEGUARD_CONSOLE_NET_WORKER_H_

#include <QImage>
#include <QObject>
#include <QTcpSocket>
#include <QTimer>
#include <QVector>

#include <cstdint>
#include <vector>

#include "protocol.h"

struct TelemetryPoint {
  uint32_t device_id{0};
  double pitch_deg{0.0};
  double roll_deg{0.0};
  int accel_mg{1000};
  bool in_alert{false};
  int temp_c{35};
  uint64_t timestamp_us{0};
};
Q_DECLARE_METATYPE(TelemetryPoint)
Q_DECLARE_METATYPE(QVector<TelemetryPoint>)
Q_DECLARE_METATYPE(std::vector<edgeguard::DeviceSummary>)
Q_DECLARE_METATYPE(edgeguard::AlertPayload)
Q_DECLARE_METATYPE(edgeguard::ControlAckPayload)

namespace edgeguard {

class NetWorker : public QObject {
  Q_OBJECT
 public:
  explicit NetWorker(QString host, uint16_t port, QObject *parent = nullptr);

 public slots:
  void start();
  void stop();
  void subscribeDevice(uint32_t device_id);
  void sendControlCmd(uint32_t target_device_id, uint8_t cmd_type, int32_t arg_i32);
  void sendResolveAlert(uint64_t event_id, const QString &note);

 signals:
  void connectionStateChanged(bool connected, const QString &info);
  void reconnectSucceeded(int reconnect_count);
  void deviceListUpdated(const std::vector<edgeguard::DeviceSummary> &devices);
  void telemetryBatchReady(const QVector<TelemetryPoint> &batch);
  void videoFrameReady(uint32_t device_id, const QImage &img);
  void alertReceived(const edgeguard::AlertPayload &alert);
  void controlAckReceived(const edgeguard::ControlAckPayload &ack);
  void resolveAckReceived(bool ok);

 private slots:
  void attemptConnect();
  void onConnected();
  void onDisconnected();
  void onReadyRead();
  void onSocketError(QAbstractSocket::SocketError err);
  void onHeartbeatTimer();
  void onFlushBatchTimer();

 private:
  void sendFrame(const Frame &f);
  void handleIncomingFrame(const Frame &f);

  QString host_;
  uint16_t port_{20090};
  QTcpSocket *socket_{nullptr};
  QTimer *reconnect_timer_{nullptr};
  QTimer *heartbeat_timer_{nullptr};
  QTimer *batch_timer_{nullptr};

  bool stopping_{false};
  bool ever_connected_{false};
  int reconnect_count_{0};
  int backoff_ms_{300};
  uint32_t subscribed_dev_{0};
  uint32_t seq_{1};
  uint32_t next_cmd_id_{1};

  std::vector<uint8_t> rx_buf_;
  QVector<TelemetryPoint> pending_batch_;
  static constexpr int kMaxBatchQueue = 512;
};

}  // namespace edgeguard

#endif  // EDGEGUARD_CONSOLE_NET_WORKER_H_
