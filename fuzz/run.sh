#!/bin/sh
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 3: libFuzzer campaign (clang 18 + ASan + UBSan) inside the mw-verify-tools image.
#   sh fuzz/run.sh build          the 5 fuzz targets (+ standalone and coverage builds), seeds
#   sh fuzz/run.sh fuzz           the campaign: at most 2 fuzz processes at a time
#   sh fuzz/run.sh post           merge (minimised corpus), coverage (llvm-cov), artifact re-run, core_props stats, summary
#   sh fuzz/run.sh all            build + fuzz + post
#   sh fuzz/run.sh one TARGET     one target only (with FZ_RUNS/FZ_TIME)
# Env: FZ_RUNS (default 20000000 execs per target), FZ_TIME (default 3600 s cap per target),
#      FZ_RSS (1500 MB), FZ_EV (evidence dir, default evidence/phase5/fuzz), FZ_OUT (build/fuzz).
# Long output goes to $FZ_EV/<target>.log; the console gets one line per step.
set -eu
FZ_RUNS=${FZ_RUNS:-20000000}
FZ_TIME=${FZ_TIME:-3600}
FZ_RSS=${FZ_RSS:-1500}
FZ_EV=${FZ_EV:-evidence/phase5/fuzz}
FZ_OUT=${FZ_OUT:-build/fuzz}
TARGETS="nj_parse nj_evidence nn replay core_props"
CC=${CC:-clang}
INC="-Iinclude -Ilib -Ithird_party/monocypher -Iproofs -Ifuzz"
SAN="-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all"
CFLAGS="-std=c11 -g -O1 -fno-omit-frame-pointer -Wall -Wextra -Werror"
MONO="third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c"
LIBS="lib/mw_plant.c lib/mw_arbiter.c lib/mw_score.c lib/mw_synth.c lib/mw_driver.c lib/mw_planner.c lib/mw_sim.c \
lib/mw_ndjson.c lib/mw_sha512.c lib/mw_evverify.c lib/mw_nn.c core/mw_core.c"

srcs() {   # the sources of one target (besides its fuzz_*.c)
    case $1 in
        nj_parse|nj_evidence) echo "lib/mw_ndjson.c lib/mw_sha512.c $MONO" ;;
        nn) echo "lib/mw_nn.c" ;;
        replay) echo "$LIBS $MONO" ;;
        core_props) echo "proofs/mw_proof.c core/mw_core.c" ;;
    esac
}
maxlen() {
    case $1 in
        nj_parse|nj_evidence) echo 4200 ;;     # > MW_NJ_LINE_MAX (4096), so the length check is fuzzed too
        nn|replay) echo 16384 ;;
        core_props) echo 8192 ;;
    esac
}
fsrc() { echo "fuzz/fuzz_$1.c"; }
covsrcs() {   # the code under test, for the llvm-cov report (the replay target #includes host/sim/mw_hostsim.c)
    srcs "$1" | tr ' ' '\n' | grep -v monocypher
    [ "$1" = replay ] && echo host/sim/mw_hostsim.c
    return 0
}

build() {
    mkdir -p "$FZ_OUT/bin" "$FZ_EV"
    { echo "# fuzz build $(date -u +%FT%TZ)"; cat /etc/mw-verify-tools.versions 2>/dev/null || true;
      echo "core/mw_core.c md5 $(md5sum core/mw_core.c | cut -d' ' -f1)"; echo "CFLAGS $CFLAGS $SAN"; } > "$FZ_EV/build_info.txt"
    for t in $TARGETS; do
        # Monocypher is vendored and built without -Werror elsewhere too (Makefile MWARN): same here
        $CC $CFLAGS $SAN $INC "$(fsrc $t)" $(srcs $t) -lm -o "$FZ_OUT/bin/fz_$t"
        $CC $CFLAGS -fsanitize=address,undefined -fno-sanitize-recover=all $INC "$(fsrc $t)" fuzz/standalone.c $(srcs $t) \
            -lm -o "$FZ_OUT/bin/fz_${t}_run"
        $CC -std=c11 -O1 -g -fprofile-instr-generate -fcoverage-mapping $INC "$(fsrc $t)" fuzz/standalone.c $(srcs $t) \
            -lm -o "$FZ_OUT/bin/fz_${t}_cov"
        echo "built fz_$t (+ _run, _cov)"
    done
    rm -rf "$FZ_OUT/seeds"
    python3 fuzz/make_seeds.py "$FZ_OUT/seeds" | tee -a "$FZ_EV/build_info.txt"
    $CC -std=c11 -O1 $INC fuzz/gen_nn_seeds.c lib/mw_nn.c -lm -o "$FZ_OUT/bin/gen_nn_seeds"
    mkdir -p "$FZ_OUT/seeds/nn"
    "$FZ_OUT/bin/gen_nn_seeds" "$FZ_OUT/seeds/nn"
    echo "seeds nn $(ls "$FZ_OUT/seeds/nn" | wc -l)" | tee -a "$FZ_EV/build_info.txt"
}

one() {
    t=$1
    mkdir -p "$FZ_OUT/corpus/$t" "$FZ_OUT/artifacts/$t" "$FZ_EV"
    if [ -z "$(ls -A "$FZ_OUT/corpus/$t")" ]; then
        cp "$FZ_OUT/seeds/$t/"* "$FZ_OUT/corpus/$t/"
    fi
    echo "$(date -u +%FT%TZ) start $t (runs $FZ_RUNS, cap $FZ_TIME s, rss $FZ_RSS MB)"
    set +e
    ( echo "# $t: $FZ_OUT/bin/fz_$t -runs=$FZ_RUNS -max_total_time=$FZ_TIME -rss_limit_mb=$FZ_RSS -max_len=$(maxlen $t)";
      echo "# started $(date -u +%FT%TZ); seeds $(ls "$FZ_OUT/seeds/$t" | wc -l)";
      "$FZ_OUT/bin/fz_$t" -runs="$FZ_RUNS" -max_total_time="$FZ_TIME" -rss_limit_mb="$FZ_RSS" -max_len="$(maxlen $t)" \
          -timeout=25 -print_final_stats=1 -artifact_prefix="$FZ_OUT/artifacts/$t/" "$FZ_OUT/corpus/$t" 2>&1;
      echo "# exit $? finished $(date -u +%FT%TZ)" ) > "$FZ_EV/$t.log" 2>&1
    set -e
    echo "$(date -u +%FT%TZ) done  $t: $(grep -E '^Done|^#[0-9]+ +DONE' "$FZ_EV/$t.log" | tail -2 | tr '\n' ' ') $(tail -1 "$FZ_EV/$t.log")"
}

fuzz() {
    # two lanes = at most 2 fuzz processes at a time: core_props alone in one, the others in turn in the other
    ( one core_props ) &
    lane_a=$!
    ( one nj_parse; one nj_evidence; one nn; one replay ) &
    lane_b=$!
    wait $lane_a
    wait $lane_b
}

arts() {   # the artifact files of one target, by libFuzzer's kind prefix
    for k in crash leak timeout oom slow-unit; do
        printf '%s %s ' "$k" "$(ls "$FZ_OUT/artifacts/$1" 2>/dev/null | grep -c "^$k-" || true)"
    done
}

post() {
    mkdir -p "$FZ_EV"
    : > "$FZ_EV/corpus.txt"
    : > "$FZ_EV/artifacts_rerun.txt"
    for t in $TARGETS; do
        rm -rf "$FZ_OUT/corpus_min/$t"
        mkdir -p "$FZ_OUT/corpus_min/$t"
        "$FZ_OUT/bin/fz_$t" -merge=1 -rss_limit_mb="$FZ_RSS" -max_len="$(maxlen $t)" "$FZ_OUT/corpus_min/$t" \
            "$FZ_OUT/corpus/$t" > "$FZ_OUT/merge_$t.log" 2>&1
        echo "$t corpus $(ls "$FZ_OUT/corpus/$t" | wc -l) files $(du -sb "$FZ_OUT/corpus/$t" | cut -f1) bytes;" \
             "minimised $(ls "$FZ_OUT/corpus_min/$t" | wc -l) files $(du -sb "$FZ_OUT/corpus_min/$t" | cut -f1) bytes;" \
             "artifacts: $(arts $t)" >> "$FZ_EV/corpus.txt"
        # every saved artifact (any kind) again through the ASan/UBSan standalone build, timed; kept in evidence
        for a in "$FZ_OUT/artifacts/$t"/*; do
            [ -f "$a" ] || continue
            mkdir -p "$FZ_EV/artifacts/$t"
            cp "$a" "$FZ_EV/artifacts/$t/"
            rc=0
            s=$(date +%s%N)
            "$FZ_OUT/bin/fz_${t}_run" "$a" > "$FZ_OUT/rerun.out" 2>&1 || rc=$?
            e=$(date +%s%N)
            echo "$t $(basename "$a") ($(wc -c < "$a") bytes): exit $rc, $(( (e - s) / 1000000 )) ms wall;" \
                 "$(tail -1 "$FZ_OUT/rerun.out")" >> "$FZ_EV/artifacts_rerun.txt"
        done
        # source coverage of the minimised corpus (llvm-cov, line/branch/function), standalone build, no libFuzzer
        rm -f "$FZ_OUT/$t.profraw"
        LLVM_PROFILE_FILE="$FZ_OUT/$t.profraw" "$FZ_OUT/bin/fz_${t}_cov" "$FZ_OUT/corpus_min/$t" > /dev/null 2>&1 || true
        llvm-profdata merge -sparse "$FZ_OUT/$t.profraw" -o "$FZ_OUT/$t.profdata"
        llvm-cov report "$FZ_OUT/bin/fz_${t}_cov" -instr-profile="$FZ_OUT/$t.profdata" $(covsrcs $t) \
            > "$FZ_EV/coverage_$t.txt" 2>&1 || true
        # per function: the file totals above also count code the target never calls (e.g. the NDJSON writers)
        llvm-cov report -show-functions "$FZ_OUT/bin/fz_${t}_cov" -instr-profile="$FZ_OUT/$t.profdata" $(covsrcs $t) \
            > "$FZ_EV/coverage_functions_$t.txt" 2>&1 || true
        echo "post $t: $(tail -1 "$FZ_EV/coverage_$t.txt")"
    done
    # the lines of the core the property fuzzer's minimised corpus never reached (llvm-cov line count 0)
    llvm-cov show "$FZ_OUT/bin/fz_core_props_cov" -instr-profile="$FZ_OUT/core_props.profdata" core/mw_core.c \
        -show-line-counts 2>&1 | awk -F'|' '$2 ~ /^ *0$/' > "$FZ_EV/coverage_core_props_unreached_lines.txt" || true
    # every input of the final core_props corpus again under ASan/UBSan, with phase/event counts
    MWF_STATS=1 "$FZ_OUT/bin/fz_core_props_run" "$FZ_OUT/corpus/core_props" > "$FZ_EV/core_props_stats.txt" 2>&1
    python3 fuzz/summarize.py "$FZ_EV" > "$FZ_EV/fuzz_summary.txt"
    cat "$FZ_EV/fuzz_summary.txt"
}

case ${1:-all} in
    build) build ;;
    fuzz) fuzz ;;
    post) post ;;
    one) one "$2" ;;
    all) build; fuzz; post ;;
    *) echo "usage: fuzz/run.sh build|fuzz|post|all|one TARGET" >&2; exit 2 ;;
esac
