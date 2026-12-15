#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""MINDWIRE Phase 2 go/no-go on recorded driving (brief section 14, HANDOFF).

    scripts/gonogo.py [--self-test] RECORDING.jsonl [...]

Input: mw_hostsim recordings (recordings/*.jsonl; record with `--record NAME`
or the ctl line {"t":"ctl","v":1,"cmd":"record","arg":"start:NAME"}).
For each recording it
  0. replays it through build/host/mw_hostsim --replay and checks the replay
     is bit-identical (same code, same inputs, same events);
  1. score through hard manoeuvres: no score-triggered question, and inside
     every manoeuvre window (1 s before .. 3 s after a hand-wheel rate
     >= 400 mrad/s, lateral accel >= 1.5 m/s^2 or a lane change) the score
     never stays below 400 pm for 1 s;
  2. every alert answer passes: every probe question is passed, no
     intervention starts, and at least 3 probes were asked.
A recording driven by a scripted (synthetic) driver can never give GO; with
--self-test it is accepted as a pipeline self-test. Writes
evidence/gonogo_<timestamp>.txt. Exit 0 = GO (or self-test pass), 1 = NO-GO.
"""
import datetime
import json
import os
import pathlib
import statistics
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
SIM = ROOT / "build" / "host" / "mw_hostsim"
ASK_PM, HOLD_MS, MIN_PROBES = 400, 1000, 3
RATE_MANOEUVRE, LAT_MANOEUVRE = 400, 1500          # mrad/s, mm/s^2
PROBE_WAIT_MS = 20000                              # a probe holds the score low until Q1 starts
TAIL_MS = 5000                                     # a question this close to the end has no outcome yet
DEFAULT_FIELDS = ["phase", "authority", "cue", "score_pm", "core_score_pm", "d_mm", "lane_off_mm", "speed_mm_s",
                  "hw_mrad", "hw_rate_mrad_s", "lat_accel_mm_s2", "heading_urad", "probe", "synth_mode",
                  "input_ok", "lane"]               # host/sim/mw_hostsim.c record_sample()


def load(path):
    rec = {"header": {}, "samples": [], "events": [], "probes": [], "wheel": 0, "scripted_wheel": 0, "end": 0}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            m = json.loads(line)
            if m.get("kind") == "header":
                rec["header"] = m
            elif m.get("kind") == "end":
                rec["end"] = m["step"]
            elif m.get("t") == "wheel":
                rec["wheel"] += 1
                if m.get("src") not in ("mouse", "phone"):
                    rec["scripted_wheel"] += 1       # src "replay": a script (e.g. cockpit_selftest), not a driver
            elif "s" in m:
                rec["samples"].append((m["step"], m["s"]))
            elif "ev" in m:
                rec["events"].append((m["step"], m["ev"], m["values"]))
            elif "probe" in m:
                rec["probes"].append(m["step"])
    return rec


def replay_identical(path):
    """Replay through the same binary; compare every non-header line."""
    with tempfile.NamedTemporaryFile(suffix=".jsonl", delete=False) as tmp:
        out = tmp.name
    try:
        subprocess.run([str(SIM), "--replay", str(path), "--out", out], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        a = [l for l in open(path, encoding="utf-8") if '"kind"' not in l]
        b = [l for l in open(out, encoding="utf-8") if '"kind"' not in l]
        return a == b, len(a)
    finally:
        os.unlink(out)


def evaluate(rec):
    h = rec["header"]
    fields = h.get("sample_fields") or DEFAULT_FIELDS          # replay headers omit the list
    dt = h.get("sample_ms", 50)
    S = [(step, dict(zip(fields, vals))) for step, vals in rec["samples"]]
    synthetic = (bool(h.get("synthetic_alert")) or rec["wheel"] == 0 or rec["scripted_wheel"] > 0 or
                 any(s["synth_mode"] for _, s in S))
    # manoeuvre windows (alert driving only: NORMAL phase, no probe, above 30 km/h)
    windows, prev_lane = [], None
    for step, s in S:
        hard = (abs(s["hw_rate_mrad_s"]) >= RATE_MANOEUVRE or abs(s["lat_accel_mm_s2"]) >= LAT_MANOEUVRE or
                (prev_lane is not None and s["lane"] != prev_lane))
        prev_lane = s["lane"]
        if hard and s["phase"] == 0 and not s["probe"] and s["speed_mm_s"] > 8000:
            if windows and step - 1000 <= windows[-1][1]:
                windows[-1][1] = step + 3000
            else:
                windows.append([step - 1000, step + 3000])
    in_win = lambda st: any(a <= st <= b for a, b in windows)
    run = worst_run = 0
    min_score = 1000
    for step, s in S:
        if in_win(step) and not s["probe"]:
            min_score = min(min_score, s["score_pm"])
            run = run + dt if s["score_pm"] < ASK_PM else 0
            worst_run = max(worst_run, run)
        else:
            run = 0
    # questions: probe-triggered, lost-input, or score-triggered
    ev = rec["events"]
    stale_steps = {st for st, name, _ in ev if name == "DRIVER_STALE"}
    probes = sorted(rec["probes"])
    score_q, probe_q, lost_q = [], [], []
    for st, name, _ in ev:
        if name != "Q1_START":
            continue
        p = next((x for x in probes if x <= st and st - x <= PROBE_WAIT_MS), None)
        if p is not None:
            probes.remove(p)
            probe_q.append(st)
        elif st in stale_steps:
            lost_q.append(st)
        else:
            score_q.append(st)
    end = rec["end"] or (S[-1][0] if S else 0)
    outcomes = []
    for q in probe_q:
        nxt = next(((name, v) for st, name, v in ev if st >= q and name in ("Q1_PASS", "Q1_FAIL")), None)
        if nxt is None and end - q < TAIL_MS:
            continue                                    # cut off by the end of the recording
        outcomes.append(nxt)
    probe_q = probe_q[:len(outcomes)] if len(outcomes) < len(probe_q) else probe_q
    passed = [v for o in outcomes if o and o[0] == "Q1_PASS" for v in [o[1]]]
    failed = [v for o in outcomes if not o or o[0] == "Q1_FAIL" for v in [o[1] if o else None]]
    starts = sorted(v[0] for v in passed)
    rmf = sum(1 for _, name, _ in ev if name == "RMF_START")
    c1 = not score_q and worst_run < HOLD_MS
    c2 = len(probe_q) >= MIN_PROBES and not failed and rmf == 0
    return {
        "synthetic": synthetic, "minutes": (rec["end"] or (S[-1][0] if S else 0)) / 60000.0,
        "manoeuvres": len(windows), "min_score": min_score, "worst_low_ms": worst_run,
        "score_q": len(score_q), "lost_q": len(lost_q), "probes": len(probe_q), "passed": len(passed),
        "failed": failed, "rmf": rmf, "c1": c1, "c2": c2,
        "start_median": statistics.median(starts) if starts else None,
        "start_p95": starts[min(len(starts) - 1, int(0.95 * len(starts)))] if starts else None,
    }


def main(argv):
    self_test = "--self-test" in argv
    paths = [a for a in argv if not a.startswith("--")]
    if not paths:
        sys.exit(__doc__)
    if not SIM.exists():
        sys.exit("gonogo: build the runner first: make hostsim")
    out = [f"== MINDWIRE Phase 2 go/no-go  {datetime.datetime.now().astimezone().isoformat(timespec='seconds')}",
           f"criteria: [1] no score-triggered question; score < {ASK_PM} pm for < {HOLD_MS} ms in manoeuvre windows",
           f"          [2] every probe answer passes, no intervention, >= {MIN_PROBES} probes"]
    ok_all = True
    for p in paths:
        same, n = replay_identical(p)
        r = evaluate(load(p))
        fails = "; ".join(f"reason {v[0]} start {v[1]} ms move {v[2]} mm rev {v[3]}" if v else "no outcome"
                          for v in r["failed"]) or "none"
        out += [f"-- {p}",
                f"   {'SYNTHETIC (scripted driver): pipeline self-test only, not go/no-go evidence' if r['synthetic'] else 'live driving'}"
                f", {r['minutes']:.1f} min",
                f"   replay bit-identical: {same} ({n} lines)",
                f"   [1] manoeuvre windows {r['manoeuvres']}, min score in them {r['min_score']} pm, "
                f"longest < {ASK_PM}: {r['worst_low_ms']} ms, score-triggered questions {r['score_q']} "
                f"(lost-input questions {r['lost_q']}) -> {'PASS' if r['c1'] else 'FAIL'}",
                f"   [2] probes {r['probes']}, passed {r['passed']}, failed: {fails}, interventions {r['rmf']}"
                f" -> {'PASS' if r['c2'] else 'FAIL'}",
                f"   answer start (Q1_PASS v[0]): median {r['start_median']} ms, slowest 5% {r['start_p95']} ms"]
        ok = same and r["c1"] and r["c2"] and (self_test or not r["synthetic"])
        ok_all &= ok
    verdict = ("SELF-TEST PASS" if self_test else "GO") if ok_all else "NO-GO"
    out.append(f"== VERDICT: {verdict}" + ("  (synthetic recordings are never GO)" if self_test else ""))
    text = "\n".join(out) + "\n"
    print(text, end="")
    ev_dir = ROOT / "evidence"
    ev_dir.mkdir(exist_ok=True)
    tag = "selftest" if self_test else "gonogo"
    path = ev_dir / f"{tag}_{datetime.datetime.now().strftime('%Y%m%d_%H%M%S')}.txt"
    path.write_text(text, encoding="utf-8")
    print(f"== saved: {path.relative_to(ROOT)}")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
