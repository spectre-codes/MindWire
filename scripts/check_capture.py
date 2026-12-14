#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Cross-checks of one 7002 capture that mw-verify does not make (Phase 5).

    scripts/check_capture.py CAPTURE.ndjson [--signed N]

mw-verify checks each evidence record (index continuity, chain linkage, record
hash, Ed25519). This adds what a single chain cannot show by itself:
  1. every event line's evidence_index names an evidence record in the capture
     with the same tick and code, and every evidence record has its event line
     (the stream shown to the driver and the signed stream agree, one to one);
  2. with --signed N (arbiterd's own count: its shutdown log line "N evidence
     records signed", or devctl 0x45): the capture starts at genesis and holds
     exactly N records, i.e. nothing was cut off at the tail. A hash chain alone
     cannot prove that (docs/PHASE4_NOTES.md, section 2, limits).
Prints "CHECK name PASS|FAIL detail" lines like the smoke; exit = failed checks.
Python stdlib only.
"""
import argparse
import json
import sys

fails = 0


def check(name, ok, detail=""):
    global fails
    print(f"CHECK {name:<40} {'PASS' if ok else 'FAIL'} {detail}", flush=True)
    if not ok:
        fails += 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--signed", type=int, default=None, help="records arbiterd says it signed")
    a = ap.parse_args()
    evidence, events, procs, bad = {}, [], 0, 0
    with open(a.capture, encoding="utf-8") as f:
        for line in f:
            try:
                m = json.loads(line)
            except ValueError:
                bad += 1
                continue
            t = m.get("t")
            if t == "evidence":
                if m["index"] in evidence:
                    bad += 1                    # a repeated index; mw-verify reports it too
                evidence[m["index"]] = (m["tick"], m["code"])
            elif t == "event":
                events.append((m["evidence_index"], m["tick"], m["code"]))
            elif t == "proc":
                procs += 1
    idx = sorted(evidence)
    print(f"INFO  capture: {len(evidence)} evidence records (index {idx[0] if idx else '-'}.."
          f"{idx[-1] if idx else '-'}), {len(events)} event lines, {procs} proc lines, {bad} unreadable/repeated")
    orphan_ev = [e for e in events if evidence.get(e[0]) != (e[1], e[2])]
    named = {e[0] for e in events}
    orphan_rec = [i for i in idx if i not in named]
    check("capture: every event has its evidence record", not orphan_ev and events != [],
          f"{len(events)} events; first mismatch {orphan_ev[0]}" if orphan_ev else f"{len(events)} events")
    check("capture: every evidence record has its event", not orphan_rec and idx != [],
          f"records without an event line: {orphan_rec[:5]}" if orphan_rec else f"{len(idx)} records")
    if a.signed is not None:
        whole = idx == list(range(len(idx)))
        check("capture: from genesis, N = records arbiterd signed", whole and len(idx) == a.signed,
              f"capture {len(idx)} records ({'0..' + str(len(idx) - 1) if whole else 'not 0..n-1'}), "
              f"arbiterd signed {a.signed}")
    return fails


if __name__ == "__main__":
    sys.exit(main())
