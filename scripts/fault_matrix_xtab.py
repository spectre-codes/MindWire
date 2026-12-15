#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""MINDWIRE Phase 5 item 4A: cross-tabs of evidence/phase5/fault_matrix.csv (tools/fault_matrix.c).

    scripts/fault_matrix_xtab.py evidence/phase5/fault_matrix.csv > evidence/phase5/fault_matrix_xtab.txt

Per fault and scenario: runs, RMF, shoulder stops, crashes split by "RMF before the crash" and "handback
before the crash", vehicle vs road edge; total simulated time. SYNTHETIC drivers (lib/mw_synth).
Python stdlib only.
"""
import csv
import sys
from collections import defaultdict


def main():
    rows = list(csv.DictReader(open(sys.argv[1], encoding="utf-8")))
    i = lambda x, k: int(x[k])
    ticks = sum(i(x, "ticks") for x in rows)
    print(f"source: {sys.argv[1]}; {len(rows)} runs; {ticks} simulated 1 ms ticks ({ticks / 3.6e6:.1f} h); SYNTHETIC drivers")
    print("crash_noRMF = crash with no RMF_START after the onset; crash_RMF = crash after an RMF_START; "
          "crash_afterHB = crash after a HANDBACK; veh = into a vehicle (else off the road)\n")
    hdr = f"{'fault':<23} {'scenario':<19} {'runs':>4} {'RMF':>4} {'shld':>4} {'crash':>5} {'noRMF':>5} {'RMF':>4} {'afterHB':>7} {'veh':>4} {'handbk':>6} {'falseQ':>6} {'AEBev':>6}"
    print(hdr)
    agg = defaultdict(lambda: defaultdict(int))
    for x in rows:
        for key in ((x["fault"], x["scenario"]), (x["fault"], "ALL")):
            a = agg[key]
            a["runs"] += 1
            a["rmf"] += 1 if i(x, "rmf_after_onset") else 0
            a["shld"] += 1 if i(x, "stopped") and i(x, "stop_on_shoulder") and not i(x, "ego_crash") else 0
            c = i(x, "ego_crash")
            a["crash"] += c
            a["c_normf"] += 1 if c and not i(x, "rmf_after_onset") else 0
            a["c_rmf"] += 1 if c and i(x, "rmf_after_onset") else 0
            a["c_hb"] += 1 if c and i(x, "ev_handback") else 0
            a["veh"] += i(x, "crash_into_vehicle")
            a["hb"] += i(x, "ev_handback")
            a["fq"] += i(x, "false_questions_alert")
            a["aeb"] += i(x, "ev_aeb")
    order = []
    for x in rows:
        if x["fault"] not in order:
            order.append(x["fault"])
    scen = ["straight", "curve", "highway_truck", "volunteer_protocol", "ALL"]
    for f in order:
        for s in scen:
            a = agg.get((f, s))
            if not a:
                continue
            print(f"{f:<23} {s:<19} {a['runs']:>4} {a['rmf']:>4} {a['shld']:>4} {a['crash']:>5} {a['c_normf']:>5} "
                  f"{a['c_rmf']:>4} {a['c_hb']:>7} {a['veh']:>4} {a['hb']:>6} {a['fq']:>6} {a['aeb']:>6}")
        print()
    # crashes: was a question running, and how long after the onset
    print("crashed runs: Q1 started before the crash? times in s after the onset (median [min..max])")
    med = lambda v: f"{sorted(v)[len(v) // 2] / 1000:.1f} [{min(v) / 1000:.1f}..{max(v) / 1000:.1f}]" if v else "-"
    for f in order:
        cr = [x for x in rows if x["fault"] == f and i(x, "ego_crash")]
        if not cr:
            continue
        withq = [x for x in cr if 0 <= i(x, "t_q1_ms") < i(x, "t_crash_ms")]
        print(f"  {f:<23} crashes {len(cr):>3}: Q1 before the crash {len(withq):>3} (Q1 at {med([i(x, 't_q1_ms') for x in withq])}), "
              f"crash at {med([i(x, 't_crash_ms') for x in cr])}; before the onset {sum(i(x, 'crash_before_onset') for x in cr)}")
    print()
    print("crashes after an RMF_START (run, world, scenario, t_rmf, t_crash ms after the onset, vehicle):")
    for x in rows:
        if i(x, "ego_crash") and i(x, "rmf_after_onset"):
            print(f"  run {x['run']} {x['fault']} world {x['world']} {x['scenario']} t_rmf {x['t_rmf_ms']} t_crash {x['t_crash_ms']} "
                  f"vehicle {x['crash_into_vehicle']} lc_approved {x['ev_lc_approved']} handbacks {x['ev_handback']}")
    print()
    # AEB in link_drop runs: before vs after the link drop (host-fed driver has no pedal channel)
    print("AEB rising edges per fault (link_drop uses the host-fed alert model: steering only, the wheel line carries no pedal):")
    ld = [x for x in rows if x["fault"] == "link_drop"]
    for f in order:
        rr = [x for x in rows if x["fault"] == f]
        print(f"  {f:<23} AEB rising edges {sum(i(x, 'ev_aeb') for x in rr):>5}, of which before the onset "
              f"{sum(i(x, 'ev_aeb_before_onset') for x in rr):>5}")


if __name__ == "__main__":
    main()
