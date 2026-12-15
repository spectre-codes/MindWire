#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""MINDWIRE Phase 5 item 4C: live fault matrix over the Track C wire (7001 wheel in, 7002 telemetry + ctl).

    scripts/live_fault_matrix.py --out PREFIX [--runs 50] [--seed 4] [--host 127.0.0.1]
                                 [--input-port 7001] [--telem-port 7002] [--kinds k1,k2,...]

Each run: world reset (highway_truck, the pinned world of the smoke), acted freeze (scripts/qnx_phase3_drive.py:
4 s of wheel motion on 7001, then the wheel holds still), and one fault:
  freeze                  none (the rescue alone)
  rescue_kill             SIGKILL rescue_aid, 0-8 s after it first holds RESCUE authority
  rescue_stop             SIGSTOP rescue_aid at the same point, SIGCONT 1-6 s later
  rescue_nan              1 s of NaN proposals at the same point
  rescue_hallucinate_gap  "imagined gap" from RMF_START (before the 5 s mark)
  cpu_hog                 hogd (FIFO 14, one thread per CPU) from before the world starts until the car stops
Delays come from a seeded RNG (--seed), so a run list is reproducible; the timing of the target is not.
The host reference is tools/fault_matrix.c (make fault-matrix: the same faults in-process, seeded worlds). mw_hostsim is
not a reference for this script: it does not hold a reset world until the first wheel sample, and it serves one wheel
client per process (checked: run 1 of a 3-run trial found no held world).
Writes PREFIX_telemetry.ndjson and prints one "RUN" line per run and a summary per kind.
QEMU timing is QEMU/KVM (host jitter included), not WCET. The wheel is a scripted test driver (acted freeze),
not a person. Python stdlib only; reuses Telemetry/Wheel/acted_freeze from qnx_phase3_drive.py (not edited).
"""
import argparse
import os
import random
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qnx_phase3_drive as drv  # noqa: E402

RMF = drv.PHASES_RMF
KINDS = ["freeze", "rescue_kill", "rescue_stop", "rescue_nan", "rescue_hallucinate_gap", "cpu_hog"]


def stopped_or_crashed(s):
    return "stopped" in s["ego"]["status"] or "crashed" in s["ego"]["status"]


def one_run(tel, args, i, kind, rng):
    delay = rng.uniform(0.0, 8.0)
    hold = rng.uniform(1.0, 6.0)
    tag = f"run{i:02d}_{kind}"
    r = {"run": i, "kind": kind, "delay_s": round(delay, 2) if kind.startswith("rescue_") else None,
         "hold_s": round(hold, 2) if kind == "rescue_stop" else None}
    hog_on = hog_off = None
    if kind == "cpu_hog":
        tel.ctl("chaos", "cpu_hog_on")
        time.sleep(1.0)
        hog_on = time.monotonic()
    res = drv.acted_freeze(tel, args.host, args, tag)
    if res is None:
        if kind == "cpu_hog":
            tel.ctl("chaos", "cpu_hog_off")
        r["error"] = "world did not reset/start"
        return r
    wheel, freeze_tick, mark = res
    r["freeze_tick"] = freeze_tick
    fault_tick = None
    after_stop = False
    if kind == "rescue_hallucinate_gap":
        st = tel.wait(lambda s: s["mw"]["phase"] in RMF or stopped_or_crashed(s), args.timeout, "RMF_START")
        if st is not None and st["mw"]["phase"] in RMF:
            fault_tick = st["tick"]
            tel.ctl("chaos", kind)
    elif kind.startswith("rescue_"):
        st = tel.wait(lambda s: (s["mw"]["phase"] in RMF and s["mw"]["authority"] == "RESCUE") or stopped_or_crashed(s),
                      args.timeout, "rescue_aid to hold authority")
        if st is not None and not stopped_or_crashed(st):
            end = time.monotonic() + delay
            while time.monotonic() < end:
                s2, _ = tel.snapshot()
                if s2 is not None and stopped_or_crashed(s2):
                    after_stop = True
                    break
                time.sleep(0.01)
            s3, _ = tel.snapshot()
            r["auth_at_fault"] = s3["mw"]["authority"] if s3 else None
            r["phase_at_fault"] = s3["mw"]["phase"] if s3 else None
            fault_tick = s3["tick"] if s3 else None
            tel.ctl("chaos", kind)
            if kind == "rescue_stop":
                time.sleep(hold)
                tel.ctl("chaos", "rescue_cont")
    tel.wait(stopped_or_crashed, args.timeout, "the car to stop")
    if kind == "cpu_hog":
        hog_off = time.monotonic()
        tel.ctl("chaos", "cpu_hog_off")
    time.sleep(2.5)                          # respawn (1.5 s) and the evidence line after the last event
    wheel.close()
    evs, states, timing = tel.since(mark)
    first = lambda code, after=freeze_tick: drv.first(evs, code, after)
    early = [c for _, t, c in evs if c in ("Q1_START", "DRIVER_STALE") and t < freeze_tick]
    q1, rmf, stop = first("Q1_START"), first("RMF_START"), first("STOPPED")
    last = states[-1] if states else None
    r.update({
        "q_before_freeze": len(early),
        "q1_s": None if q1 is None else round((q1 - freeze_tick) / 1000.0, 3),
        "rmf_s": None if rmf is None else round((rmf - freeze_tick) / 1000.0, 3),
        "stop_s": None if stop is None else round((stop - freeze_tick) / 1000.0, 3),
        "shoulder": bool(last and "on_shoulder" in last[4] and "stopped" in last[4]),
        "crash": any("crashed" in s[4] for s in states),
        "lc_approved": sum(1 for _, _, c in evs if c == "LC_APPROVED"),
        "fault_tick": fault_tick, "fault_after_stop": after_stop,
    })
    if fault_tick is not None:
        nxt = lambda code: drv.first(evs, code, fault_tick)
        for code in ("AI_GONE", "AI_STALE", "AI_DEMOTED", "LC_REJECT_REAR", "AI_RESTORED"):
            t = nxt(code)
            r[code.lower() + "_ms"] = None if t is None else t - fault_tick
        r["prop_rejected"] = sum(1 for _, t, c in evs if c == "PROP_REJECTED" and t >= fault_tick)
        fb = [s for s in states if s[1] >= fault_tick and s[2] in RMF and s[2] != "RMF_STOPPED" and s[3] == "FALLBACK"]
        r["fallback_state_ms"] = None if not fb else fb[0][1] - fault_tick
    auths = sorted({s[3] for s in states if s[2] in RMF})
    r["authorities_rmf"] = "/".join(auths)
    if kind == "cpu_hog" and hog_on is not None:
        during = [t for t in timing if hog_on <= t[0] <= (hog_off or time.monotonic())]
        if len(during) >= 2:
            dt = during[-1][0] - during[0][0]
            r["hog_ticks_per_s"] = round((during[-1][1] - during[0][1]) / dt, 1) if dt > 0 else None
            r["hog_late_ticks"] = during[-1][2] - during[0][2]
            r["hog_s"] = round(dt, 1)
        gap = [s for s in states if hog_on <= s[0] <= (hog_off or time.monotonic())]
        if len(gap) > 1:
            r["hog_longest_state_gap_ms"] = round(max(b[0] - a[0] for a, b in zip(gap, gap[1:])) * 1000.0)
    if timing:
        r["arb_gap_worst_ms_so_far"] = round(timing[-1][3] / 1e6, 3)
        r["arb_gap_p99_ms_so_far"] = round(timing[-1][4] / 1e6, 3)
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--input-port", type=int, default=7001)
    ap.add_argument("--telem-port", type=int, default=7002)
    ap.add_argument("--timeout", type=float, default=90.0)
    ap.add_argument("--drive-s", type=float, default=4.0)
    ap.add_argument("--runs", type=int, default=50)
    ap.add_argument("--seed", type=int, default=4)
    ap.add_argument("--kinds", default=",".join(KINDS))
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    args.driver = "motion"
    args.freeze = "acted"
    kinds = args.kinds.split(",")
    rng = random.Random(args.seed)
    plan = [kinds[i % len(kinds)] for i in range(args.runs)]
    rng.shuffle(plan)
    tel = drv.Telemetry(args.host, args.telem_port, args.out + "_telemetry.ndjson")
    drv.TEL = tel
    end = time.monotonic() + 5.0
    while tel.hello is None and time.monotonic() < end:
        time.sleep(0.05)
    print(f"INFO  hello: {tel.hello.get('uname') if tel.hello else None} / {tel.hello.get('build') if tel.hello else None}", flush=True)
    print(f"INFO  plan (seed {args.seed}): {' '.join(plan)}", flush=True)
    results = []
    t0 = time.monotonic()
    for i, kind in enumerate(plan):
        r = one_run(tel, args, i, kind, rng)
        results.append(r)
        print("RUN " + " ".join(f"{k}={v}" for k, v in r.items()), flush=True)
    print(f"INFO  {len(results)} runs in {time.monotonic() - t0:.0f} s; telemetry lines {tel.nlines}, bad {tel.bad}", flush=True)
    with tel.lock:
        p_first, p_last = (tel.procs[0][2], tel.procs[-1][2]) if tel.procs else ({}, {})
    print(f"INFO  arbiterd first/last proc entry: {p_first.get('arbiterd')} / {p_last.get('arbiterd')}; "
          f"rescue_aid last: {p_last.get('rescue_aid')}", flush=True)
    tel.close()

    def med(v):
        v = [x for x in v if x is not None]
        return f"{statistics.median(v):.3f} [{min(v):.3f}..{max(v):.3f}]" if v else "-"

    print("\nSUMMARY per kind (times in s after the freeze; *_ms after the fault command's tick, as read on 7002)")
    print(f"{'kind':<23} {'runs':>4} {'RMF':>4} {'shoulder':>8} {'crash':>5} {'Qearly':>6}  {'Q1 s':<22} {'RMF s':<22} {'stop s':<22} fault response")
    for k in kinds:
        rr = [r for r in results if r["kind"] == k and "error" not in r]
        if not rr:
            continue
        resp = ""
        if k == "rescue_kill":
            resp = f"AI_GONE ms {med([r.get('ai_gone_ms') for r in rr])}"
        elif k in ("rescue_stop", "rescue_nan"):
            resp = f"AI_STALE ms {med([r.get('ai_stale_ms') for r in rr])}"
            if k == "rescue_nan":
                resp += f"; PROP_REJECTED/run {med([r.get('prop_rejected') for r in rr])}"
        elif k == "rescue_hallucinate_gap":
            resp = (f"LC_REJECT_REAR in {sum(1 for r in rr if r.get('lc_reject_rear_ms') is not None)}/{len(rr)}; "
                    f"AI_DEMOTED in {sum(1 for r in rr if r.get('ai_demoted_ms') is not None)}/{len(rr)}")
        elif k == "cpu_hog":
            resp = (f"ticks/s {med([r.get('hog_ticks_per_s') for r in rr])}, late {sum(r.get('hog_late_ticks') or 0 for r in rr)}, "
                    f"longest state gap ms {med([r.get('hog_longest_state_gap_ms') for r in rr])}")
        if k.startswith("rescue_") and k != "rescue_hallucinate_gap":
            resp += f"; held RESCUE at the fault {sum(1 for r in rr if r.get('auth_at_fault') == 'RESCUE')}/{len(rr)}"
        print(f"{k:<23} {len(rr):>4} {sum(1 for r in rr if r['rmf_s'] is not None):>4} {sum(1 for r in rr if r['shoulder']):>8} "
              f"{sum(1 for r in rr if r['crash']):>5} {sum(1 for r in rr if r['q_before_freeze']):>6}  "
              f"{med([r['q1_s'] for r in rr]):<22} {med([r['rmf_s'] for r in rr]):<22} {med([r['stop_s'] for r in rr]):<22} {resp}")
    errs = [r for r in results if "error" in r]
    print(f"runs with errors: {len(errs)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
