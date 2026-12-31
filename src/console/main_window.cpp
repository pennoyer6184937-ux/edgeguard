#include "main_window.h"

#include <QApplication>
#include <QDateTime>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QSplitter>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>

namespace edgeguard {

MainWindow::MainWindow(const QString &host, uint16_t port, const QString &db_path, QWidget *parent)
    : QMainWindow(parent) {
  qRegisterMetaType<uint8_t>("uint8_t");
  qRegisterMetaType<uint32_t>("uint32_t");
  qRegisterMetaType<int32_t>("int32_t");
  qRegisterMetaType<uint64_t>("uint64_t");
  qRegisterMetaType<TelemetryPoint>("TelemetryPoint");
  qRegisterMetaType<QVector<TelemetryPoint>>("QVector<TelemetryPoint>");
  qRegisterMetaType<std::vector<edgeguard::DeviceSummary>>("std::vector<edgeguard::DeviceSummary>");
  qRegisterMetaType<edgeguard::AlertPayload>("edgeguard::AlertPayload");
  qRegisterMetaType<edgeguard::ControlAckPayload>("edgeguard::ControlAckPayload");
  qRegisterMetaType<std::vector<edgeguard::StoredEventRow>>("std::vector<edgeguard::StoredEventRow>");
  qRegisterMetaType<edgeguard::StoredEventRow>("edgeguard::StoredEventRow");

  setupUi();
  report_.rss_start_kb = readSelfRssKb();
  run_clock_.start();

  // 1. Dedicated Network QThread (moveToThread + QueuedConnection)
  net_thread_ = new QThread(this);
  net_worker_ = new NetWorker(host, port);
  net_worker_->moveToThread(net_thread_);
  connect(net_thread_, &QThread::started, net_worker_, &NetWorker::start);
  connect(net_thread_, &QThread::finished, net_worker_, &QObject::deleteLater);

  connect(net_worker_, &NetWorker::connectionStateChanged, this, &MainWindow::onConnectionStateChanged,
          Qt::QueuedConnection);
  connect(net_worker_, &NetWorker::reconnectSucceeded, this,
          [this](int cnt) {
            report_.reconnects_ok = cnt;
            logLine(QString("[NET] 断线自动重连成功 (#%1)").arg(cnt));
          },
          Qt::QueuedConnection);
  connect(net_worker_, &NetWorker::deviceListUpdated, this, &MainWindow::onDeviceListUpdated, Qt::QueuedConnection);
  connect(net_worker_, &NetWorker::telemetryBatchReady, this, &MainWindow::onTelemetryBatch, Qt::QueuedConnection);
  connect(net_worker_, &NetWorker::videoFrameReady, this, &MainWindow::onVideoFrame, Qt::QueuedConnection);
  connect(net_worker_, &NetWorker::alertReceived, this, &MainWindow::onAlertReceived, Qt::QueuedConnection);
  connect(net_worker_, &NetWorker::controlAckReceived, this, &MainWindow::onControlAck, Qt::QueuedConnection);
  connect(net_worker_, &NetWorker::resolveAckReceived, this, &MainWindow::onResolveAck, Qt::QueuedConnection);

  // 2. Dedicated SQLite3 Query QThread (never blocks main UI!)
  db_thread_ = new QThread(this);
  db_worker_ = new DbWorker(db_path);
  db_worker_->moveToThread(db_thread_);
  connect(db_thread_, &QThread::started, db_worker_, &DbWorker::initDb);
  connect(db_thread_, &QThread::finished, db_worker_, &QObject::deleteLater);
  connect(event_model_, &EventTableModel::requestQueryPage, db_worker_, &DbWorker::queryPage, Qt::QueuedConnection);
  connect(db_worker_, &DbWorker::pageLoaded, event_model_, &EventTableModel::onPageLoaded, Qt::QueuedConnection);
  connect(db_worker_, &DbWorker::detailLoaded, this, &MainWindow::onEventDetailLoaded, Qt::QueuedConnection);

  net_thread_->start();
  db_thread_->start();

  // 3. 60fps double-buffered waveform tick (16ms) + UI responsiveness latency probe (20ms)
  render_timer_ = new QTimer(this);
  connect(render_timer_, &QTimer::timeout, this, &MainWindow::onRenderTick);
  render_timer_->start(16);

  ui_probe_timer_ = new QTimer(this);
  connect(ui_probe_timer_, &QTimer::timeout, this, &MainWindow::onUiProbeTick);
  ui_probe_clock_.start();
  ui_probe_timer_->start(20);

  QTimer::singleShot(300, this, [this]() { event_model_->requestRefresh(); });
}

MainWindow::~MainWindow() {
  if (render_timer_) render_timer_->stop();
  if (ui_probe_timer_) ui_probe_timer_->stop();
  if (net_worker_) {
    QMetaObject::invokeMethod(net_worker_, "stop", Qt::QueuedConnection);
  }
  if (net_thread_) {
    net_thread_->quit();
    net_thread_->wait(2000);
  }
  if (db_thread_) {
    db_thread_->quit();
    db_thread_->wait(2000);
  }
}

void MainWindow::setupUi() {
  setWindowTitle("EdgeGuard 工业设备多模态监控与远程运维控制台 (Qt5 / C++17)");
  resize(1280, 780);
  setStyleSheet(
      "QMainWindow, QWidget { background-color: #0f172a; color: #e2e8f0; font-family: 'Noto Sans CJK SC', 'Sans Serif'; font-size: 12px; }"
      "QGroupBox { border: 1px solid #334155; border-radius: 6px; margin-top: 10px; padding: 8px; font-weight: bold; color: #38bdf8; }"
      "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }"
      "QTreeWidget, QTableView, QPlainTextEdit, QLineEdit, QSpinBox { background-color: #111c32; border: 1px solid #334155; border-radius: 4px; color: #f8fafc; }"
      "QHeaderView::section { background-color: #1e293b; color: #94a3b8; padding: 4px; border: 1px solid #334155; }"
      "QPushButton { background-color: #0284c7; color: white; border: none; border-radius: 4px; padding: 6px 12px; font-weight: bold; }"
      "QPushButton:hover { background-color: #0369a1; }"
      "QTabBar::tab { background: #1e293b; color: #94a3b8; padding: 7px 16px; border-top-left-radius: 4px; border-top-right-radius: 4px; }"
      "QTabBar::tab:selected { background: #0284c7; color: white; }");

  auto *central = new QWidget(this);
  auto *root = new QVBoxLayout(central);

  // Top bar
  auto *top_bar = new QHBoxLayout();
  auto *title_lbl = new QLabel("EdgeGuard 工业无人现场设备监控与远程运维平台");
  title_lbl->setStyleSheet("font-size: 16px; font-weight: bold; color: #38bdf8;");
  status_badge_ = new QLabel("● 初始化中");
  status_badge_->setStyleSheet("color: #f59e0b; font-weight: bold;");
  stats_label_ = new QLabel("遥测: 0 | 视频: 0 | 告警: 0");
  stats_label_->setStyleSheet("color: #94a3b8;");
  top_bar->addWidget(title_lbl);
  top_bar->addStretch();
  top_bar->addWidget(stats_label_);
  top_bar->addSpacing(16);
  top_bar->addWidget(status_badge_);
  root->addLayout(top_bar);

  // Main splitter: Left Device Tree | Right Tabs
  auto *splitter = new QSplitter(Qt::Horizontal, this);

  // Left: Online Device Tree
  auto *dev_box = new QGroupBox("在线边缘设备列表");
  auto *dev_lay = new QVBoxLayout(dev_box);
  device_tree_ = new QTreeWidget();
  device_tree_->setHeaderLabels({"设备名称 / ID", "状态", "阈值", "告警数"});
  device_tree_->setColumnWidth(0, 145);
  device_tree_->setColumnWidth(1, 56);
  device_tree_->setColumnWidth(2, 52);
  connect(device_tree_, &QTreeWidget::itemSelectionChanged, this, &MainWindow::onDeviceSelected);
  dev_lay->addWidget(device_tree_);
  splitter->addWidget(dev_box);

  // Right: Tabs (Tab 1 Live Monitor & Control | Tab 2 Historical Replay)
  tabs_ = new QTabWidget();

  // --- Tab 1: Live Monitor & Remote Control ---
  auto *live_tab = new QWidget();
  auto *live_lay = new QVBoxLayout(live_tab);

  auto *upper_row = new QHBoxLayout();
  auto *vid_box = new QGroupBox("实时现场视频预览 (JPEG / 拥塞保实时)");
  auto *vid_lay = new QVBoxLayout(vid_box);
  video_label_ = new QLabel("等待视频流...");
  video_label_->setAlignment(Qt::AlignCenter);
  video_label_->setMinimumSize(360, 260);
  video_label_->setStyleSheet("background-color: #020617; border: 1px solid #1e293b;");
  vid_lay->addWidget(video_label_);
  upper_row->addWidget(vid_box, 3);

  auto *ctrl_box = new QGroupBox("远程控制与设备运维");
  auto *ctrl_lay = new QVBoxLayout(ctrl_box);
  auto *th_row = new QHBoxLayout();
  th_row->addWidget(new QLabel("倾倒告警阈值 (°):"));
  threshold_spin_ = new QSpinBox();
  threshold_spin_->setRange(15, 85);
  threshold_spin_->setValue(45);
  th_row->addWidget(threshold_spin_);
  ctrl_lay->addLayout(th_row);

  auto *btn_th = new QPushButton("下发倾倒阈值 (ControlCmd)");
  auto *btn_snap = new QPushButton("一键远程现场抓拍");
  auto *btn_inj = new QPushButton("注入倾倒异常告警 (测试)");
  btn_inj->setStyleSheet("background-color: #dc2626;");
  connect(btn_th, &QPushButton::clicked, this, &MainWindow::onApplyThreshold);
  connect(btn_snap, &QPushButton::clicked, this, &MainWindow::onSnapshotNow);
  connect(btn_inj, &QPushButton::clicked, this, &MainWindow::onInjectAlert);
  ctrl_lay->addWidget(btn_th);
  ctrl_lay->addWidget(btn_snap);
  ctrl_lay->addWidget(btn_inj);

  op_log_ = new QPlainTextEdit();
  op_log_->setReadOnly(true);
  op_log_->setMaximumBlockCount(200);
  ctrl_lay->addWidget(op_log_);
  upper_row->addWidget(ctrl_box, 2);
  live_lay->addLayout(upper_row, 3);

  auto *wave_box = new QGroupBox("200Hz 实时姿态波形与水平仪 (QPainter 60fps 双缓冲)");
  auto *wave_lay = new QVBoxLayout(wave_box);
  live_wave_ = new WaveformWidget();
  wave_lay->addWidget(live_wave_);
  live_lay->addWidget(wave_box, 2);
  tabs_->addTab(live_tab, "实时监控与远程控制");

  // --- Tab 2: Historical Anomaly Replay & Disposition ---
  auto *hist_tab = new QWidget();
  auto *hist_lay = new QVBoxLayout(hist_tab);

  auto *hist_top = new QHBoxLayout();
  auto *btn_refresh = new QPushButton("刷新事件库 (SQLite3 懒加载)");
  connect(btn_refresh, &QPushButton::clicked, this, [this]() { event_model_->requestRefresh(); });
  note_edit_ = new QLineEdit();
  note_edit_->setPlaceholderText("输入现场处置记录（如：已派人扶正货架并复核传感器）");
  note_edit_->setText("现场巡检确认已处置恢复");
  auto *btn_resolve = new QPushButton("标记「已处置」");
  btn_resolve->setStyleSheet("background-color: #16a34a;");
  connect(btn_resolve, &QPushButton::clicked, this, &MainWindow::onResolveSelected);
  hist_top->addWidget(btn_refresh);
  hist_top->addWidget(note_edit_, 1);
  hist_top->addWidget(btn_resolve);
  hist_lay->addLayout(hist_top);

  event_model_ = new EventTableModel(this);
  event_table_ = new QTableView();
  event_table_->setModel(event_model_);
  event_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  event_table_->setSelectionMode(QAbstractItemView::SingleSelection);
  event_table_->horizontalHeader()->setStretchLastSection(true);
  connect(event_table_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
          [this](const QModelIndex &cur, const QModelIndex &) {
            if (!cur.isValid()) return;
            selected_event_id_ = event_model_->eventIdAt(cur.row());
            QMetaObject::invokeMethod(db_worker_, "loadDetail", Qt::QueuedConnection,
                                      Q_ARG(uint64_t, selected_event_id_));
          });
  hist_lay->addWidget(event_table_, 2);

  auto *replay_row = new QHBoxLayout();
  replay_img_label_ = new QLabel("选中历史告警事件查看现场取证图");
  replay_img_label_->setAlignment(Qt::AlignCenter);
  replay_img_label_->setMinimumSize(320, 220);
  replay_img_label_->setStyleSheet("background-color: #020617; border: 1px solid #334155;");
  replay_wave_ = new WaveformWidget();
  replay_row->addWidget(replay_img_label_, 2);
  replay_row->addWidget(replay_wave_, 3);
  hist_lay->addLayout(replay_row, 2);
  tabs_->addTab(hist_tab, "历史告警回溯与处置");

  splitter->addWidget(tabs_);
  splitter->setSizes({310, 960});
  root->addWidget(splitter, 1);

  setCentralWidget(central);
  statusBar()->showMessage("EdgeGuard Ready");
}

void MainWindow::logLine(const QString &msg) {
  op_log_->appendPlainText(QString("[%1] %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), msg));
}

void MainWindow::onConnectionStateChanged(bool connected, const QString &info) {
  status_badge_->setText(connected ? ("● " + info) : ("○ " + info));
  status_badge_->setStyleSheet(connected ? "color: #22c55e; font-weight: bold;"
                                         : "color: #f59e0b; font-weight: bold;");
  logLine(info);
}

void MainWindow::onDeviceListUpdated(const std::vector<DeviceSummary> &devices) {
  device_tree_->clear();
  for (const auto &d : devices) {
    auto *item = new QTreeWidgetItem(device_tree_);
    item->setText(0, QString("%1 (%2)").arg(QString::fromStdString(d.device_name)).arg(d.device_id));
    item->setData(0, Qt::UserRole, d.device_id);
    QString st = d.online ? (d.in_alert ? "告警" : "在线") : "离线";
    item->setText(1, st);
    item->setForeground(1, d.online ? (d.in_alert ? QColor("#ef4444") : QColor("#22c55e")) : QColor("#64748b"));
    item->setText(2, QString("%1°").arg(d.tilt_threshold_cdeg / 100));
    item->setText(3, QString::number(d.alert_count));
    if (d.device_id == active_device_id_) {
      item->setSelected(true);
      live_wave_->setThresholdDeg(d.tilt_threshold_cdeg / 100.0);
    }
  }
}

void MainWindow::onDeviceSelected() {
  auto items = device_tree_->selectedItems();
  if (items.isEmpty()) return;
  active_device_id_ = items.first()->data(0, Qt::UserRole).toUInt();
  QMetaObject::invokeMethod(net_worker_, "subscribeDevice", Qt::QueuedConnection,
                            Q_ARG(uint32_t, active_device_id_));
  logLine(QString("切换订阅设备 ID=%1").arg(active_device_id_));
}

void MainWindow::onTelemetryBatch(const QVector<TelemetryPoint> &batch) {
  report_.telemetry_samples += static_cast<uint64_t>(batch.size());
  QVector<TelemetryPoint> filtered;
  filtered.reserve(batch.size());
  for (const auto &pt : batch) {
    if (pt.device_id == active_device_id_) filtered.push_back(pt);
  }
  if (!filtered.isEmpty()) {
    live_wave_->appendBatch(filtered);
  }
  stats_label_->setText(QString("遥测: %1 | 视频: %2 | 告警: %3 | FPS: %4")
                            .arg(report_.telemetry_samples)
                            .arg(report_.video_frames)
                            .arg(report_.alerts_received)
                            .arg(live_wave_->currentFps(), 0, 'f', 1));
}

void MainWindow::onVideoFrame(uint32_t device_id, const QImage &img) {
  report_.video_frames++;
  if (device_id == active_device_id_ && !img.isNull()) {
    video_label_->setPixmap(QPixmap::fromImage(img).scaled(video_label_->size(), Qt::KeepAspectRatio,
                                                           Qt::FastTransformation));
  }
}

void MainWindow::onAlertReceived(const AlertPayload &alert) {
  report_.alerts_received++;
  selected_event_id_ = alert.event_id;
  logLine(QString("[ALERT #%1] 峰值 Pitch=%2° (阈值 %3°), 现场证据已入库")
              .arg(alert.event_id)
              .arg(alert.pitch_cdeg / 100.0, 0, 'f', 1)
              .arg(alert.threshold_cdeg / 100.0, 0, 'f', 0));
  event_model_->requestRefresh();
}

void MainWindow::onControlAck(const ControlAckPayload &ack) {
  if (ack.status_code == 0) report_.control_acks_ok++;
  logLine(QString("[CTRL_ACK cmd=%1 dev=%2] %3 (code=%4)")
              .arg(ack.cmd_id)
              .arg(ack.target_device_id)
              .arg(QString::fromStdString(ack.message))
              .arg(ack.status_code));
}

void MainWindow::onResolveAck(bool ok) {
  if (ok) report_.resolve_acks_ok++;
  logLine(ok ? "[OPS] 告警事件已成功标记为 RESOLVED" : "[OPS] 标记处置失败");
  event_model_->requestRefresh();
}

void MainWindow::onEventDetailLoaded(const StoredEventRow &row) {
  QImage img;
  if (!row.jpeg_data.empty() &&
      img.loadFromData(row.jpeg_data.data(), static_cast<int>(row.jpeg_data.size()), "JPG")) {
    replay_img_label_->setPixmap(
        QPixmap::fromImage(img).scaled(replay_img_label_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
  }
  replay_wave_->setStaticWave(row.pitch_wave_cdeg, row.threshold_cdeg / 100.0);
}

void MainWindow::onApplyThreshold() {
  int deg = threshold_spin_->value();
  QMetaObject::invokeMethod(net_worker_, "sendControlCmd", Qt::QueuedConnection,
                            Q_ARG(uint32_t, active_device_id_),
                            Q_ARG(uint8_t, static_cast<uint8_t>(ControlCmdType::kSetTiltThreshold)),
                            Q_ARG(int32_t, deg * 100));
  live_wave_->setThresholdDeg(deg);
}

void MainWindow::onSnapshotNow() {
  QMetaObject::invokeMethod(net_worker_, "sendControlCmd", Qt::QueuedConnection,
                            Q_ARG(uint32_t, active_device_id_),
                            Q_ARG(uint8_t, static_cast<uint8_t>(ControlCmdType::kSnapshotNow)),
                            Q_ARG(int32_t, 0));
}

void MainWindow::onInjectAlert() {
  QMetaObject::invokeMethod(net_worker_, "sendControlCmd", Qt::QueuedConnection,
                            Q_ARG(uint32_t, active_device_id_),
                            Q_ARG(uint8_t, static_cast<uint8_t>(ControlCmdType::kInjectTestAlert)),
                            Q_ARG(int32_t, 0));
}

void MainWindow::onResolveSelected() {
  if (selected_event_id_ == 0 && event_model_->rowCount() > 0) {
    selected_event_id_ = event_model_->eventIdAt(0);
  }
  if (selected_event_id_ == 0) return;
  QMetaObject::invokeMethod(net_worker_, "sendResolveAlert", Qt::QueuedConnection,
                            Q_ARG(uint64_t, selected_event_id_), Q_ARG(QString, note_edit_->text()));
}

void MainWindow::onRenderTick() { live_wave_->tickFrame(); }

void MainWindow::onUiProbeTick() {
  double elapsed_ms = static_cast<double>(ui_probe_clock_.nsecsElapsed()) / 1e6;
  ui_probe_clock_.restart();
  double jitter = std::max(0.0, elapsed_ms - 20.0);
  ui_jitter_ms_.push_back(jitter);
}

long MainWindow::readSelfRssKb() {
  std::ifstream f("/proc/self/status");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("VmRSS:", 0) == 0) {
      std::istringstream iss(line.substr(6));
      long v = 0;
      if (iss >> v) return v;
    }
  }
  return -1;
}

ConsolePerfReport MainWindow::perfReport() const {
  ConsolePerfReport r = report_;
  double elapsed_s = static_cast<double>(run_clock_.elapsed()) / 1000.0;
  r.avg_fps = elapsed_s > 0.0 ? (static_cast<double>(live_wave_->totalRenderedFrames()) / elapsed_s) : 0.0;
  r.rss_end_kb = readSelfRssKb();
  if (!ui_jitter_ms_.empty()) {
    auto sorted = ui_jitter_ms_;
    std::sort(sorted.begin(), sorted.end());
    r.ui_p50_ms = sorted[sorted.size() / 2];
    r.ui_p99_ms = sorted[static_cast<size_t>(0.99 * static_cast<double>(sorted.size() - 1))];
    r.ui_max_ms = sorted.back();
  }
  return r;
}

void MainWindow::startAutoVerification(int duration_sec, const QString &screenshot_path) {
  // Scripted live industrial workflow: subscribe dev 1001 -> set threshold -> snapshot -> resolve -> screenshot -> exit
  QTimer::singleShot(1000, this, [this]() {
    QMetaObject::invokeMethod(net_worker_, "subscribeDevice", Qt::QueuedConnection, Q_ARG(uint32_t, 1001U));
  });
  QTimer::singleShot(1800, this, [this]() {
    threshold_spin_->setValue(38);
    onApplyThreshold();
  });
  QTimer::singleShot(2500, this, [this]() { onSnapshotNow(); });
  QTimer::singleShot(3500, this, [this]() { onResolveSelected(); });

  if (!screenshot_path.isEmpty()) {
    // Capture live populated GUI (all 3 online devices + 62fps waveform + control ACKs) before fault-inject server restart
    QTimer::singleShot(4500, this, [this, screenshot_path]() {
      QPixmap shot = this->grab();
      shot.save(screenshot_path, "PNG");
      std::cout << "[CONSOLE_SCREENSHOT_SAVED] " << screenshot_path.toStdString() << " (" << shot.width() << "x"
                << shot.height() << ")" << std::endl;
    });
  }

  QTimer::singleShot(duration_sec * 1000, this, [this]() {
    auto r = perfReport();
    std::cout << "[QT5_CONSOLE_PERF] telemetry_samples=" << r.telemetry_samples
              << " video_frames=" << r.video_frames << " alerts=" << r.alerts_received
              << " ctrl_acks_ok=" << r.control_acks_ok << " resolve_acks_ok=" << r.resolve_acks_ok
              << " reconnects_ok=" << r.reconnects_ok << " avg_fps=" << r.avg_fps
              << " ui_p50_ms=" << r.ui_p50_ms << " ui_p99_ms=" << r.ui_p99_ms
              << " ui_max_ms=" << r.ui_max_ms << " rss_start_kb=" << r.rss_start_kb
              << " rss_end_kb=" << r.rss_end_kb << " db_events=" << event_model_->totalDbCount() << std::endl;
    QApplication::quit();
  });
}

}  // namespace edgeguard
