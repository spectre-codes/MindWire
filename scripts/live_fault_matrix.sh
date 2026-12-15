#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 4C: live fault matrix on the QNX 8.0.0 QEMU target.
#
#   MW_PYTHON=/tmp/mwvenv/bin/python scripts/live_fault_matrix.sh            # no policy (QEMU restarted to policy id:0)
#   MW_SECPOL=1 MW_RUNS=10 MW_PYTHON=... scripts/live_fault_matrix.sh        # pushes the policy (RAM until QEMU restarts)
#
# Deploys the built x86_64 daemons (make qnx; nothing is rebuilt here), starts supervisord (under the policy:
# on -T supervisord_t, as the Phase 3 smoke does), runs scripts/live_fault_matrix.py (MW_RUNS runs, default 50,
# seed MW_MATRIX_SEED), then: daemon gap statistics, respawn counts, shutdown, arbiterd's signed count,
# build/host/mw-verify + scripts/check_capture.py on the whole capture (one arbiterd = one chain), the schema.
# Output: evidence/phase5/live_matrix_<stamp>[_secpol].txt (+ _telemetry.ndjson, _evidence.pub).
# Timings are QEMU/KVM numbers (host jitter included), not WCET.
set -uo pipefail
cd "$(dirname "$0")/.."
SDP="${MW_SDP:-$HOME/qnx-hackathon/qnx800}"
T_HOST="${MW_TARGET_HOST:-127.0.0.1}"
T_PORT="${MW_TARGET_PORT:-2222}"
PY="${MW_PYTHON:-python3}"
SEED="${MW_SEED:-445397932}"
RUNS="${MW_RUNS:-50}"
MSEED="${MW_MATRIX_SEED:-4}"
SECPOL="${MW_SECPOL:-0}"
ARCH=x86_64
BIN=/tmp/mindwire/bin
LOG=/tmp/mindwire/log
DAEMONS="plantd arbiterd driver_detd rescue_aid supervisord telemetryd hogd"
STAMP="$(date +%Y%m%d_%H%M%S)"
[ "$SECPOL" = 1 ] && STAMP="${STAMP}_secpol"
PFX="${MW_OUT_DIR:-evidence/phase5}/live_matrix_${STAMP}"
OUT="${PFX}.txt"
SSH=(ssh -n -p "$T_PORT" -o BatchMode=yes -o ConnectTimeout=5 "root@${T_HOST}")
log() { printf '%s\n' "$*" | tee -a "$OUT"; }
tsh() { "${SSH[@]}" "$@" 2>&1 | tee -a "$OUT"; return "${PIPESTATUS[0]}"; }

log "== MINDWIRE item 4C live fault matrix  $(date -Is)  runs $RUNS  matrix seed $MSEED  world seed $SEED  secpol $SECPOL"
log "== git $(git rev-parse --short HEAD)$(git diff --quiet -- qnx lib core include || echo ' (qnx/lib/core/include modified)')"
for d in $DAEMONS mw-verify; do [ -x "build/$ARCH/$d" ] || { log "missing build/$ARCH/$d: run make qnx"; exit 1; }; done
"${SSH[@]}" true 2>/dev/null || { log "target not reachable on ${T_HOST}:${T_PORT}"; exit 2; }
tsh uname -a
tsh "echo policy before: \$(secpol -Q 2>&1)"
"${SSH[@]}" "for p in supervisord hogd telemetryd rescue_aid driver_detd arbiterd plantd; do slay -f \$p >/dev/null 2>&1; done; sleep 1; rm -rf $LOG; rm -f /tmp/mindwire/evidence.pub; mkdir -p $BIN $LOG" >>"$OUT" 2>&1
# shellcheck disable=SC2086
scp -O -P "$T_PORT" -o BatchMode=yes $(for d in $DAEMONS mw-verify; do printf 'build/%s/%s ' "$ARCH" "$d"; done) "root@${T_HOST}:$BIN/" >>"$OUT" 2>&1 \
    || { log "deploy failed"; exit 1; }
START="$BIN/supervisord"
if [ "$SECPOL" = 1 ]; then
    if [ -z "${QNX_HOST:-}" ]; then source "$SDP/qnxsdp-env.sh" >/dev/null; fi
    PUSH="$SDP/target/qnx/$ARCH/bin/secpolpush"
    scp -O -P "$T_PORT" -o BatchMode=yes "$PUSH" "root@${T_HOST}:$BIN/" >>"$OUT" 2>&1 &&
    "${SSH[@]}" "mkdir -p /tmp/mindwire/secpol" >>"$OUT" 2>&1 &&
    scp -O -P "$T_PORT" -o BatchMode=yes build/secpol/mindwire_policy.bin "root@${T_HOST}:/tmp/mindwire/secpol/" >>"$OUT" 2>&1 \
        || { log "policy deploy failed"; exit 1; }
    tsh "ln -sPf /tmp/mindwire/secpol/mindwire_policy.bin /proc/boot/secpol.bin && $BIN/secpolpush && echo policy now: \$(secpol -Q)"
    "${SSH[@]}" true 2>/dev/null || { log "lock-out after the push: restart QEMU"; exit 3; }
    log "INFO  a new SSH login works under the policy; the policy stays in RAM until QEMU restarts"
    START="on -T supervisord_t $BIN/supervisord"
fi
"${SSH[@]}" "$START --scenario highway_truck --seed $SEED --bindir $BIN </dev/null >$LOG/supervisord.log 2>&1 &" >>"$OUT" 2>&1
up=1
for _ in $(seq 1 40); do
    if "${SSH[@]}" "test -e /dev/mindwire/ctl && grep -q 'telemetry + ctl on' $LOG/telemetryd.log && grep -q 'jailed' $LOG/rescue_aid.log" 2>/dev/null; then up=0; break; fi
    sleep 0.5
done
[ $up = 0 ] || { log "system did not come up"; tsh "cat $LOG/supervisord.log"; exit 1; }
tsh "pidin | grep tmp/mindwire"
scp -O -P "$T_PORT" -o BatchMode=yes "root@${T_HOST}:/tmp/mindwire/evidence.pub" "${PFX}_evidence.pub" >>"$OUT" 2>&1

log "== live runs (scripts/live_fault_matrix.py)"
"$PY" scripts/live_fault_matrix.py --host "$T_HOST" --runs "$RUNS" --seed "$MSEED" --out "$PFX" 2>&1 | tee -a "$OUT"
rc=${PIPESTATUS[0]}
log "== matrix script exit $rc"

log "== daemon gap statistics and respawns (last lines; QEMU/KVM, not WCET)"
for d in plantd arbiterd driver_detd; do tsh "grep -E 'loop:|gaps' $LOG/$d.log | tail -1"; done
tsh "grep -E 'stamped ahead|plant read' $LOG/arbiterd.log | tail -1"
tsh "echo respawned rescue_aid: \$(grep -c 'respawned rescue_aid' $LOG/supervisord.log); echo arbiterd starts: \$(grep -c 'Ed25519 public key' $LOG/arbiterd.log)"
"${SSH[@]}" "slay -f supervisord >/dev/null 2>&1; sleep 2" >>"$OUT" 2>&1
WIPE="$("${SSH[@]}" "grep 'secret key wiped' $LOG/arbiterd.log | tail -1" 2>/dev/null)"
log "${WIPE:-arbiterd logged no key wipe}"
SIGNED="$(printf '%s' "$WIPE" | sed -n 's/.*stopping: \([0-9]*\) evidence records signed.*/\1/p')"
[ "$SECPOL" = 1 ] && tsh "echo policy still in force: \$(secpol -Q)  -- restart QEMU to remove it"
CAP="${PFX}_telemetry.ndjson"
log "\$ build/host/mw-verify --pubkey ${PFX}_evidence.pub $CAP"
build/host/mw-verify --pubkey "${PFX}_evidence.pub" "$CAP" 2>&1 | tail -3 | tee -a "$OUT"
"$PY" scripts/check_capture.py "$CAP" --signed "${SIGNED:-0}" 2>&1 | tail -3 | tee -a "$OUT"
if "$PY" -c 'import jsonschema' 2>/dev/null; then
    "$PY" scripts/check_telemetry.py "$CAP" 2>&1 | tail -2 | tee -a "$OUT"
fi
log "== saved: $OUT"
