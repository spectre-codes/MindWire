/* SPDX-License-Identifier: MIT
 * Host tests for lib/mw_plant.c, plus one closed loop with the core:
 * a frozen driver in highway_truck. Run: make plant-test
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mw_core.h"
#include "mw_plant.h"
#include "mw_arbiter.h"

static int g_fail = 0, g_checks = 0;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static mw_actuate_t cmd_driver(int32_t rw_urad, int32_t hw_mrad, uint32_t flags)
{
    mw_actuate_t c;
    memset(&c, 0, sizeof c);
    c.hdr.type = MW_MSG_ACTUATE;
    c.hdr.version = MW_WIRE_VERSION;
    c.authority = MW_AUTH_DRIVER;
    c.road_wheel_urad = rw_urad;
    c.twin_hand_wheel_mrad = hw_mrad;
    c.twin_flags = flags;
    return c;
}

#define ALL_OK (MW_DRV_F_INPUT_VALID | MW_DRV_F_EYES_OPEN | MW_DRV_F_FACE_SEEN)

static void test_drift_and_speed(void)
{
    static mw_plant_t p;
    mw_actuate_t c = cmd_driver(0, 0, ALL_OK);
    mw_plant_init(&p, MW_SCN_STRAIGHT, 42u);
    for (int i = 0; i < 10000; i++) {
        mw_plant_step(&p, &c);
    }
    CHECK(p.ego.d < 3.5 - 1.0, "frozen wheel drifts toward the shoulder (d %.2f m after 10 s)", p.ego.d);
    CHECK(fabs(p.ego.v - 30.556) < 1e-6, "zero pedal holds speed (%.3f)", p.ego.v);
    CHECK(fabs(p.twin.d - p.ego.d) < 1e-9, "twin and ego see the same road");
    printf("  frozen wheel on a straight: drifted %.2f m in 10 s\n", 3.5 - p.ego.d);
}

static void test_curve_follow(void)
{
    static mw_plant_t p;
    double worst = 0.0;
    mw_plant_init(&p, MW_SCN_CURVE, 1u);
    p.crown = 0.0;
    for (int i = 0; i < 120000; i++) {
        double k = mw_plant_curvature(&p, p.ego.s);
        double e = p.ego.d - 3.5;
        double rw = 2.85 * k + 2.85 * (-0.5 * e - 1.5 * p.ego.v * sin(p.ego.psi)) / (p.ego.v * p.ego.v);
        mw_actuate_t c = cmd_driver((int32_t)lround(rw * 1e6), 0, ALL_OK);
        p.gust = 0.0;
        mw_plant_step(&p, &c);
        worst = (fabs(e) > worst) ? fabs(e) : worst;
    }
    CHECK(worst < 0.15, "a lane keeper follows the curves within 15 cm (%.3f m)", worst);
    CHECK((p.ego.status & MW_VEH_S_CRASHED) == 0u, "no crash on the curve course");
}

static void test_twin_and_faults(void)
{
    static mw_plant_t p;
    mw_actuate_t c = cmd_driver(0, 0, MW_DRV_F_EYES_OPEN | MW_DRV_F_FACE_SEEN);   /* no input arriving */
    mw_plant_init(&p, MW_SCN_STRAIGHT, 3u);
    for (int i = 0; i < 2900; i++) {
        mw_plant_step(&p, &c);
    }
    CHECK(!(p.twin_checks & MW_TWIN_EDSS) && !(p.twin_checks & MW_TWIN_HANDS), "hands check fails, EDSS not yet");
    for (int i = 0; i < 200; i++) {
        mw_plant_step(&p, &c);
    }
    CHECK(p.twin_checks & MW_TWIN_EDSS, "3 s of a failed check starts the twin's EDSS");
    for (int i = 0; i < 20000; i++) {
        mw_plant_step(&p, &c);
    }
    CHECK((p.twin.status & MW_VEH_S_STOPPED) && (p.twin.status & MW_VEH_S_HAZARDS) && fabs(p.twin.d - 3.5) < 0.5,
          "twin stops in its lane with hazards (d %.2f)", p.twin.d);

    mw_plant_init(&p, MW_SCN_STRAIGHT, 3u);
    c = cmd_driver(0, 0, ALL_OK);
    mw_plant_step(&p, &c);
    for (int i = 0; i < 3000; i++) {
        mw_plant_step(&p, NULL);                  /* arbiter silent */
    }
    CHECK(p.ego.v < 30.556 - 3.0 && fabs(p.ego.d - 3.5) < 0.3, "silent arbiter: plant holds the lane and brakes");

    mw_plant_init(&p, MW_SCN_STRAIGHT, 3u);
    p.tgt[0].s = p.ego.s + 3.0;
    p.tgt[0].d = p.ego.d;
    mw_plant_step(&p, &c);
    CHECK(p.ego.status & MW_VEH_S_CRASHED, "overlap with a target is a crash");
}

/* Closed loop, highway_truck: alert lane keeping for 12 s, then the driver
 * freezes (eyes open, hands on, input arriving); the score drops 2 s later.
 * The twin drifts into the truck; MINDWIRE waits for the truck, then takes
 * the car to the shoulder. */
static void test_loop_truck(void)
{
    static mw_plant_t p;
    static mw_arb_t a;
    mw_plant_state_t ps;
    mw_driver_prop_t dp;
    mw_actuate_t act;
    int32_t hw = 0, hw_prev = 0;
    uint32_t t_rmf = 0u, t_twin_crash = 0u, rejects_wait = 0u, lc_ok = 0u;
    mw_plant_init(&p, MW_SCN_HIGHWAY_TRUCK, 77u);
    mw_arb_init(&a, 5u);
    for (uint32_t t = 0; t < 80000u && !(a.out.phase == MW_PH_RMF_STOPPED); t++) {
        mw_plant_publish(&p, &ps);
        if (t < 12000u) {                         /* alert: a lane keeper on lane 1 */
            double e = ps.ego.d_mm / 1000.0 - 3.5, v = ps.ego.speed_mm_s / 1000.0;
            double rw = 2.85 * ps.road.curv_upm[0] * 1e-6 + 2.85 * (-0.6 * e - 1.5 * v * ps.ego.heading_urad * 1e-6) / (v * v);
            hw = (int32_t)lround(rw * 15.0 * 1000.0);
        } else if (t % 100u == 0u) {              /* frozen: a passive grip lets the wheel recentre */
            hw = hw * 94 / 100;
        }
        memset(&dp, 0, sizeof dp);
        dp.hdr.type = MW_MSG_DRIVER_PROP;
        dp.hdr.version = MW_WIRE_VERSION;
        dp.hand_wheel_mrad = hw;
        dp.hand_wheel_rate_mrad_s = (hw - hw_prev) * 1000;
        dp.mind_score_pm = (t < 14000u) ? 900 : 100;
        dp.flags = MW_DRV_F_INPUT_VALID | MW_DRV_F_SCORE_VALID | MW_DRV_F_EYES_OPEN | MW_DRV_F_FACE_SEEN | MW_DRV_F_SRC_SYNTH;
        hw_prev = hw;
        mw_arb_step(&a, t, (uint32_t)rand(), &ps, &dp, 0u, 1u, NULL, MW_AGE_NONE, 0u, p.t_ns, &act);
        mw_plant_step(&p, &act);
        if (a.events & MW_EV_RMF_START) t_rmf = t;
        if (getenv("MW_DEBUG") && (a.events & (MW_EV_RMF_START | MW_EV_LC_ALLOWED | MW_EV_LC_APPROVED)))
            printf("  dbg t=%u ev=0x%x ego v=%.1f lane d=%d truck ds=%.1f rear=%d\n", t, a.events, p.ego.v,
                   ps.ego.d_mm, p.tgt[0].s - p.ego.s, a.out.rear_decel_req_mm_s2);
        if (!t_twin_crash && (p.twin.status & MW_VEH_S_CRASHED)) t_twin_crash = t;
        if (a.out.phase == MW_PH_RMF_HOLD && a.out.lc_countdown_ms == 0u && t_rmf &&
            a.out.rear_decel_req_mm_s2 > MW_R79_RMF_REAR_DECEL_MAX_MM_S2) rejects_wait++;
        if (a.events & MW_EV_LC_APPROVED) lc_ok++;
        CHECK(!(p.ego.status & MW_VEH_S_CRASHED), "MINDWIRE car crashed at %u ms", t);
        if (p.ego.status & MW_VEH_S_CRASHED) break;
    }
    CHECK(t_twin_crash != 0u && t_twin_crash > 12000u, "the red twin drifts into the truck (%u ms)", t_twin_crash);
    CHECK(t_rmf != 0u, "MINDWIRE intervened");
    CHECK(rejects_wait > 0u, "the rear rule held the lane change while the truck was alongside");
    CHECK(lc_ok == 2u, "two lane changes after the truck passed (%u)", lc_ok);
    CHECK(a.out.phase == MW_PH_RMF_STOPPED && (p.ego.status & MW_VEH_S_ON_SHOULDER), "stopped on the shoulder");
    printf("  truck loop: freeze 12.0 s, twin crash %.1f s, RMF %.1f s, blocked by truck %.1f s, stopped %.1f s\n",
           t_twin_crash / 1000.0, t_rmf / 1000.0, rejects_wait / 1000.0, p.tick / 1000.0);
}

int main(void)
{
    srand(1u);
    test_drift_and_speed();
    test_curve_follow();
    test_twin_and_faults();
    test_loop_truck();
    printf("%s: %d checks, %d failed\n", g_fail ? "plant tests FAILED" : "plant tests OK", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
