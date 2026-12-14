#!/bin/sh
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 2: CBMC runner (inside the mw-verify-tools container; `make proofs` starts it).
#   proofs/run.sh selftest | constants | validators | step | nonint 1|2|3 | induct
#   proofs/run.sh trace K [notargets] [reach PHASE]
#   proofs/run.sh mutant ID HARNESS PROP     (HARNESS: step|induct|validators|nonint2|trace1)
#   proofs/run.sh mutants                    (the mutation table, item 2c)
#   proofs/run.sh all                        (everything except mutants and deep trace sweeps)
# Each CBMC run writes evidence/phase5/cbmc_<name>.txt (command, versions, core md5, CBMC output,
# wall time, max RSS) and appends one line to evidence/phase5/cbmc_summary.txt.
set -u
EV=${MW_EV:-evidence/phase5}
TO=${MW_TIMEOUT:-14400}
CORE=core/mw_core.c
LIB=proofs/mw_proof.c
INC="-Iinclude -Iproofs -DMWP_CBMC"
CHECKS="--bounds-check --pointer-check --signed-overflow-check --undefined-shift-check --conversion-check --div-by-zero-check"
UNW="--unwind 66 --unwinding-assertions"
mkdir -p "$EV"

summarize() { # file name
    res=$(grep -E '^VERIFICATION (SUCCESSFUL|FAILED)' "$1" | tail -1)
    nf=$(grep -E '^\*\* [0-9]+ of [0-9]+ failed' "$1" | tail -1)
    tm=$(grep '^# time:' "$1" | tail -1 | sed 's/^# time: //')
    np=$(grep -cE '^\[[^]]*\] .*: (SUCCESS|FAILURE)$' "$1")
    nfail=$(grep -cE '^\[[^]]*\] .*: FAILURE$' "$1")
    line="$2: ${res:-NO VERDICT (timeout or out of memory)} | properties $np, failed $nfail ${nf:+| $nf }| $tm"
    echo "$line"
    echo "$(date -u +%FT%TZ) $line" >> "$EV/cbmc_summary.txt"
}

cbmc_run() { # name, then cbmc arguments
    name=$1; shift
    out="$EV/cbmc_$name.txt"
    {
        echo "# MINDWIRE Phase 5 item 2: CBMC run '$name'"
        echo "# date: $(date -u +%FT%TZ); container mw-verify-tools; cbmc $(cbmc --version)"
        echo "# core/mw_core.c md5: $(md5sum $CORE | cut -d' ' -f1)"
        echo "# cmd: cbmc $*"
    } > "$out"
    /usr/bin/time -f '# time: %e s wall, %M KB max RSS, exit %x' timeout "$TO" cbmc "$@" >> "$out" 2>&1
    summarize "$out" "$name"
}

prop_id() { # description prefix, then cbmc files/defines: the CBMC property id(s) of that assertion
    pfx=$1; shift
    cbmc --show-properties "$@" 2>/dev/null |
        awk -v p="$pfx" '/^Property /{id=$2; sub(":$","",id)} $0 ~ "^  "p" " {print id}' | paste -sd, -
}

job=${1:-all}
case "$job" in
selftest)
    mkdir -p build/proofs
    gcc -std=c11 -O2 -Wall -Wextra -Werror -Wshadow $INC -UMWP_CBMC proofs/selftest.c $LIB $CORE -o build/proofs/selftest &&
        for s in 1 2 3 4; do ./build/proofs/selftest 3000000 $s || exit 1; done ;;
constants)
    python3 proofs/check_constants.py ;;
validators)
    cbmc_run validators proofs/harness_validators.c $LIB $CORE $INC $CHECKS $UNW ;;
step)
    cbmc_run step proofs/harness_step.c $LIB $CORE $INC $CHECKS $UNW --slice-formula ;;
nonint)
    cbmc_run "nonint$2" proofs/harness_nonint.c $LIB $CORE $INC -DMWP_NI_MODE="$2" $CHECKS $UNW --slice-formula ;;
induct)
    cbmc_run induct proofs/harness_induct.c $LIB $CORE $INC $CHECKS $UNW --slice-formula ;;
trace)
    k=$2; shift 2; extra=""; tag="trace_k$k"
    while [ $# -gt 0 ]; do
        case "$1" in
        notargets) extra="$extra -DMWP_TRACE_NO_TARGETS"; tag="${tag}_notgt" ;;
        reach) extra="$extra -DMWP_REACH_PHASE=$2"; tag="${tag}_reach$2"; shift ;;
        esac
        shift
    done
    u=$((k + 1)); [ $u -lt 66 ] && u=66
    cbmc_run "$tag" proofs/harness_trace.c $LIB $CORE $INC -DMWP_K="$k" $extra $CHECKS --unwind $u --unwinding-assertions --slice-formula ;;
mutant)
    id=$2; h=$3; p=$4
    python3 proofs/mutants/mutate.py "$id" >/dev/null || exit 1
    m=proofs/mutants/gen/mw_core_$id.c
    case "$h" in
    step)       set -- proofs/harness_step.c $LIB $m $INC -DMWP_NO_P2G ;;
    induct)     set -- proofs/harness_induct.c $LIB $m $INC -DMWP_INDUCT_HISTORY_ONLY ;;
    validators) set -- proofs/harness_validators.c $LIB $m $INC ;;
    nonint2)    set -- proofs/harness_nonint.c $LIB $m $INC -DMWP_NI_MODE=2 ;;
    trace1)     set -- proofs/harness_trace.c $LIB $m $INC -DMWP_K=1 ;;
    *) echo "unknown harness $h"; exit 2 ;;
    esac
    ids=$(prop_id "$p" "$@")
    [ -n "$ids" ] || { echo "no property with prefix '$p'"; exit 2; }
    cbmc_run "mutant_${id}_$h" "$@" $CHECKS $UNW --slice-formula --property "$ids" --trace --compact-trace ;;
mutants)
    # id harness property: each must FAIL (counterexample) except m2a, which is expected to SURVIVE
    while read -r id h p; do
        [ -n "$id" ] && "$0" mutant "$id" "$h" "$p"
    done <<'TABLE'
m1_rate_limit step P1b
m2a_decel_final_only step P5a
m2b_decel_two_layers step P5a
m3_lc_delay_4s step P6a
m3_lc_delay_4s induct H3
m4_warn_to_rmf_4s step P3a
m4_warn_to_rmf_4s induct H2
m5_validator_range validators P8b
m6_rescue_mixes_driver nonint2 P2-N2b
m7_handback_30ms step P4a
m7_handback_30ms induct H4
m8_warn_clock trace1 P3f
m8_warn_clock induct H2
TABLE
    ;;
all)
    "$0" constants && "$0" selftest && "$0" validators && "$0" step &&
        "$0" nonint 1 && "$0" nonint 2 && "$0" nonint 3 && "$0" induct ;;
*)
    sed -n '3,8p' "$0"; exit 2 ;;
esac
