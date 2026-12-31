# EdgeGuard — Industrial Device Real-Time Monitoring & Remote O&M Platform (Linux C++17 + Qt5)

![EdgeGuard Live Qt5 Console](evidence/edgeguard_console_live.png)

A complete C/S industrial monitoring, anomaly evidence collection, and remote O&M system combining a **Linux C++17 Multi-Reactor central server** (`epoll` ET + `eventfd` + `timerfd` + `signalfd` + SQLite3 WAL) with a **Qt5 multi-threaded industrial HMI console** (`QTcpSocket` + `moveToThread` + `QPainter` 60fps double-buffered waveform + `QAbstractTableModel` lazy-loaded event replay).

## Architecture

```text
[Virtual / RK3568 Edge Agents]  ──(TCP Binary CRC32: 200Hz Telemetry / 5fps JPEG / Alerts / ControlAck)──▶
[Linux C++17 Multi-Reactor Server]
   ├─ One-Loop-Per-Thread (1 Main Acceptor + 4 Sub-Reactors, eventfd lock-free dispatch)
   ├─ Device Session Registry (duplicate-login eviction + 15s timerfd idle disconnect)
   ├─ Pub/Sub Live Fan-Out with Differentiated Backpressure (drop stale video >=64KB, persist 100% alerts)
   ├─ Center SQLite3 WAL Event Store (alert JPEG snapshot + 200Hz pre/post waveform + disposition)
   └─ Bidirectional Remote Control Routing (SET_THRESHOLD / SNAPSHOT_NOW / INJECT_ALERT)
                                ──(QTcpSocket + Exponential Backoff Auto-Reconnect)──▶
[Qt5 Industrial Monitoring & Remote O&M Console]
   ├─ NetWorker (dedicated QThread via moveToThread, off-UI JPEG decode, 16ms bounded batch flush)
   ├─ Custom QPainter Double-Buffered 60fps Pitch/Roll Waveform & Attitude Horizon Dial
   ├─ Online Multi-Device Tree + Remote Control Panel + Real-Time ControlAck Log
   └─ Event History Replay Tab (DbWorker QThread + QAbstractTableModel canFetchMore/fetchMore + Disposition)
```

## Real Linux 6.18 + Qt 5.15 Verification Highlights

- **Sanitizers (Release + ASan/UBSan + TSan)**: End-to-end integration test covering duplicate-login kick, SQLite3 WAL alert persistence & `RESOLVED` disposition, bidirectional remote control ACK, and differentiated video congestion drop — **0 warnings, 0 leaks, 0 data races**.
- **1,000-Device Concurrent Telemetry (4 Sub-Reactors)**: **515,912 QPS**, `P50 = 1.80 ms`, **`P99 = 3.37 ms`**, `VmHWM = 14.5 MB`.
- **1,000 Silent Connections 15s Timeout Eviction**: **1000/1000 evicted within 59 ms (`14,984–15,043 ms`)**, `/proc/<pid>/fd` cleanly returned to exact baseline (`23`).
- **Qt5 Console Live E2E (3 Virtual Agents @ 200Hz + 5fps JPEG + Mid-Session Server Restart)**:
  - Custom `QPainter` double-buffered rendering at **62.0 FPS**, UI event-loop response **`P99 < 1 ms`**.
  - Mid-session server restart automatically recovered via exponential-backoff `QTcpSocket` reconnect.

## Build & Run (Ubuntu 24.04 / WSL2)

```bash
sudo apt-get install -y build-essential cmake ninja-build qtbase5-dev libsqlite3-dev libjpeg-turbo8-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# Terminal 1: Start Multi-Reactor Central Server
./build/edgeguard_server --port 20090 --threads 4 --idle-ms 15000 --db /tmp/edgeguard.db

# Terminal 2: Start 3 Simulated Industrial Edge Agents (200Hz IMU + 5fps JPEG)
./build/edge_agent_sim --ip 127.0.0.1 --port 20090 --count 3 --auto-alert-sec 2

# Terminal 3: Launch Qt5 Industrial Monitoring & O&M Console
./build/edgeguard_console --host 127.0.0.1 --port 20090 --db /tmp/edgeguard.db
```
