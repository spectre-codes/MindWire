#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 2: summarise CBMC evidence files without printing them.
#   python3 proofs/summarize.py evidence/phase5/cbmc_step.txt [...]
# Per file: verdict, wall time, max RSS, the explicit harness properties (id: result) and the
# automatic checks grouped by class (overflow, bounds, pointer, conversion, div-by-zero, shift,
# unwinding) restricted to core/mw_core.c, with SUCCESS/FAILURE counts.
import re
import sys
from collections import Counter

RES = re.compile(r"^\[(?P<name>[^\]]+)\] (?:line (?P<line>\d+) )?(?P<desc>.*): (?P<res>SUCCESS|FAILURE)$")
ID = re.compile(r"^(P[1-8][a-z]?|P2-N\d[a-z]?|S-ind: S\d|S-base|J-ind: J\d+|J-base|H\d[a-z]?|O\d+|HLP\d|REACH)\b")


def klass(name, desc):
    d = desc.lower()
    if ".unwind." in name or "unwinding assertion" in d:
        return "unwinding"
    if "overflow" in d and "conversion" not in d and "type conversion" not in d and "cast" not in d:
        return "signed overflow"
    if "conversion" in d or "type-cast" in d or "cast" in d:
        return "conversion"
    if "division by zero" in d:
        return "div-by-zero"
    if "shift" in d:
        return "undefined shift"
    if "array" in d and ("bound" in d or "index" in d):
        return "array bounds"
    if "pointer" in d or "dereference" in d or "object bounds" in d or "deallocated" in d or "invalid" in d:
        return "pointer"
    return "other"


# Which functions' assertions/checks a harness actually reaches (linked-but-unreached code would
# otherwise be counted as trivially successful).
STEPF = {"main", "mwp_check_step", "mwp_state_sane_assert"}
HISTF = STEPF | {"mwp_check_history", "mwp_inv_assert"}
VALIDF = {"mw_validate_driver_prop", "mw_validate_rescue_prop", "in_range", "mw_rear_decel_required_mm_s2",
          "mw_lat_accel_mm_s2", "clamp_i64", "sat_i32"}


def kind(path):
    for k in ("validators", "nonint", "induct", "trace", "step"):
        if k in path:
            return k
    return "step"


def main():
    for path in sys.argv[1:]:
        kd = kind(path)
        assert_funcs = {"validators": {"check_driver", "check_rescue", "check_helpers"}, "nonint": {"main"},
                        "induct": HISTF, "trace": HISTF, "step": STEPF}[kd]
        if kd == "induct" and "HISTORY_ONLY" in open(path, errors="replace").read(2000):
            assert_funcs = {"main", "mwp_check_history", "mwp_inv_assert"}
        txt = open(path, errors="replace").read().splitlines()
        verdict = next((l for l in reversed(txt) if l.startswith("VERIFICATION")), "NO VERDICT")
        tm = next((l[8:] for l in reversed(txt) if l.startswith("# time:")), "?")
        explicit = []
        auto = Counter()
        auto_fail = Counter()
        for l in txt:
            m = RES.match(l)
            if not m:
                continue
            desc, res, name = m.group("desc"), m.group("res"), m.group("name")
            idm = ID.match(desc)
            func = name.split(".")[0]
            if idm and ".assertion." in name:
                if func not in assert_funcs:
                    continue
                explicit.append((idm.group(1), res))
            elif name.startswith(("mw_", "clamp", "sat_", "abs_", "sign_", "elapsed", "reached", "lfsr", "make_view",
                                  "lane_", "tgt_", "in_lane", "aeb_", "rw_for", "pd_", "fallback", "support_",
                                  "pick_", "q_", "purposeful", "pred_", "trust_", "ai_", "to_normal", "handback",
                                  "rmf_", "ask_", "next_lane", "lc_", "driver_rw", "is_rmf", "age_add", "in_range")):
                if kd == "validators" and func not in VALIDF:
                    continue
                k = klass(name, desc)
                auto[k] += 1
                if res == "FAILURE":
                    auto_fail[k] += 1
        print("== %s: %s | %s" % (path, verdict, tm))
        fails = [i for i, r in explicit if r == "FAILURE"]
        print("   explicit properties: %d, failed %d%s" % (len(explicit), len(fails), (": " + ", ".join(fails)) if fails else ""))
        print("   automatic checks in core functions: " +
              ", ".join("%s %d%s" % (k, v, (" (%d FAILED)" % auto_fail[k]) if auto_fail[k] else "") for k, v in sorted(auto.items())))


if __name__ == "__main__":
    main()
