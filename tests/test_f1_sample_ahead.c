/* SPDX-License-Identifier: MIT
 * Regression test for finding F1 (docs/PHASE5_NOTES.md; reproducer tools/repro/drv_future_sample.c,
 * `make repro-drv-stale`). The reproducer turned into a test of the FIXED behaviour.
 *
 * F1: driver_detd stamps a wheel sample with the newest plant tick T, then, after a late wake-up,
 * steps the missed ticks T-n+1 .. T (n <= 20). A proposal tick t0 < T saw the sample as
 * (t0 - T) mod 2^32 ms old, i.e. about 4.3e9: INPUT_VALID clear, sample_age 1,000,000, and the core
 * raised DRIVER_STALE + Q1_START while the driver steered.
 * Fix (lib/mw_driver.c, sample_age()): a sample up to MW_DRV_AHEAD_MAX (50) ticks ahead is age 0,
 * as in arbiterd's RX_AHEAD_MAX rule; further ahead is another world (no usable sample, as before).
 *
 *   part 1  lib/mw_driver alone: the live case, the 50/51 window edge, ordinary ages unchanged,
 *           every driver_detd catch-up pattern (n = 2..20, every phase of the 10 ms proposal grid)
 *   part 2  lib/mw_sim, the smoke's world (highway_truck, seed 445397931): the injected sample stamped
 *           one tick ahead gives NO DRIVER_STALE and no question, and the whole run is byte-identical
 *           to the untouched run (core output, actuator command, events, accepted proposal)
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "mw_core.h"
#include "mw_driver.h"
#include "mw_plant.h"
#include "mw_sim.h"

static int g_checks, g_fail;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define WORLD_SEED  445397931ull
#define T_INJECT    2760u           /* a proposal tick (multiple of MW_DRV_PROP_MS) */
#define T_END       3500u
#define LIVE_FLAGS  (MW_DRV_F_SRC_PHONE | MW_DRV_F_FACE_SEEN | MW_DRV_F_EYES_OPEN)   /* 268 */

static mw_plant_state_t g_ps;

/* One proposal from a fresh driver layer: a sample at `stamp`, then a step at `tick`. */
static mw_driver_prop_t one(uint32_t stamp, uint32_t tick)
{
    mw_drv_t d;
    uint32_t probe = 0u;
    mw_drv_init(&d, 1u);
    mw_drv_wheel(&d, stamp, 12, MW_DRV_F_SRC_PHONE, -1, -1, 1u);
    (void)mw_drv_step(&d, tick, 0u, &g_ps, 0u, MW_PH_NORMAL, 0u, &probe);
    return d.prop;
}

static void part1(void)
{
    mw_driver_prop_t p;
    uint32_t bad = 0u, built = 0u;

    /* the live case: stamped 2761, stepped 2760 */
    p = one(2761u, 2760u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) != 0u, "stamp 2761, step 2760: INPUT_VALID set (flags %u)", (unsigned)p.flags);
    CHECK(p.sample_age_ms == 0u, "stamp 2761, step 2760: sample age 0 (got %u)", (unsigned)p.sample_age_ms);
    CHECK(p.flags == (LIVE_FLAGS | MW_DRV_F_INPUT_VALID), "flags = 269, the live 268 plus INPUT_VALID (got %u)",
          (unsigned)p.flags);

    /* the window edge, and across the 2^32 wrap */
    p = one(2760u + MW_DRV_AHEAD_MAX, 2760u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) != 0u && p.sample_age_ms == 0u, "50 ticks ahead: age 0, valid");
    p = one(2760u + MW_DRV_AHEAD_MAX + 1u, 2760u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) == 0u && p.sample_age_ms == 1000000u,
          "51 ticks ahead: another world, not valid, age 1,000,000 as before (got %u)", (unsigned)p.sample_age_ms);
    p = one(5u, 0xFFFFFFF0u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) != 0u && p.sample_age_ms == 0u, "21 ticks ahead across the tick wrap: age 0");
    p = one(0xFFFFFFF5u, 10u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) != 0u && p.sample_age_ms == 21u, "21 ticks old across the tick wrap: age 21");

    /* ordinary ages are unchanged */
    p = one(2760u, 2760u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) != 0u && p.sample_age_ms == 0u, "same tick: age 0");
    p = one(2560u, 2760u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) != 0u && p.sample_age_ms == 200u, "200 ms old: still fresh (stale > 200)");
    p = one(2559u, 2760u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) == 0u && p.sample_age_ms == 201u, "201 ms old: stale, age 201");
    p = one(0u, 2000000u);
    CHECK((p.flags & MW_DRV_F_INPUT_VALID) == 0u && p.sample_age_ms == 1000000u, "2,000,000 ms old: saturates at 1,000,000");
    {
        mw_drv_t d;
        uint32_t probe = 0u;
        mw_drv_init(&d, 1u);
        (void)mw_drv_step(&d, 2760u, 0u, &g_ps, 0u, MW_PH_NORMAL, 0u, &probe);
        CHECK((d.prop.flags & MW_DRV_F_INPUT_VALID) == 0u && d.prop.sample_age_ms == 1000000u, "no sample yet: not valid");
    }

    /* driver_detd's catch-up after a late wake-up: the line read in this loop is stamped T (the newest
     * plant tick), then the loop steps T-n+1 .. T. Every proposal built must carry valid input. */
    for (uint32_t n = 2u; n <= 20u; n++) {
        for (uint32_t T = 2700u; T < 2710u; T++) {
            mw_drv_t d;
            uint32_t probe = 0u;
            mw_drv_init(&d, 1u);
            mw_drv_wheel(&d, T - n, 10, MW_DRV_F_SRC_PHONE, -1, -1, 1u);
            (void)mw_drv_step(&d, T - n, 0u, &g_ps, 0u, MW_PH_NORMAL, 0u, &probe);
            mw_drv_wheel(&d, T, 12, MW_DRV_F_SRC_PHONE, -1, -1, 2u);
            for (uint32_t t = T - n + 1u; t != T + 1u; t++) {
                if (mw_drv_step(&d, t, 0u, &g_ps, 0u, MW_PH_NORMAL, 0u, &probe) == 1) {
                    built++;
                    bad += ((d.prop.flags & MW_DRV_F_INPUT_VALID) == 0u || d.prop.sample_age_ms != 0u) ? 1u : 0u;
                }
            }
        }
    }
    CHECK(built > 0u && bad == 0u, "catch-up n = 2..20, 10 grid phases: %u proposals, %u without valid input", built, bad);
    printf("  part 1: catch-up patterns gave %u proposals, %u invalid\n", built, bad);
}

static int32_t wheel_at(uint32_t tick)     /* natural motion, like qnx_phase3_drive.py */
{
    const double s = (double)tick / 1000.0;
    return (int32_t)(60.0 * sin(2.0 * 3.14159265 * 0.31 * s) + 25.0 * sin(2.0 * 3.14159265 * 0.9 * s + 1.0));
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ b[i]) * 0x100000001B3ull;
    }
    return h;
}

static uint32_t g_age[2][T_END];   /* accepted proposal's sample_age_ms per tick, per arm */

/* The host reference to T_END. inject: at T_INJECT the phone line is stamped one tick ahead, as
 * driver_detd's catch-up does (same value, same seq; only the stamp differs). Returns a hash of every
 * tick's core output, actuator command, events and accepted driver proposal with its sample_age_ms
 * masked; the sample ages are kept in g_age[inject] (the stamp itself differs by one tick). */
static uint64_t run_world(int inject, uint32_t *n_stale, uint32_t *q1_tick)
{
    static mw_sim_t s;
    mw_driver_prop_t dp;
    uint64_t h = 0xCBF29CE484222325ull;
    uint32_t seq = 0u;
    *n_stale = 0u;
    *q1_tick = 0u;
    mw_sim_init(&s, MW_SCN_HIGHWAY_TRUCK, WORLD_SEED);
    while (s.tick < T_END) {
        const uint32_t t = s.tick;
        if (t % 20u == 0u) {                        /* a phone line every 20 ms */
            if (inject != 0 && t == T_INJECT) {
                s.input_src = MW_DRV_F_SRC_PHONE;
                mw_drv_wheel(&s.drv, t + 1u, wheel_at(t), MW_DRV_F_SRC_PHONE, -1, -1, ++seq);
            } else {
                mw_sim_wheel(&s, wheel_at(t), MW_DRV_F_SRC_PHONE, -1, -1, ++seq);
            }
        }
        mw_sim_step(&s);
        *n_stale += ((s.events & MW_EV_DRIVER_STALE) != 0u) ? 1u : 0u;
        if ((s.events & MW_EV_Q1_START) != 0u && *q1_tick == 0u) {
            *q1_tick = t;
        }
        h = fnv(h, &t, sizeof t);
        h = fnv(h, &s.arb.out, sizeof s.arb.out);
        h = fnv(h, &s.act, sizeof s.act);
        h = fnv(h, &s.events, sizeof s.events);
        dp = s.dprop;
        g_age[inject != 0][t] = dp.sample_age_ms;
        dp.sample_age_ms = 0u;
        h = fnv(h, &dp, sizeof dp);
    }
    return h;
}

static void part2(void)
{
    uint32_t na, nb, qa, qb;
    const uint64_t ha = run_world(0, &na, &qa);
    const uint64_t hb = run_world(1, &nb, &qb);
    uint32_t n_diff = 0u, first = 0u, last = 0u, other = 0u;
    for (uint32_t t = 0u; t < T_END; t++) {
        if (g_age[0][t] != g_age[1][t]) {
            first = (n_diff == 0u) ? t : first;
            last = t;
            n_diff++;
            other += (g_age[0][t] != g_age[1][t] + 1u) ? 1u : 0u;
        }
    }
    printf("  part 2: arm A (untouched) DRIVER_STALE x%u, Q1 %u; arm B (stamp %u at tick %u) DRIVER_STALE x%u, Q1 %u\n",
           na, qa, T_INJECT + 1u, T_INJECT, nb, qb);
    printf("          run hash A %016llx, B %016llx\n", (unsigned long long)ha, (unsigned long long)hb);
    CHECK(na == 0u && qa == 0u, "arm A: no DRIVER_STALE, no question to T_END");
    CHECK(nb == 0u && qb == 0u, "arm B: no DRIVER_STALE, no question to T_END (F1 raised both at %u)", T_INJECT);
    printf("          sample_age_ms differs on %u ticks (%u..%u), always by exactly 1 ms: %s\n", n_diff, first, last,
           (other == 0u) ? "yes" : "NO");
    CHECK(ha == hb, "arm B equals arm A byte for byte on every tick (core output, command, events, proposal "
          "apart from its sample age)");
    CHECK(n_diff == MW_DRV_PROP_MS && first == T_INJECT + MW_DRV_PROP_MS && other == 0u,
          "the sample ages differ only for the one proposal after the stamp (2770: 9 ms, not 10)");
}

int main(void)
{
    memset(&g_ps, 0, sizeof g_ps);
    part1();
    part2();
    printf("f1 sample-ahead tests: %d checks, %d failed\n", g_checks, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
