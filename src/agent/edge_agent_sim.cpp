/**
 * @file edge_agent_sim.cpp
 * Multi-Device Industrial Edge Agent Simulator (no dev board required!).
 * Runs N simulated industrial nodes (Warehouse Rack / Inspection Robot / Power Cabinet):
 *  - Streams realistic 200Hz Pitch/Roll/Accel telemetry + 5fps real libjpeg-turbo encoded preview frames
 *  - Triggers tilt/impact alerts with pre/post 200Hz waveform + JPEG snapshot
 *  - Executes bidirectional remote commands (SET_THRESHOLD, SNAPSHOT_NOW, INJECT_ALERT) and sends ControlAck
 */

#include <cstdio>
#include <arpa/inet.h>
#include <fcntl.h>
#include <jpeglib.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "protocol.h"

using namespace edgeguard;

static std::atomic<bool> g_stop{false};
static void OnSig(int) { g_stop.store(true); }

// Render a realistic synthetic industrial camera frame (320x240 RGB -> JPEG via libjpeg-turbo)
static std::vector<uint8_t> RenderCameraJpeg(uint32_t dev_id, uint32_t frame_no, double pitch_deg, double roll_deg,
                                             bool in_alert) {
  constexpr int W = 320;
  constexpr int H = 240;
  std::vector<uint8_t> rgb(static_cast<size_t>(W * H * 3), 0);

  const double rad = roll_deg * 3.14159265 / 180.0;
  const double cy = H * 0.5 + pitch_deg * 1.8;
  const double s = std::sin(rad);
  const double c = std::cos(rad);

  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      double dx = x - W * 0.5;
      double dy = y - cy;
      double rot_y = -dx * s + dy * c;
      uint8_t r = 18, g = 28, b = 42;
      if (rot_y > 0) {
        // Floor / industrial rack grid
        bool grid = ((x + static_cast<int>(frame_no * 2)) % 32 == 0) || (y % 24 == 0);
        r = grid ? 48 : 26;
        g = grid ? 72 : 38;
        b = grid ? 96 : 52;
      } else {
        // Upper warehouse ceiling gradient
        r = 14;
        g = 24 + static_cast<uint8_t>((H - y) / 10);
        b = 44 + static_cast<uint8_t>((H - y) / 8);
      }
      // Horizon indicator line
      if (std::abs(rot_y) < 1.5) {
        r = in_alert ? 255 : 46;
        g = in_alert ? 68 : 220;
        b = in_alert ? 68 : 140;
      }
      // Red alarm border flash when tilt alert active
      if (in_alert && (x < 6 || x >= W - 6 || y < 6 || y >= H - 6)) {
        r = 235;
        g = 45;
        b = 55;
      }
      // Moving inspection target box
      int bx = static_cast<int>((frame_no * 5 + dev_id * 40) % (W - 60)) + 20;
      int by = 90;
      if (x >= bx && x <= bx + 36 && y >= by && y <= by + 36 &&
          (x <= bx + 1 || x >= bx + 35 || y <= by + 1 || y >= by + 35)) {
        r = 250;
        g = 190;
        b = 40;
      }
      size_t idx = static_cast<size_t>((y * W + x) * 3);
      rgb[idx + 0] = r;
      rgb[idx + 1] = g;
      rgb[idx + 2] = b;
    }
  }

  jpeg_compress_struct cinfo{};
  jpeg_error_mgr jerr{};
  cinfo.err = jpeg_std_error(&jerr);
  jpeg_create_compress(&cinfo);

  unsigned char *out_buf = nullptr;
  unsigned long out_size = 0;
  jpeg_mem_dest(&cinfo, &out_buf, &out_size);
  cinfo.image_width = W;
  cinfo.image_height = H;
  cinfo.input_components = 3;
  cinfo.in_color_space = JCS_RGB;
  jpeg_set_defaults(&cinfo);
  jpeg_set_quality(&cinfo, 75, TRUE);
  jpeg_start_compress(&cinfo, TRUE);

  while (cinfo.next_scanline < cinfo.image_height) {
    JSAMPROW row = &rgb[static_cast<size_t>(cinfo.next_scanline) * W * 3];
    jpeg_write_scanlines(&cinfo, &row, 1);
  }
  jpeg_finish_compress(&cinfo);
  std::vector<uint8_t> jpeg(out_buf, out_buf + out_size);
  jpeg_destroy_compress(&cinfo);
  free(out_buf);
  return jpeg;
}

static bool SendAll(int fd, const std::vector<uint8_t> &buf) {
  size_t off = 0;
  while (off < buf.size()) {
    ssize_t n = send(fd, buf.data() + off, buf.size() - off, MSG_NOSIGNAL);
    if (n > 0) off += static_cast<size_t>(n);
    else if (n == -1 && errno == EINTR) continue;
    else return false;
  }
  return true;
}

static void RunVirtualDevice(const std::string &ip, uint16_t port, uint32_t dev_id, const std::string &name,
                             int auto_alert_sec) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return;
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, ip.c_str(), &addr.sin_addr);
  if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    close(fd);
    return;
  }
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);

  int32_t tilt_threshold_cdeg = 4500;
  RegisterPayload reg{ClientRole::kDevice, tilt_threshold_cdeg, "v2.1.0-rk3568", name};
  Frame rf{kVersion, MsgType::kRegister, dev_id, 1, NowMonoUs(), PackRegister(reg)};
  SendAll(fd, EncodeFrameVec(rf));

  std::deque<int16_t> pitch_history;
  std::vector<uint8_t> rx_buf;
  uint32_t seq = 2;
  uint32_t video_no = 0;
  auto t_start = std::chrono::steady_clock::now();
  bool auto_alert_fired = false;
  bool force_alert = false;
  uint64_t next_tick_us = NowMonoUs();

  while (!g_stop.load()) {
    const uint64_t now_us = NowMonoUs();
    if (now_us < next_tick_us) {
      std::this_thread::sleep_for(std::chrono::microseconds(std::min<uint64_t>(2000, next_tick_us - now_us)));
      continue;
    }
    next_tick_us += 5000ULL;  // Exact 200Hz telemetry cadence!

    // Poll incoming ControlCmd frames from server
    uint8_t tmp[1024];
    while (true) {
      ssize_t r = recv(fd, tmp, sizeof(tmp), 0);
      if (r > 0) rx_buf.insert(rx_buf.end(), tmp, tmp + r);
      else break;
    }
    while (rx_buf.size() >= kMinFrameSize) {
      Frame in_f;
      size_t consumed = 0;
      auto res = DecodeFrame(rx_buf.data(), rx_buf.size(), in_f, consumed);
      if (res == DecodeResult::kIncomplete) break;
      if (res != DecodeResult::kOk) {
        rx_buf.clear();
        break;
      }
      rx_buf.erase(rx_buf.begin(), rx_buf.begin() + static_cast<std::ptrdiff_t>(consumed));
      if (in_f.type == MsgType::kControlCmd) {
        ControlCmdPayload cmd;
        if (UnpackControlCmd(in_f.payload, cmd)) {
          ControlAckPayload ack;
          ack.cmd_id = cmd.cmd_id;
          ack.target_device_id = dev_id;
          ack.status_code = 0;
          if (cmd.cmd_type == ControlCmdType::kSetTiltThreshold) {
            tilt_threshold_cdeg = cmd.arg_i32;
            ack.applied_value = tilt_threshold_cdeg;
            ack.message = "Threshold updated to " + std::to_string(tilt_threshold_cdeg / 100) + " deg";
          } else if (cmd.cmd_type == ControlCmdType::kSnapshotNow) {
            ack.applied_value = tilt_threshold_cdeg;
            ack.message = "Manual snapshot captured";
            AlertPayload ap;
            ap.alert_type = 3;  // MANUAL_SNAPSHOT
            ap.pitch_cdeg = pitch_history.empty() ? 0 : pitch_history.back();
            ap.roll_cdeg = 320;
            ap.threshold_cdeg = tilt_threshold_cdeg;
            ap.pitch_wave_cdeg.assign(pitch_history.begin(), pitch_history.end());
            ap.jpeg_data = RenderCameraJpeg(dev_id, ++video_no, ap.pitch_cdeg / 100.0, 3.2, false);
            Frame af{kVersion, MsgType::kAlertEvent, dev_id, seq++, NowMonoUs(), PackAlert(ap)};
            SendAll(fd, EncodeFrameVec(af));
          } else if (cmd.cmd_type == ControlCmdType::kInjectTestAlert) {
            force_alert = true;
            ack.applied_value = tilt_threshold_cdeg;
            ack.message = "Anomaly fault injected";
          }
          Frame ackf{kVersion, MsgType::kControlAck, dev_id, seq++, NowMonoUs(), PackControlAck(ack)};
          SendAll(fd, EncodeFrameVec(ackf));
        }
      }
    }

    double elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    double pitch_deg = 8.0 * std::sin(elapsed_s * 1.4 + dev_id) + 2.5 * std::cos(elapsed_s * 5.2);
    double roll_deg = 5.0 * std::cos(elapsed_s * 1.1 + dev_id * 0.7);
    bool in_alert = false;

    if (force_alert || (auto_alert_sec > 0 && !auto_alert_fired && elapsed_s >= auto_alert_sec)) {
      pitch_deg = 52.4;  // Exceeds 45.0 deg threshold!
      roll_deg = -14.8;
      in_alert = true;
      auto_alert_fired = true;
      force_alert = false;
    }

    int32_t pitch_cdeg = static_cast<int32_t>(pitch_deg * 100.0);
    int32_t roll_cdeg = static_cast<int32_t>(roll_deg * 100.0);
    pitch_history.push_back(static_cast<int16_t>(pitch_cdeg));
    if (pitch_history.size() > 400) pitch_history.pop_front();

    TelemetryPayload tp;
    tp.pitch_cdeg = pitch_cdeg;
    tp.roll_cdeg = roll_cdeg;
    tp.accel_mg = in_alert ? 2150 : 1005;
    tp.alert_flags = in_alert ? 1 : 0;
    tp.temp_c = static_cast<uint8_t>(36 + (dev_id % 6));
    tp.mcu_tick_ms = static_cast<uint32_t>(elapsed_s * 1000.0);
    Frame tf{kVersion, MsgType::kTelemetry, dev_id, seq++, NowMonoUs(), PackTelemetry(tp)};
    if (!SendAll(fd, EncodeFrameVec(tf))) break;

    if (in_alert) {
      AlertPayload ap;
      ap.alert_type = 1;  // TILT
      ap.pitch_cdeg = pitch_cdeg;
      ap.roll_cdeg = roll_cdeg;
      ap.threshold_cdeg = tilt_threshold_cdeg;
      ap.pitch_wave_cdeg.assign(pitch_history.begin(), pitch_history.end());
      ap.jpeg_data = RenderCameraJpeg(dev_id, ++video_no, pitch_deg, roll_deg, true);
      Frame af{kVersion, MsgType::kAlertEvent, dev_id, seq++, NowMonoUs(), PackAlert(ap)};
      SendAll(fd, EncodeFrameVec(af));
    }

    // Stream 5fps real JPEG preview (every 40th 200Hz sample)
    if (seq % 40 == 0) {
      auto jpeg = RenderCameraJpeg(dev_id, ++video_no, pitch_deg, roll_deg, in_alert);
      Frame vf{kVersion, MsgType::kVideoFrame, dev_id, seq++, NowMonoUs(), std::move(jpeg)};
      if (!SendAll(fd, EncodeFrameVec(vf))) break;
    }
  }
  close(fd);
}

int main(int argc, char **argv) {
  std::string ip = "127.0.0.1";
  uint16_t port = 20090;
  int count = 3;
  int auto_alert_sec = 2;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--ip" && i + 1 < argc) ip = argv[++i];
    else if (a == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::atoi(argv[++i]));
    else if (a == "--count" && i + 1 < argc) count = std::atoi(argv[++i]);
    else if (a == "--auto-alert-sec" && i + 1 < argc) auto_alert_sec = std::atoi(argv[++i]);
  }
  std::signal(SIGINT, OnSig);
  std::signal(SIGTERM, OnSig);

  const char *names[] = {"AGV-Patrol-01", "Rack-BayA-02", "Cabinet-HV-03", "Forklift-04", "Crane-Node-05"};
  std::vector<std::thread> threads;
  for (int i = 0; i < count; ++i) {
    uint32_t dev_id = static_cast<uint32_t>(1001 + i);
    std::string name = (i < 5) ? names[i] : ("EdgeNode-" + std::to_string(dev_id));
    threads.emplace_back(RunVirtualDevice, ip, port, dev_id, name, (i == 0) ? auto_alert_sec : 0);
  }
  std::cout << "[EDGE_AGENT_SIM] Running " << count << " virtual industrial devices -> " << ip << ":" << port
            << std::endl;
  for (auto &t : threads) t.join();
  return 0;
}
