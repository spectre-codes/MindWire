/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2: native self-test of the proof library (NOT a proof).
 * Drives the unmodified core from mw_core_init over random traces (tick += 1) and evaluates every
 * per-tick property, every history property and the invariants S and J on each tick, exactly as the
 * CBMC harnesses state them. Purpose: catch a wrong spec before spending CBMC time on it, and show
 * the deep phases are reached (so the predicates are exercised, not vacuous).
 *   gcc -std=c11 -O2 -Iinclude -Iproofs proofs/selftest.c proofs/mw_proof.c core/mw_core.c
 *   ./selftest [ticks] [seed]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mw_proof.h"

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 32);
}
static int32_t rr(int32_t lo, int32_t hi)
{
    return lo + (int32_t)(rnd() % (uint32_t)(hi - lo + 1));
}

enum { R_GARBAGE, R_NO_DRIVER, R_ALERT, R_GESTURE, R_SLOW, R_N };

static void gen(mw_core_in_t *in, uint32_t tick, int regime, int32_t *hw, int32_t *d, int32_t *v)
{
    uint32_t i;
    if (regime == R_GARBAGE) {
        unsigned char *p = (unsigned char *)in;
        for (i = 0u; i < sizeof *in; i++) {
            p[i] = (unsigned char)rnd();
        }
        in->tick = tick;
        return;
    }
    memset(in, 0, sizeof *in);
    in->tick = tick;
    in->rand32 = rnd();
    *d = mwp_clamp_i32(*d + rr(-40, 40), -4500, 8000);
    *v = mwp_clamp_i32(*v + rr(-30, 30), 0, 40000);
    in->ego.s_mm = (int64_t)tick * 30;
    in->ego.d_mm = *d;
    in->ego.heading_urad = rr(-20000, 20000);
    in->ego.speed_mm_s = *v;
    in->road.lane_width_mm = 3500;
    in->road.shoulder_width_mm = 3000;
    in->road.n_lanes = rr(1, 3);
    in->road.shoulder_ok_mm = (rnd() % 8u) ? 500000 : 0;
    in->road.curv_upm[0] = rr(-300, 300);
    in->n_targets = rnd() % 4u;
    for (i = 0u; i < in->n_targets; i++) {
        in->targets[i].s_mm = in->ego.s_mm + rr(-60000, 60000);
        in->targets[i].d_mm = rr(-1, 2) * 3500;
        in->targets[i].speed_mm_s = rr(15000, 35000);
        in->targets[i].length_mm = 4500;
        in->targets[i].width_mm = 1800;
    }
    in->driver.hdr.type = (uint16_t)MW_MSG_DRIVER_PROP;
    in->driver.hdr.version = (uint16_t)MW_WIRE_VERSION;
    in->driver.flags = MW_DRV_F_INPUT_VALID | MW_DRV_F_SCORE_VALID | MW_DRV_F_SRC_PHONE;
    in->driver_alive = 1u;
    in->driver.mind_score_pm = (regime == R_ALERT) ? rr(0, 1000) : 900;
    if (regime == R_NO_DRIVER) {
        in->driver_age_ms = MW_AGE_NONE;
    } else if (regime == R_GESTURE) {
        in->driver.hand_wheel_rate_mrad_s = 400;
        *hw = mwp_clamp_i32(*hw + 1, -9000, 9000);
    } else if (regime == R_SLOW) {
        in->driver.hand_wheel_rate_mrad_s = ((tick / 4000u) & 1u) ? 90 : -90;
        *hw = mwp_clamp_i32(*hw + (((tick / 4000u) & 1u) ? 1 : -1) * (int32_t)((tick % 11u) == 0u), -9000, 9000);
    } else {
        in->driver.hand_wheel_rate_mrad_s = rr(-3000, 3000);
        *hw = mwp_clamp_i32(*hw + in->driver.hand_wheel_rate_mrad_s / 1000, -9000, 9000);
    }
    in->driver.hand_wheel_mrad = *hw;
    in->rescue.hdr.type = (uint16_t)MW_MSG_RESCUE_PROP;
    in->rescue.hdr.version = (uint16_t)MW_WIRE_VERSION;
    in->rescue.road_wheel_urad = rr(-3000, 3000);
    in->rescue.accel_mm_s2 = rr(-6000, 0);
    in->rescue.target_lane = rr(-1, 1);
    in->rescue.flags = MW_RSC_F_VALID | ((rnd() % 4u) ? MW_RSC_F_REQ_LC : 0u) | ((rnd() % 50u) ? 0u : MW_RSC_F_REQ_STOP);
    for (i = 0u; i < MW_PRED_N; i++) {
        in->rescue.pred_d_mm[i] = *d + rr(-200, 200);
        in->rescue.pred_sigma_mm[i] = 100;
    }
    in->rescue_age_ms = rnd() % 12u;
    in->rescue_alive = (rnd() % 1000u) ? 1u : 0u;
}

int main(int argc, char **argv)
{
    const uint32_t ticks = (argc > 1) ? (uint32_t)strtoul(argv[1], 0, 10) : 2000000u;
    static mw_core_state_t st, pre;
    static mw_core_in_t in;
    mw_core_out_t out;
    mwp_ghost_t g, g2;
    uint32_t phases[7] = { 0 }, hb = 0u, rmf = 0u, lc = 0u, regime_end = 0u;
    int regime = R_NO_DRIVER;
    int32_t hw = 0, d = 0, v = 30000;
    uint32_t t0;
    if (argc > 2) {
        rng ^= strtoull(argv[2], 0, 10) * 0x2545F4914F6CDD1Dull;
    }
    t0 = rnd();
    mw_core_init(&st, rnd());
    mwp_ghost_init(&g, t0 - 1u);
    if (!mwp_state_sane(&st) || !mwp_inv(&st, &g)) {
        mwp_fail("base: S or J false after mw_core_init");
    }
    for (uint32_t k = 0u; k < ticks; k++) {
        if (k >= regime_end) {
            regime = (int)(rnd() % R_N);
            regime_end = k + 500u + rnd() % 12000u;
        }
        gen(&in, t0 + k, regime, &hw, &d, &v);
        pre = st;
        mw_core_step(&in, &st, &out);
        mwp_check_step(&pre, &in, &st, &out);
        mwp_ghost_step(&g, &in, &out, &g2);
        mwp_check_history(&pre, &g, &in, &st, &out, &g2);
        g = g2;
        phases[out.phase <= 6u ? out.phase : 0u]++;
        hb += (out.events & MW_EV_HANDBACK) ? 1u : 0u;
        rmf += (out.events & MW_EV_RMF_START) ? 1u : 0u;
        lc += (out.events & MW_EV_LC_APPROVED) ? 1u : 0u;
    }
    printf("selftest: %u ticks, %lu failed checks; RMF %u, LC approvals %u, handbacks %u\n",
           ticks, mwp_fail_count, rmf, lc, hb);
    printf("  phase ticks: N %u A1 %u A2 %u HOLD %u LC %u STOPPING %u STOPPED %u\n",
           phases[0], phases[1], phases[2], phases[3], phases[4], phases[5], phases[6]);
    return (mwp_fail_count == 0u && rmf > 0u && lc > 0u && hb > 0u && phases[6] > 0u) ? 0 : 1;
}
