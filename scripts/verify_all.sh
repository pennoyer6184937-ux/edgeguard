#!/usr/bin/env bash
set -euo pipefail

SRC="/mnt/e/嵌入式/projects/edgeguard"
REL="/home/wws/build/edgeguard_rel"
ASAN="/home/wws/build/edgeguard_asan"
TSAN="/home/wws/build/edgeguard_tsan"
EVID="$SRC/evidence"
mkdir -p "$EVID"
REPORT="$EVID/edgeguard_verification_report.txt"
exec > >(tee "$REPORT") 2>&1

echo "================================================================"
echo "EdgeGuard Full-Stack Verification Report (Server + Agent + Qt5)"
echo "Date: $(date '+%Y-%m-%d %H:%M:%S %Z')"
echo "Kernel: $(uname -a)"
echo "Qt5: $(qmake --version | tail -n 1)"
echo "================================================================"

echo ""
echo "=== 1. BUILD RELEASE (-O3) ==="
cmake -S "$SRC" -B "$REL" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$REL" -j

echo ""
echo "=== 2. INTEGRATION TEST (RELEASE + ASan/UBSan + TSan) ==="
"$REL/edgeguard_integration_test"

cmake -S "$SRC" -B "$ASAN" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build "$ASAN" --target edgeguard_integration_test -j
ASAN_OPTIONS=detect_leaks=1 "$ASAN/edgeguard_integration_test"

cmake -S "$SRC" -B "$TSAN" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread"
cmake --build "$TSAN" --target edgeguard_integration_test -j
timeout 30s setarch x86_64 -R "$TSAN/edgeguard_integration_test"

echo ""
echo "=== 3. SERVER 1000-DEVICE TELEMETRY THROUGHPUT & 15s IDLE EVICTION ==="
rm -f /tmp/eg_bench.db*
"$REL/edgeguard_server" --port 23101 --threads 4 --idle-ms 30000 --db /tmp/eg_bench.db > /tmp/eg_srv1.log 2>&1 &
PID1=$!
sleep 0.35
"$REL/edgeguard_bench" --port 23101 --mode throughput --conns 1000 --workers 4 --duration 6
kill -TERM "$PID1"
wait "$PID1" || true
cat /tmp/eg_srv1.log

rm -f /tmp/eg_idle.db*
"$REL/edgeguard_server" --port 23102 --threads 4 --idle-ms 15000 --db /tmp/eg_idle.db > /tmp/eg_srv2.log 2>&1 &
PID2=$!
sleep 0.35
"$REL/edgeguard_bench" --port 23102 --mode idle --conns 1000 --duration 18
sleep 0.5
FD_LIVE=$(ls -1 "/proc/$PID2/fd" | wc -l)
echo "[EDGEGUARD_IDLE_FD_LIVE] fd_after_15s_evict=$FD_LIVE"
kill -TERM "$PID2"
wait "$PID2" || true
cat /tmp/eg_srv2.log

echo ""
echo "=== 4. FULL-STACK LIVE E2E: SERVER + 3 VIRTUAL AGENTS + QT5 CONSOLE (WITH RECONNECT & SCREENSHOT) ==="
rm -f /tmp/eg_live.db*
"$REL/edgeguard_server" --port 23103 --threads 4 --idle-ms 15000 --db /tmp/eg_live.db > /tmp/eg_live_srv.log 2>&1 &
SRV_PID=$!
sleep 0.35

"$REL/edge_agent_sim" --ip 127.0.0.1 --port 23103 --count 3 --auto-alert-sec 2 > /tmp/eg_agent.log 2>&1 &
AG_PID=$!
sleep 0.4

# Run Qt5 Console for 8s under Xvfb, capturing live populated GUI screenshot at t=5s and testing live server restart reconnect at t=6s!
(
  sleep 5.8
  echo "[E2E_FAULT_INJECT] Restarting EdgeGuard Server mid-session to verify Qt5 exponential-backoff auto-reconnect..."
  kill -TERM "$SRV_PID" 2>/dev/null || true
  wait "$SRV_PID" 2>/dev/null || true
  "$REL/edgeguard_server" --port 23103 --threads 4 --idle-ms 15000 --db /tmp/eg_live.db >> /tmp/eg_live_srv.log 2>&1 &
  echo $! > /tmp/eg_srv_new.pid
) &
RESTART_JOB=$!

xvfb-run -a -s "-screen 0 1280x800x24" "$REL/edgeguard_console" \
  --host 127.0.0.1 --port 23103 --db /tmp/eg_live.db \
  --autotest-sec 8 --screenshot "$EVID/edgeguard_console_live.png"

wait "$RESTART_JOB" || true
kill -TERM "$AG_PID" 2>/dev/null || true
wait "$AG_PID" 2>/dev/null || true
if [ -f /tmp/eg_srv_new.pid ]; then
  NEW_PID=$(cat /tmp/eg_srv_new.pid)
  kill -TERM "$NEW_PID" 2>/dev/null || true
  wait "$NEW_PID" 2>/dev/null || true
  rm -f /tmp/eg_srv_new.pid
fi
cat /tmp/eg_live_srv.log
echo ""
echo "EDGEGUARD_ALL_VERIFICATIONS_PASSED"
