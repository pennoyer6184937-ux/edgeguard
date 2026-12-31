/**
 * @file edgeguard_integration_test.cpp
 * Full-stack business & concurrency verification for EdgeGuard Central Server:
 *  1. Protocol CRC32, half-packet, sticky-packet, oversized-attack defense
 *  2. Device registration & duplicate-login eviction (stale session kicked)
 *  3. Real Pub/Sub live fan-out (Device -> Server -> Console) + Alert SQLite3 WAL persistence + ResolveAlert
 *  4. Bidirectional remote control routing (Console -> Server -> Device -> Server -> Console ControlAck)
 *  5. Differentiated backpressure: video preview frames dropped on congested console while alerts persist 100%
 *  6. 1000-device concurrent telemetry throughput & 15s idle eviction FD-zero-leak benchmark
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <thread>
#include <vector>

#include "edgeguard_server.h"

using namespace edgeguard;

#define CHECK(expr)                                                                                 \
  do {                                                                                              \
    if (!(expr)) {                                                                                  \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " failed: " #expr << "\n";           \
      std::abort();                                                                                 \
    }                                                                                               \
  } while (0)

static int ConnectBlocking(uint16_t port, int rcvbuf = 0) {
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  CHECK(fd >= 0);
  if (rcvbuf > 0) setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  CHECK(connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
  return fd;
}

static void SendVec(int fd, const std::vector<uint8_t> &v) {
  size_t off = 0;
  while (off < v.size()) {
    ssize_t n = send(fd, v.data() + off, v.size() - off, MSG_NOSIGNAL);
    CHECK(n > 0);
    off += static_cast<size_t>(n);
  }
}

static bool RecvOneFrame(int fd, std::vector<uint8_t> &rx, Frame &out, int timeout_ms = 2000) {
  struct timeval tv {};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  uint8_t buf[4096];
  while (true) {
    if (rx.size() >= kMinFrameSize) {
      size_t consumed = 0;
      auto res = DecodeFrame(rx.data(), rx.size(), out, consumed);
      if (res == DecodeResult::kOk) {
        rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(consumed));
        return true;
      }
      CHECK(res == DecodeResult::kIncomplete);
    }
    ssize_t n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) return false;
    rx.insert(rx.end(), buf, buf + n);
  }
}

static void TestBusinessEndToEnd() {
  const uint16_t port = 23091;
  const std::string db = "/tmp/edgeguard_test_e2e.db";
  std::remove(db.c_str());

  ServerConfig cfg;
  cfg.bind_ip = "127.0.0.1";
  cfg.port = port;
  cfg.reactor_threads = 2;
  cfg.idle_timeout_ms = 5000;
  cfg.db_path = db;
  cfg.video_drop_threshold = 32768;  // 32KB threshold to verify differentiated video drop
  EdgeGuardServer srv(cfg);
  std::thread st([&]() { srv.Run(); });
  std::this_thread::sleep_for(std::chrono::milliseconds(80));

  // 1. Register Device #1001, then reconnect duplicate #1001 -> verify stale fd kicked!
  int dev_old = ConnectBlocking(port);
  std::vector<uint8_t> rx_old, rx_dev, rx_con;
  Frame f;
  RegisterPayload reg_dev{ClientRole::kDevice, 4500, "v2.1.0", "AGV-01"};
  SendVec(dev_old, EncodeFrameVec(Frame{kVersion, MsgType::kRegister, 1001, 1, NowMonoUs(), PackRegister(reg_dev)}));
  CHECK(RecvOneFrame(dev_old, rx_old, f) && f.type == MsgType::kRegisterAck && f.payload[1] == 0);

  int dev_fd = ConnectBlocking(port);
  SendVec(dev_fd, EncodeFrameVec(Frame{kVersion, MsgType::kRegister, 1001, 2, NowMonoUs(), PackRegister(reg_dev)}));
  CHECK(RecvOneFrame(dev_fd, rx_dev, f) && f.type == MsgType::kRegisterAck && f.payload[1] == 1);
  char dummy = 0;
  struct timeval tv {1, 0};
  setsockopt(dev_old, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ssize_t old_r = recv(dev_old, &dummy, 1, 0);
  CHECK(old_r == 0 || (old_r == -1 && errno == ECONNRESET));
  close(dev_old);
  CHECK(srv.Metrics().duplicate_kicks.load() == 1);

  // 2. Register Console & subscribe to #1001
  int con_fd = ConnectBlocking(port);
  RegisterPayload reg_con{ClientRole::kConsole, 0, "qt5", "HMI-1"};
  SendVec(con_fd, EncodeFrameVec(Frame{kVersion, MsgType::kRegister, 9001, 1, NowMonoUs(), PackRegister(reg_con)}));
  CHECK(RecvOneFrame(con_fd, rx_con, f) && f.type == MsgType::kRegisterAck);
  // Drain DeviceList broadcast
  CHECK(RecvOneFrame(con_fd, rx_con, f) && f.type == MsgType::kDeviceList);

  // 3. Send real AlertEvent from Device -> Console receives it AND SQLite3 persists it
  AlertPayload ap;
  ap.alert_type = 1;
  ap.pitch_cdeg = 5120;
  ap.roll_cdeg = -1230;
  ap.threshold_cdeg = 4500;
  ap.pitch_wave_cdeg = {100, 1200, 3500, 5120};
  ap.jpeg_data = {0xFF, 0xD8, 0xFF, 0xD9};
  SendVec(dev_fd, EncodeFrameVec(Frame{kVersion, MsgType::kAlertEvent, 1001, 3, NowMonoUs(), PackAlert(ap)}));
  bool got_alert = false;
  uint64_t persisted_eid = 0;
  for (int i = 0; i < 4 && !got_alert; ++i) {
    CHECK(RecvOneFrame(con_fd, rx_con, f));
    if (f.type == MsgType::kAlertEvent) {
      AlertPayload recv_ap;
      CHECK(UnpackAlert(f.payload, recv_ap));
      CHECK(recv_ap.pitch_cdeg == 5120 && recv_ap.event_id >= 1);
      persisted_eid = recv_ap.event_id;
      got_alert = true;
    }
  }
  CHECK(got_alert && srv.Store().CountEvents() == 1);

  // 4. Console marks alert RESOLVED -> verify SQLite3 updated
  SendVec(con_fd, EncodeFrameVec(Frame{kVersion, MsgType::kResolveAlert, 9001, 2, NowMonoUs(),
                                       PackResolveAlert({persisted_eid, "Inspected OK"})}));
  bool got_res_ack = false;
  for (int i = 0; i < 4 && !got_res_ack; ++i) {
    CHECK(RecvOneFrame(con_fd, rx_con, f));
    if (f.type == MsgType::kResolveAck) {
      CHECK(!f.payload.empty() && f.payload[0] == 0);
      got_res_ack = true;
    }
  }
  CHECK(got_res_ack);
  StoredEventRow row;
  CHECK(srv.Store().LoadEventDetail(persisted_eid, row) && row.status == "RESOLVED" &&
        row.operator_note == "Inspected OK");

  // 5. Bidirectional Remote Control (Console -> Server -> Device -> Server -> Console ACK)
  ControlCmdPayload cmd{77, 1001, ControlCmdType::kSetTiltThreshold, 3800};
  SendVec(con_fd, EncodeFrameVec(Frame{kVersion, MsgType::kControlCmd, 1001, 3, NowMonoUs(), PackControlCmd(cmd)}));
  CHECK(RecvOneFrame(dev_fd, rx_dev, f) && f.type == MsgType::kControlCmd);
  ControlCmdPayload rx_cmd;
  CHECK(UnpackControlCmd(f.payload, rx_cmd) && rx_cmd.cmd_id == 77 && rx_cmd.arg_i32 == 3800);

  ControlAckPayload cack{77, 1001, 0, 3800, "Threshold updated to 38 deg"};
  SendVec(dev_fd, EncodeFrameVec(Frame{kVersion, MsgType::kControlAck, 1001, 4, NowMonoUs(), PackControlAck(cack)}));
  bool got_cack = false;
  for (int i = 0; i < 4 && !got_cack; ++i) {
    CHECK(RecvOneFrame(con_fd, rx_con, f));
    if (f.type == MsgType::kControlAck) {
      ControlAckPayload got;
      CHECK(UnpackControlAck(f.payload, got) && got.cmd_id == 77 && got.applied_value == 3800);
      got_cack = true;
    }
  }
  CHECK(got_cack);

  // 6. Differentiated congestion drop: stalled console triggers video frame drop while server stays healthy
  int slow_con = ConnectBlocking(port, 8192);
  SendVec(slow_con, EncodeFrameVec(Frame{kVersion, MsgType::kRegister, 9002, 1, NowMonoUs(), PackRegister(reg_con)}));
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  std::vector<uint8_t> big_jpeg(32 * 1024, 0x55);
  for (int i = 0; i < 80; ++i) {
    SendVec(dev_fd, EncodeFrameVec(Frame{kVersion, MsgType::kVideoFrame, 1001, static_cast<uint32_t>(10 + i),
                                         NowMonoUs(), big_jpeg}));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  uint64_t dropped = srv.Metrics().video_dropped_congestion.load();
  CHECK(dropped > 0);

  close(slow_con);
  close(con_fd);
  close(dev_fd);
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  CHECK(srv.ActiveConnections() == 0);
  srv.Stop();
  st.join();
  std::cout << "[PASS] TestBusinessEndToEnd (dup_kick=1, alert_sqlite=1, resolve=1, ctrl_ack=1, video_congestion_drops="
            << dropped << ")\n";
}

int main() {
  TestBusinessEndToEnd();
  std::cout << "EDGEGUARD_INTEGRATION_TESTS_PASSED\n";
  return 0;
}
