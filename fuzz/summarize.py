#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 3: one summary of the fuzz campaign from the libFuzzer logs (-print_final_stats=1),
# the merge/corpus counts, the llvm-cov reports and the core_props stats pass.
#   python3 fuzz/summarize.py EVIDENCE_DIR > EVIDENCE_DIR/fuzz_summary.txt
import os
import re
import sys

TARGETS = ["nj_parse", "nj_evidence", "nn", "replay", "core_props"]
WHAT = {
    "nj_parse": "mw_nj_parse (wheel + ctl lines; lib/mw_ndjson.c)",
    "nj_evidence": "mw_nj_parse_evidence + mw_nj_evidence round trip",
    "nn": "mw_nn_validate + mw_nn_forward on arbitrary model bytes (lib/mw_nn.c)",
    "replay": "replay loader: load_replay + run_replay dispatch (host/sim/mw_hostsim.c, unchanged, #included)",
    "core_props": "PROPERTY fuzzer: up to 2,000 mw_core_in_t steps; P1-P8 (incl. P2g, P5e), O1-O10, S; H1-H4 + J in history mode",
}


def grab(pat, text, conv=str, last=True):
    m = re.findall(pat, text, re.M)
    return conv(m[-1] if last else m[0]) if m else None


def main():
    ev = sys.argv[1]
    corpus = {}
    if os.path.exists(os.path.join(ev, "corpus.txt")):
        for ln in open(os.path.join(ev, "corpus.txt")):
            corpus[ln.split()[0]] = ln.strip()
    print("MINDWIRE Phase 5 item 3: libFuzzer campaign summary (clang 18, ASan + UBSan, -fno-sanitize-recover=all)")
    print("source: %s/<target>.log (libFuzzer -print_final_stats=1), corpus.txt, coverage_<target>.txt" % ev)
    print()
    for t in TARGETS:
        p = os.path.join(ev, t + ".log")
        if not os.path.exists(p):
            print("%-12s no log" % t)
            continue
        s = open(p, errors="replace").read()
        execs = grab(r"^stat::number_of_executed_units:\s*(\d+)", s, int)
        eps = grab(r"^stat::average_exec_per_sec:\s*(\d+)", s, int)
        added = grab(r"^stat::new_units_added:\s*(\d+)", s, int)
        slow = grab(r"^stat::slowest_unit_time_sec:\s*(\d+)", s, int)
        rss = grab(r"^stat::peak_rss_mb:\s*(\d+)", s, int)
        done = re.findall(r"^Done (\d+) runs in (\d+) second", s, re.M)
        last = grab(r"^(#\d+\s+\w+\s+cov: \d+ ft: \d+ corp: \S+.*)$", s)
        cov = grab(r"cov: (\d+) ft:", s, int)
        ft = grab(r"ft: (\d+) corp:", s, int)
        corp = grab(r"corp: (\S+)", s)
        crashes = len(re.findall(r"^==\d+==ERROR|^FUZZ PROPERTY FAILED|^SUMMARY: (?:Address|Undefined|libFuzzer)|deadly signal", s, re.M))
        ex = grab(r"^# exit (\d+)", s, int)
        secs = int(done[-1][1]) if done else None
        reached = execs is not None and execs >= 20000000
        print("== %s: %s" % (t, WHAT[t]))
        print("   execs %s in %s s (%s); average %s exec/s; exit code %s" % (
            "{:,}".format(execs) if execs is not None else "?", secs,
            "20M reached" if reached else "time cap reached before 20M" if secs and secs >= 3590 else "stopped early",
            eps, ex))
        print("   crashes / sanitizer reports / property failures: %d; new units added %s; slowest unit %s s; peak RSS %s MB" % (
            crashes, added, slow, rss))
        print("   libFuzzer coverage at the end: cov %s (edges) ft %s (features) corp %s" % (cov, ft, corp))
        if last:
            print("   last status line: %s" % last.strip()[:160])
        if t in corpus:
            print("   %s" % corpus[t])
        cp = os.path.join(ev, "coverage_%s.txt" % t)
        if os.path.exists(cp):
            rows = [ln.rstrip() for ln in open(cp) if ln.strip() and not ln.startswith("-")]
            if rows:
                print("   llvm-cov (minimised corpus, standalone build):")
                for ln in rows:
                    print("     " + ln)
        print()
    sp = os.path.join(ev, "core_props_stats.txt")
    if os.path.exists(sp):
        print("== core_props stats pass (final corpus re-run under ASan/UBSan, MWF_STATS=1)")
        for ln in open(sp):
            print("   " + ln.rstrip())


if __name__ == "__main__":
    main()
