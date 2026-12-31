/**
 * @file server_main.cpp
 * EdgeGuard Central Multi-Reactor Server executable with signalfd graceful shutdown.
 */

#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <sys/signalfd.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

#include "edgeguard_server.h"

using namespace edgeguard;

static int ReadFdCount() {
  DIR *d = opendir("/proc/self/fd");
  if (!d) return -1;
  int n = 0;
  while (readdir(d) != nullptr) ++n;
  closedir(d);
  return n > 3 ? (n - 3) : 0;
}

static long ReadProcKb(const char *key) {
  std::ifstream f("/proc/self/status");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind(key, 0) == 0) {
      std::istringstream iss(line.substr(std::strlen(key)));
      long v = 0;
      if (iss >> v) return v;
    }
  }
  return -1;
}

int main(int argc, char **argv) {
  ServerConfig cfg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) cfg.port = static_cast<uint16_t>(std::atoi(argv[++i]));
    else if (a == "--threads" && i + 1 < argc) cfg.reactor_threads = std::atoi(argv[++i]);
    else if (a == "--idle-ms" && i + 1 < argc) cfg.idle_timeout_ms = std::strtoull(argv[++i], nullptr, 10);
    else if (a == "--db" && i + 1 < argc) cfg.db_path = argv[++i];
  }

  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGINT);
  sigaddset(&mask, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &mask, nullptr);
  int sfd = signalfd(-1, &mask, SFD_CLOEXEC);

  EdgeGuardServer srv(cfg);
  std::cout << "[EDGEGUARD_SERVER_READY] port=" << cfg.port << " threads=" << cfg.reactor_threads
            << " idle_ms=" << cfg.idle_timeout_ms << " db=" << cfg.db_path
            << " fd_base=" << ReadFdCount() << " rss_kb=" << ReadProcKb("VmRSS:") << std::endl;

  std::thread sig_t([&]() {
    struct signalfd_siginfo info {};
    ssize_t n = read(sfd, &info, sizeof(info));
    (void)n;
    srv.Stop();
  });

  srv.Run();
  kill(getpid(), SIGTERM);
  if (sig_t.joinable()) sig_t.join();
  close(sfd);

  const auto &m = srv.Metrics();
  std::cout << "[EDGEGUARD_SERVER_SUMMARY] accepted=" << m.accepted.load() << " closed=" << m.closed.load()
            << " active=" << srv.ActiveConnections() << " frames_ok=" << m.frames_ok.load()
            << " telemetry_rx=" << m.telemetry_rx.load() << " video_rx=" << m.video_rx.load()
            << " video_dropped=" << m.video_dropped_congestion.load()
            << " alerts_persisted=" << m.alerts_persisted.load()
            << " control_routed=" << m.control_cmds_routed.load()
            << " dup_kicks=" << m.duplicate_kicks.load()
            << " proto_err=" << m.proto_errors.load()
            << " fd_final=" << ReadFdCount()
            << " rss_kb=" << ReadProcKb("VmRSS:")
            << " hwm_kb=" << ReadProcKb("VmHWM:") << std::endl;
  return 0;
}
