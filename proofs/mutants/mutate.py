#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 2(c): mutation sanity for the CBMC harnesses.
# Writes proofs/mutants/gen/mw_core_<id>.c = a COPY of core/mw_core.c with one deliberate defect
# (core/ itself is never touched) and proofs/mutants/gen/<id>.diff. Each edit must match exactly
# once in the core, or the script fails (so a stale mutant can never silently become a no-op).
#   python3 proofs/mutants/mutate.py            # all mutants
#   python3 proofs/mutants/mutate.py --list     # id, harness, expected failing property
import difflib
import os
import sys

CORE = "core/mw_core.c"
OUT = "proofs/mutants/gen"
INC_ANCHOR = '#include "mw_core.h"\n'

# id: (harness, property id expected to FAIL, what the defect is, [(old, new), ...])
MUTANTS = {
    "m1_rate_limit": ("step", "P1b", "the per-tick road-wheel rate limiter is deleted", [
        ("    rw = clamp_i32(rw, last - MW_ROAD_WHEEL_STEP_MAX_URAD, last + MW_ROAD_WHEEL_STEP_MAX_URAD);\n", "    (void)last;\n"),
    ]),
    "m2a_decel_final_only": ("step", "P5a", "the final limiter no longer keys 9 m/s^2 on AEB (one layer only; "
                             "expected to SURVIVE: every non-AEB source is already bounded by 4 m/s^2)", [
        ("accel = clamp_i32(accel, (aeb_on != 0u) ? -MW_AEB_DECEL_MAX_MM_S2 : -MW_R79_RMF_DECEL_MAX_MM_S2,",
         "accel = clamp_i32(accel, -MW_AEB_DECEL_MAX_MM_S2,"),
    ]),
    "m2b_decel_two_layers": ("step", "P5a", "as m2a, and the rescue AI's braking is clamped to the wire range "
                             "(12 m/s^2) instead of R79's 4 m/s^2", [
        ("accel = clamp_i32(accel, (aeb_on != 0u) ? -MW_AEB_DECEL_MAX_MM_S2 : -MW_R79_RMF_DECEL_MAX_MM_S2,",
         "accel = clamp_i32(accel, -MW_AEB_DECEL_MAX_MM_S2,"),
        ("const int32_t ai = clamp_i32(in->rescue.accel_mm_s2, -MW_R79_RMF_DECEL_MAX_MM_S2, 0);",
         "const int32_t ai = clamp_i32(in->rescue.accel_mm_s2, -MW_ACCEL_MAX_MM_S2, 0);"),
    ]),
    "m3_lc_delay_4s": ("step,induct", "P6a,H3", "the core uses a 4 s lane-change delay (constant redefined in the copy)", [
        (INC_ANCHOR, INC_ANCHOR + "#undef MW_R79_RMF_LC_DELAY_MS\n#define MW_R79_RMF_LC_DELAY_MS 4000u\n"),
    ]),
    "m4_warn_to_rmf_4s": ("step,induct", "P3a,H2", "the intervention may start 4 s after the first warning", [
        ("#define MW_CORE_WARN_TO_RMF_MS         5000u", "#define MW_CORE_WARN_TO_RMF_MS         4000u"),
    ]),
    "m5_validator_range": ("validators", "P8b", "the driver validator accepts twice the hand-wheel range", [
        ("in_range(p->hand_wheel_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD)",
         "in_range(p->hand_wheel_mrad, -2 * MW_HAND_WHEEL_MAX_MRAD, 2 * MW_HAND_WHEEL_MAX_MRAD)"),
    ]),
    "m6_rescue_mixes_driver": ("nonint2", "P2-N2b", "under RESCUE the driver's hand wheel is added to the AI's command", [
        ("        rw = in->rescue.road_wheel_urad;             /* validated: rsc_ok is required for RESCUE */",
         "        rw = in->rescue.road_wheel_urad + ((w.drv_ok != 0u) ? w.hw : 0);"),
    ]),
    "m7_handback_30ms": ("step,induct", "P4a,H4", "a 30 ms gesture hands back (hold time 300 -> 30 ms)", [
        ("return ((st->purposeful_ms >= MW_HANDBACK_HOLD_MS) && (dev >= MW_CORE_PURP_DEFLECT_MRAD)) ? 1u : 0u;",
         "return ((st->purposeful_ms >= 30u) && (dev >= MW_CORE_PURP_DEFLECT_MRAD)) ? 1u : 0u;"),
    ]),
    "m8_warn_clock": ("trace,induct", "P3f,H2", "Q1 no longer starts the first-warning clock (rmf_t0 left stale)", [
        ("            st->rmf_t0 = tick;                       /* first warning */\n", ""),
    ]),
}


def main():
    if "--list" in sys.argv:
        for k, (h, p, d, _) in MUTANTS.items():
            print("%s\t%s\t%s\t%s" % (k, h, p, d))
        return 0
    src = open(CORE).read()
    os.makedirs(OUT, exist_ok=True)
    only = [a for a in sys.argv[1:] if not a.startswith("--")]
    for k, (_, _, _, edits) in MUTANTS.items():
        if only and k not in only:
            continue
        mut = src
        for old, new in edits:
            n = mut.count(old)
            if n != 1:
                print("mutate.py: %s: edit text found %d times (need exactly 1): %r" % (k, n, old[:60]))
                return 1
            mut = mut.replace(old, new)
        hdr = "/* MUTANT %s of core/mw_core.c for proofs/ only (Phase 5 item 2c). NOT the product. */\n" % k
        with open(os.path.join(OUT, "mw_core_%s.c" % k), "w") as f:
            f.write(hdr + mut)
        diff = difflib.unified_diff(src.splitlines(True), mut.splitlines(True), CORE, "mutant/" + k)
        with open(os.path.join(OUT, "%s.diff" % k), "w") as f:
            f.writelines(diff)
    print("mutate.py: wrote %d mutant copies to %s" % (len(only) if only else len(MUTANTS), OUT))
    return 0


if __name__ == "__main__":
    sys.exit(main())
