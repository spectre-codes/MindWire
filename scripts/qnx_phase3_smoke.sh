#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Phase 3 + 4 live smoke for MINDWIRE on the QNX 8.0.0 QEMU target.
#
#   scripts/qnx_phase3_smoke.sh
#
#  1. host gates: make host-test, make qnx (skip with MW_SKIP_BUILD=1)
#  2. target answers key-based SSH (never a port probe: trap #8)
#  3. deploy the 7 daemons (x86_64) to /tmp/mindwire/bin, start supervisord
#  4. who runs where: pidin priorities/policies, uids, /dev/mindwire modes
#  5. breakout probes, both ways, all 7 must be denied with the expected errno:
#       a. rescue_aid --probe run directly (own grant, wrong creator PID)
#       b. chaos breakout_probe written to /dev/mindwire/ctl as root
#          (supervisord passes a real handle minted for its own PID)
#  6. over TCP 7001/7002 only (scripts/qnx_phase3_drive.py): acted freeze ->
#     two questions -> R79 shoulder rescue; rescue_kill fallback; cpu_hog_on
#  7. daemon logs (gap statistics, respawns, grants/revokes), stop, schema check
# Phase 4 checks (added in the Phase 5 live session):
#  3k. evidence key: /tmp/mindwire/evidence.pub (scp, saved as _evidence.pub) =
#      the key in arbiterd's log = devctl 0x45 (tools/mw-pubkey, make qnx-tools);
#      the evidence node refuses uid 1000
#  5.  probes 1 and 6: EACCES without the policy, EPERM with it (strict)
#  7k. key unchanged after the runs; arbiterd logs "secret key wiped" at shutdown
#  8.  proc lines alone through the schema; build/host/mw-verify on the capture
#      (PASS, t_ns = tick ms); a wrong t_ns convention and three copies with one
#      hex digit flipped (hash, sig, prev_hash) must FAIL with their diagnostic;
#      the QNX mw-verify on the target; scripts/check_capture.py (event <->
#      evidence one to one; records from genesis = arbiterd's signed count)
#  6e/8e (fix pass, item E): arbiterd's chain head in slog2 (slog2info -b mw_evidence):
#      written while it runs; after shutdown every logged head is in the capture, the
#      capture ends at the shutdown head, the fingerprint is the published key's, and a
#      copy cut 3 records short FAILS scripts/check_evhead.py on the 1 s heads alone
# MW_SECPOL=1 (Step 7): before 3, push build/secpol/mindwire_policy.bin with
# secpolpush (mutable; RAM only: restarting QEMU removes it), check that a NEW
# SSH login still works, start supervisord as supervisord_t (on -T), watch
# denials with secpolmonitor -ap, and check the channel MAC with on -T: same
# uid, a type the policy does not allow is refused. Then 4-7 as above.
# Everything goes to evidence/phase3_<time>[_secpol].txt (+ _telemetry.ndjson).
# Exit status: number of failed checks. Timings are QEMU numbers.
#
# Environment (optional): MW_SDP, MW_TARGET_USER (root), MW_TARGET_HOST
# (127.0.0.1), MW_TARGET_PORT (2222), MW_SKIP_BUILD=1, MW_RUNS ("freeze
# rescue_kill cpu_hog"), MW_PYTHON (python3 with jsonschema, for step 7),
# MW_SEED (445397932: plant seed; the same world as "mw_hostsim --seed 445397931",
# since lib/mw_sim seeds the plant with seed + 1; the host reference rescues it:
# Q1 13.1 s, RMF 18.1 s, stopped 43.1 s), MW_DRIVE_S (4: wheel motion before the freeze).
set -uo pipefail

cd "$(dirname "$0")/.."
SDP="${MW_SDP:-$HOME/qnx-hackathon/qnx800}"
T_USER="${MW_TARGET_USER:-root}"
T_HOST="${MW_TARGET_HOST:-127.0.0.1}"
T_PORT="${MW_TARGET_PORT:-2222}"
RUNS="${MW_RUNS:-freeze rescue_kill cpu_hog}"
PY="${MW_PYTHON:-python3}"
SEED="${MW_SEED:-445397932}"
DRIVE_S="${MW_DRIVE_S:-4}"
SECPOL="${MW_SECPOL:-0}"
ARCH=x86_64
BIN=/tmp/mindwire/bin
LOG=/tmp/mindwire/log
DAEMONS="plantd arbiterd driver_detd rescue_aid supervisord telemetryd hogd"

mkdir -p evidence
STAMP="$(date +%Y%m%d_%H%M%S)"
[ "$SECPOL" = 1 ] && STAMP="${STAMP}_secpol"
OUT="evidence/phase3_${STAMP}.txt"
FAILS=0
log() { printf '%s\n' "$*" | tee -a "$OUT"; }
check() {   # check NAME OK(0/1) DETAIL
    if [ "$2" = 0 ]; then log "CHECK $(printf '%-40s' "$1") PASS $3"; else log "CHECK $(printf '%-40s' "$1") FAIL $3"; FAILS=$((FAILS + 1)); fi
}
SSH=(ssh -n -p "$T_PORT" -o BatchMode=yes -o ConnectTimeout=5 "${T_USER}@${T_HOST}")
tsh() { "${SSH[@]}" "$@" 2>&1 | tee -a "$OUT"; return "${PIPESTATUS[0]}"; }

log "== MINDWIRE Phase 3 smoke  $(date -Is)"
if [ -z "${QNX_HOST:-}" ]; then
    # shellcheck disable=SC1091
    source "$SDP/qnxsdp-env.sh" >/dev/null
fi

if [ "${MW_SKIP_BUILD:-0}" != 1 ]; then
    log "== 1. host gates"
    make -s host-test >>"$OUT" 2>&1; check "make host-test" $? ""
    make -s qnx >>"$OUT" 2>&1; check "make qnx (x86_64 + aarch64le)" $? ""
    make -s qnx-tools >>"$OUT" 2>&1; check "make qnx-tools (mw-pubkey)" $? ""
fi
for d in $DAEMONS mw-verify mw-pubkey; do
    [ -x "build/$ARCH/$d" ] || { log "missing build/$ARCH/$d: run make qnx qnx-tools"; exit 1; }
done
VERIFY=build/host/mw-verify
[ -x "$VERIFY" ] || { log "missing $VERIFY: run make verify"; exit 1; }
POLICY=build/secpol/mindwire_policy.bin
PUSH="$SDP/target/qnx/$ARCH/bin/secpolpush"
if [ "$SECPOL" = 1 ]; then
    [ -f "$POLICY" ] || { log "missing $POLICY: run make qnx"; exit 1; }
    [ -x "$PUSH" ] || { log "missing $PUSH (not in the target image; copied from the SDP)"; exit 1; }
fi

log "== 2. target reachable over key-based SSH on ${T_HOST}:${T_PORT}?"
if ! "${SSH[@]}" true 2>/dev/null; then
    log "not reachable: boot QEMU (hostfwd 2222->22, 7001->7001, 7002->7002) and rerun"
    log "== saved: $OUT"
    exit 2
fi
tsh uname -a
tsh "pidin info | head -12"

log "== 3. deploy and start"
"${SSH[@]}" "for p in supervisord hogd telemetryd rescue_aid driver_detd arbiterd plantd; do slay -f \$p >/dev/null 2>&1; done; sleep 1; rm -rf $LOG; rm -f /tmp/mindwire/evidence.pub; mkdir -p $BIN $LOG" 2>&1 | tee -a "$OUT"
# shellcheck disable=SC2086
scp -O -P "$T_PORT" -o BatchMode=yes $(for d in $DAEMONS mw-verify mw-pubkey; do printf 'build/%s/%s ' "$ARCH" "$d"; done) \
    "${T_USER}@${T_HOST}:$BIN/" >>"$OUT" 2>&1
check "deploy (scp)" $? "$BIN"
START="$BIN/supervisord"
if [ "$SECPOL" = 1 ]; then
    log "== 3s. secpol: push the MINDWIRE policy (mutable; restart QEMU to remove it)"
    scp -O -P "$T_PORT" -o BatchMode=yes "$PUSH" "${T_USER}@${T_HOST}:$BIN/" >>"$OUT" 2>&1 &&
    "${SSH[@]}" "mkdir -p /tmp/mindwire/secpol" >>"$OUT" 2>&1 &&
    scp -O -P "$T_PORT" -o BatchMode=yes "$POLICY" "${T_USER}@${T_HOST}:/tmp/mindwire/secpol/" >>"$OUT" 2>&1
    check "deploy policy + secpolpush (scp)" $? "/tmp/mindwire/secpol/mindwire_policy.bin"
    tsh "echo policy id before: \$(secpol -Q 2>&1)"
    tsh "ln -sPf /tmp/mindwire/secpol/mindwire_policy.bin /proc/boot/secpol.bin && ls -l /proc/boot/secpol.bin && $BIN/secpolpush && echo policy id now: \$(secpol -Q)"
    check "secpolpush" $? ""
    "${SSH[@]}" true 2>/dev/null
    rc=$?
    check "a NEW SSH login works under the policy" $rc ""
    [ $rc = 0 ] || { log "lock-out: restart QEMU (the policy lives in RAM only)"; log "== saved: $OUT"; exit 3; }
    tsh "secpol -f capability -t rescue_t 2>&1 | head -30"
    "${SSH[@]}" "secpolmonitor -ap -o $LOG/secpolmon.log </dev/null >/dev/null 2>&1 &" >>"$OUT" 2>&1
    START="on -T supervisord_t $BIN/supervisord"
fi
"${SSH[@]}" "$START --scenario highway_truck --seed $SEED --bindir $BIN </dev/null >$LOG/supervisord.log 2>&1 &" >>"$OUT" 2>&1
up=1
for _ in $(seq 1 40); do
    if "${SSH[@]}" "test -e /dev/mindwire/ctl && test -e /dev/mindwire/steer && test -e /dev/mindwire/evidence && grep -q 'telemetry + ctl on' $LOG/telemetryd.log && grep -q 'jailed' $LOG/rescue_aid.log" 2>/dev/null; then
        up=0; break
    fi
    sleep 0.5
done
check "system up (paths, telemetryd, jailed rescue_aid)" $up ""
tsh "cat $LOG/supervisord.log"

log "== 3k. evidence key (Phase 4): the .pub file, arbiterd's log, devctl 0x45"
PUB="evidence/phase3_${STAMP}_evidence.pub"
scp -O -P "$T_PORT" -o BatchMode=yes "${T_USER}@${T_HOST}:/tmp/mindwire/evidence.pub" "$PUB" >>"$OUT" 2>&1
rc=$?
PK="$(tr -d '\n' <"$PUB" 2>/dev/null)"
check "evidence.pub fetched: 64 hex digits" "$([ $rc = 0 ] && [[ $PK =~ ^[0-9a-f]{64}$ ]] && echo 0 || echo 1)" "${PK:-none}"
LOGPK="$("${SSH[@]}" "grep -o 'Ed25519 public key [0-9a-f]*' $LOG/arbiterd.log | tail -1" 2>/dev/null | awk '{print $4}')"
check "evidence.pub = the key in arbiterd's log" "$([ -n "$PK" ] && [ "$PK" = "$LOGPK" ] && echo 0 || echo 1)" "log ${LOGPK:-none}"
DEVPK="$("${SSH[@]}" "$BIN/mw-pubkey" 2>&1)"
rc=$?
log "mw-pubkey (root): $DEVPK"
check "devctl 0x45 key = evidence.pub, Ed25519" "$([ $rc = 0 ] && [ "${DEVPK%% *}" = "$PK" ] && echo 0 || echo 1)" "exit $rc"
DEVU="$("${SSH[@]}" "on -u 1000:1000 $BIN/mw-pubkey" 2>&1)"
rc=$?
log "mw-pubkey (uid 1000): $DEVU"
check "evidence node refuses uid 1000" "$([ $rc != 0 ] && echo 0 || echo 1)" "exit $rc"

log "== 4. who runs where"
tsh "ls -l /dev/mindwire"
# threads with priority+policy (f = FIFO, s = sporadic) and state
tsh "pidin | grep tmp/mindwire; pidin | grep io-sock | head -2"
tsh "pidin user | grep -E 'plantd|arbiterd|driver_detd|rescue_aid|supervisord|telemetryd'"
want_uid() {   # want_uid NAME UID: the daemon's own getuid() after the drop, from its start line
    local line
    line="$("${SSH[@]}" "grep -E 'uid $2([^0-9]|\$)' $LOG/$1.log | head -1" 2>/dev/null)"
    check "$1 runs as uid $2" "$([ -n "$line" ] && echo 0 || echo 1)" "${line:-no start line with uid $2}"
}
want_uid plantd 1003; want_uid arbiterd 1002; want_uid driver_detd 1001
want_uid rescue_aid 1000; want_uid telemetryd 1004
if [ "$SECPOL" = 1 ]; then
    log "== 4s. secpol: types and the channel MAC"
    for d in supervisord rescue_aid; do
        line="$("${SSH[@]}" "grep -m1 -E 'type (supervisord|rescue)_t' $LOG/$d.log" 2>/dev/null)"
        check "$d runs in its secpol type" "$([ -n "$line" ] && echo 0 || echo 1)" "${line:-no type in its start line}"
    done
    tsh "grep -h 'from the secpol policy' $LOG/plantd.log $LOG/arbiterd.log $LOG/supervisord.log"
    n="$("${SSH[@]}" "cat $LOG/plantd.log $LOG/arbiterd.log $LOG/supervisord.log | grep -c 'from the secpol policy'" 2>/dev/null)"
    check "secpol_resmgr_attach applied the mount_point rules" "$([ "${n:-0}" = 5 ] && echo 0 || echo 1)" "${n:-0}/5 paths"
    tsh "grep -h 'secpol type' $LOG/supervisord.log"
    # /dev/mindwire/steer is mode 0666: the uid check lets anyone in; only the type differs
    tsh "on -T driver_t -u 1000:1000 ls -l /dev/mindwire/steer"
    check "MAC: driver_t (uid 1000) may reach /dev/mindwire/steer" $? ""
    tsh "on -T hogd_t -u 1000:1000 ls -l /dev/mindwire/steer"
    rc=$?
    check "MAC: hogd_t (same uid 1000) is refused /dev/mindwire/steer" "$([ $rc != 0 ] && echo 0 || echo 1)" "exit $rc"
fi

probe_errno() {   # probe_errno LABEL N TEXT: probes 1 and 6 get EACCES without the policy, EPERM with it
    local want=EACCES got
    [ "$SECPOL" = 1 ] && want=EPERM
    got="$(printf '%s\n' "$3" | sed -n "s/^PROBE $2 .*errno=\([A-Z]*\)(.*/\1/p" | head -1)"
    check "$1: probe $2 errno = $want" "$([ "$got" = "$want" ] && echo 0 || echo 1)" "got ${got:-no PROBE $2 line}"
}

log "== 5a. breakout probes: rescue_aid --probe (direct, own grant under a wrong creator)"
PROBE_AS=""
[ "$SECPOL" = 1 ] && PROBE_AS="on -T rescue_t "       # under the policy: in its own type, as supervisord starts it
tsh "${PROBE_AS}$BIN/rescue_aid --probe"
rc=$?
check "probes (direct): 7/7 denied as expected" "$([ $rc = 0 ] && echo 0 || echo 1)" "exit $rc"
P5A="$(sed -n '/^== 5a\./,$p' "$OUT")"
probe_errno "probes (direct)" 1 "$P5A"
probe_errno "probes (direct)" 6 "$P5A"

log "== 5b. breakout probes: chaos breakout_probe via /dev/mindwire/ctl (handle minted for supervisord)"
"${SSH[@]}" "echo '{\"t\":\"ctl\",\"v\":1,\"cmd\":\"chaos\",\"arg\":\"breakout_probe\"}' > /dev/mindwire/ctl" >>"$OUT" 2>&1
check "root may write /dev/mindwire/ctl" $? ""
sleep 3
tsh "cat $LOG/probe.log"
npass="$("${SSH[@]}" "grep -c '^PROBE .*-> PASS' $LOG/probe.log" 2>/dev/null)"
check "probes (supervisord handle): 7/7 denied as expected" "$([ "${npass:-0}" = 7 ] && echo 0 || echo 1)" "${npass:-0}/7 PASS"
P5B="$("${SSH[@]}" "cat $LOG/probe.log" 2>/dev/null)"
probe_errno "probes (supervisord handle)" 1 "$P5B"
probe_errno "probes (supervisord handle)" 6 "$P5B"
tsh "grep -E 'breakout probe|probe' $LOG/supervisord.log | tail -3"

log "== 6. live runs over TCP: $RUNS"
# shellcheck disable=SC2086
"$PY" scripts/qnx_phase3_drive.py --host "$T_HOST" --drive-s "$DRIVE_S" --out "evidence/phase3_${STAMP}" $RUNS 2>&1 | tee -a "$OUT"
check "live runs ($RUNS)" "${PIPESTATUS[0]}" "see CHECK lines above"
# fix pass, item E: arbiterd's chain head in slog2, live (arbiterd still running)
EVH_LIVE="$("${SSH[@]}" "slog2info -b mw_evidence 2>/dev/null | grep evhead | tail -2" 2>/dev/null)"
printf '%s\n' "$EVH_LIVE" | sed 's/^/INFO  slog2 (live, arbiterd running): /' | tee -a "$OUT"
check "slog2 chain head is being written (slog2info -b mw_evidence)" \
    "$(printf '%s' "$EVH_LIVE" | grep -q 'evhead tick' && echo 0 || echo 1)" ""

log "== 7. daemon logs"
sleep 2
for d in supervisord plantd arbiterd driver_detd rescue_aid telemetryd hogd; do
    log "-- $d"
    tsh "tail -40 $LOG/$d.log 2>/dev/null"
done
tsh "grep -c 'rescue_aid connected' $LOG/arbiterd.log"
n="$("${SSH[@]}" "grep -c 'respawned rescue_aid' $LOG/supervisord.log" 2>/dev/null)"
case " $RUNS " in *" rescue_kill "*)
    check "supervisord respawned rescue_aid" "$([ "${n:-0}" -ge 1 ] && echo 0 || echo 1)" "${n:-0} respawns"
    # io_close_ocb -> shm_revoke(); ESRCH = the process (and its mapping) was already gone
    tsh "grep -E 'revoked pid|shm_revoke\\(pid' $LOG/plantd.log | tail -5"
    r="$("${SSH[@]}" "grep -cE 'revoked pid|shm_revoke\\(pid' $LOG/plantd.log" 2>/dev/null)"
    check "plantd revoke on io_close_ocb" "$([ "${r:-0}" -ge 1 ] && echo 0 || echo 1)" "${r:-0} revoke calls logged";;
esac
log "== 7k. evidence key after the runs (Phase 4)"
PK2="$("${SSH[@]}" "cat /tmp/mindwire/evidence.pub" 2>/dev/null | tr -d '\n')"
check "evidence.pub unchanged after the runs" "$([ -n "$PK" ] && [ "$PK2" = "$PK" ] && echo 0 || echo 1)" "${PK2:-none}"
DEV2="$("${SSH[@]}" "$BIN/mw-pubkey" 2>&1)"
rc=$?
log "mw-pubkey (root): $DEV2"
SIGNED_LIVE="$(printf '%s' "$DEV2" | sed -n 's/.*records=\([0-9]*\).*/\1/p')"
check "devctl 0x45 after the runs: same key" "$([ $rc = 0 ] && [ "${DEV2%% *}" = "$PK" ] && echo 0 || echo 1)" \
    "records signed so far ${SIGNED_LIVE:-?}"
left="$("${SSH[@]}" "slay -f supervisord >/dev/null 2>&1; sleep 2; pidin | grep -cE 'plantd|arbiterd|driver_detd|rescue_aid|telemetryd|hogd'" 2>/dev/null)"
log "$left MINDWIRE processes left after slay supervisord"
check "supervisord shutdown stops every daemon" "$([ "$left" = 0 ] && echo 0 || echo 1)" "${left:-?} left"
WIPE="$("${SSH[@]}" "grep 'secret key wiped' $LOG/arbiterd.log | tail -1" 2>/dev/null)"
log "${WIPE:-arbiterd logged no key wipe}"
SIGNED="$(printf '%s' "$WIPE" | sed -n 's/.*stopping: \([0-9]*\) evidence records signed.*/\1/p')"
check "arbiterd: secret key wiped at shutdown" "$([ -n "$SIGNED" ] && echo 0 || echo 1)" "${SIGNED:-?} records signed"
if [ "$SECPOL" = 1 ]; then
    log "-- secpolmonitor -ap (refused checks while MINDWIRE ran)"
    tsh "slay -f secpolmonitor >/dev/null 2>&1; sleep 1; wc -l $LOG/secpolmon.log; head -80 $LOG/secpolmon.log"
    tsh "echo policy still in force: \$(secpol -Q)  -- restart QEMU to remove it"
fi

if "$PY" -c 'import jsonschema' 2>/dev/null; then
    "$PY" scripts/check_telemetry.py "evidence/phase3_${STAMP}_telemetry.ndjson" 2>&1 | tee -a "$OUT"
    check "telemetry matches docs/telemetry_v1.schema.json" "${PIPESTATUS[0]}" ""
else
    log "INFO  schema check skipped: $PY has no jsonschema (see scripts/check_telemetry.py)"
fi

log "== 8. Phase 4: proc lines, signed evidence (mw-verify), tamper test"
CAP="evidence/phase3_${STAMP}_telemetry.ndjson"
TMPD="$(mktemp -d)"
trap 'rm -rf "$TMPD"' EXIT
grep '"t":"proc"' "$CAP" >"$TMPD/proc.ndjson"
nproc="$(wc -l <"$TMPD/proc.ndjson")"
if "$PY" -c 'import jsonschema' 2>/dev/null; then
    "$PY" scripts/check_telemetry.py "$TMPD/proc.ndjson" 2>&1 | tee -a "$OUT"
    rc=${PIPESTATUS[0]}
    check "proc lines alone pass the schema" "$([ $rc = 0 ] && [ "$nproc" -ge 1 ] && echo 0 || echo 1)" "$nproc proc lines"
fi
log "\$ $VERIFY --pubkey $PUB $CAP"
vout="$("$VERIFY" --pubkey "$PUB" "$CAP" 2>&1)"
rc=$?
log "$vout"
check "mw-verify (host) on the capture" "$rc" "exit $rc"
check "t_ns convention = tick ms (arbiterd)" "$(printf '%s' "$vout" | grep -q 't_ns = tick ms (arbiterd)' && echo 0 || echo 1)" ""
vout="$("$VERIFY" --pubkey "$PUB" --t-ns tick1 "$CAP" 2>&1)"
rc=$?
log "$(printf '%s\n' "$vout" | head -3)"
check "a forced t_ns = (tick+1) ms is rejected" "$([ $rc = 1 ] && echo 0 || echo 1)" "exit $rc"
for fld in hash sig prev_hash; do
    tline="$("$PY" scripts/evidence_tamper.py "$CAP" "$TMPD/t_$fld.ndjson" --field "$fld" 2>&1)"
    log "$tline"
    ln="$(printf '%s' "$tline" | sed -n 's/^tampered line \([0-9]*\) .*/\1/p')"
    vout="$("$VERIFY" --pubkey "$PUB" "$TMPD/t_$fld.ndjson" 2>&1)"
    rc=$?
    log "$vout"
    check "one $fld hex digit flipped: mw-verify FAILS there" \
        "$([ $rc = 1 ] && [ -n "$ln" ] && printf '%s' "$vout" | grep -q "FAIL line $ln:" && echo 0 || echo 1)" \
        "exit $rc, line ${ln:-?}"
done
scp -O -P "$T_PORT" -o BatchMode=yes "$CAP" "${T_USER}@${T_HOST}:/tmp/mindwire/capture.ndjson" >>"$OUT" 2>&1 &&
scp -O -P "$T_PORT" -o BatchMode=yes "$TMPD/t_sig.ndjson" "${T_USER}@${T_HOST}:/tmp/mindwire/capture_t_sig.ndjson" >>"$OUT" 2>&1
tsh "$BIN/mw-verify --pubkey /tmp/mindwire/evidence.pub /tmp/mindwire/capture.ndjson"
rc=$?
check "mw-verify (QNX x86_64) on the target: capture" "$rc" "exit $rc"
tsh "$BIN/mw-verify --pubkey /tmp/mindwire/evidence.pub /tmp/mindwire/capture_t_sig.ndjson"
rc=$?
check "mw-verify (QNX x86_64) on the target: sig tamper" "$([ $rc = 1 ] && echo 0 || echo 1)" "exit $rc"
"${SSH[@]}" "rm -f /tmp/mindwire/capture.ndjson /tmp/mindwire/capture_t_sig.ndjson" >/dev/null 2>&1
"$PY" scripts/check_capture.py "$CAP" ${SIGNED:+--signed "$SIGNED"} 2>&1 | tee -a "$OUT"
check "capture cross-checks (scripts/check_capture.py)" "${PIPESTATUS[0]}" ""

# 8e (fix pass, item E): every chain head arbiterd logged to slog2 (1 s + shutdown) is in the capture,
# the capture ends at the shutdown head, and the fingerprint is the published key's
EVH="$("${SSH[@]}" "slog2info -b mw_evidence 2>/dev/null | grep evhead" 2>/dev/null)"
printf '%s\n' "$EVH" | tail -3 | sed 's/^/INFO  slog2 (after shutdown): /' | tee -a "$OUT"
printf '%s\n' "$EVH" | "$PY" scripts/check_evhead.py "$CAP" ${PK:+--pubkey "$PK"} ${SIGNED:+--signed "$SIGNED"} 2>&1 | tee -a "$OUT"
check "slog2 chain heads are all in the capture; it ends at the shutdown head" "${PIPESTATUS[1]}" ""
CUT="evidence/phase3_${STAMP}_cut3.ndjson"
"$PY" - "$CAP" "$CUT" <<'PYCUT'
import sys
lines = open(sys.argv[1], encoding="utf-8").read().splitlines(True)
ev = [i for i, l in enumerate(lines) if '"t":"evidence"' in l]
drop = set(ev[-3:])
open(sys.argv[2], "w", encoding="utf-8").writelines(l for i, l in enumerate(lines) if i not in drop)
PYCUT
printf '%s\n' "$EVH" | "$PY" scripts/check_evhead.py "$CUT" --no-shutdown 2>&1 | tee -a "$OUT"
rc=${PIPESTATUS[1]}
check "a capture cut 3 records short FAILS the slog2 head check (tick heads only)" "$([ "$rc" = 1 ] && echo 0 || echo 1)" "exit $rc"
rm -f "$CUT"

log "== result: $FAILS failed checks"
log "== saved: $OUT"
exit "$FAILS"
