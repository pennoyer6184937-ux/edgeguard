#ifndef EDGEGUARD_CONSOLE_MAIN_WINDOW_H_
#define EDGEGUARD_CONSOLE_MAIN_WINDOW_H_

#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>

#include <vector>

#include "event_table_model.h"
#include "net_worker.h"
#include "waveform_widget.h"

namespace edgeguard {

struct ConsolePerfReport {
  uint64_t telemetry_samples{0};
  uint64_t video_frames{0};
  uint64_t alerts_received{0};
  uint64_t control_acks_ok{0};
  uint64_t resolve_acks_ok{0};
  int reconnects_ok{0};
  double avg_fps{0.0};
  double ui_p50_ms{0.0};
  double ui_p99_ms{0.0};
  double ui_max_ms{0.0};
  long rss_start_kb{0};
  long rss_end_kb{0};
};

class MainWindow : public QMainWindow {
  Q_OBJECT
 public:
  MainWindow(const QString &host, uint16_t port, const QString &db_path, QWidget *parent = nullptr);
  ~MainWindow() override;

  void startAutoVerification(int duration_sec, const QString &screenshot_path);
  ConsolePerfReport perfReport() const;

 private slots:
  void onConnectionStateChanged(bool connected, const QString &info);
  void onDeviceListUpdated(const std::vector<edgeguard::DeviceSummary> &devices);
  void onTelemetryBatch(const QVector<TelemetryPoint> &batch);
  void onVideoFrame(uint32_t device_id, const QImage &img);
  void onAlertReceived(const edgeguard::AlertPayload &alert);
  void onControlAck(const edgeguard::ControlAckPayload &ack);
  void onResolveAck(bool ok);
  void onEventDetailLoaded(const edgeguard::StoredEventRow &row);

  void onDeviceSelected();
  void onApplyThreshold();
  void onSnapshotNow();
  void onInjectAlert();
  void onResolveSelected();
  void onRenderTick();
  void onUiProbeTick();

 private:
  void setupUi();
  void logLine(const QString &msg);
  static long readSelfRssKb();

  QThread *net_thread_{nullptr};
  NetWorker *net_worker_{nullptr};
  QThread *db_thread_{nullptr};
  DbWorker *db_worker_{nullptr};
  EventTableModel *event_model_{nullptr};

  QLabel *status_badge_{nullptr};
  QLabel *stats_label_{nullptr};
  QTreeWidget *device_tree_{nullptr};
  QTabWidget *tabs_{nullptr};
  QLabel *video_label_{nullptr};
  WaveformWidget *live_wave_{nullptr};
  QSpinBox *threshold_spin_{nullptr};
  QPlainTextEdit *op_log_{nullptr};

  QTableView *event_table_{nullptr};
  QLabel *replay_img_label_{nullptr};
  WaveformWidget *replay_wave_{nullptr};
  QLineEdit *note_edit_{nullptr};
  uint64_t selected_event_id_{0};
  uint32_t active_device_id_{1001};

  QTimer *render_timer_{nullptr};
  QTimer *ui_probe_timer_{nullptr};
  QElapsedTimer ui_probe_clock_;
  QElapsedTimer run_clock_;
  std::vector<double> ui_jitter_ms_;

  ConsolePerfReport report_{};
};

}  // namespace edgeguard

#endif  // EDGEGUARD_CONSOLE_MAIN_WINDOW_H_
