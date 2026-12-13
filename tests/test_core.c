/* SPDX-License-Identifier: MIT
 * Host unit tests for core/mw_core.c: validators, helpers, the steering
 * question, the R79 rescue, earned authority, AEB, and a randomised
 * property run that checks P1-P8 on every tick (a host-side stand-in for
 * the CBMC proofs, which come in Phase 5). Run: make core-test
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mw_units.h"
#include "mw_wire.h"
#include "mw_core.h"

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- A 1 ms kinematic car so tests can close the loop (tests may use doubles) ---- */
typedef struct car { double s, d, psi, v; } car_t;

static void car_step(car_t *c, int32_t rw_urad, int32_t accel, int32_t kappa_upm)
{
    const double dt = 0.001, L = MW_WHEELBASE_MM / 1000.0;
    double yaw = c->v * (rw_urad * 1e-6) / L;
    c->psi += (yaw - c->v * kappa_upm * 1e-6) * dt;
    c->d += c->v * sin(c->psi) * dt;
    c->s += c->v * dt;
    c->v += accel / 1000.0 * dt;
    if (c->v < 0.0) {
        c->v = 0.0;
    }
}

/* ---- Test world: 2 lanes + shoulder, ego at 110 km/h ---- */
#define LANE_W   3500
#define SH_W     3000
#define V110     30556

typedef struct sim {
    mw_core_in_t    in;
    mw_core_state_t st;
    mw_core_out_t   out;
    car_t           car;
    uint32_t        tick;
    int32_t         hw;            /* the scripted driver's wheel this tick */
    int32_t         hw_hist[10];   /* 10 ms of history for the rate */
    int32_t         score;
    uint32_t        drv_alive;
    uint32_t        input_ok;
    uint32_t        ev_all;        /* every event raised since the last clear */
    int32_t         kappa;
    int32_t         pedal_acc;     /* pm */
    int32_t         pedal_brk;     /* pm */
} sim_t;

static void sim_init(sim_t *s, int32_t d0_mm)
{
    memset(s, 0, sizeof *s);
    mw_core_init(&s->st, 12345u);
    s->car.d = d0_mm / 1000.0;
    s->car.v = V110 / 1000.0;
    s->score = 900;
    s->drv_alive = 1u;
    s->input_ok = 1u;
    s->in.road.lane_width_mm = LANE_W;
    s->in.road.shoulder_width_mm = SH_W;
    s->in.road.n_lanes = 2;
    s->in.road.shoulder_ok_mm = 5000000;
    s->in.road.speed_limit_mm_s = V110;
    s->in.rescue_age_ms = MW_AGE_NONE;
    s->in.rescue.hdr.type = MW_MSG_RESCUE_PROP;
    s->in.rescue.hdr.version = MW_WIRE_VERSION;
}

static void sim_driver_prop(sim_t *s)
{
    mw_driver_prop_t *p = &s->in.driver;
    memset(p, 0, sizeof *p);
    p->hdr.type = MW_MSG_DRIVER_PROP;
    p->hdr.version = MW_WIRE_VERSION;
    p->hand_wheel_mrad = s->hw;
    p->hand_wheel_rate_mrad_s = (s->hw - s->hw_hist[s->tick % 10u]) * 100;
    p->mind_score_pm = s->score;
    p->accel_pedal_pm = s->pedal_acc;
    p->brake_pedal_pm = s->pedal_brk;
    p->flags = MW_DRV_F_SCORE_VALID | MW_DRV_F_SRC_MOUSE | (s->input_ok ? MW_DRV_F_INPUT_VALID : 0u);
    s->hw_hist[s->tick % 10u] = s->hw;
    s->in.driver_age_ms = 0u;
    s->in.driver_alive = s->drv_alive;
}

static void sim_tick(sim_t *s)
{
    s->in.tick = s->tick;
    s->in.rand32 = (uint32_t)rand();
    s->in.ego.s_mm = (int64_t)llround(s->car.s * 1000.0);
    s->in.ego.d_mm = (int32_t)lround(s->car.d * 1000.0);
    s->in.ego.heading_urad = (int32_t)lround(s->car.psi * 1e6);
    s->in.ego.speed_mm_s = (int32_t)lround(s->car.v * 1000.0);
    for (unsigned i = 0; i < MW_CURV_N; i++) {
        s->in.road.curv_upm[i] = s->kappa;
    }
    sim_driver_prop(s);
    mw_core_step(&s->in, &s->st, &s->out);
    s->ev_all |= s->out.events;
    car_step(&s->car, s->out.road_wheel_urad, s->out.accel_mm_s2, s->kappa);
    s->in.ego.road_wheel_urad = s->out.road_wheel_urad;
    if (s->in.rescue_age_ms < MW_AGE_NONE) {
        s->in.rescue_age_ms++;
    }
    s->tick++;
}

static void sim_run(sim_t *s, uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        sim_tick(s);
    }
}

/* Run until an event bit appears (returns ms waited) or the limit passes (returns -1). */
static int sim_until(sim_t *s, uint32_t ev, uint32_t limit_ms)
{
    for (uint32_t i = 0; i < limit_ms; i++) {
        sim_tick(s);
        if ((s->out.events & ev) != 0u) {
            return (int)i;
        }
    }
    return -1;
}

/* A good classical rescue AI: lane-keeps toward a target lane and predicts
 * its own path with a constant-heading extrapolation. */
static void sim_ai(sim_t *s, int32_t rw, int32_t accel, int32_t target_lane, uint32_t flags)
{
    mw_rescue_prop_t *r = &s->in.rescue;
    const double vlat = s->car.v * sin(s->car.psi);
    static const double h[3] = { 0.1, 0.25, 0.5 };
    r->hdr.seq++;
    r->plan_seq++;
    r->road_wheel_urad = rw;
    r->accel_mm_s2 = accel;
    r->target_lane = target_lane;
    r->flags = MW_RSC_F_VALID | flags;
    for (unsigned i = 0; i < 3; i++) {
        r->pred_d_mm[i] = (int32_t)lround((s->car.d + vlat * h[i]) * 1000.0);
        r->pred_sigma_mm[i] = 200;
    }
    s->in.rescue_age_ms = 0u;
    s->in.rescue_alive = 1u;
}

/* ==== Tests ==== */

static void test_validators(void)
{
    mw_driver_prop_t d;
    mw_rescue_prop_t r;
    memset(&d, 0, sizeof d);
    d.hdr.type = MW_MSG_DRIVER_PROP;
    d.hdr.version = MW_WIRE_VERSION;
    d.flags = MW_DRV_F_INPUT_VALID | MW_DRV_F_SRC_PHONE;
    CHECK(mw_validate_driver_prop(&d) == MW_OK, "good driver prop");
    CHECK(mw_validate_driver_prop(NULL) == MW_E_TYPE, "NULL driver prop");
    d.hand_wheel_mrad = MW_HAND_WHEEL_MAX_MRAD + 1;
    CHECK(mw_validate_driver_prop(&d) == MW_E_RANGE, "hand wheel range");
    d.hand_wheel_mrad = -MW_HAND_WHEEL_MAX_MRAD;
    CHECK(mw_validate_driver_prop(&d) == MW_OK, "hand wheel at the limit");
    d.mind_score_pm = 1001;
    CHECK(mw_validate_driver_prop(&d) == MW_E_RANGE, "score range");
    d.mind_score_pm = 0;
    d.brake_pedal_pm = -1;
    CHECK(mw_validate_driver_prop(&d) == MW_E_RANGE, "pedal range");
    d.brake_pedal_pm = 0;
    d.flags |= MW_DRV_F_SRC_MOUSE;
    CHECK(mw_validate_driver_prop(&d) == MW_E_FLAGS, "two source bits");
    d.flags = 1u << 5;
    CHECK(mw_validate_driver_prop(&d) == MW_E_FLAGS, "unknown flag");
    d.flags = 0u;
    d.hdr.version = 2u;
    CHECK(mw_validate_driver_prop(&d) == MW_E_VERSION, "version");
    d.hdr.type = MW_MSG_RESCUE_PROP;
    CHECK(mw_validate_driver_prop(&d) == MW_E_TYPE, "type");

    memset(&r, 0, sizeof r);
    r.hdr.type = MW_MSG_RESCUE_PROP;
    r.hdr.version = MW_WIRE_VERSION;
    r.target_lane = MW_LANE_SHOULDER;
    CHECK(mw_validate_rescue_prop(&r, 2) == MW_OK, "good rescue prop");
    r.target_lane = 1;
    CHECK(mw_validate_rescue_prop(&r, 2) == MW_OK, "lane 1 of 2");
    r.target_lane = 2;
    CHECK(mw_validate_rescue_prop(&r, 2) == MW_E_LANE, "lane 2 of 2");
    r.target_lane = 0;
    CHECK(mw_validate_rescue_prop(&r, -7) == MW_E_LANE, "garbage n_lanes leaves only the shoulder");
    r.pred_sigma_mm[2] = -1;
    CHECK(mw_validate_rescue_prop(&r, 2) == MW_E_RANGE, "negative sigma");
    r.pred_sigma_mm[2] = 0;
    r.road_wheel_urad = MW_ROAD_WHEEL_MAX_URAD + 1;
    CHECK(mw_validate_rescue_prop(&r, 2) == MW_E_RANGE, "road wheel range");
    r.road_wheel_urad = 0;
    r.flags = 0x8u;
    CHECK(mw_validate_rescue_prop(&r, 2) == MW_E_FLAGS, "unknown rescue flag");
}

static void test_helpers(void)
{
    /* 30 m gap, rear at 30 m/s, ego at 20 m/s: 10^2 / (2 (30 - 4 - 2)) = 2.083 m/s^2 */
    CHECK(mw_rear_decel_required_mm_s2(30000, 30000, 20000) == 2083, "rear decel %d",
          mw_rear_decel_required_mm_s2(30000, 30000, 20000));
    CHECK(mw_rear_decel_required_mm_s2(-500, 25000, 25000) == INT32_MAX, "alongside saturates");
    CHECK(mw_rear_decel_required_mm_s2(5000, 50000, 10000) == INT32_MAX, "inside reaction distance");
    CHECK(mw_rear_decel_required_mm_s2(50000, 20000, 25000) == 0, "not closing");
    CHECK(mw_rear_decel_required_mm_s2(INT64_MIN, INT32_MIN, INT32_MAX) == INT32_MAX, "extremes");
    /* 30 m/s, 1 mrad road wheel: 900 * 0.001 / 2.85 = 0.3158 m/s^2 */
    CHECK(mw_lat_accel_mm_s2(30000, 1000, 0) == 315, "lat accel %d", mw_lat_accel_mm_s2(30000, 1000, 0));
    /* following a 1 km curve exactly adds nothing */
    CHECK(abs(mw_lat_accel_mm_s2(30000, 2850, 1000)) <= 1, "curve-following adds nothing");
    CHECK(mw_lat_accel_mm_s2(INT32_MIN, INT32_MAX, INT32_MIN) == INT32_MAX, "extremes saturate");
}

static void sim_warm(sim_t *s, int32_t d0_mm)
{
    sim_init(s, d0_mm);
    sim_run(s, 10500u);                          /* past the 10 s question refractory */
    s->ev_all = 0u;
}

/* Answer: react after react_ms, ease amp mrad toward the cue (or away) at 100 mrad/s. */
static uint32_t answer(sim_t *s, uint32_t pass_ev, uint32_t fail_ev, int32_t sign_flip, int react_ms, int32_t amp)
{
    const int32_t sg = ((s->out.cue == MW_CUE_LEFT) ? 1 : -1) * sign_flip;
    const int32_t hw0 = s->hw;
    for (int t = 0; t < 3500; t++) {
        int32_t ramp = (t > react_ms) ? (t - react_ms) / 10 : 0;
        s->hw = hw0 + sg * ((ramp < amp) ? ramp : amp);
        sim_tick(s);
        if (s->out.events & pass_ev) {
            return 1u;
        }
        if (s->out.events & fail_ev) {
            return 2u;
        }
    }
    return 0u;
}

static void test_question_pass(void)
{
    sim_t s;
    int w;
    sim_warm(&s, LANE_W);
    s.score = 100;
    w = sim_until(&s, MW_EV_Q1_START, 3000u);
    CHECK((w >= 990) && (w <= 1010), "Q1 after 1 s of low score (%d ms)", w);
    CHECK(s.out.cue != MW_CUE_NONE && (s.out.hmi & MW_HMI_CHIME), "cue and chime shown");
    CHECK(s.out.authority == MW_AUTH_DRIVER, "driver keeps authority while asked");
    s.score = 900;
    CHECK(answer(&s, MW_EV_Q1_PASS, MW_EV_Q1_FAIL, 1, 450, 30) == 1u, "alert answer passes");
    CHECK(s.out.phase == MW_PH_NORMAL && s.out.cue == MW_CUE_NONE, "back to NORMAL");
    CHECK(s.st.counters[MW_CNT_Q_PASSED] == 1u, "pass counted");
    /* a slow, late answer: 1.2 s reaction still passes */
    s.hw = 0;
    s.car.d = LANE_W / 1000.0;
    s.car.psi = 0.0;
    sim_run(&s, 10500u);
    s.score = 100;
    CHECK(sim_until(&s, MW_EV_Q1_START, 3000u) >= 0, "second question");
    s.score = 900;
    CHECK(answer(&s, MW_EV_Q1_PASS, MW_EV_Q1_FAIL, 1, 1200, 30) == 1u, "late answer passes");
}

static void test_question_fails(void)
{
    sim_t s;
    sim_warm(&s, LANE_W);
    s.score = 100;
    CHECK(sim_until(&s, MW_EV_Q1_START, 3000u) >= 0, "Q1");
    CHECK(answer(&s, MW_EV_Q1_PASS, MW_EV_Q1_FAIL, -1, 300, 80) == 2u, "wrong side fails");
    CHECK((s.st.q_started & 0xFFu) == 2u, "reason 2 wrong side (%u)", (unsigned)(s.st.q_started & 0xFFu));

    sim_warm(&s, LANE_W);
    s.score = 100;
    CHECK(sim_until(&s, MW_EV_Q1_START, 3000u) >= 0, "Q1");
    for (int t = 0; t < 3500 && !(s.out.events & (MW_EV_Q1_PASS | MW_EV_Q1_FAIL)); t++) {
        s.hw = (int32_t)lround(60.0 * sin(2.0 * 3.14159265358979 * 3.0 * t / 1000.0));   /* clonic 3 Hz */
        sim_tick(&s);
    }
    CHECK(s.out.events & MW_EV_Q1_FAIL, "clonic input fails");
    CHECK((s.st.q_started & 0xFFu) == 3u, "reason 3 oscillation (%u)", (unsigned)(s.st.q_started & 0xFFu));
}

/* Frozen driver, no rescue AI: two failed questions, then the fallback
 * takes the car to the shoulder under the R79 rules. */
static void test_frozen_rescue(void)
{
    sim_t s;
    uint32_t t_q1 = 0u, t_rmf = 0u, t_stop = 0u, lcs = 0u;
    int32_t worst_lat = 0, worst_decel = 0;
    sim_warm(&s, LANE_W);
    s.score = 100;
    CHECK(sim_until(&s, MW_EV_Q1_START, 3000u) >= 0, "Q1");
    t_q1 = s.tick - 1u;
    CHECK(sim_until(&s, MW_EV_Q1_FAIL, 4000u) >= 0, "Q1 fails");
    CHECK((s.st.q_started & 0xFFu) == 1u, "reason 1 no start");
    CHECK(sim_until(&s, MW_EV_Q2_START, 1000u) >= 0, "Q2 after the pause");
    CHECK(s.out.hmi & MW_HMI_VOICE_CHECKIN, "spoken check-in with Q2");
    CHECK(sim_until(&s, MW_EV_RMF_START, 8000u) >= 0, "intervention");
    t_rmf = s.tick - 1u;
    CHECK(s.ev_all & MW_EV_Q2_FAIL, "Q2 failed first");
    CHECK(t_rmf - t_q1 >= 5000u, "intervention >= 5 s after the first warning (%u ms)", t_rmf - t_q1);
    CHECK(s.out.authority == MW_AUTH_FALLBACK, "no AI: fallback");
    CHECK(s.out.body & MW_BODY_HAZARDS, "hazards on");
    for (uint32_t i = 0; i < 90000u && s.out.phase != MW_PH_RMF_STOPPED; i++) {
        sim_tick(&s);
        if (s.out.phase == MW_PH_RMF_LANE_CHANGE) {
            CHECK(s.tick - 1u - t_rmf >= MW_R79_RMF_LC_DELAY_MS, "P6: lane change inside 5 s");
            worst_lat = (abs(s.out.lc_lat_accel_mm_s2) > worst_lat) ? abs(s.out.lc_lat_accel_mm_s2) : worst_lat;
        }
        if (s.out.events & MW_EV_LC_APPROVED) {
            lcs++;
        }
        if (!s.out.aeb_active && -s.out.accel_mm_s2 > worst_decel) {
            worst_decel = -s.out.accel_mm_s2;
        }
        if (s.out.events & MW_EV_STOPPED) {
            t_stop = s.tick;
        }
    }
    CHECK(s.out.phase == MW_PH_RMF_STOPPED && t_stop != 0u, "stopped");
    CHECK(lcs == 2u, "two lane changes: lane 1 -> lane 0 -> shoulder (%u)", lcs);
    CHECK(worst_lat <= 500, "fallback lane change <= 0.5 m/s^2 extra (%d)", worst_lat);
    CHECK(worst_decel <= MW_RMF_DECEL_NOMINAL_MM_S2, "planned braking <= 2.5 m/s^2 (%d)", worst_decel);
    CHECK(fabs(s.car.d * 1000.0 + (LANE_W + SH_W) / 2.0) < 400.0, "on the shoulder centre (d = %.0f mm)",
          s.car.d * 1000.0);
    CHECK((s.out.body & (MW_BODY_HAZARDS | MW_BODY_ECALL | MW_BODY_UNLOCK | MW_BODY_PARK)) ==
          (MW_BODY_HAZARDS | MW_BODY_ECALL | MW_BODY_UNLOCK | MW_BODY_PARK), "stopped body flags");
    printf("  frozen driver: Q1 -> RMF %u ms, RMF -> stop %.1f s, lane changes %u, worst LC lat %d mm/s2\n",
           t_rmf - t_q1, (t_stop - t_rmf) / 1000.0, lcs, worst_lat);
}

static void to_rmf(sim_t *s)
{
    sim_warm(s, LANE_W);
    s->score = 100;
    (void)sim_until(s, MW_EV_RMF_START, 12000u);
}

static void test_input_loss(void)
{
    sim_t s;
    sim_warm(&s, LANE_W);
    s.input_ok = 0u;
    sim_tick(&s);
    CHECK((s.out.events & (MW_EV_DRIVER_STALE | MW_EV_Q1_START)) == (MW_EV_DRIVER_STALE | MW_EV_Q1_START),
          "lost input: DRIVER_STALE and Q1 at once");
    CHECK(sim_until(&s, MW_EV_RMF_START, 8000u) >= 4900, "lost input = no answer: intervention after >= 5 s");
    sim_warm(&s, LANE_W);
    s.drv_alive = 0u;
    sim_tick(&s);
    CHECK(s.out.events & MW_EV_DRIVER_STALE, "driver_detd gone counts as lost input");
}

static void test_handback(void)
{
    sim_t s;
    int t0 = -1, got = -1;
    to_rmf(&s);
    CHECK(s.out.phase == MW_PH_RMF_HOLD, "in the intervention");
    /* involuntary input must not hand back: clonic jerks and a stuck pedal, 5 s */
    for (int t = 0; t < 5000; t++) {
        s.hw = (int32_t)lround(80.0 * sin(2.0 * 3.14159265358979 * 3.0 * t / 1000.0));
        s.pedal_acc = 1000;
        sim_tick(&s);
        CHECK(!(s.out.events & MW_EV_HANDBACK), "clonic input handed back at %d ms", t);
        if (s.out.events & MW_EV_HANDBACK) {
            break;
        }
    }
    CHECK(s.out.authority != MW_AUTH_DRIVER, "still in the rescue after jerks");
    s.hw = 0;
    s.pedal_acc = 0;
    sim_run(&s, 200u);
    /* purposeful: ease 120 mrad at 300 mrad/s and hold (P4) */
    for (int t = 0; t < 1500 && got < 0; t++) {
        s.hw = (t * 3 / 10 < 120) ? t * 3 / 10 : 120;
        sim_tick(&s);
        if (t0 < 0 && s.st.purposeful_ms > 0u) {
            t0 = t;
        }
        if (s.out.events & MW_EV_HANDBACK) {
            got = t;
        }
    }
    CHECK(got >= 0 && s.out.authority == MW_AUTH_DRIVER, "purposeful input hands back");
    CHECK(got - t0 <= (int)MW_HANDBACK_HOLD_MS, "P4: handback %d ms after the gesture began", got - t0);
}

static void test_aeb_and_p5(void)
{
    sim_t s;
    sim_warm(&s, LANE_W);
    s.pedal_brk = 1000;
    s.in.n_targets = 0u;
    sim_tick(&s);
    CHECK(s.out.accel_mm_s2 == -MW_R79_RMF_DECEL_MAX_MM_S2 && !s.out.aeb_active,
          "P5: full brake pedal without a predicted collision stops at 4 m/s^2 (%d)", s.out.accel_mm_s2);
    s.pedal_brk = 0;
    s.in.n_targets = 1u;
    s.in.targets[0].s_mm = (int64_t)llround(s.car.s * 1000.0) + 40000;
    s.in.targets[0].d_mm = LANE_W;
    s.in.targets[0].speed_mm_s = 0;
    s.in.targets[0].length_mm = 4500;
    s.in.targets[0].width_mm = 1800;
    s.in.targets[0].kind = MW_TGT_CAR;
    sim_tick(&s);
    CHECK(s.out.aeb_active == 1u && s.out.accel_mm_s2 < -MW_R79_RMF_DECEL_MAX_MM_S2,
          "AEB brakes past 4 m/s^2 for a stopped car 1.2 s ahead (%d)", s.out.accel_mm_s2);
    CHECK(s.out.accel_mm_s2 >= -MW_AEB_DECEL_MAX_MM_S2, "AEB within 9 m/s^2");
}

/* Test AI: lane-keeps on its target lane centre (gentle PD, curvature 0). */
static void ai_drive(sim_t *s, int32_t target_lane, uint32_t flags, int32_t accel)
{
    const double c = (target_lane < 0) ? -(LANE_W + SH_W) / 2000.0 : target_lane * LANE_W / 1000.0;
    const double vlat = s->car.v * sin(s->car.psi);
    double v = (s->car.v < 3.0) ? 3.0 : s->car.v;
    double a = -0.5 * (s->car.d - c) - 1.3 * vlat;
    a = (a > 0.4) ? 0.4 : ((a < -0.4) ? -0.4 : a);
    sim_ai(s, (int32_t)lround(a * 2.85 / (v * v) * 1e6), accel, target_lane, flags);
}

static int32_t lane_now(const sim_t *s)
{
    double d = s->car.d * 1000.0;
    return (d < -LANE_W / 2.0) ? -1 : (int32_t)((d + LANE_W / 2.0) / LANE_W);
}

static void test_rescue_ai(void)
{
    sim_t s;
    uint32_t rmf = 0u;
    /* good AI: holds authority, then loses it the tick it dies */
    sim_warm(&s, LANE_W);
    s.score = 100;
    for (int i = 0; i < 12000 && !(s.out.events & MW_EV_RMF_START); i++) {
        ai_drive(&s, lane_now(&s), 0u, -2000);
        sim_tick(&s);
    }
    CHECK(s.out.authority == MW_AUTH_RESCUE, "trusted AI drives the rescue");
    for (int i = 0; i < 2000; i++) {
        ai_drive(&s, lane_now(&s), 0u, -2000);
        sim_tick(&s);
    }
    CHECK(s.out.authority == MW_AUTH_RESCUE && s.out.ai_trust_pm > MW_AI_TRUST_INIT_PM,
          "accurate predictions earn trust (%d)", s.out.ai_trust_pm);
    s.in.rescue_alive = 0u;
    sim_tick(&s);
    CHECK((s.out.events & MW_EV_AI_GONE) && s.out.authority == MW_AUTH_FALLBACK, "AI killed: fallback same tick");

    /* frozen AI: stale after 50 ms */
    to_rmf(&s);
    for (int i = 0; i < 3000; i++) {
        ai_drive(&s, lane_now(&s), 0u, -2000);
        sim_tick(&s);
    }
    CHECK(s.out.authority == MW_AUTH_RESCUE, "AI restored after warm-up (%u)", s.out.authority);
    int stale = sim_until(&s, MW_EV_AI_STALE, 200u);
    CHECK(stale >= 48 && stale <= 52 && s.out.authority == MW_AUTH_FALLBACK, "AI frozen: stale at 50 ms (%d)", stale);

    /* early lane-change request: rejected and demoted */
    sim_warm(&s, LANE_W);
    s.score = 100;
    for (int i = 0; i < 12000 && !(s.out.events & MW_EV_RMF_START); i++) {
        ai_drive(&s, lane_now(&s), 0u, -2000);
        sim_tick(&s);
    }
    rmf = s.tick - 1u;
    ai_drive(&s, 0, MW_RSC_F_REQ_LC, -2000);
    sim_tick(&s);
    CHECK((s.out.events & MW_EV_LC_REJECT_EARLY) && (s.out.events & MW_EV_AI_DEMOTED) &&
          s.out.authority == MW_AUTH_FALLBACK, "early lane change: rejected, AI demoted");
    (void)rmf;
}

/* True once the intervention is past its 5 s no-lane-change window. */
static int is_req_time(const sim_t *s)
{
    return (s->st.phase >= MW_PH_RMF_HOLD) && (s->st.phase <= MW_PH_RMF_STOPPING) &&
           ((s->tick - s->st.rmf_t0) >= MW_R79_RMF_LC_DELAY_MS + 100u);
}

/* The truck: the AI "sees" a gap beside a truck in lane 0. The rear rule
 * rejects the lane change and the AI loses the wheel. */
static void test_hallucinated_gap(void)
{
    sim_t s;
    uint32_t rmf, got = 0u, waited_ok = 1u, lc = 0u;
    sim_warm(&s, LANE_W);
    s.score = 100;
    s.in.n_targets = 1u;
    s.in.targets[0].d_mm = 0;
    s.in.targets[0].length_mm = 16500;
    s.in.targets[0].width_mm = 2550;
    s.in.targets[0].kind = MW_TGT_TRUCK;
    for (int i = 0; i < 20000 && !got; i++) {
        s.in.targets[0].s_mm = (int64_t)llround(s.car.s * 1000.0) - 2000;   /* alongside, slightly behind */
        s.in.targets[0].speed_mm_s = (int32_t)lround(s.car.v * 1000.0);
        if (s.out.events & MW_EV_RMF_START) {
            rmf = s.tick - 1u;
            (void)rmf;
        }
        ai_drive(&s, (is_req_time(&s)) ? 0 : 1, is_req_time(&s) ? MW_RSC_F_REQ_LC : 0u, -2000);
        sim_tick(&s);
        if (s.out.events & MW_EV_LC_REJECT_REAR) {
            got = 1u;
            CHECK((s.out.events & MW_EV_AI_DEMOTED) && s.out.authority == MW_AUTH_FALLBACK,
                  "imagined gap: AI demoted to fallback");
        }
    }
    CHECK(got, "lane change beside the truck rejected");
    for (int i = 0; i < 3000; i++) {             /* the fallback waits while the truck is alongside */
        s.in.targets[0].s_mm = (int64_t)llround(s.car.s * 1000.0) - 2000;
        s.in.targets[0].speed_mm_s = (int32_t)lround(s.car.v * 1000.0);
        sim_tick(&s);
        waited_ok &= (s.out.phase != MW_PH_RMF_LANE_CHANGE) ? 1u : 0u;
    }
    CHECK(waited_ok && s.out.rear_decel_req_mm_s2 == INT32_MAX, "no lane change into the truck (rear %d)",
          s.out.rear_decel_req_mm_s2);
    s.in.n_targets = 0u;                         /* the truck has gone */
    for (int i = 0; i < 2000 && !lc; i++) {
        sim_tick(&s);
        lc = (s.out.events & MW_EV_LC_APPROVED) ? 1u : 0u;
    }
    CHECK(lc, "lane change approved once the lane is clear");
}

/* ==== Randomised property run (P1-P3, P5-P8 on every tick) ==== */

static uint64_t g_rng = 0x2545F4914F6CDD1DULL;

static uint32_t rnd(void)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return (uint32_t)((g_rng * 0x2545F4914F6CDD1DULL) >> 32);
}

static int32_t rnd_in(int32_t lo, int32_t hi)
{
    return lo + (int32_t)(rnd() % (uint32_t)(hi - lo + 1));
}

/* Mostly plausible, sometimes any 32-bit value. */
static int32_t rnd_field(int32_t lo, int32_t hi, uint32_t garbage_pct)
{
    return ((rnd() % 100u) < garbage_pct) ? (int32_t)rnd() : rnd_in(lo, hi);
}

static int64_t iabs(int64_t x)
{
    return (x < 0) ? -x : x;
}

static int driver_fields_ok(const mw_driver_prop_t *p)
{
    uint32_t s = p->flags & 0x0F00u;
    return p->hdr.type == MW_MSG_DRIVER_PROP && p->hdr.version == MW_WIRE_VERSION &&
           iabs(p->hand_wheel_mrad) <= MW_HAND_WHEEL_MAX_MRAD && iabs(p->hand_wheel_rate_mrad_s) <= MW_HW_RATE_MAX_MRAD_S &&
           p->accel_pedal_pm >= 0 && p->accel_pedal_pm <= 1000 && p->brake_pedal_pm >= 0 && p->brake_pedal_pm <= 1000 &&
           p->mind_score_pm >= 0 && p->mind_score_pm <= 1000 && (p->flags & ~MW_DRV_F_KNOWN) == 0u && (s & (s - 1u)) == 0u;
}

static int rescue_fields_ok(const mw_rescue_prop_t *p, int32_t n)
{
    for (unsigned i = 0; i < MW_PRED_N; i++) {
        if (iabs(p->pred_d_mm[i]) > MW_LATERAL_MAX_MM || p->pred_sigma_mm[i] < 0 || p->pred_sigma_mm[i] > MW_SIGMA_MAX_MM) {
            return 0;
        }
    }
    return p->hdr.type == MW_MSG_RESCUE_PROP && p->hdr.version == MW_WIRE_VERSION &&
           iabs(p->road_wheel_urad) <= MW_ROAD_WHEEL_MAX_URAD && iabs(p->accel_mm_s2) <= MW_ACCEL_MAX_MM_S2 &&
           (p->flags & ~MW_RSC_F_KNOWN) == 0u &&
           (p->target_lane == MW_LANE_SHOULDER || (n >= 1 && n <= 6 && p->target_lane >= 0 && p->target_lane < n));
}

/* Regimes the random driver switches between, so deep phases are reached. */
enum { R_ALERT, R_ABSENT, R_LOST, R_GARBAGE, R_GESTURE, R_N };

static void random_inputs(mw_core_in_t *in, const car_t *c, uint32_t tick, int regime, int32_t *hw)
{
    const uint32_t g = (regime == R_GARBAGE) ? 40u : 0u;
    mw_driver_prop_t *dp = &in->driver;
    mw_rescue_prop_t *rp = &in->rescue;
    in->tick = tick;
    in->rand32 = rnd();
    in->ego.s_mm = ((rnd() % 1000u) < 2u) ? (int64_t)(((uint64_t)rnd() << 32) | rnd()) : (int64_t)llround(c->s * 1000.0);
    in->ego.d_mm = rnd_field((int32_t)lround(c->d * 1000.0), (int32_t)lround(c->d * 1000.0), g);
    in->ego.heading_urad = rnd_field((int32_t)lround(c->psi * 1e6), (int32_t)lround(c->psi * 1e6), g);
    in->ego.speed_mm_s = rnd_field((int32_t)lround(c->v * 1000.0), (int32_t)lround(c->v * 1000.0), g);
    in->road.lane_width_mm = rnd_field(3500, 3500, g);
    in->road.shoulder_width_mm = rnd_field(0, 3500, g);
    in->road.n_lanes = rnd_field(1, 3, g);
    in->road.shoulder_ok_mm = rnd_field(((tick / 7000u) % 4u == 0u) ? 0 : 3000000,
                                        ((tick / 7000u) % 4u == 0u) ? 0 : 3000000, g);
    for (unsigned i = 0; i < MW_CURV_N; i++) {
        in->road.curv_upm[i] = rnd_field(-1500, 1500, g);
    }
    in->n_targets = (regime == R_GARBAGE) ? ((rnd() % 100u < 10u) ? rnd() : (rnd() % 11u))
                                          : (((tick / 4000u) % 3u == 0u) ? (rnd() % 3u) : 0u);
    for (unsigned i = 0; i < MW_MAX_TARGETS; i++) {
        mw_target_t *t = &in->targets[i];
        t->s_mm = (rnd() % 100u < g) ? (int64_t)(((uint64_t)rnd() << 32) | rnd())
                                     : (int64_t)llround(c->s * 1000.0) + rnd_in(-60000, 60000);
        t->d_mm = rnd_field(-3500, 7000, g);
        t->speed_mm_s = rnd_field(0, 40000, g);
        t->length_mm = rnd_field(4000, 18000, g);
        t->width_mm = rnd_field(1700, 2600, g);
        t->kind = 1u + (rnd() & 1u);
    }
    if (regime == R_ALERT) {
        *hw += rnd_in(-3, 3);
    } else if (regime == R_GESTURE) {
        *hw += (int32_t)(tick % 3u == 0u);
    }
    *hw = (*hw > 9000) ? 9000 : ((*hw < -9000) ? -9000 : *hw);
    dp->hdr.type = (uint16_t)((rnd() % 100u < g) ? rnd() : MW_MSG_DRIVER_PROP);
    dp->hdr.version = (uint16_t)((rnd() % 100u < g) ? rnd() : MW_WIRE_VERSION);
    dp->hand_wheel_mrad = (regime == R_GARBAGE) ? (int32_t)rnd() : *hw;
    dp->hand_wheel_rate_mrad_s = (regime == R_GESTURE) ? 333 : rnd_field(-300, 300, g);
    dp->accel_pedal_pm = rnd_field(0, 1000, g);
    dp->brake_pedal_pm = rnd_field(0, 300, g);
    dp->mind_score_pm = (regime == R_ABSENT) ? rnd_in(0, 300) : rnd_field(500, 1000, g);
    dp->flags = (rnd() % 100u < g) ? rnd() : (MW_DRV_F_INPUT_VALID | MW_DRV_F_SCORE_VALID | MW_DRV_F_SRC_PHONE);
    dp->sample_age_ms = (regime == R_LOST) ? rnd() : (uint32_t)rnd_in(0, 40);
    in->driver_age_ms = (regime == R_LOST) ? rnd_in(0, 1000) : rnd_in(0, 10);
    in->driver_alive = (regime == R_LOST) ? (rnd() & 1u) : 1u;
    rp->hdr.type = (uint16_t)((rnd() % 100u < g) ? rnd() : MW_MSG_RESCUE_PROP);
    rp->hdr.version = MW_WIRE_VERSION;
    rp->road_wheel_urad = rnd_field(-3000, 3000, g);
    rp->accel_mm_s2 = rnd_field(-6000, 500, g);
    rp->target_lane = rnd_field(-1, 2, g);
    rp->flags = (rnd() % 100u < g) ? rnd() : (MW_RSC_F_VALID | ((rnd() % 50u == 0u) ? MW_RSC_F_REQ_LC : 0u));
    for (unsigned i = 0; i < MW_PRED_N; i++) {
        rp->pred_d_mm[i] = rnd_field(in->ego.d_mm - 100, in->ego.d_mm + 100, g + 5u);
        rp->pred_sigma_mm[i] = rnd_field(50, 300, g);
    }
    in->rescue_age_ms = (rnd() % 100u < 5u) ? rnd_in(0, 200) : rnd_in(0, 10);
    in->rescue_alive = (rnd() % 1000u < 2u) ? 0u : 1u;
}

static void test_properties(uint32_t ticks)
{
    static mw_core_in_t in;
    static mw_core_state_t st;
    mw_core_out_t out;
    car_t c = { 0.0, 3.5, 0.0, 30.0 };
    int32_t hw = 0, prev_rw = 0;
    uint32_t prev_auth = MW_AUTH_DRIVER, t_q1 = 0u, t_rmf = 0u, q1f = 0u, q2f = 0u;
    uint32_t bad[9] = { 0 }, phases[7] = { 0 }, n_rmf = 0u, n_lc = 0u, n_hb = 0u, n_stop = 0u;
    int regime = R_ALERT;
    uint32_t regime_end = 10000u;
    memset(&in, 0, sizeof in);
    mw_core_init(&st, 7u);
    for (uint32_t t = 0; t < ticks; t++) {
        if (t >= regime_end) {
            regime = (int)(rnd() % R_N);
            regime_end = t + 1000u + rnd() % 15000u;
        }
        random_inputs(&in, &c, t, regime, &hw);
        mw_core_step(&in, &st, &out);
        /* P8 */
        if (mw_validate_driver_prop(&in.driver) == MW_OK && !driver_fields_ok(&in.driver)) bad[8]++;
        if (mw_validate_rescue_prop(&in.rescue, in.road.n_lanes) == MW_OK &&
            !rescue_fields_ok(&in.rescue, in.road.n_lanes)) bad[8]++;
        /* P1 */
        if (iabs(out.road_wheel_urad) > MW_ROAD_WHEEL_MAX_URAD ||
            iabs((int64_t)out.road_wheel_urad - prev_rw) > MW_ROAD_WHEEL_STEP_MAX_URAD) bad[1]++;
        /* P2 */
        if (out.authority < MW_AUTH_DRIVER || out.authority > MW_AUTH_FALLBACK ||
            ((out.authority == MW_AUTH_DRIVER) != (out.phase <= MW_PH_ASK2))) bad[2]++;
        /* P3 */
        if (out.events & MW_EV_Q1_START) { t_q1 = t; q1f = 0u; q2f = 0u; }
        if (out.events & MW_EV_Q1_FAIL) q1f = 1u;
        if (out.events & MW_EV_Q2_FAIL) q2f = 1u;
        if (out.events & MW_EV_RMF_START) { t_rmf = t; n_rmf++; }
        if (prev_auth == MW_AUTH_DRIVER && out.authority != MW_AUTH_DRIVER &&
            (!(out.events & MW_EV_RMF_START) || !q1f || !q2f || (t - t_q1) < 5000u)) bad[3]++;
        /* P5 */
        if ((!out.aeb_active && out.accel_mm_s2 < -MW_R79_RMF_DECEL_MAX_MM_S2) ||
            out.accel_mm_s2 < -MW_AEB_DECEL_MAX_MM_S2) bad[5]++;
        /* P6, P7 */
        if (out.phase == MW_PH_RMF_LANE_CHANGE) {
            n_lc++;
            if ((t - t_rmf) < MW_R79_RMF_LC_DELAY_MS || iabs(out.lc_lat_accel_mm_s2) > MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2) bad[6]++;
            if (out.rear_decel_req_mm_s2 > MW_R79_RMF_REAR_DECEL_MAX_MM_S2) bad[7]++;
        }
        if (out.phase > MW_PH_RMF_STOPPED || out.cue > MW_CUE_RIGHT || out.ai_trust_pm < 0 || out.ai_trust_pm > 1000 ||
            (out.cue != MW_CUE_NONE && out.phase != MW_PH_ASK1 && out.phase != MW_PH_ASK2)) bad[0]++;
        n_hb += (out.events & MW_EV_HANDBACK) ? 1u : 0u;
        n_stop += (out.events & MW_EV_STOPPED) ? 1u : 0u;
        phases[out.phase <= 6u ? out.phase : 0u]++;
        prev_rw = out.road_wheel_urad;
        prev_auth = out.authority;
        car_step(&c, out.road_wheel_urad, out.accel_mm_s2, 0);
        if (c.v > 45.0 || c.d > 9.0 || c.d < -4.0) {         /* keep the test car on a plausible road */
            c.v = (c.v > 45.0) ? 30.0 : c.v;
            c.d = 3.5;
            c.psi = 0.0;
        }
    }
    for (unsigned i = 0; i < 9; i++) {
        CHECK(bad[i] == 0u, "property %s%u violated %u times", i ? "P" : "misc ", i, bad[i]);
    }
    printf("  properties: %u ticks, %u interventions, %u lane-change ticks, %u handbacks, %u stops\n",
           ticks, n_rmf, n_lc, n_hb, n_stop);
    printf("  phase ticks: N %u A1 %u A2 %u HOLD %u LC %u STOPPING %u STOPPED %u\n",
           phases[0], phases[1], phases[2], phases[3], phases[4], phases[5], phases[6]);
    CHECK(n_rmf > 10u && n_lc > 1000u && n_hb > 5u && n_stop > 0u, "random run reached the deep phases");
}

int main(int argc, char **argv)
{
    uint32_t ticks = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 3000000u;
    srand(1u);
    test_validators();
    test_helpers();
    test_question_pass();
    test_question_fails();
    test_frozen_rescue();
    test_input_loss();
    test_handback();
    test_aeb_and_p5();
    test_rescue_ai();
    test_hallucinated_gap();
    test_properties(ticks);
    printf("%s: %d checks, %d failed\n", (g_fail == 0) ? "core tests OK" : "core tests FAILED", g_checks, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
