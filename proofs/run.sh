#!/bin/sh
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 2: CBMC runner (inside the mw-verify-tools container; `make proofs` starts it).
#   proofs/run.sh selftest | constants | validators | step | nonint 1|2|3 | induct
#   proofs/run.sh trace K [notargets] [reach PHASE]
#   proofs/run.sh mutant ID HARNESS PROP     (HARNESS: step|induct|validators|nonint2|trace1)
#   proofs/run.sh mutants                    (the mutation table, item 2c)
#   proofs/run.sh all                        (everything except mutants and deep trace sweeps)
#   proofs/run.sh reverify                   (fix pass: the groups that passed, induct, trace 1-4, mutants)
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

prop_id() { # description prefix, then cbmc files/defines: "--property ID" for that assertion
    pfx=$1; shift
    prop_sel desc "^$pfx " "$@"
}

prop_sel() { # desc|file REGEX, then cbmc files/defines: "--property ID ..." for every property whose
             # description (desc) or source file (file) matches REGEX
    m=$1; pat=$2; shift 2
    cbmc --show-properties "$@" 2>/dev/null |
        awk -v m="$m" -v p="$pat" '
            /^Property /{id=$2; sub(":$","",id); n=0; next}
            id != "" { n++
                if (n == 1) { f = $2 }
                if (n == 2) { d = $0; sub(/^  /, "", d)
                    if ((m == "desc" && d ~ p) || (m == "file" && f ~ p)) printf "--property %s ", id
                    id = "" } }'
}

cbmc_group() { # name desc|file REGEX, then cbmc files/defines (checks, unwinding, slicing added here)
    gname=$1; gm=$2; gp=$3; shift 3
    sel=$(prop_sel "$gm" "$gp" "$@" $CHECKS $UNW)
    [ -n "$sel" ] || { echo "$gname: no property matches $gm '$gp'"; return 2; }
    cbmc_run "$gname" "$@" $CHECKS $UNW --slice-formula $sel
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
    cbmc_run validators proofs/harness_validators.c $CORE $INC $CHECKS $UNW ;;
step)
    # The STEP harness, one CBMC run per property group (a single 61-assertion run gave no verdict
    # in 25 min; see PROOFS.md). Each group: same harness, same flags, its own cone of influence.
    S="proofs/harness_step.c $LIB $CORE $INC"
    shift
    for g in ${*:-ub P1 P2 P2g P3 P4 P5 P6P7 O S spec}; do
        case "$g" in
        ub)   cbmc_group step_ub file 'core/mw_core\.c' $S ;;
        spec) cbmc_group step_spec_ub file 'proofs/' $S ;;
        P2)   cbmc_group step_P2 desc '^P2[a-f] ' $S ;;
        P2g)  cbmc_group step_P2g desc '^P2g ' $S ;;
        P5ad) cbmc_group step_P5ad desc '^P5[a-d] ' $S ;;
        P5fh) cbmc_group step_P5fh desc '^P5[f-h] ' $S ;;
        P5e)  cbmc_group step_P5e desc '^P5e ' $S ;;
        P6P7) cbmc_group step_P6P7 desc '^P[67][a-c]? ' $S ;;
        O)    cbmc_group step_O desc '^O[0-9]+ ' $S ;;
        S)    cbmc_group step_S desc '^S-' $S ;;
        *)    cbmc_group "step_$g" desc "^$g[a-z]? " $S ;;
        esac
    done ;;
nonint)
    cbmc_group "nonint$2" desc '^P2-N' proofs/harness_nonint.c $LIB $CORE $INC -DMWP_NI_MODE="$2" ;;
induct)
    # History only: the per-tick properties and core UB under J are implied by the STEP groups (J => S).
    I="proofs/harness_induct.c $LIB $CORE $INC -DMWP_INDUCT_HISTORY_ONLY"
    cbmc_group induct_H desc '^H[0-9]' $I
    cbmc_group induct_J desc '^J-' $I ;;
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
    # History properties, J and the reach witness on every one of the K steps. (Per-tick properties
    # and UB are covered for ALL reachable states by the STEP groups; set MW_TRACE_ALL=1 to add them.)
    T="proofs/harness_trace.c $LIB $CORE $INC -DMWP_K=$k $extra"
    sel=$(prop_sel desc "${MW_TRACE_PROPS:-^(H[0-9]|J-|REACH)}" $T $CHECKS)
    [ -n "${MW_TRACE_ALL:-}" ] && sel=""
    cbmc_run "$tag" $T $CHECKS --unwind $u --unwinding-assertions --slice-formula $sel ;;
mutant)
    id=$2; h=$3; p=$4
    python3 proofs/mutants/mutate.py "$id" >/dev/null || exit 1
    m=proofs/mutants/gen/mw_core_$id.c
    case "$h" in
    step)       set -- proofs/harness_step.c $LIB $m $INC -DMWP_NO_P2G ;;
    induct)     set -- proofs/harness_induct.c $LIB $m $INC -DMWP_INDUCT_HISTORY_ONLY ;;
    validators) set -- proofs/harness_validators.c $m $INC ;;
    nonint2)    set -- proofs/harness_nonint.c $LIB $m $INC -DMWP_NI_MODE=2 ;;
    trace1)     set -- proofs/harness_trace.c $LIB $m $INC -DMWP_K=1 ;;
    *) echo "unknown harness $h"; exit 2 ;;
    esac
    ids=$(prop_id "$p" "$@" $CHECKS $UNW)
    [ -n "$ids" ] || { echo "no property with prefix '$p'"; exit 2; }
    cbmc_run "mutant_${id}_$h" "$@" $CHECKS $UNW --slice-formula $ids --trace --compact-trace ;;
trace-sweep)
    # trace-sweep BUDGET_S [notargets]: K = 1, 2, 3, ... each capped at BUDGET_S; stops at the first run
    # without VERIFICATION SUCCESSFUL (timeout or failure). Prints the deepest K that passed.
    budget=$2; shift 2
    last=0
    for k in 1 2 3 4 5 6 8 10 12 16 20 24 32 40 48 64 80 100; do
        line=$(MW_TIMEOUT=$budget "$0" trace "$k" "$@" | tail -1)
        echo "$line"
        case "$line" in *"VERIFICATION SUCCESSFUL"*) last=$k ;; *) break ;; esac
    done
    echo "trace-sweep $*: deepest K with VERIFICATION SUCCESSFUL = $last" | tee -a "$EV/cbmc_summary.txt" ;;
mutants)
    # id harness property: each must FAIL (a counterexample) against a property that PASSES on the real core
    while read -r id h p; do
        [ -n "$id" ] && "$0" mutant "$id" "$h" "$p"
    done <<'TABLE'
m1_rate_limit step P1b
m3_lc_delay_4s step P6a
m4_warn_to_rmf_4s step P3a
m7_handback_30ms step P4a
m5_validator_range validators P8b
m3_lc_delay_4s induct H3
m4_warn_to_rmf_4s induct H2
m8_warn_clock induct H2
TABLE
    ;;
all)
    "$0" constants && "$0" selftest && "$0" validators && "$0" step &&
        "$0" nonint 1 && "$0" nonint 2 && "$0" nonint 3 && "$0" induct ;;
reverify)
    # Fix pass (F1/F2): every run that had a verdict of SUCCESS before the fix, one CBMC job at a time,
    # then TRACE K = 1..4 and the 8-run mutation table. step_ub is NOT here: it runs alone afterwards.
    # Use MW_EV=evidence/phase5/fix so the pre-fix evidence files stay as they were.
    "$0" constants || exit 1
    "$0" validators
    "$0" step P1 P2 P3 P4 P5ad P5fh P6P7 O S
    "$0" induct
    for k in 1 2 3 4; do MW_TIMEOUT=600 "$0" trace "$k"; done
    "$0" mutants ;;
*)
    sed -n '3,8p' "$0"; exit 2 ;;
esac
