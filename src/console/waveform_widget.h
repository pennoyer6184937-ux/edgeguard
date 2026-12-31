#ifndef EDGEGUARD_CONSOLE_WAVEFORM_WIDGET_H_
#define EDGEGUARD_CONSOLE_WAVEFORM_WIDGET_H_

#include <QElapsedTimer>
#include <QPixmap>
#include <QVector>
#include <QWidget>

#include <deque>

#include "net_worker.h"

namespace edgeguard {

// Custom double-buffered 60fps real-time Pitch/Roll waveform & attitude indicator widget
class WaveformWidget : public QWidget {
  Q_OBJECT
 public:
  explicit WaveformWidget(QWidget *parent = nullptr);

  void appendBatch(const QVector<TelemetryPoint> &batch);
  void setThresholdDeg(double deg);
  void setStaticWave(const std::vector<int16_t> &pitch_cdeg, double threshold_deg);
  double currentFps() const noexcept { return measured_fps_; }
  uint64_t totalRenderedFrames() const noexcept { return total_frames_; }
  void tickFrame();

 protected:
  void paintEvent(QPaintEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;

 private:
  void renderToBackBuffer();

  struct Sample {
    double pitch{0.0};
    double roll{0.0};
    bool alert{false};
  };

  static constexpr size_t kWindowSamples = 400;  // 2.0s @ 200Hz
  std::deque<Sample> samples_;
  double threshold_deg_{45.0};
  double latest_pitch_{0.0};
  double latest_roll_{0.0};
  bool latest_alert_{false};

  QPixmap back_buffer_;
  QElapsedTimer fps_timer_;
  int frames_in_window_{0};
  double measured_fps_{0.0};
  uint64_t total_frames_{0};
};

}  // namespace edgeguard

#endif  // EDGEGUARD_CONSOLE_WAVEFORM_WIDGET_H_
