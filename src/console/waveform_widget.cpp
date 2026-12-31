#include "waveform_widget.h"

#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <algorithm>
#include <cmath>

namespace edgeguard {

WaveformWidget::WaveformWidget(QWidget *parent) : QWidget(parent) {
  setMinimumHeight(210);
  setAttribute(Qt::WA_OpaquePaintEvent, true);
  fps_timer_.start();
}

void WaveformWidget::appendBatch(const QVector<TelemetryPoint> &batch) {
  for (const auto &pt : batch) {
    samples_.push_back(Sample{pt.pitch_deg, pt.roll_deg, pt.in_alert});
    if (samples_.size() > kWindowSamples) samples_.pop_front();
    latest_pitch_ = pt.pitch_deg;
    latest_roll_ = pt.roll_deg;
    latest_alert_ = pt.in_alert;
  }
}

void WaveformWidget::setThresholdDeg(double deg) {
  threshold_deg_ = deg;
  update();
}

void WaveformWidget::setStaticWave(const std::vector<int16_t> &pitch_cdeg, double threshold_deg) {
  samples_.clear();
  threshold_deg_ = threshold_deg;
  for (int16_t v : pitch_cdeg) {
    double deg = v / 100.0;
    samples_.push_back(Sample{deg, 0.0, std::abs(deg) >= threshold_deg_});
  }
  if (!samples_.empty()) {
    latest_pitch_ = samples_.back().pitch;
    latest_alert_ = samples_.back().alert;
  }
  update();
}

void WaveformWidget::tickFrame() {
  renderToBackBuffer();
  update();
  ++frames_in_window_;
  ++total_frames_;
  qint64 ms = fps_timer_.elapsed();
  if (ms >= 500) {
    measured_fps_ = static_cast<double>(frames_in_window_) * 1000.0 / static_cast<double>(ms);
    frames_in_window_ = 0;
    fps_timer_.restart();
  }
}

void WaveformWidget::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  back_buffer_ = QPixmap(size());
  renderToBackBuffer();
}

void WaveformWidget::renderToBackBuffer() {
  if (size().isEmpty()) return;
  if (back_buffer_.size() != size()) {
    back_buffer_ = QPixmap(size());
  }
  QPainter p(&back_buffer_);
  p.setRenderHint(QPainter::Antialiasing, true);

  const int W = width();
  const int H = height();
  p.fillRect(0, 0, W, H, QColor("#0b1220"));

  // Split right 140px for Attitude Horizon Dial
  const int dial_w = (W > 420) ? 140 : 0;
  const int plot_w = W - dial_w - 14;
  const int plot_x = 8;
  const int plot_y = 26;
  const int plot_h = H - 36;

  // Plot frame & grid
  p.setPen(QPen(QColor("#1e293b"), 1));
  p.drawRect(plot_x, plot_y, plot_w, plot_h);
  for (int i = 1; i < 6; ++i) {
    int y = plot_y + (plot_h * i) / 6;
    p.drawLine(plot_x, y, plot_x + plot_w, y);
  }
  for (int i = 1; i < 8; ++i) {
    int x = plot_x + (plot_w * i) / 8;
    p.drawLine(x, plot_y, x, plot_y + plot_h);
  }

  auto degToY = [&](double deg) -> double {
    double clamped = std::max(-90.0, std::min(90.0, deg));
    return plot_y + plot_h * (0.5 - clamped / 180.0);
  };

  // Zero line & +/- threshold dashed red lines
  p.setPen(QPen(QColor("#334155"), 1));
  p.drawLine(plot_x, static_cast<int>(degToY(0.0)), plot_x + plot_w, static_cast<int>(degToY(0.0)));

  QPen th_pen(QColor("#ef4444"), 1, Qt::DashLine);
  p.setPen(th_pen);
  p.drawLine(plot_x, static_cast<int>(degToY(threshold_deg_)), plot_x + plot_w,
             static_cast<int>(degToY(threshold_deg_)));
  p.drawLine(plot_x, static_cast<int>(degToY(-threshold_deg_)), plot_x + plot_w,
             static_cast<int>(degToY(-threshold_deg_)));

  // Plot Pitch (cyan) and Roll (amber) curves
  if (samples_.size() >= 2) {
    QPainterPath pitch_path;
    QPainterPath roll_path;
    const size_t n = samples_.size();
    for (size_t i = 0; i < n; ++i) {
      double x = plot_x + static_cast<double>(i) * plot_w / static_cast<double>(kWindowSamples - 1);
      double yp = degToY(samples_[i].pitch);
      double yr = degToY(samples_[i].roll);
      if (i == 0) {
        pitch_path.moveTo(x, yp);
        roll_path.moveTo(x, yr);
      } else {
        pitch_path.lineTo(x, yp);
        roll_path.lineTo(x, yr);
      }
    }
    p.setPen(QPen(QColor("#f59e0b"), 1.6));
    p.drawPath(roll_path);
    p.setPen(QPen(latest_alert_ ? QColor("#ef4444") : QColor("#38bdf8"), 2.0));
    p.drawPath(pitch_path);
  }

  // Header telemetry HUD
  p.setPen(QColor("#e2e8f0"));
  p.setFont(QFont("Sans Serif", 9, QFont::Bold));
  p.drawText(plot_x + 4, 18,
             QString("Pitch: %1°   Roll: %2°   阈值: ±%3°   绘制: %4 FPS")
                 .arg(latest_pitch_, 0, 'f', 1)
                 .arg(latest_roll_, 0, 'f', 1)
                 .arg(threshold_deg_, 0, 'f', 0)
                 .arg(measured_fps_, 0, 'f', 1));

  // Right-side Attitude Horizon Indicator Dial
  if (dial_w > 0) {
    const int cx = plot_x + plot_w + dial_w / 2 + 4;
    const int cy = plot_y + plot_h / 2;
    const int r = std::min(dial_w / 2 - 12, plot_h / 2 - 10);
    p.save();
    p.translate(cx, cy);
    p.setPen(QPen(latest_alert_ ? QColor("#ef4444") : QColor("#38bdf8"), 2));
    p.setBrush(QColor("#111c32"));
    p.drawEllipse(QPoint(0, 0), r, r);

    p.rotate(-latest_roll_);
    int dy = static_cast<int>(std::max(-r + 6.0, std::min(r - 6.0, latest_pitch_ * r / 90.0)));
    p.setPen(QPen(latest_alert_ ? QColor("#ef4444") : QColor("#22c55e"), 2.2));
    p.drawLine(-r + 8, dy, r - 8, dy);
    p.restore();

    p.setPen(QColor("#94a3b8"));
    p.setFont(QFont("Sans Serif", 8));
    p.drawText(cx - 28, cy + r + 14, "姿态水平仪");
  }
}

void WaveformWidget::paintEvent(QPaintEvent *) {
  if (back_buffer_.size() != size()) {
    renderToBackBuffer();
  }
  QPainter p(this);
  p.drawPixmap(0, 0, back_buffer_);
}

}  // namespace edgeguard
