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
    "replay": "replay loader: load_replay, then apply_wheel/apply_ctl/do_step in a COPY of run_replay's loop "
              "(256-step budget; run_replay itself is not called) (host/sim/mw_hostsim.c, unchanged, #included)",
    "core_props": "PROPERTY fuzzer: up to 2,000 mw_core_in_t steps; P1-P8 (incl. P2g, P5e), O1-O10, S; H1-H4 + J in history mode",
}


def grab(pat, text, conv=str, last=True):
    m = re.findall(pat, text, re.M)
    return conv(m[-1] if last else m[0]) if m else None


def fn_reached(path):
    """llvm-cov report -show-functions: lines/branches summed over the functions the corpus reached (>= 1 line run).
    The file totals also count code a target never calls (e.g. the NDJSON writers in the parser targets)."""
    out, cur = [], None
    for ln in open(path):
        m = re.match(r"File '(.+)':", ln)
        if m:
            cur = [m.group(1).replace("/w/", ""), 0, 0, 0, 0, 0, 0]
            out.append(cur)
            continue
        f = ln.split()
        if cur and len(f) == 10 and f[1].isdigit() and f[0] != "TOTAL":
            lines, lmiss, br, bmiss = int(f[4]), int(f[5]), int(f[7]), int(f[8])
            if lmiss < lines:
                cur[1] += 1
                cur[2] += lines
                cur[3] += lmiss
                cur[4] += br
                cur[5] += bmiss
            else:
                cur[6] += 1
    for name, nf, lines, lmiss, br, bmiss, nnot in out:
        if nf == 0:
            yield "%-24s no function reached (%d functions)" % (name, nnot)
        else:
            yield "%-24s %3d functions reached, %3d not; in the reached ones: lines %d/%d (%.2f%%), branches %d/%d (%.2f%%)" % (
                name, nf, nnot, lines - lmiss, lines, 100.0 * (lines - lmiss) / lines, br - bmiss, br,
                100.0 * (br - bmiss) / br if br else 100.0)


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
        crashes = len(re.findall(r"^==\d+==ERROR|^FUZZ PROPERTY FAILED|^SUMMARY: (?:Address|Undefined|libFuzzer)|deadly signal|^ALARM:",
                                 s, re.M))
        ex = grab(r"^# exit (\d+)", s, int)
        secs = int(done[-1][1]) if done else None
        reached = execs is not None and execs >= 20000000
        interrupted = re.search(r"^==\d+== libFuzzer: run interrupted; exiting", s, re.M) is not None
        if reached:
            how = "20M reached"
        elif secs and secs >= 3590:
            how = "time cap reached before 20M"
        elif interrupted and execs and eps:
            # libFuzzer's average is execs / whole seconds of wall clock (system_clock) since start
            secs = "~%d" % (execs // eps)
            how = "INTERRUPTED by a signal (libFuzzer: run interrupted) before the cap and before 20M; final stats written"
        else:
            how = "stopped early"
        print("== %s: %s" % (t, WHAT[t]))
        print("   execs %s in %s s wall (%s); average %s exec/s; exit code %s" % (
            "{:,}".format(execs) if execs is not None else "?", secs, how, eps,
            ex if ex is not None else "not written (the wrapper was stopped too)"))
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
        fp = os.path.join(ev, "coverage_functions_%s.txt" % t)
        if os.path.exists(fp):
            print("   llvm-cov per function (coverage_functions_%s.txt), summed over the functions the corpus reached:" % t)
            for ln in fn_reached(fp):
                print("     " + ln)
        print()
    ap = os.path.join(ev, "artifacts_rerun.txt")
    if os.path.exists(ap):
        rows = [ln.rstrip() for ln in open(ap) if ln.strip()]
        print("== saved artifacts re-run through the ASan/UBSan standalone build (%d files; copies in artifacts/)" % len(rows))
        for ln in rows or ["(none)"]:
            print("   " + ln)
        print()
    sp = os.path.join(ev, "core_props_stats.txt")
    if os.path.exists(sp):
        print("== core_props stats pass (final corpus re-run under ASan/UBSan, MWF_STATS=1)")
        for ln in open(sp):
            print("   " + ln.rstrip())


if __name__ == "__main__":
    main()
