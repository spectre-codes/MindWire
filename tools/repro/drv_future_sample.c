/* SPDX-License-Identifier: MIT
 * Reproducer (Phase 5 finding F1, docs/PHASE5_NOTES.md): a wheel sample stamped
 * with a tick NEWER than the tick mw_drv_step() is stepping makes the 100 Hz
 * proposal "input not valid" with sample_age_ms = 1,000,000, and the core then
 * raises DRIVER_STALE + Q1_START while the driver is steering.
 *
 * How it happens live (frozen code, not changed here):
 *   qnx/driver_detd/driver_detd.c handle_line(): mw_drv_wheel(.., G.ps.tick, ..)
 *     stamps the sample with the NEWEST plant tick T.
 *   loop(): when the loop ran late, it then catches up with
 *     mw_drv_step(t) for t = T-n+1 .. T; only t % MW_DRV_PROP_MS == 0 builds a
 *     proposal. If that t0 < T, lib/mw_driver.c computes
 *     age = t0 - sample_tick (uint32_t) -> wraps -> saturated to 1,000,000,
 *     fresh = 0, MW_DRV_F_INPUT_VALID clear.
 *   core/mw_core.c: drv_ok = 0 in NORMAL -> MW_EV_DRIVER_STALE | MW_EV_Q1_START.
 * Live signature (event values): [driver_age 0, sample_age 1000000, alive 1,
 * flags 268 = SRC_PHONE|FACE_SEEN|EYES_OPEN without INPUT_VALID].
 *
 * This program uses the unmodified lib/ and core/ objects:
 *   part 1  mw_drv_* alone: stamp at 2761, step 2760 -> the bad proposal
 *   part 2  the whole one-process system (lib/mw_sim, the host reference) in the
 *           smoke's world (highway_truck, seed 445397931 = target 445397932),
 *           natural wheel motion; arm A = untouched, arm B = one sample stamped
 *           one tick ahead at tick 2760, as driver_detd's catch-up does.
 * Exit 0 = the defect reproduced exactly as described; 1 = it did not.
 *   make repro-drv-stale
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "mw_core.h"
#include "mw_driver.h"
#include "mw_plant.h"
#include "mw_sim.h"

#define WORLD_SEED  445397931ull
#define T_INJECT    2760u           /* a proposal tick (multiple of MW_DRV_PROP_MS) */
#define T_END       3500u

static int fails;

static void expect(int ok, const char *what)
{
    printf("  %-66s %s\n", what, ok ? "yes" : "NO");
    if (!ok) {
        fails++;
    }
}

static int32_t wheel_at(uint32_t tick)     /* natural motion, like qnx_phase3_drive.py */
{
    const double s = (double)tick / 1000.0;
    return (int32_t)(60.0 * sin(2.0 * 3.14159265 * 0.31 * s) + 25.0 * sin(2.0 * 3.14159265 * 0.9 * s + 1.0));
}

/* Runs the host reference to T_END; returns the first tick with DRIVER_STALE (or 0). */
static uint32_t run_world(int inject, int32_t v_out[8], uint32_t *q1_tick, uint32_t *n_stale)
{
    static mw_sim_t s;
    uint32_t first = 0u, seq = 0u;
    *q1_tick = 0u;
    *n_stale = 0u;
    mw_sim_init(&s, MW_SCN_HIGHWAY_TRUCK, WORLD_SEED);
    while (s.tick < T_END) {
        const uint32_t t = s.tick;
        if (t % 20u == 0u) {                        /* a phone line every 20 ms */
            mw_sim_wheel(&s, wheel_at(t), MW_DRV_F_SRC_PHONE, -1, -1, ++seq);
        }
        if (inject != 0 && t == T_INJECT) {
            /* driver_detd: the loop woke late, the newest plant tick is t+1; the line it
             * read is stamped t+1, then the catch-up steps t (a proposal tick) first. */
            mw_drv_wheel(&s.drv, t + 1u, wheel_at(t), MW_DRV_F_SRC_PHONE, -1, -1, ++seq);
        }
        mw_sim_step(&s);
        if ((s.events & MW_EV_DRIVER_STALE) != 0u) {
            (*n_stale)++;
            if (first == 0u) {
                first = t;
                mw_arb_event_values(&s.arb, 16u, v_out);   /* bit 16 = MW_EV_DRIVER_STALE */
            }
        }
        if ((s.events & MW_EV_Q1_START) != 0u && *q1_tick == 0u) {
            *q1_tick = t;
        }
    }
    return first;
}

int main(void)
{
    mw_drv_t d;
    mw_plant_state_t ps;
    uint32_t probe = 0u, q1a, q1b, na, nb, sa, sb;
    int32_t va[8] = { 0 }, vb[8] = { 0 };

    printf("part 1: lib/mw_driver alone\n");
    memset(&ps, 0, sizeof ps);
    mw_drv_init(&d, 1u);
    mw_drv_wheel(&d, 2759u, 10, MW_DRV_F_SRC_PHONE, -1, -1, 1u);
    (void)mw_drv_step(&d, 2759u, 0u, &ps, 0u, MW_PH_NORMAL, 0u, &probe);
    mw_drv_wheel(&d, 2761u, 12, MW_DRV_F_SRC_PHONE, -1, -1, 2u);   /* stamped with the newest tick */
    expect(mw_drv_step(&d, 2760u, 0u, &ps, 0u, MW_PH_NORMAL, 0u, &probe) == 1, "step(2760) builds a proposal");
    printf("    proposal: flags %u (INPUT_VALID %s), sample_age_ms %u\n", (unsigned)d.prop.flags,
           (d.prop.flags & MW_DRV_F_INPUT_VALID) ? "set" : "clear", (unsigned)d.prop.sample_age_ms);
    expect((d.prop.flags & MW_DRV_F_INPUT_VALID) == 0u, "a 1-tick-old sample is reported NOT valid");
    expect(d.prop.sample_age_ms == 1000000u, "sample_age_ms saturated at 1,000,000 (2760 - 2761 wrapped)");
    expect(d.prop.flags == 268u, "flags = 268 (the live value: PHONE|FACE|EYES, no INPUT_VALID)");

    printf("part 2: lib/mw_sim (host reference), highway_truck seed %llu, wheel moving the whole time\n",
           (unsigned long long)WORLD_SEED);
    sa = run_world(0, va, &q1a, &na);
    sb = run_world(1, vb, &q1b, &nb);
    printf("    arm A (untouched):   DRIVER_STALE x%u (first tick %u), first Q1_START %u\n", na, sa, q1a);
    printf("    arm B (one sample stamped %u at tick %u): DRIVER_STALE x%u (first tick %u), first Q1_START %u\n",
           T_INJECT + 1u, T_INJECT, nb, sb, q1b);
    printf("    arm B DRIVER_STALE values [%d,%d,%d,%d,...]\n", vb[0], vb[1], vb[2], vb[3]);
    expect(na == 0u && q1a == 0u, "arm A: no DRIVER_STALE, no question to T_END");
    expect(sb == T_INJECT, "arm B: DRIVER_STALE at exactly the injected proposal tick");
    expect(q1b == T_INJECT, "arm B: Q1_START in the same tick (a question while steering)");
    expect(vb[0] == 0 && vb[1] == 1000000 && vb[2] == 1 && vb[3] == 268,
           "arm B values = [0,1000000,1,268], the live signature");
    printf("%s: %d expectation(s) not met\n", fails ? "NOT REPRODUCED" : "REPRODUCED", fails);
    return fails ? 1 : 0;
}
