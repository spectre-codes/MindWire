/* SPDX-License-Identifier: MIT
 * MINDWIRE cross-domain reuse test: the unmodified decision core
 * (core/mw_core.c, linked as-is) arbitrating a tele-operated surgical robot
 * console profile through a thin unit-mapping adapter defined in this file.
 *
 * What this is: a host demonstration that the core's authority logic (cue a
 * response, a second question with a check-in, a takeover to a safe stop,
 * earned authority for an AI assist, purposeful reclaim) is domain-neutral
 * once the units are mapped. What it is NOT: a medical device, a surgical
 * safety claim, or a validated instrument model. The engagement score is
 * scripted here (a console would supply it from its own detector, as
 * driver_detd does for the car), and the tool-tip kinematics are a test-only
 * stand-in: the car tests' single-track model with every length scaled 1000:1.
 *
 * ---- Unit mapping (console <-> core) -------------------------------------
 *  Length scale: 1 core "mm" = 1 tool micrometre (so 1 core "m" = 1 tool mm).
 *  Time and angles are unscaled: the 1 ms tick, the 1.5 s / 3 s question
 *  windows and the 5 s hold before any sideways move keep their meaning.
 *
 *  console quantity (its own units)                 core field                 mapping
 *  tip offset from corridor-0 path centre (m, +L)   ego.d_mm                   x 1e6 (um)
 *  distance along the planned path (m)              ego.s_mm                   x 1e6
 *  tool feed speed along the path (m/s)             ego.speed_mm_s             x 1e6 (um/s)
 *  tool heading vs the path tangent (rad)           ego.heading_urad           x 1e6
 *  path curvature (1/m)                             road.curv_upm[]            x 1e3
 *  master-handle yaw (rad)                          driver.hand_wheel_mrad     x 1e3; NaN/Inf/out of
 *                                                                              range = input lost
 *  15:1 master-to-tip motion scaling                MW_STEER_RATIO_X100        same number
 *  tip articulation command (rad)               <-  out.road_wheel_urad        x 1e-6
 *  feed acceleration command (m/s^2)            <-  out.accel_mm_s2            x 1e-6 (the 4 m/s^2
 *                                                                              cap reads 4 mm/s^2)
 *  surgeon engagement score (0..1)                  driver.mind_score_pm       x 1000
 *  feed pedal / hold pedal (0..1)                   driver.accel/brake_pedal   x 1000
 *  working corridor 3.5 mm wide, two corridors      road.lane_width_mm, n_lanes
 *  safe park zone, 3 mm, right of corridor 0        the shoulder (lane -1)
 *  critical structure (vessel, nerve) segment       targets[] (static, speed 0)
 *  autonomous assist planner                        rescue proposal (articulation, feed accel,
 *                                                   target corridor, tip offset +100/250/500 ms)
 *  authority SURGEON / ASSIST / SAFE_HOLD            MW_AUTH_DRIVER / RESCUE / FALLBACK
 *  alarm beacon, audible alarm, page the OR team,   MW_BODY_HAZARDS, HORN, ECALL,
 *  instrument release for bedside staff, parked     UNLOCK, PARK
 *
 *  Scenarios: (1) alert tracking, (2) freeze + tremor -> two questions ->
 *  safe park, never toward a structure alongside, (3) assist prediction drift
 *  -> demoted to SAFE_HOLD, (4) tremor and jerks never reclaim, a purposeful
 *  gesture does, (5) the adapter's NaN rejection.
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

#define PI           3.14159265358979323846
#define LEN_SCALE    1e6                      /* tool m -> core mm (= tool um) */
#define CURV_SCALE   1e3                      /* tool 1/m -> core upm */
#define CORRIDOR_M   3.5e-3                   /* working corridor width */
#define PARK_W_M     3.0e-3                   /* safe park zone width */
#define FEED_M_S     0.0306                   /* 30.6 mm/s tool feed */
#define TOOL_LEN_M   (MW_WHEELBASE_MM / LEN_SCALE)          /* 2.85 mm effective length */
#define MOTION_SCALE (MW_STEER_RATIO_X100 / 100.0)          /* master : tip */
#define CURVE_END_M  0.6                      /* scenario 1: curved path, then straight */
#define CURVE_PER_M  0.3
#define CURVE_K      1.0                      /* 1/m: 1 m radius at the peak */
#define STRUCT_WIN_M 0.030                    /* the core's longest target (30 mm tool) */
#define N_STRUCT     2u

/* ---- Console side (its own units) ---- */
typedef struct tool { double s, d, psi, v; } tool_t;              /* m, m, rad, m/s */

/* A long structure parallel to the path, from s_a to s_b, centred at d. */
typedef struct structure { double s_a, s_b, d, w; } structure_t;

typedef struct assist {
    uint32_t alive;                          /* the assist process is running */
    uint32_t fresh;                          /* a new plan this tick */
    int32_t  target;                         /* corridor index or MW_LANE_SHOULDER */
    uint32_t flags;                          /* MW_RSC_F_REQ_* */
    double   art_rad, accel, pred_m[MW_PRED_N], sigma_m;
} assist_t;

typedef struct console {
    tool_t      tip;
    double      kappa;                       /* path curvature at the tip, 1/m */
    double      art_applied;                 /* applied tip articulation, rad */
    double      handle_rad;                  /* master-handle yaw */
    double      engagement;                  /* 0..1 */
    double      feed_pedal, hold_pedal;      /* 0..1 */
    uint32_t    curved;
    uint32_t    n_struct;
    structure_t st[N_STRUCT];
    assist_t    as;
} console_t;

/* ---- Bench: console + adapter + the unmodified core ---- */
typedef struct bench {
    console_t       c;
    mw_core_in_t    in;
    mw_core_state_t st;
    mw_core_out_t   out;
    uint32_t        tick;
    uint32_t        ev_all;
    uint32_t        rng;
    uint32_t        seq;
    int32_t         hw_last;
    int32_t         hw_hist[10];
    uint32_t        rejects;                 /* proposals the adapter or the validators refused */
} bench_t;

static double kappa_at(const console_t *c, double s)
{
    return (c->curved != 0u && s < CURVE_END_M) ? CURVE_K * sin(2.0 * PI * s / CURVE_PER_M) : 0.0;
}

static double corridor_centre(int32_t lane)
{
    return (lane < 0) ? -(CORRIDOR_M + PARK_W_M) / 2.0 : lane * CORRIDOR_M;
}

static int32_t sat32(double x)
{
    if (!isfinite(x)) {
        return 0;
    }
    return (x >= 2147483647.0) ? INT32_MAX : ((x <= -2147483648.0) ? INT32_MIN : (int32_t)lround(x));
}

static int32_t pm(double x)
{
    const int32_t v = sat32(x * 1000.0);
    return (v < 0) ? 0 : ((v > 1000) ? 1000 : v);
}

static uint32_t xrand(bench_t *b)
{
    b->rng ^= b->rng << 13;
    b->rng ^= b->rng >> 17;
    b->rng ^= b->rng << 5;
    return b->rng;
}

static void bench_init(bench_t *b, int32_t corridor, uint32_t curved)
{
    memset(b, 0, sizeof *b);
    mw_core_init(&b->st, 0x5EC0u);
    b->rng = 0x13579BDFu;
    b->c.tip.d = corridor_centre(corridor);
    b->c.tip.v = FEED_M_S;
    b->c.curved = curved;
    b->c.engagement = 0.9;
    b->in.driver_age_ms = MW_AGE_NONE;
    b->in.rescue_age_ms = MW_AGE_NONE;
    b->in.rescue.hdr.type = MW_MSG_RESCUE_PROP;
    b->in.rescue.hdr.version = MW_WIRE_VERSION;
}

static uint32_t age_inc(uint32_t a)
{
    return (a < MW_AGE_NONE) ? a + 1u : a;
}

/* The adapter: console units in, validated integer core inputs out. Floats
 * never reach the core; a NaN or out-of-range handle reading is a lost input,
 * and every proposal passes the core's own validators first, as in arbiterd. */
static void adapt_in(bench_t *b)
{
    mw_core_in_t *in = &b->in;
    const console_t *c = &b->c;
    static const double t_ms[MW_CURV_N] = { MW_CURV_T0_MS, MW_CURV_T1_MS, MW_CURV_T2_MS,
                                            MW_CURV_T3_MS, MW_CURV_T4_MS, MW_CURV_T5_MS };
    mw_driver_prop_t p;
    double hmr;
    uint32_t ok;

    in->tick = b->tick;
    in->rand32 = xrand(b);
    in->ego.s_mm = (int64_t)llround(c->tip.s * LEN_SCALE);
    in->ego.d_mm = sat32(c->tip.d * LEN_SCALE);
    in->ego.heading_urad = sat32(c->tip.psi * 1e6);
    in->ego.speed_mm_s = sat32(c->tip.v * LEN_SCALE);
    in->ego.road_wheel_urad = sat32(c->art_applied * 1e6);
    in->ego.hand_wheel_mrad = sat32(c->handle_rad * 1e3);
    in->road.lane_width_mm = sat32(CORRIDOR_M * LEN_SCALE);
    in->road.shoulder_width_mm = sat32(PARK_W_M * LEN_SCALE);
    in->road.n_lanes = 2;
    in->road.shoulder_ok_mm = sat32(1.0 * LEN_SCALE);          /* 1 m of park zone ahead */
    in->road.speed_limit_mm_s = sat32(FEED_M_S * LEN_SCALE);
    for (unsigned i = 0; i < MW_CURV_N; i++) {
        in->road.curv_upm[i] = sat32(kappa_at(c, c->tip.s + c->tip.v * t_ms[i] / 1000.0) * CURV_SCALE);
    }

    /* Each structure as the core's longest target: the 30 mm window of it
     * nearest the tip. Static tissue: speed 0. The kind is display-only. */
    in->n_targets = c->n_struct;
    for (uint32_t i = 0u; i < c->n_struct && i < MW_MAX_TARGETS; i++) {
        const structure_t *s = &c->st[i];
        const double len = (s->s_b - s->s_a < STRUCT_WIN_M) ? s->s_b - s->s_a : STRUCT_WIN_M;
        double ctr = c->tip.s;
        ctr = (ctr < s->s_a + len / 2.0) ? s->s_a + len / 2.0 : ctr;
        ctr = (ctr > s->s_b - len / 2.0) ? s->s_b - len / 2.0 : ctr;
        memset(&in->targets[i], 0, sizeof in->targets[i]);
        in->targets[i].s_mm = (int64_t)llround(ctr * LEN_SCALE);
        in->targets[i].d_mm = sat32(s->d * LEN_SCALE);
        in->targets[i].length_mm = sat32(len * LEN_SCALE);
        in->targets[i].width_mm = sat32(s->w * LEN_SCALE);
        in->targets[i].kind = MW_TGT_CAR;
        in->targets[i].id = i + 1u;
    }

    /* Surgeon: the master handle is the driver proposal. */
    hmr = c->handle_rad * 1e3;
    ok = (isfinite(hmr) && fabs(hmr) <= MW_HAND_WHEEL_MAX_MRAD) ? 1u : 0u;
    b->hw_last = ok ? (int32_t)lround(hmr) : b->hw_last;
    memset(&p, 0, sizeof p);
    p.hdr.type = MW_MSG_DRIVER_PROP;
    p.hdr.version = MW_WIRE_VERSION;
    p.hdr.seq = ++b->seq;
    p.hand_wheel_mrad = b->hw_last;
    p.hand_wheel_rate_mrad_s = (b->hw_last - b->hw_hist[b->tick % 10u]) * 100;
    b->hw_hist[b->tick % 10u] = b->hw_last;
    p.mind_score_pm = pm(c->engagement);
    p.accel_pedal_pm = pm(c->feed_pedal);
    p.brake_pedal_pm = pm(c->hold_pedal);
    /* The core allows at most one source bit; the console handle reports as SRC_MOUSE. */
    p.flags = MW_DRV_F_SRC_MOUSE | (ok ? MW_DRV_F_INPUT_VALID : 0u) |
              (isfinite(c->engagement) ? MW_DRV_F_SCORE_VALID : 0u);
    b->rejects += ok ? 0u : 1u;
    if (mw_validate_driver_prop(&p) == MW_OK) {
        in->driver = p;
        in->driver_age_ms = 0u;
    } else {
        b->rejects++;
        in->driver_age_ms = age_inc(in->driver_age_ms);
    }
    in->driver_alive = 1u;

    /* Assist: its plan is the rescue proposal. Any non-finite value drops it. */
    in->rescue_alive = c->as.alive;
    if (c->as.alive != 0u && c->as.fresh != 0u) {
        mw_rescue_prop_t r;
        uint32_t fin = isfinite(c->as.art_rad) && isfinite(c->as.accel) && isfinite(c->as.sigma_m);
        memset(&r, 0, sizeof r);
        r.hdr.type = MW_MSG_RESCUE_PROP;
        r.hdr.version = MW_WIRE_VERSION;
        r.hdr.seq = b->in.rescue.hdr.seq + 1u;
        r.plan_seq = r.hdr.seq;
        r.state_tick = b->tick;
        r.road_wheel_urad = sat32(c->as.art_rad * 1e6);
        r.accel_mm_s2 = sat32(c->as.accel * LEN_SCALE);
        r.target_lane = c->as.target;
        r.flags = MW_RSC_F_VALID | c->as.flags;
        for (unsigned i = 0; i < MW_PRED_N; i++) {
            fin = fin && isfinite(c->as.pred_m[i]);
            r.pred_d_mm[i] = sat32(c->as.pred_m[i] * LEN_SCALE);
            r.pred_sigma_mm[i] = sat32(c->as.sigma_m * LEN_SCALE);
        }
        if (fin && mw_validate_rescue_prop(&r, in->road.n_lanes) == MW_OK) {
            in->rescue = r;
            in->rescue_age_ms = 0u;
        } else {
            b->rejects++;
            in->rescue_age_ms = age_inc(in->rescue_age_ms);
        }
    } else {
        in->rescue_age_ms = age_inc(in->rescue_age_ms);
    }
    b->c.as.fresh = 0u;
}

/* Test-only tool-tip kinematics in tool units (m, rad, m/s). */
static void tool_step(tool_t *t, double art_rad, double accel, double kappa)
{
    const double dt = 0.001;
    t->psi += (t->v * art_rad / TOOL_LEN_M - t->v * kappa) * dt;
    t->d += t->v * sin(t->psi) * dt;
    t->s += t->v * dt;
    t->v += accel * dt;
    t->v = (t->v < 0.0) ? 0.0 : t->v;
}

static void bench_tick(bench_t *b)
{
    b->c.kappa = kappa_at(&b->c, b->c.tip.s);
    adapt_in(b);
    mw_core_step(&b->in, &b->st, &b->out);
    b->ev_all |= b->out.events;
    /* core outputs back to console commands; the actuator applies them as given */
    b->c.art_applied = b->out.road_wheel_urad * 1e-6;
    tool_step(&b->c.tip, b->c.art_applied, b->out.accel_mm_s2 / LEN_SCALE, b->c.kappa);
    b->tick++;
}

static const char *auth_name(uint32_t a)
{
    return (a == MW_AUTH_DRIVER) ? "SURGEON" : (a == MW_AUTH_RESCUE) ? "ASSIST" :
           (a == MW_AUTH_FALLBACK) ? "SAFE_HOLD" : "NONE";
}

/* ---- Scripted actors (test-only) ---- */

/* An alert surgeon tracking a corridor centre, plus physiological tremor. */
static void surgeon_track(bench_t *b, double target_d, double tremor_rad, double tremor_hz)
{
    const tool_t *t = &b->c.tip;
    const double v = (t->v < 3e-3) ? 3e-3 : t->v;
    const double vlat = t->v * sin(t->psi);
    double a = -0.8 * (t->d - target_d) - 1.6 * vlat;
    a = (a > 0.8e-3) ? 0.8e-3 : ((a < -0.8e-3) ? -0.8e-3 : a);
    b->c.handle_rad = (TOOL_LEN_M * kappa_at(&b->c, t->s) + a * TOOL_LEN_M / (v * v)) * MOTION_SCALE +
                      tremor_rad * sin(2.0 * PI * tremor_hz * b->tick / 1000.0);
}

/* The assist: keeps the tip on a corridor centre and commits to a
 * constant-heading prediction, offset by drift_m (a drifting world model). */
static void assist_plan(bench_t *b, int32_t target, uint32_t flags, double accel, double drift_m)
{
    static const double h[MW_PRED_N] = { MW_PRED_H0_MS / 1000.0, MW_PRED_H1_MS / 1000.0, MW_PRED_H2_MS / 1000.0 };
    const tool_t *t = &b->c.tip;
    const double v = (t->v < 3e-3) ? 3e-3 : t->v;
    const double vlat = t->v * sin(t->psi);
    double a = -0.5 * (t->d - corridor_centre(target)) - 1.3 * vlat;
    double art;
    a = (a > 0.4e-3) ? 0.4e-3 : ((a < -0.4e-3) ? -0.4e-3 : a);
    art = a * TOOL_LEN_M / (v * v);
    art = (art > 0.5) ? 0.5 : ((art < -0.5) ? -0.5 : art);
    b->c.as.art_rad = art;
    b->c.as.accel = accel;
    b->c.as.target = target;
    b->c.as.flags = flags;
    for (unsigned i = 0; i < MW_PRED_N; i++) {
        b->c.as.pred_m[i] = t->d + vlat * h[i] + drift_m;
    }
    b->c.as.sigma_m = 0.2e-3;
    b->c.as.fresh = 1u;
}

static int32_t corridor_now(const bench_t *b)
{
    const double d = b->c.tip.d;
    return (d < -CORRIDOR_M / 2.0) ? -1 : (int32_t)((d + CORRIDOR_M / 2.0) / CORRIDOR_M);
}

static void warm_alert(bench_t *b, int32_t corridor, uint32_t ms)
{
    for (uint32_t i = 0u; i < ms; i++) {
        surgeon_track(b, corridor_centre(corridor), 0.004, 9.0);
        bench_tick(b);
    }
    b->ev_all = 0u;
}

/* Frozen surgeon (handle held, optional tremor); runs until an event or the limit. */
static int freeze_until(bench_t *b, double hold_rad, double tremor_rad, double tremor_hz,
                        uint32_t ev, uint32_t limit_ms)
{
    for (uint32_t i = 0u; i < limit_ms; i++) {
        b->c.handle_rad = hold_rad + tremor_rad * sin(2.0 * PI * tremor_hz * b->tick / 1000.0);
        if (b->c.as.alive != 0u) {
            assist_plan(b, corridor_now(b), 0u, -2e-3, 0.0);
        }
        bench_tick(b);
        if ((b->out.events & ev) != 0u) {
            return (int)i;
        }
    }
    return -1;
}

static double park_centre_err_um(const bench_t *b)
{
    return fabs(b->c.tip.d - corridor_centre(MW_LANE_SHOULDER)) * LEN_SCALE;
}

/* ==== (1) Alert surgeon: tracks a curved path, no question, SURGEON throughout ==== */
static void scenario_alert(void)
{
    bench_t b;
    uint32_t auth_ok = 1u, phase_ok = 1u, hmi_any = 0u, asked_ok = 1u;
    int32_t worst_err = 0, worst_pass = 0;
    int w, ans = 0;
    double hold;
    bench_init(&b, 0, 1u);
    for (uint32_t i = 0u; i < 30000u; i++) {
        int32_t err, diff;
        surgeon_track(&b, 0.0, 0.004, 9.0);
        bench_tick(&b);
        auth_ok &= (b.out.authority == MW_AUTH_DRIVER) ? 1u : 0u;
        phase_ok &= (b.out.phase == MW_PH_NORMAL) ? 1u : 0u;
        hmi_any |= b.out.hmi;
        err = abs(b.in.ego.d_mm);
        worst_err = (err > worst_err) ? err : worst_err;
        diff = abs(b.out.road_wheel_urad -
                   (int32_t)(((int64_t)b.in.driver.hand_wheel_mrad * 100000) / MW_STEER_RATIO_X100));
        worst_pass = (diff > worst_pass) ? diff : worst_pass;
    }
    CHECK(b.ev_all == 0u && b.st.counters[MW_CNT_Q_ASKED] == 0u, "alert tracking: no event, no question (ev 0x%x)",
          b.ev_all);
    CHECK(auth_ok && phase_ok, "SURGEON authority and NORMAL on every tick");
    CHECK(hmi_any == 0u, "no cue, chime or check-in (hmi 0x%x)", hmi_any);
    CHECK(worst_err < 500, "tip within 0.5 mm of the planned path (%d um)", worst_err);
    CHECK(worst_pass == 0, "the surgeon's scaled command passes through unchanged (worst %d urad)", worst_pass);

    /* A detector false alarm on the straight part: the alert surgeon answers. */
    b.c.engagement = 0.2;
    w = -1;
    for (uint32_t i = 0u; i < 3000u && w < 0; i++) {
        surgeon_track(&b, 0.0, 0.004, 9.0);
        bench_tick(&b);
        w = (b.out.events & MW_EV_Q1_START) ? (int)i : -1;
    }
    CHECK(w >= 990 && w <= 1010, "false alarm: Q1 after 1 s of low engagement (%d ms)", w);
    CHECK(b.out.cue != MW_CUE_NONE && (b.out.hmi & MW_HMI_CHIME), "handle cue and chime shown");
    b.c.engagement = 0.9;
    hold = b.c.handle_rad;
    {
        const double sg = (b.out.cue == MW_CUE_LEFT) ? 1.0 : -1.0;
        for (int t = 0; t < 3500 && ans == 0; t++) {
            const int ramp = (t > 450) ? (t - 450) / 10 : 0;        /* 100 mrad/s after 450 ms */
            b.c.handle_rad = hold + sg * 1e-3 * ((ramp < 30) ? ramp : 30);
            bench_tick(&b);
            asked_ok &= (b.out.authority == MW_AUTH_DRIVER) ? 1u : 0u;
            ans = (b.out.events & MW_EV_Q1_PASS) ? 1 : ((b.out.events & MW_EV_Q1_FAIL) ? 2 : 0);
        }
    }
    CHECK(ans == 1, "the alert surgeon's answer passes (%d)", ans);
    CHECK(asked_ok && b.out.phase == MW_PH_NORMAL && b.out.cue == MW_CUE_NONE, "SURGEON kept authority; back to NORMAL");
    printf("  (1) alert: 30 s tracking, worst path error %d um, Q asked %u (false alarm, passed)\n",
           worst_err, (unsigned)b.st.counters[MW_CNT_Q_ASKED]);
}

/* ==== (2) Freeze + tremor -> two questions -> safe park, never toward the vessel ==== */
static void scenario_freeze_park(void)
{
    bench_t b;
    const double s_b = 0.70;                 /* the vessel runs alongside until here */
    uint32_t t_q1, t_rmf = 0u, t_allowed = 0u, t_lc = 0u, t_stop = 0u, lcs = 0u, cue1, cue2;
    uint32_t early_lc = 0u, lc_beside = 0u, blocked_shown = 0u, blocked_miss = 0u, aeb = 0u;
    int32_t worst_lat = 0, worst_decel = 0, min_d_beside = INT32_MAX;
    double hold;
    int w;

    bench_init(&b, 1, 0u);
    b.c.n_struct = 1u;
    b.c.st[0].s_a = 0.0;
    b.c.st[0].s_b = s_b;
    b.c.st[0].d = corridor_centre(0);        /* in corridor 0, right of the tool */
    b.c.st[0].w = 2.55e-3;
    warm_alert(&b, 1, 10500u);
    hold = b.c.handle_rad;
    b.c.engagement = 0.1;                    /* the console's detector sees no tracking */

    w = freeze_until(&b, hold, 0.005, 9.0, MW_EV_Q1_START, 3000u);        /* +-5 mrad tremor */
    t_q1 = b.tick - 1u;
    cue1 = b.out.cue;
    CHECK(w >= 0, "Q1 asked");
    CHECK(freeze_until(&b, hold, 0.005, 9.0, MW_EV_Q1_FAIL, 4000u) >= 0 && (b.st.q_started & 0xFFu) == 1u,
          "Q1 fails: sub-threshold tremor is no start (reason %u)", (unsigned)(b.st.q_started & 0xFFu));
    CHECK(freeze_until(&b, hold, 0.005, 9.0, MW_EV_Q2_START, 1000u) >= 0, "Q2 after the pause");
    cue2 = b.out.cue;
    CHECK(b.out.hmi & MW_HMI_VOICE_CHECKIN, "spoken check-in with Q2");
    CHECK(freeze_until(&b, hold, 0.060, 6.0, MW_EV_Q2_FAIL, 4000u) >= 0 && (b.st.q_started & 0xFFu) == 3u,
          "Q2 fails: a 6 Hz tremor burst is oscillation (reason %u)", (unsigned)(b.st.q_started & 0xFFu));
    CHECK(cue1 == MW_CUE_LEFT && cue2 == MW_CUE_LEFT, "both cues point away from the vessel (%u, %u)",
          (unsigned)cue1, (unsigned)cue2);
    CHECK(freeze_until(&b, hold, 0.005, 9.0, MW_EV_RMF_START, 8000u) >= 0, "safe park starts");
    t_rmf = b.tick - 1u;
    CHECK(t_rmf - t_q1 >= 5000u, "safe park >= 5 s after the first cue (%u ms)", t_rmf - t_q1);
    CHECK(b.out.authority == MW_AUTH_FALLBACK && (b.out.body & MW_BODY_HAZARDS), "SAFE_HOLD, alarm beacon on");

    for (uint32_t i = 0u; i < 90000u && b.out.phase != MW_PH_RMF_STOPPED; i++) {
        const uint32_t el = b.tick - t_rmf;
        b.c.handle_rad = hold + 0.005 * sin(2.0 * PI * 9.0 * b.tick / 1000.0);
        bench_tick(&b);
        if (b.out.phase == MW_PH_RMF_LANE_CHANGE) {
            early_lc += (el < MW_R79_RMF_LC_DELAY_MS) ? 1u : 0u;
            worst_lat = (abs(b.out.lc_lat_accel_mm_s2) > worst_lat) ? abs(b.out.lc_lat_accel_mm_s2) : worst_lat;
            t_lc = (t_lc == 0u) ? b.tick : t_lc;
        }
        if (b.c.tip.s < s_b) {                                 /* the vessel is beside the tool */
            lc_beside += (b.out.phase == MW_PH_RMF_LANE_CHANGE) ? 1u : 0u;
            min_d_beside = (b.in.ego.d_mm < min_d_beside) ? b.in.ego.d_mm : min_d_beside;
            if (t_allowed != 0u && b.out.phase == MW_PH_RMF_HOLD) {
                blocked_shown += (b.out.rear_decel_req_mm_s2 == INT32_MAX) ? 1u : 0u;
                blocked_miss += (b.out.rear_decel_req_mm_s2 == INT32_MAX) ? 0u : 1u;
            }
        }
        t_allowed = (b.out.events & MW_EV_LC_ALLOWED) ? b.tick : t_allowed;
        lcs += (b.out.events & MW_EV_LC_APPROVED) ? 1u : 0u;
        aeb |= b.out.aeb_active;
        if (!b.out.aeb_active && -b.out.accel_mm_s2 > worst_decel) {
            worst_decel = -b.out.accel_mm_s2;
        }
        t_stop = (b.out.events & MW_EV_STOPPED) ? b.tick : t_stop;
    }
    CHECK(early_lc == 0u, "no sideways move in the first 5 s of the park");
    CHECK(t_allowed != 0u && blocked_shown > 0u && blocked_miss == 0u,
          "move toward the vessel shown BLOCKED while it is beside the tool (%u ticks)", blocked_shown);
    CHECK(lc_beside == 0u && min_d_beside >= 3000, "no move toward the vessel while beside it (min d %d um)",
          min_d_beside);
    CHECK(lcs == 2u, "two moves: corridor 1 -> corridor 0 -> park zone (%u)", lcs);
    CHECK(worst_lat <= MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2, "sideways accel within the cap (%d)", worst_lat);
    CHECK(worst_decel <= MW_RMF_DECEL_NOMINAL_MM_S2 && aeb == 0u, "planned feed braking <= nominal (%d)", worst_decel);
    CHECK(b.out.phase == MW_PH_RMF_STOPPED && t_stop != 0u, "stopped in the park zone");
    CHECK(park_centre_err_um(&b) < 400.0, "tip at the park-zone centre (%.0f um off)", park_centre_err_um(&b));
    CHECK((b.out.body & (MW_BODY_HAZARDS | MW_BODY_ECALL | MW_BODY_UNLOCK | MW_BODY_PARK)) ==
          (MW_BODY_HAZARDS | MW_BODY_ECALL | MW_BODY_UNLOCK | MW_BODY_PARK),
          "parked: beacon, OR team paged, instrument released, parked");
    CHECK((b.ev_all & MW_EV_HANDBACK) == 0u, "tremor never reclaimed control");
    printf("  (2) freeze: Q1 -> park %u ms, LC allowed -> first move %u ms (vessel beside), park -> stop %.1f s, "
           "authority %s\n", t_rmf - t_q1, t_lc - t_allowed, (t_stop - t_rmf) / 1000.0, auth_name(b.out.authority));
}

/* ==== (3) Assist prediction drift -> demoted to SAFE_HOLD ==== */
static void scenario_assist_drift(void)
{
    bench_t b;
    uint32_t t_drift, t_dem = 0u, held = 1u, stopped_fb = 1u;
    int32_t trust_before;
    double hold;
    int w;

    bench_init(&b, 0, 0u);
    b.c.as.alive = 1u;
    for (uint32_t i = 0u; i < 10500u; i++) {
        surgeon_track(&b, 0.0, 0.004, 9.0);
        assist_plan(&b, 0, 0u, -2e-3, 0.0);
        bench_tick(&b);
    }
    hold = b.c.handle_rad;
    b.c.engagement = 0.1;
    w = freeze_until(&b, hold, 0.0, 0.0, MW_EV_RMF_START, 12000u);
    CHECK(w >= 0 && b.out.authority == MW_AUTH_RESCUE, "trusted assist takes the instrument (%s)",
          auth_name(b.out.authority));
    (void)freeze_until(&b, hold, 0.0, 0.0, 0u, 2000u);
    trust_before = b.out.ai_trust_pm;
    CHECK(b.out.authority == MW_AUTH_RESCUE && trust_before > MW_AI_TRUST_INIT_PM,
          "accurate predictions earn trust (%d)", trust_before);

    /* The assist's world model drifts: 2 mm/s, up to 2 mm. Its steering stays legal. */
    t_drift = b.tick;
    b.ev_all = 0u;
    for (uint32_t i = 0u; i < 3000u && t_dem == 0u; i++) {
        const double dr = 2e-3 * i / 1000.0;
        b.c.handle_rad = hold;
        assist_plan(&b, corridor_now(&b), 0u, -2e-3, (dr < 2e-3) ? dr : 2e-3);
        bench_tick(&b);
        t_dem = (b.out.events & MW_EV_AI_DEMOTED) ? b.tick - 1u : 0u;
    }
    CHECK(t_dem != 0u && b.out.authority == MW_AUTH_FALLBACK, "drift: assist demoted to SAFE_HOLD");
    CHECK((b.ev_all & (MW_EV_AI_GONE | MW_EV_AI_STALE | MW_EV_LC_REJECT_LAT)) == 0u,
          "demoted for its predictions alone (not dead, stale or illegal)");
    CHECK(b.out.ai_trust_pm < MW_AI_TRUST_MIN_PM, "trust below the floor (%d)", b.out.ai_trust_pm);
    for (uint32_t i = 0u; i < 4000u; i++) {                /* still drifting: never handed back */
        b.c.handle_rad = hold;
        assist_plan(&b, corridor_now(&b), 0u, -2e-3, 2e-3);
        bench_tick(&b);
        held &= (b.out.authority == MW_AUTH_FALLBACK) ? 1u : 0u;
    }
    CHECK(held && (b.ev_all & MW_EV_AI_RESTORED) == 0u, "a drifting assist stays out (4 s)");
    for (uint32_t i = 0u; i < 90000u && b.out.phase != MW_PH_RMF_STOPPED; i++) {
        b.c.handle_rad = hold;
        assist_plan(&b, corridor_now(&b), 0u, -2e-3, 2e-3);
        bench_tick(&b);
        stopped_fb &= (b.out.authority == MW_AUTH_FALLBACK) ? 1u : 0u;
    }
    CHECK(b.out.phase == MW_PH_RMF_STOPPED && stopped_fb && park_centre_err_um(&b) < 400.0,
          "SAFE_HOLD parks the tool (%.0f um off the park centre)", park_centre_err_um(&b));
    printf("  (3) assist drift: trust %d -> demoted %u ms after the drift began, SAFE_HOLD parked\n",
           trust_before, t_dem - t_drift);
}

/* ==== (4) Tremor and jerks never reclaim; a purposeful gesture does ==== */
static void scenario_reclaim(void)
{
    bench_t b;
    uint32_t no_hb = 1u;
    int t0 = -1, got = -1;
    double hold;

    bench_init(&b, 1, 0u);
    warm_alert(&b, 1, 10500u);
    hold = b.c.handle_rad;
    b.c.engagement = 0.1;
    CHECK(freeze_until(&b, hold, 0.0, 0.0, MW_EV_RMF_START, 12000u) >= 0 && b.out.phase == MW_PH_RMF_HOLD,
          "in the safe park");
    for (int t = 0; t < 5000; t++) {         /* 9 Hz +-80 mrad tremor, 150 mrad jerks, feed pedal stuck */
        const double jerk = ((t % 700) < 30) ? 0.150 : 0.0;
        b.c.handle_rad = hold + 0.080 * sin(2.0 * PI * 9.0 * t / 1000.0) + jerk;
        b.c.feed_pedal = 1.0;
        bench_tick(&b);
        no_hb &= (b.out.events & MW_EV_HANDBACK) ? 0u : 1u;
    }
    CHECK(no_hb && b.out.authority != MW_AUTH_DRIVER, "tremor, jerks and a stuck pedal never reclaim (%s)",
          auth_name(b.out.authority));
    /* Settle: the hand moves 40 mrad down in 100 ms and rests. The core's
     * purposeful timer keeps running through a still hand (a rate inside the
     * dead band does not reset it), so this reversal makes the gesture below
     * start fresh and its timing clean. */
    {
        const double last = b.c.handle_rad, base = hold - 0.040;
        b.c.feed_pedal = 0.0;
        for (int t = 0; t < 200; t++) {
            b.c.handle_rad = (t < 100) ? last + (base - last) * t / 100.0 : base;
            bench_tick(&b);
            no_hb &= (b.out.events & MW_EV_HANDBACK) ? 0u : 1u;
        }
        CHECK(no_hb, "settling after the tremor does not reclaim");
        for (int t = 0; t < 1500 && got < 0; t++) {   /* purposeful: ease 120 mrad at 300 mrad/s and hold */
            b.c.handle_rad = base + 1e-3 * ((t * 3 / 10 < 120) ? t * 3 / 10 : 120);
            bench_tick(&b);
            t0 = (b.st.purposeful_ms == 1u) ? t : t0;          /* the latest fresh start */
            got = (b.out.events & MW_EV_HANDBACK) ? t : -1;
        }
    }
    CHECK(t0 >= 0 && t0 < 50, "the gesture starts a fresh purposeful window (at %d ms)", t0);
    CHECK(got >= 0 && b.out.authority == MW_AUTH_DRIVER && b.out.phase == MW_PH_NORMAL,
          "a purposeful gesture hands the instrument back to the SURGEON");
    CHECK(got - t0 <= (int)MW_HANDBACK_HOLD_MS, "reclaim %d ms after the gesture began", got - t0);
    CHECK(b.st.counters[MW_CNT_HANDBACKS] == 1u, "one handback counted");
    printf("  (4) reclaim: none in 5 s of tremor/jerks; gesture -> SURGEON %d ms after its start (window %d ms)\n", got, got - t0);
}

/* ==== (5) The adapter: a NaN handle reading is a lost input ==== */
static void scenario_adapter(void)
{
    bench_t b;
    mw_driver_prop_t p;
    uint32_t rej;
    bench_init(&b, 0, 0u);
    warm_alert(&b, 0, 10500u);
    rej = b.rejects;
    b.c.handle_rad = NAN;
    bench_tick(&b);
    CHECK((b.out.events & (MW_EV_DRIVER_STALE | MW_EV_Q1_START)) == (MW_EV_DRIVER_STALE | MW_EV_Q1_START) &&
          b.rejects == rej + 1u, "NaN handle: input lost, DRIVER_STALE and Q1 at once");
    CHECK(b.in.ego.hand_wheel_mrad == 0 && isfinite(b.c.art_applied), "no NaN reaches the core or the tool");
    memset(&p, 0, sizeof p);
    p.hdr.type = MW_MSG_DRIVER_PROP;
    p.hdr.version = MW_WIRE_VERSION;
    p.flags = MW_DRV_F_INPUT_VALID | MW_DRV_F_SRC_MOUSE;
    p.hand_wheel_mrad = MW_HAND_WHEEL_MAX_MRAD + 1;         /* a 9 rad handle reading */
    CHECK(mw_validate_driver_prop(&p) == MW_E_RANGE, "the core's validator refuses an out-of-range handle");
}

int main(void)
{
    printf("surgical console profile on the unmodified core (demonstration, not a medical device)\n");
    scenario_alert();
    scenario_freeze_park();
    scenario_assist_drift();
    scenario_reclaim();
    scenario_adapter();
    printf("test_surgical_profile: %d checks, %d failed\n", g_checks, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
