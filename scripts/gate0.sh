#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Gate 0 for MINDWIRE: toolchain, contracts, and the 1 kHz timing baseline.
#
#   scripts/gate0.sh
#
# Steps 1-2 run on the host. Steps 3-7 run only if the QEMU target answers
# key-based SSH. Never port-probe the target: QNX 8.0's OpenSSH penalises
# unauthenticated probes (trap #8), so readiness is checked with "ssh true".
#
# Environment (optional):
#   MW_SDP          QNX SDP root            (default: ~/qnx-hackathon/qnx800)
#   MW_TARGET_USER  SSH user on the target  (default: root)
#   MW_TARGET_HOST  SSH host                (default: 127.0.0.1)
#   MW_TARGET_PORT  SSH port (QEMU hostfwd) (default: 2222)
set -euo pipefail

cd "$(dirname "$0")/.."
SDP="${MW_SDP:-$HOME/qnx-hackathon/qnx800}"
T_USER="${MW_TARGET_USER:-root}"
T_HOST="${MW_TARGET_HOST:-127.0.0.1}"
T_PORT="${MW_TARGET_PORT:-2222}"

mkdir -p evidence
OUT="evidence/gate0_$(date +%Y%m%d_%H%M%S).txt"
log() { printf '%s\n' "$*" | tee -a "$OUT"; }

log "== MINDWIRE Gate 0  $(date -Is)"
if [ -z "${QNX_HOST:-}" ]; then
    # shellcheck disable=SC1091
    source "$SDP/qnxsdp-env.sh" >/dev/null
fi
log "QNX_HOST=${QNX_HOST}"
log "QNX_TARGET=${QNX_TARGET}"

log "== 1. host contract check (gcc -Werror -Wpadded)"
make -s host-test 2>&1 | tee -a "$OUT"

log "== 2. QNX builds (qcc x86_64 + aarch64le, -Werror -Wpadded)"
make -s qnx 2>&1 | tee -a "$OUT"
file build/x86_64/gate0_tick build/aarch64le/gate0_tick 2>&1 | tee -a "$OUT"

log "== 3. target reachable over key-based SSH on ${T_HOST}:${T_PORT}?"
SSH=(ssh -p "$T_PORT" -o BatchMode=yes -o ConnectTimeout=5 "${T_USER}@${T_HOST}")
if ! "${SSH[@]}" true 2>/dev/null; then
    log "not reachable: boot QEMU (with hostfwd 2222->22) and rerun; steps 4-7 skipped"
    log "== saved: $OUT"
    exit 0
fi
scp -O -P "$T_PORT" -o BatchMode=yes build/x86_64/gate0_tick build/x86_64/test_contracts \
    "${T_USER}@${T_HOST}:/tmp/" 2>&1 | tee -a "$OUT"

log "== 4. uname -a"
"${SSH[@]}" uname -a 2>&1 | tee -a "$OUT"

log "== 5. contract check on the target"
"${SSH[@]}" /tmp/test_contracts 2>&1 | tee -a "$OUT"

log "== 6. io-sock priority (expected 21; MW_PRIO_IOSOCK_EXPECTED in include/mw_qnx.h)"
"${SSH[@]}" "pidin | grep -i io-sock | head -8" 2>&1 | tee -a "$OUT" || true

log "== 7. 1 kHz baseline, idle, 10 s, SCHED_FIFO 65 on CPU 0"
"${SSH[@]}" /tmp/gate0_tick 10 65 0x1 2>&1 | tee -a "$OUT"

log "== saved: $OUT"
