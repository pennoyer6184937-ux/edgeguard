/**
 * @file edgeguard_bench.cpp
 * High-concurrency EdgeGuard telemetry load generator & 15s idle eviction verifier.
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
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "protocol.h"

using namespace edgeguard;

static int ConnectNB(const std::string &ip, uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, ip.c_str(), &addr.sin_addr);
  if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  return fd;
}

struct Slot {
  int fd{-1};
  uint32_t dev_id{0};
  uint32_t seq{1};
  bool closed{false};
  std::vector<uint8_t> tx;
  size_t tx_off{0};
  std::vector<uint8_t> rx;
  size_t rx_off{0};
};

static bool Flush(Slot &s) {
  while (s.tx_off < s.tx.size()) {
    ssize_t n = send(s.fd, s.tx.data() + s.tx_off, s.tx.size() - s.tx_off, MSG_NOSIGNAL);
    if (n > 0) s.tx_off += static_cast<size_t>(n);
    else if (n == -1 && errno == EINTR) continue;
    else if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
    else {
      s.closed = true;
      return false;
    }
  }
  s.tx.clear();
  s.tx_off = 0;
  return true;
}

static void QueueTelemetry(Slot &s) {
  TelemetryPayload tp{1230, -450, 1005, 0, 38, 0, s.seq * 5};
  // Set MSB of seq so server replies lightweight HeartbeatAck for exact RTT measurement
  Frame f{kVersion, MsgType::kTelemetry, s.dev_id, 0x80000000U | (s.seq++), NowMonoUs(), PackTelemetry(tp)};
  EncodeFrame(f, s.tx);
}

int main(int argc, char **argv) {
  std::string ip = "127.0.0.1";
  uint16_t port = 20090;
  std::string mode = "throughput";
  int conns = 1000;
  int workers = 4;
  int duration = 6;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::atoi(argv[++i]));
    else if (a == "--mode" && i + 1 < argc) mode = argv[++i];
    else if (a == "--conns" && i + 1 < argc) conns = std::atoi(argv[++i]);
    else if (a == "--workers" && i + 1 < argc) workers = std::atoi(argv[++i]);
    else if (a == "--duration" && i + 1 < argc) duration = std::atoi(argv[++i]);
  }

  if (mode == "idle") {
    int ep = epoll_create1(EPOLL_CLOEXEC);
    std::vector<int> fds;
    for (int i = 0; i < conns; ++i) {
      int fd = ConnectNB(ip, port);
      if (fd < 0) return 1;
      epoll_event ev{};
      ev.events = EPOLLIN | EPOLLRDHUP;
      ev.data.fd = fd;
      epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
      fds.push_back(fd);
    }
    int evicted = 0;
    uint64_t t0 = NowMonoUs();
    uint64_t first_ms = 0, last_ms = 0;
    std::vector<epoll_event> evs(1024);
    while (NowMonoUs() < t0 + static_cast<uint64_t>(duration) * 1000000ULL && evicted < conns) {
      int n = epoll_wait(ep, evs.data(), static_cast<int>(evs.size()), 100);
      for (int i = 0; i < n; ++i) {
        int fd = evs[static_cast<size_t>(i)].data.fd;
        char b[8];
        ssize_t r = recv(fd, b, sizeof(b), 0);
        if (r == 0 || (r == -1 && errno != EAGAIN && errno != EWOULDBLOCK) ||
            (evs[static_cast<size_t>(i)].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR))) {
          epoll_ctl(ep, EPOLL_CTL_DEL, fd, nullptr);
          close(fd);
          ++evicted;
          uint64_t ms = (NowMonoUs() - t0) / 1000ULL;
          if (first_ms == 0) first_ms = ms;
          last_ms = ms;
        }
      }
    }
    close(ep);
    std::cout << "[EDGEGUARD_IDLE] total=" << conns << " evicted=" << evicted << " first_ms=" << first_ms
              << " last_ms=" << last_ms << std::endl;
    return evicted == conns ? 0 : 2;
  }

  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::vector<uint64_t> acks(static_cast<size_t>(workers), 0);
  std::vector<std::vector<uint64_t>> rtts(static_cast<size_t>(workers));
  std::vector<std::thread> ts;

  for (int w = 0; w < workers; ++w) {
    ts.emplace_back([&, w]() {
      int s0 = (conns * w) / workers;
      int s1 = (conns * (w + 1)) / workers;
      int cnt = s1 - s0;
      int ep = epoll_create1(EPOLL_CLOEXEC);
      std::vector<Slot> slots(static_cast<size_t>(cnt));
      for (int i = 0; i < cnt; ++i) {
        slots[static_cast<size_t>(i)].dev_id = static_cast<uint32_t>(2000 + s0 + i);
        slots[static_cast<size_t>(i)].fd = ConnectNB(ip, port);
        if (slots[static_cast<size_t>(i)].fd < 0) {
          slots[static_cast<size_t>(i)].closed = true;
          continue;
        }
        epoll_event ev{};
        ev.events = EPOLLIN | EPOLLRDHUP;
        ev.data.u32 = static_cast<uint32_t>(i);
        epoll_ctl(ep, EPOLL_CTL_ADD, slots[static_cast<size_t>(i)].fd, &ev);
      }
      ready.fetch_add(1);
      while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));

      for (auto &s : slots) {
        if (!s.closed) {
          QueueTelemetry(s);
          Flush(s);
        }
      }
      uint64_t t_end = NowMonoUs() + static_cast<uint64_t>(duration) * 1000000ULL;
      std::vector<epoll_event> evs(512);
      uint8_t tmp[4096];
      rtts[static_cast<size_t>(w)].reserve(200000);
      while (NowMonoUs() < t_end) {
        int n = epoll_wait(ep, evs.data(), static_cast<int>(evs.size()), 5);
        uint64_t now = NowMonoUs();
        for (int i = 0; i < n; ++i) {
          auto &s = slots[evs[static_cast<size_t>(i)].data.u32];
          if (s.closed) continue;
          while (true) {
            ssize_t r = recv(s.fd, tmp, sizeof(tmp), 0);
            if (r > 0) s.rx.insert(s.rx.end(), tmp, tmp + r);
            else if (r == 0) {
              s.closed = true;
              break;
            } else break;
          }
          Frame ack;
          while (s.rx.size() - s.rx_off >= kMinFrameSize) {
            size_t consumed = 0;
            auto st = DecodeFrame(s.rx.data() + s.rx_off, s.rx.size() - s.rx_off, ack, consumed);
            if (st == DecodeResult::kIncomplete) break;
            if (st != DecodeResult::kOk) {
              s.closed = true;
              break;
            }
            s.rx_off += consumed;
            acks[static_cast<size_t>(w)]++;
            if (now >= ack.timestamp_us) rtts[static_cast<size_t>(w)].push_back(now - ack.timestamp_us);
            if (!s.closed) {
              QueueTelemetry(s);
              Flush(s);
            }
          }
          if (s.rx_off == s.rx.size()) {
            s.rx.clear();
            s.rx_off = 0;
          } else if (s.rx_off > 4096) {
            s.rx.erase(s.rx.begin(), s.rx.begin() + static_cast<std::ptrdiff_t>(s.rx_off));
            s.rx_off = 0;
          }
        }
      }
      for (auto &s : slots) if (!s.closed && s.fd >= 0) close(s.fd);
      close(ep);
    });
  }

  while (ready.load() < workers) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  uint64_t t0 = NowMonoUs();
  go.store(true);
  for (auto &t : ts) t.join();
  double sec = static_cast<double>(NowMonoUs() - t0) / 1e6;

  uint64_t tot = 0;
  std::vector<uint64_t> all;
  for (int w = 0; w < workers; ++w) {
    tot += acks[static_cast<size_t>(w)];
    all.insert(all.end(), rtts[static_cast<size_t>(w)].begin(), rtts[static_cast<size_t>(w)].end());
  }
  std::sort(all.begin(), all.end());
  auto pct = [&](double p) {
    return all.empty() ? 0.0 : static_cast<double>(all[static_cast<size_t>(p * (all.size() - 1))]) / 1000.0;
  };
  std::cout << std::fixed << std::setprecision(1) << "[EDGEGUARD_BENCH] conns=" << conns << " acks=" << tot
            << " qps=" << (static_cast<double>(tot) / sec) << std::setprecision(3) << " p50_ms=" << pct(0.50)
            << " p99_ms=" << pct(0.99) << " max_ms=" << pct(1.0) << std::endl;
  return 0;
}
