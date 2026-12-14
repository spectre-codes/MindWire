/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5, finding F2 (docs/PHASE5_NOTES.md): reproducer on the UNMODIFIED core.
 *
 * P4 says: during an intervention, purposeful driver input held for MW_HANDBACK_HOLD_MS returns
 * authority to DRIVER within one more tick. The core's own definition (core/mw_core.c, "Purposeful
 * input"): a smooth gesture in one direction, >= 60 mrad from where it started, held for 300 ms.
 *
 * Scenario (open loop, core only, fixed plant inputs; tick += 1, 1 ms):
 *   0 ms      no driver input -> Q1, Q2 fail -> RMF at 5000 ms (FALLBACK, no rescue_aid)
 *   6000 ms   valid driver input at rest (hw 0, rate 0)
 *   [TWITCH]  6500 ms: one tick at +80 mrad/s (a 1 ms twitch, below the 120 mrad/s reversal band),
 *             then the wheel is held still at hw 0
 *   7500 ms   a slow, smooth gesture: rate R mrad/s, hw moves R/1000 mrad per ms, for 2000 ms
 * Cases:
 *   A  no twitch, gesture right at -100 mrad/s          (control: the core's definition accepts it)
 *   B  twitch,    gesture right at -100 mrad/s          (F2: never hands back)
 *   C  twitch,    gesture right at -200 mrad/s          (control: a fast reversal resets, then hands back)
 *   D  twitch,    gesture left  at +100 mrad/s          (control: same direction as the twitch)
 * Exit status: 0 when the observed behaviour matches the finding (B never hands back, A/C/D do).
 */
#include <stdio.h>
#include <string.h>
#include "mw_core.h"

static mw_core_state_t st;
static mw_core_in_t in;

static void plant(uint32_t tick)
{
    memset(&in, 0, sizeof in);
    in.tick = tick;
    in.ego.s_mm = (int64_t)tick * 25;
    in.ego.d_mm = 3500;                       /* centre of lane 1 */
    in.ego.speed_mm_s = 25000;
    in.road.lane_width_mm = 3500;
    in.road.shoulder_width_mm = 3000;
    in.road.n_lanes = 2;
    in.road.shoulder_ok_mm = 500000;
    in.driver_age_ms = MW_AGE_NONE;           /* no driver until 6000 ms */
    in.rescue_age_ms = MW_AGE_NONE;
}

static void driver(int32_t hw, int32_t rate)
{
    in.driver.hdr.type = (uint16_t)MW_MSG_DRIVER_PROP;
    in.driver.hdr.version = (uint16_t)MW_WIRE_VERSION;
    in.driver.hand_wheel_mrad = hw;
    in.driver.hand_wheel_rate_mrad_s = rate;
    in.driver.mind_score_pm = 900;
    in.driver.flags = MW_DRV_F_INPUT_VALID | MW_DRV_F_SCORE_VALID | MW_DRV_F_SRC_PHONE;
    in.driver_age_ms = 0u;
    in.driver_alive = 1u;
}

/* Returns the ms after the gesture start at which authority returned to DRIVER, or -1. */
static int run(const char *name, int twitch, int32_t rate)
{
    mw_core_out_t out;
    uint32_t t;
    uint32_t rmf_at = 0u;
    int handback = -1;
    int32_t hw = 0;
    mw_core_init(&st, 1u);
    for (t = 0u; t <= 9500u; t++) {
        plant(t);
        if (t >= 6000u && t < 7500u) {
            driver(0, (twitch && t == 6500u) ? 80 : 0);
        } else if (t >= 7500u) {
            hw = (rate * (int32_t)(t - 7500u)) / 1000;      /* smooth: R/1000 mrad per ms */
            driver(hw, rate);
        }
        mw_core_step(&in, &st, &out);
        if ((out.events & MW_EV_RMF_START) != 0u) {
            rmf_at = t;
        }
        if (t >= 7500u && handback < 0 && out.authority == MW_AUTH_DRIVER) {
            handback = (int)(t - 7500u);
        }
    }
    printf("%-58s RMF at %u ms; gesture %+5d mrad/s, %+5d mrad after 2000 ms: ", name, rmf_at, rate, hw);
    if (handback >= 0) {
        printf("handback %d ms after the gesture started\n", handback);
    } else {
        printf("NO handback (authority %u, gesture timer %u ms, anchor %d mrad)\n",
               st.authority, st.purposeful_ms, st.q_hw0_mrad);
    }
    return handback;
}

int main(void)
{
    const int a = run("A no twitch,   slow gesture right (control)", 0, -100);
    const int b = run("B twitch +80,  slow gesture right (F2)", 1, -100);
    const int c = run("C twitch +80,  fast gesture right (control)", 1, -200);
    const int d = run("D twitch +80,  slow gesture left (control)", 1, 100);
    const int match = (a >= 0) && (b < 0) && (c >= 0) && (d >= 0);
    printf("F2 %s: the same slow 200 mrad gesture that hands back from rest (A) never hands back after a "
           "1 ms twitch the other way (B)\n", match ? "REPRODUCED" : "NOT reproduced");
    return match ? 0 : 1;
}
