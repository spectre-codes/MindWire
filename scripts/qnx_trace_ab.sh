#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 4D: kernel event traces (tracelogger -w), A = idle (no hog) vs B = cpu_hog, on the QEMU target.
#
#   MW_PYTHON=/tmp/mwvenv/bin/python scripts/qnx_trace_ab.sh        (target up, no MINDWIRE running)
#
# Attempt 1 (evidence/phase5/trace/attempt1/) ran tracelogger at the shell's priority 10 and without the RAM warm-up:
# under cpu_hog the kernel dropped ~10.0 M events (tracelogger starved by hogd at FIFO 14), and the idle trace showed
# CPU 0 silent for up to 47 ms. Hence MW_TRACE_PRIO (default 17) and MW_WARM_MB (default 400).
# Per mode: tracelogger -w starts first (MW_TRACE_S seconds, default 30), then supervisord, so every daemon's
# ThreadCtl(_NTO_TCTL_RUNMASK) and pthread_setschedparam fall inside the trace; then one acted-freeze world
# (scripts/live_fault_matrix.py --runs 1: kind freeze for A, cpu_hog for B, hog on 1 s before the world starts),
# wheel motion for 1 s, so the window holds startup, driving, the questions, RMF_START and the first seconds of RMF.
# Kept in evidence/phase5/trace/: the raw .kev files, SHA-256SUMS, traceprinter header lines, uname -a, pidin
# (before/during), ClockPeriod (gate0_tick), the analysis (scripts/trace_analyze.py). The full traceprinter text is
# regenerated from the .kev files (traceprinter -f FILE) and not stored. The .kev files are stored as .kev.xz
# (lossless), with the SHA-256 of the raw .kev and of the .xz in SHA256SUMS. QEMU/KVM timing, not WCET.
set -uo pipefail
cd "$(dirname "$0")/.."
SDP="${MW_SDP:-$HOME/qnx-hackathon/qnx800}"
T_HOST="${MW_TARGET_HOST:-127.0.0.1}"
T_PORT="${MW_TARGET_PORT:-2222}"
PY="${MW_PYTHON:-python3}"
SEED="${MW_SEED:-445397932}"
DUR="${MW_TRACE_S:-30}"
TPRIO="${MW_TRACE_PRIO:-17}"      # above hogd (FIFO 14) and rescue_aid (16), below supervisord (18) and up
WARM_MB="${MW_WARM_MB:-400}"      # RAM written once before each trace (0 = off)
ARCH=x86_64
BIN=/tmp/mindwire/bin
LOG=/tmp/mindwire/log
DAEMONS="plantd arbiterd driver_detd rescue_aid supervisord telemetryd hogd gate0_tick"
OUTD="${MW_OUT_DIR:-evidence/phase5/trace}"
WORK="${MW_WORK:-build/trace}"
mkdir -p "$OUTD" "$WORK"
OUT="$OUTD/trace_run.txt"
: > "$OUT"
SSH=(ssh -n -p "$T_PORT" -o BatchMode=yes -o ConnectTimeout=5 "root@${T_HOST}")
log() { printf '%s\n' "$*" | tee -a "$OUT"; }
tsh() { "${SSH[@]}" "$@" 2>&1 | tee -a "$OUT"; return "${PIPESTATUS[0]}"; }
if [ -z "${QNX_HOST:-}" ]; then source "$SDP/qnxsdp-env.sh" >/dev/null; fi

log "== MINDWIRE item 4D kernel traces  $(date -Is)  ${DUR} s per mode  git $(git rev-parse --short HEAD)"
for d in $DAEMONS; do [ -x "build/$ARCH/$d" ] || { log "missing build/$ARCH/$d: run make qnx"; exit 1; }; done
"${SSH[@]}" true 2>/dev/null || { log "target not reachable"; exit 2; }
n="$("${SSH[@]}" 'pidin | grep -c tmp/mindwire' 2>/dev/null)"
[ "${n:-0}" = 0 ] || { log "MINDWIRE is running on the target ($n threads): stop it first"; exit 2; }
"${SSH[@]}" "rm -rf $LOG; mkdir -p $BIN $LOG" >>"$OUT" 2>&1
# shellcheck disable=SC2086
scp -O -P "$T_PORT" -o BatchMode=yes $(for d in $DAEMONS; do printf 'build/%s/%s ' "$ARCH" "$d"; done) "root@${T_HOST}:$BIN/" >>"$OUT" 2>&1 \
    || { log "deploy failed"; exit 1; }
{
    echo "\$ uname -a"; "${SSH[@]}" uname -a
    echo "\$ secpol -Q"; "${SSH[@]}" secpol -Q
    echo "\$ pidin info"; "${SSH[@]}" pidin info
    echo "\$ $BIN/gate0_tick 2 65 0x1   (ClockPeriod(CLOCK_REALTIME) and a 2 s 1 kHz pulse loop on CPU 0, nothing else running)"
    "${SSH[@]}" "$BIN/gate0_tick 2 65 0x1"
} > "$OUTD/target_info.txt" 2>&1
log "target info -> $OUTD/target_info.txt: $(grep -m1 -E '^QNX' "$OUTD/target_info.txt"); $(grep -m1 'clock period' "$OUTD/target_info.txt")"

for mode in A_idle B_cpu_hog; do
    kind=freeze; [ "$mode" = B_cpu_hog ] && kind=cpu_hog
    KEV=/dev/shmem/trace_${mode}.kev        # RAM: /tmp is /data/var/tmp (64 MB partition) on this image
    log "== $mode: on -p $TPRIO tracelogger -w -s $DUR, then supervisord (threads pinned inside the trace), then one '$kind' world"
    "${SSH[@]}" "for p in supervisord hogd telemetryd rescue_aid driver_detd arbiterd plantd tracelogger; do slay -f \$p >/dev/null 2>&1; done; sleep 1; rm -f $KEV; rm -rf $LOG; mkdir -p $LOG" >>"$OUT" 2>&1
    if [ "$WARM_MB" -gt 0 ]; then
        "${SSH[@]}" "dd if=/dev/zero of=/dev/shmem/mw_warm bs=1048576 count=$WARM_MB >/dev/null 2>&1; rm -f /dev/shmem/mw_warm" >>"$OUT" 2>&1
        log "wrote and freed $WARM_MB MB in /dev/shmem before the trace (guest RAM touched once)"
    fi
    "${SSH[@]}" "on -p $TPRIO tracelogger -w -n 0 -s $DUR -k 64 -b 2048 -f $KEV </dev/null >$LOG/tracelogger.log 2>&1 &" >>"$OUT" 2>&1
    sleep 1
    "${SSH[@]}" "$BIN/supervisord --scenario highway_truck --seed $SEED --bindir $BIN </dev/null >$LOG/supervisord.log 2>&1 &" >>"$OUT" 2>&1
    up=1
    for _ in $(seq 1 40); do
        if "${SSH[@]}" "test -e /dev/mindwire/ctl && grep -q 'telemetry + ctl on' $LOG/telemetryd.log && grep -q 'jailed' $LOG/rescue_aid.log" 2>/dev/null; then up=0; break; fi
        sleep 0.25
    done
    [ $up = 0 ] || { log "system did not come up"; tsh "cat $LOG/supervisord.log"; exit 1; }
    {
        echo "\$ pidin   ($mode, after startup, inside the trace; MINDWIRE threads, then their runmasks)"
        "${SSH[@]}" "pidin | grep -E 'pid tid|mindwire|tracelogger'"
        for d in plantd arbiterd driver_detd rescue_aid telemetryd supervisord; do
            echo "\$ pidin -p $d -F '%a %b %N %p %J %i'"
            "${SSH[@]}" "pidin -p $d -F '%a %b %N %p %J %i' | grep -vE 'Inherit'"
        done
    } > "$OUTD/pidin_${mode}.txt" 2>&1
    "$PY" scripts/live_fault_matrix.py --host "$T_HOST" --runs 1 --kinds "$kind" --drive-s 1 --out "$WORK/drive_${mode}" \
        > "$WORK/drive_${mode}.txt" 2>&1 &
    dpid=$!
    for _ in $(seq 1 $((DUR + 30))); do
        "${SSH[@]}" "pidin -p tracelogger >/dev/null 2>&1" 2>/dev/null || break
        sleep 1
    done
    log "$(grep -E '^RUN' "$WORK/drive_${mode}.txt" | cut -c1-200)"
    wait "$dpid" 2>/dev/null
    tsh "cat $LOG/tracelogger.log | tail -3; ls -l $KEV"
    for d in plantd arbiterd driver_detd; do tsh "grep -E 'loop:|gaps' $LOG/$d.log | tail -1"; done
    "${SSH[@]}" "slay -f supervisord >/dev/null 2>&1; sleep 2" >>"$OUT" 2>&1
    scp -O -P "$T_PORT" -o BatchMode=yes "root@${T_HOST}:$KEV" "$WORK/" >>"$OUT" 2>&1 || { log "copy of $KEV failed"; exit 1; }
    "${SSH[@]}" "rm -f $KEV" >>"$OUT" 2>&1
    traceprinter -f "$WORK/trace_${mode}.kev" > "$WORK/trace_${mode}.txt" 2>"$WORK/traceprinter_${mode}.err"
    log "traceprinter exit $? -> $WORK/trace_${mode}.txt ($(wc -l < "$WORK/trace_${mode}.txt") lines)"
    {
        echo "\$ traceprinter -f trace_${mode}.kev | (header: the lines before the first event, as printed)"
        awk '/^t:0x/ {exit} {print}' "$WORK/trace_${mode}.txt"
    } > "$OUTD/traceprinter_header_${mode}.txt"
done
# the raw .kev files are kept xz-compressed (lossless: xz -dk gives back the same bytes, checked against SHA256SUMS)
for mode in A_idle B_cpu_hog; do xz -9 -T0 -k -c "$WORK/trace_${mode}.kev" > "$OUTD/trace_${mode}.kev.xz"; done
(cd "$WORK" && sha256sum trace_A_idle.kev trace_B_cpu_hog.kev) > "$OUTD/SHA256SUMS"
(cd "$OUTD" && sha256sum trace_A_idle.kev.xz trace_B_cpu_hog.kev.xz) >> "$OUTD/SHA256SUMS"
log "$(cat "$OUTD/SHA256SUMS")"
"$PY" scripts/trace_analyze.py --pidin "$OUTD/pidin_A_idle.txt" "$WORK/trace_A_idle.txt" "$WORK/trace_B_cpu_hog.txt" \
    > "$OUTD/trace_analysis.txt" 2>&1
log "analysis exit $? -> $OUTD/trace_analysis.txt"
log "== saved: $OUT"
