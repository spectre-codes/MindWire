#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Split a recorded drive at every world reset and report each segment (report only).

    scripts/drive_segments.py RECORDING.jsonl [--out evidence/phase5/drive1_segments.txt]

A world reset is a {"t":"ctl","cmd":"scenario"} line: the cockpit's NEW TEST button ("Start Again") or a
scenario change. Each segment runs from one reset to the next (the first from step 0, the last to the end line).
Every segment is scored with gonogo.py's own load() + evaluate(), unchanged: same question classes
(probe / lost-input / score-triggered), same 20 s probe-to-Q1 match, same 5 s tail rule. The only difference
from the whole-file run is that nothing is matched across a reset: a probe and a question, or a question and
its outcome, count together only when both are in the same world.
Steps are sim milliseconds; a held world (waiting for the first wheel sample after a reset) does not step,
so a duration is driving time. Q1_FAIL reasons (core/mw_core.c): 1 no start, 2 wrong side, 3 oscillation,
4 no move.
"""
import json
import os
import pathlib
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import gonogo  # noqa: E402

ROOT = gonogo.ROOT
REASON = {1: "no start", 2: "wrong side", 3: "oscillation", 4: "no move"}


def split(path):
    header, resets, body, end = None, [], [], None
    with open(path, encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            m = json.loads(line)
            if m.get("kind") == "header":
                header = line
            elif m.get("kind") == "end":
                end = m["step"]
            else:
                if m.get("t") == "ctl" and m.get("cmd") == "scenario":
                    resets.append(m["rec_step"])
                step = m.get("step", m.get("rec_step"))
                body.append((step, m, line))
    if end is None:
        end = max(s for s, _, _ in body)
    bounds = [0] + resets + [end]
    segs = []
    for i in range(len(bounds) - 1):
        a, b = bounds[i], bounds[i + 1]
        last = i == len(bounds) - 2
        lines = [l for s, m, l in body
                 if (a <= s < b or (last and s == b)) and not (m.get("t") == "ctl" and m.get("rec_step") == a and i)]
        segs.append((a, b, lines, "end of recording" if last else "NEW TEST / scenario reset"))
    return header, resets, segs


def score(header, a, b, lines):
    with tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False, encoding="utf-8") as tmp:
        tmp.write(header)
        tmp.writelines(lines)
        tmp.write(json.dumps({"t": "rec", "kind": "end", "step": b}) + "\n")
        name = tmp.name
    try:
        rec = gonogo.load(name)
        r = gonogo.evaluate(rec)
    finally:
        os.unlink(name)
    names = [ev for _, ev, _ in rec["events"]]
    r["notes"] = [n for n in ("STOPPED", "AEB") if n in names]
    r["probe_marks"] = len(rec["probes"])
    r["q1"] = names.count("Q1_START")
    return r


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    if not args:
        sys.exit(__doc__)
    path = args[0]
    out_rel = argv[argv.index("--out") + 1] if "--out" in argv else "evidence/phase5/drive1_segments.txt"
    if out_rel in args:
        args.remove(out_rel)
    header, resets, segs = split(path)
    whole = gonogo.evaluate(gonogo.load(path))
    out = [f"== drive segments (report only; gonogo.py criteria unchanged): {path}",
           f"world resets (ctl scenario) at steps: {', '.join(str(r) for r in resets)} -> {len(resets)} resets, "
           f"{len(segs)} segments",
           "columns: seg, steps [from, to), duration s (sim steps; a held world does not step), probes asked/passed, interventions (RMF_START), "
           "score-triggered questions, lost-input questions, Q1 starts, probe marks, ended by, events",
           ""]
    tot = dict(dur=0, probes=0, passed=0, rmf=0, score_q=0, lost_q=0, q1=0, marks=0)
    for k, (a, b, lines, why) in enumerate(segs, 1):
        r = score(header, a, b, lines)
        dur = (b - a) / 1000.0
        fails = "; ".join(f"{REASON.get(v[0], v[0])} (start {v[1]} ms, move {v[2]} mm)" if v else "no outcome"
                          for v in r["failed"])
        out.append(f"seg {k:2d}  [{a:6d}, {b:6d})  {dur:6.1f} s  probes {r['probes']}/{r['passed']}  "
                   f"interventions {r['rmf']}  score-triggered {r['score_q']:2d}  lost-input {r['lost_q']}  "
                   f"Q1 {r['q1']:2d}  probe marks {r['probe_marks']}  ended by {why}"
                   + (f"  [{', '.join(r['notes'])}]" if r["notes"] else ""))
        if fails:
            out.append(f"        failed probes: {fails}")
        tot["dur"] += dur
        tot["probes"] += r["probes"]
        tot["passed"] += r["passed"]
        tot["rmf"] += r["rmf"]
        tot["score_q"] += r["score_q"]
        tot["lost_q"] += r["lost_q"]
        tot["q1"] += r["q1"]
        tot["marks"] += r["probe_marks"]
    out += ["",
            f"sum over segments: {tot['dur']:.1f} s, probes asked {tot['probes']}, passed {tot['passed']}, "
            f"interventions {tot['rmf']}, score-triggered {tot['score_q']}, lost-input {tot['lost_q']}, "
            f"Q1 starts {tot['q1']}, probe marks {tot['marks']}",
            f"whole file (gonogo.py evaluate): probes asked {whole['probes']}, passed {whole['passed']}, "
            f"interventions {whole['rmf']}, score-triggered {whole['score_q']}, lost-input {whole['lost_q']}"]
    if (tot["probes"], tot["score_q"]) != (whole["probes"], whole["score_q"]):
        out.append(f"difference: the whole-file run matches a probe to the next Q1_START within "
                   f"{gonogo.PROBE_WAIT_MS} ms even across a reset; split per world, "
                   f"{whole['probes'] - tot['probes']} probe slot(s) move to score-triggered.")
    text = "\n".join(out) + "\n"
    print(text, end="")
    p = ROOT / out_rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text, encoding="utf-8")
    print(f"== saved: {out_rel}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
