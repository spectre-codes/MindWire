#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# scripts/rec.sh NAME SCENARIO : record a human drive through the cockpit on the host sim.
# Ports 17001/17002 (QEMU owns 7001/7002). The bridge serves http://127.0.0.1:8080.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PI=17001
PT=17002

usage() {
  cat <<'EOF'
usage: scripts/rec.sh NAME SCENARIO
  SCENARIO: straight | curve | highway_truck | volunteer_protocol

Starts (or reuses) the bridge on 8080 -> 127.0.0.1:17001/17002 (log /tmp/bridge.log),
stops any mw_hostsim on 17001/17002, then runs
  build/host/mw_hostsim --scenario SCENARIO --record NAME --port-input 17001 --port-telem 17002
The world HOLDS at tick 0 until the first wheel sample. Ctrl+C stops and prints the file.

For the go/no-go (scripts/gonogo.py) record with SCENARIO = volunteer_protocol:
it is the only scenario with probe questions by default (one every 20-40 s).
The gate needs, from a human driver (mouse in the cockpit, not a scripted pattern):
  [2] at least 3 probe questions, every one PASSED, and no intervention (no RMF):
      when MINDWIRE asks "ease left/right", start steering that way within 1.5 s
      (>= 15 mrad of wheel), keep it smooth (at most 2 reversals, no jerk) until the
      car has moved >= 100 mm toward the cue, inside 3 s;
  [1] no score-triggered question, and in every manoeuvre window (wheel rate
      >= 400 mrad/s, lateral accel >= 1.5 m/s^2, or a lane change, from 1 s before
      to 3 s after) the score never stays below 400 pm for 1 s: drive normally,
      including a few lane changes and firm corrections, and keep steering
      (small corrections are needed: road crown and wind drift the car).
  The recording must not contain a scripted driver (ctl driver <pattern>).
Drive at least ~3 min (3 probes at 20-40 s each, plus margin; 5 min is safer).
Then:  python3 scripts/gonogo.py recordings/NAME_<timestamp>.jsonl
EOF
}

if [ "${1:-}" = "--help" ] || [ "${1:-}" = "-h" ] || [ $# -lt 2 ]; then
  usage
  [ $# -lt 2 ] && [ "${1:-}" != "--help" ] && [ "${1:-}" != "-h" ] && exit 2
  exit 0
fi
NAME="$1"
SCN="$2"
case "$SCN" in straight|curve|highway_truck|volunteer_protocol) ;; *) echo "rec.sh: unknown scenario $SCN" >&2; exit 2 ;; esac
case "$NAME" in *[!A-Za-z0-9_-]*|"") echo "rec.sh: NAME must be [A-Za-z0-9_-]+" >&2; exit 2 ;; esac
SIM="$ROOT/build/host/mw_hostsim"
[ -x "$SIM" ] || make -C "$ROOT" -s hostsim || exit 1

# 1. bridge on 8080 -> 17001/17002 (restart it if it points elsewhere)
bridge_ok=0
for pid in $(pgrep -f "node .*host/bridge/server.js" 2>/dev/null); do
  if tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | grep -qx "MW_WHEEL_PORT=$PI" &&
     tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | grep -qx "MW_TELEM_PORT=$PT"; then
    bridge_ok=1
  else
    kill "$pid" 2>/dev/null
  fi
done
if [ "$bridge_ok" = 0 ]; then
  sleep 0.3
  ( cd "$ROOT" && MW_WHEEL_PORT=$PI MW_TELEM_PORT=$PT nohup node host/bridge/server.js >/tmp/bridge.log 2>&1 & )
  sleep 0.8
  echo "rec.sh: bridge started on http://127.0.0.1:8080 -> $PI/$PT (log /tmp/bridge.log)"
else
  echo "rec.sh: bridge already on $PI/$PT"
fi

# 2. any mw_hostsim on 17001/17002 goes
for pid in $(pgrep -f "mw_hostsim.*--port-input $PI" 2>/dev/null) $(pgrep -f "mw_hostsim.*--port-telem $PT" 2>/dev/null); do
  kill "$pid" 2>/dev/null
done
sleep 0.3

# 3. the sim, recording; it holds the world until the first wheel sample
cd "$ROOT" || exit 1
STAMP=$(date +%s)
"$SIM" --scenario "$SCN" --record "$NAME" --port-input $PI --port-telem $PT &
SPID=$!
trap 'kill -INT $SPID 2>/dev/null' INT TERM
sleep 0.5
echo "Open http://127.0.0.1:8080, put the cursor on the centre line, drive; Ctrl+C to stop"
wait $SPID
wait $SPID 2>/dev/null
trap - INT TERM

# 4. the recording
REC=$(ls -t "$ROOT"/recordings/"${NAME}"_*.jsonl 2>/dev/null | head -1)
if [ -z "$REC" ] || [ "$(stat -c %Y "$REC")" -lt "$STAMP" ]; then
  echo "rec.sh: WARNING: no recording recordings/${NAME}_*.jsonl was written" >&2
  exit 1
fi
SIZE=$(stat -c %s "$REC")
echo "recording: ${REC#"$ROOT"/} ($SIZE bytes)"
if [ "$SIZE" -eq 0 ]; then
  echo "rec.sh: WARNING: the recording is empty (0 bytes)" >&2
  exit 1
fi
echo "go/no-go:  python3 scripts/gonogo.py ${REC#"$ROOT"/}"
