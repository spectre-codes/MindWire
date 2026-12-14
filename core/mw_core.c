/* SPDX-License-Identifier: MIT
 * MINDWIRE: the decision core (implements include/mw_core.h).
 *
 * Pure integer C11: no OS headers, no heap, no floating point, no atomics,
 * every loop bounded by a compile-time constant. Every input field is
 * clamped before use, so any mw_core_in_t value is safe (P1-P8).
 * Wrapper contract: in->tick advances by 1 per call (1 kHz). A backward
 * jump reads as zero elapsed time, never as a long one.
 * Steering sign: positive = left (ISO 8855); d is + left.
 * Owner: Track A.
 */
#include <stdint.h>
#include "mw_units.h"
#include "mw_wire.h"
#include "mw_core.h"

/* ==== Core-private parameters (not wire contract; tuned on volunteer data) ==== */

/* Ego body; tests check these match lib/mw_plant.h. */
#define MW_CORE_EGO_LENGTH_MM          4700
#define MW_CORE_EGO_WIDTH_MM           1850

/* Sanitising bounds for plant fields. */
#define MW_CORE_S_ABS_MAX_MM           ((int64_t)1 << 50)
#define MW_CORE_HEADING_MAX_URAD       500000
#define MW_CORE_CURV_MAX_UPM           20000      /* 50 m radius */
#define MW_CORE_LANE_W_MIN_MM          2500
#define MW_CORE_LANE_W_MAX_MM          6000
#define MW_CORE_SHOULDER_W_MAX_MM      6000
#define MW_CORE_N_LANES_MAX            6
#define MW_CORE_SHOULDER_OK_MAX_MM     100000000
#define MW_CORE_TGT_LEN_MAX_MM         30000
#define MW_CORE_TGT_W_MAX_MM           4000

/* Steering question. */
#define MW_CORE_Q_ANTICIPATE_MS        100u       /* ISO 17488 counts responses from 100 ms */
#define MW_CORE_Q_WRONG_MM             400        /* car moved this far away before a start */
#define MW_CORE_Q_STEADY_MM_S          250        /* ask only while |lateral speed| is below this ... */
#define MW_CORE_Q_DEFER_MAX_MS         3000u      /* ... or once the question has waited this long */
#define MW_CORE_Q_MIN_SPEED_MM_S       8000       /* no score-triggered question below ~30 km/h */
#define MW_CORE_RATE_DEADBAND_MRAD_S   120        /* reversal counting ignores slower motion */
#define MW_CORE_JERK_MRAD_S            6000       /* faster hand-wheel motion is a jerk */
#define MW_CORE_WARN_TO_RMF_MS         5000u      /* intervention >= 5 s after the first warning */
#define MW_CORE_CHIME_MS               400u
#define MW_CORE_SIDE_WINDOW_MM         20000      /* a vehicle this close alongside blocks a side */

/* st->q_started: 0 = no start yet; start ms + 1 while running; after the
 * question ends: DONE | (Q2) | ((start ms + 1) << 8) | reason (0 = pass,
 * 1 no start, 2 wrong side, 3 oscillation, 4 no move: ARCHITECTURE.md 9). */
#define MW_CORE_QS_DONE                0x80000000u
#define MW_CORE_QS_Q2                  0x40000000u
#define MW_CORE_QS_START_SHIFT         8u
#define MW_CORE_QS_START_MASK          0xFFFFu
#define MW_CORE_QS_REASON_MASK         0xFFu
#define MW_Q_FAIL_NO_START             1u
#define MW_Q_FAIL_WRONG_SIDE           2u
#define MW_Q_FAIL_OSCILLATION          3u
#define MW_Q_FAIL_NO_MOVE              4u

/* Purposeful input (handback, check-in answer, move-away after the stop):
 * a smooth gesture in one direction, >= DEFLECT from where it started,
 * held for MW_HANDBACK_HOLD_MS. Jerks and pedals never qualify. */
#define MW_CORE_PURP_RATE_MIN_MRAD_S   60
#define MW_CORE_PURP_DEFLECT_MRAD      60

/* Lane-keeping support under DRIVER authority (before confirmation). */
#define MW_CORE_SUP_KE_PM              800        /* stiffness, 1/s^2 x 1000 */
#define MW_CORE_SUP_KV_PM              1400       /* damping, 1/s x 1000 */
#define MW_CORE_SUP_LAT_MAX_MM_S2      800
#define MW_CORE_SUP_EDGE_MM            700        /* during a question: act only beyond this */
#define MW_CORE_SUP_FULL_PM            300        /* support at full strength below this score */

/* Fallback controller (part of the core, ARCHITECTURE.md 4.4). */
#define MW_CORE_FB_KE_PM               640
#define MW_CORE_FB_KV_PM               1440
#define MW_CORE_FB_LAT_MAX_MM_S2       800        /* lane keeping */
#define MW_CORE_FB_LC_LAT_MAX_MM_S2    500        /* lane changes */
#define MW_CORE_V_MIN_STEER_MM_S       3000

/* Rescue profile. */
#define MW_CORE_RMF_LC_SPEED_MM_S      16667      /* 60 km/h while lane changes remain */
#define MW_CORE_STOPPING_MIN_DECEL     1000       /* the AI must brake at least this when stopping */
#define MW_CORE_STOPPED_HOLD_MM_S2     1000
#define MW_CORE_LC_WAIT_MAX_MS         30000u     /* no gap for this long: stop in lane */
#define MW_CORE_LC_MAX_MS              15000u
#define MW_CORE_LC_ARRIVE_MM           300
#define MW_CORE_LC_ARRIVE_VLAT_MM_S    300
#define MW_CORE_LC_FRONT_MIN_MM        10000
#define MW_CORE_LC_FRONT_TTC_MS        3000
#define MW_CORE_SHOULDER_MIN_W_MM      2500
#define MW_CORE_SHOULDER_MIN_LEN_MM    100000
#define MW_CORE_HORN_MS                6000u
#define MW_CORE_LANE_UNSET             (-100)     /* lc_target_lane before LC_ALLOWED */

/* Rescue AI earned authority. */
#define MW_CORE_AI_RESTORE_PM          400        /* hysteresis above MW_AI_TRUST_MIN_PM */
#define MW_CORE_AI_HIT_PM              2
#define MW_CORE_AI_MISS_PM             25
#define MW_CORE_AI_ILLEGAL_PM          100
#define MW_CORE_AI_GONE_TRUST_PM       200
#define MW_CORE_PRED_TOL_H0_MM         150
#define MW_CORE_PRED_TOL_H2_MM         600
#define MW_CORE_PRED_FRESH_MS          10u
#define MW_CORE_PRED_SPACING_MS        25u        /* 3 x 20 stored per 500 ms fits the ring */

/* Driver longitudinal: zero pedals hold speed; braking capped at 4 m/s^2 (P5). */
#define MW_CORE_PEDAL_ACCEL_MAX_MM_S2  3000
#define MW_CORE_BRAKE_LIGHT_MM_S2      (-1000)

/* ==== Integer helpers ==== */

static int32_t clamp_i32(int32_t x, int32_t lo, int32_t hi)
{
    return (x < lo) ? lo : ((x > hi) ? hi : x);
}

static int64_t clamp_i64(int64_t x, int64_t lo, int64_t hi)
{
    return (x < lo) ? lo : ((x > hi) ? hi : x);
}

static int32_t sat_i32(int64_t x)
{
    return (int32_t)clamp_i64(x, (int64_t)INT32_MIN, (int64_t)INT32_MAX);
}

static int32_t abs_sat(int32_t x)
{
    return sat_i32((x < 0) ? -(int64_t)x : (int64_t)x);
}

static int32_t sign_i32(int32_t x)
{
    return (x > 0) ? 1 : ((x < 0) ? -1 : 0);
}

/* Milliseconds from t0 to now; a backward jump reads as 0. */
static uint32_t elapsed_ms(uint32_t now, uint32_t t0)
{
    uint32_t d = now - t0;
    return (d >= 0x80000000u) ? 0u : d;
}

static uint32_t reached(uint32_t now, uint32_t deadline)
{
    return ((now - deadline) < 0x80000000u) ? 1u : 0u;
}

static uint32_t lfsr_step(uint32_t x)
{
    uint32_t y = x >> 1;
    if ((x & 1u) != 0u) {
        y ^= 0xD0000001u;
    }
    return (y == 0u) ? 0x6D57u : y;
}

/* ==== Sanitised view of one tick's inputs ==== */

typedef struct mw_view {
    int64_t  s;            /* ego centre along the road */
    int32_t  d;            /* ego lateral position, + left */
    int32_t  psi;          /* heading relative to the road, urad */
    int32_t  v;            /* speed, >= 0 */
    int32_t  v_lat;        /* lateral speed v * psi, mm/s */
    int32_t  kappa;        /* road curvature at the ego, upm */
    int32_t  lane_w;
    int32_t  sh_w;
    int32_t  n_lanes;
    int32_t  sh_ok;        /* usable shoulder length ahead */
    int32_t  lane;         /* ego lane index, MW_LANE_SHOULDER = -1 */
    int32_t  e;            /* offset from the ego lane centre */
    uint32_t n_t;          /* targets used */
    uint32_t drv_ok;       /* driver input fresh and valid */
    uint32_t score_ok;
    int32_t  score;
    int32_t  hw;           /* hand wheel, mrad (only meaningful when drv_ok) */
    int32_t  hw_rate;
    uint32_t rsc_ok;       /* rescue proposal fresh, valid, process alive */
} mw_view_t;

static int32_t lane_of(int32_t d, int32_t w, int32_t n)
{
    int32_t half = w / 2;
    int32_t idx;
    if (d < -half) {
        return MW_LANE_SHOULDER;
    }
    idx = (d + half) / w;
    return (idx > (n - 1)) ? (n - 1) : idx;
}

static int32_t lane_centre(int32_t lane, int32_t w, int32_t sh_w)
{
    return (lane < 0) ? (-(w + sh_w) / 2) : (lane * w);
}

static uint32_t shoulder_reachable(const mw_view_t *w)
{
    return ((w->sh_w >= MW_CORE_SHOULDER_MIN_W_MM) &&
            (w->sh_ok >= MW_CORE_SHOULDER_MIN_LEN_MM)) ? 1u : 0u;
}

/* ==== Validators (P8): read only *p; accept only documented ranges ====
 * Driver: type, version, |hand_wheel| <= MW_HAND_WHEEL_MAX_MRAD,
 * |rate| <= MW_HW_RATE_MAX_MRAD_S, pedals and score in 0..MW_PM_MAX,
 * flags inside MW_DRV_F_KNOWN with at most one source bit.
 * hdr.seq, hdr.t_send_ns, sample_age_ms and host_seq take any value. */
static int32_t in_range(int32_t x, int32_t lo, int32_t hi)
{
    return ((x >= lo) && (x <= hi)) ? 1 : 0;
}

int32_t mw_validate_driver_prop(const mw_driver_prop_t *p)
{
    const uint32_t src = MW_DRV_F_SRC_PHONE | MW_DRV_F_SRC_MOUSE |
                         MW_DRV_F_SRC_REPLAY | MW_DRV_F_SRC_SYNTH;
    uint32_t s;
    if (p == 0) {
        return MW_E_TYPE;
    }
    if (p->hdr.type != (uint16_t)MW_MSG_DRIVER_PROP) {
        return MW_E_TYPE;
    }
    if (p->hdr.version != (uint16_t)MW_WIRE_VERSION) {
        return MW_E_VERSION;
    }
    if ((in_range(p->hand_wheel_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD) == 0) ||
        (in_range(p->hand_wheel_rate_mrad_s, -MW_HW_RATE_MAX_MRAD_S, MW_HW_RATE_MAX_MRAD_S) == 0) ||
        (in_range(p->accel_pedal_pm, 0, MW_PM_MAX) == 0) ||
        (in_range(p->brake_pedal_pm, 0, MW_PM_MAX) == 0) ||
        (in_range(p->mind_score_pm, 0, MW_PM_MAX) == 0)) {
        return MW_E_RANGE;
    }
    if ((p->flags & ~MW_DRV_F_KNOWN) != 0u) {
        return MW_E_FLAGS;
    }
    s = p->flags & src;
    if ((s & (s - 1u)) != 0u) {      /* more than one source bit */
        return MW_E_FLAGS;
    }
    return MW_OK;
}

/* Rescue: type, version, |road_wheel| <= MW_ROAD_WHEEL_MAX_URAD,
 * |accel| <= MW_ACCEL_MAX_MM_S2, target_lane MW_LANE_SHOULDER or
 * 0..n_lanes-1 (n_lanes outside 1..MW_CORE_N_LANES_MAX leaves only the
 * shoulder), flags inside MW_RSC_F_KNOWN, |pred_d| <= MW_LATERAL_MAX_MM,
 * sigma in 0..MW_SIGMA_MAX_MM. plan_seq and state_tick take any value. */
int32_t mw_validate_rescue_prop(const mw_rescue_prop_t *p, int32_t n_lanes)
{
    int32_t max_lane;
    uint32_t i;
    if (p == 0) {
        return MW_E_TYPE;
    }
    if (p->hdr.type != (uint16_t)MW_MSG_RESCUE_PROP) {
        return MW_E_TYPE;
    }
    if (p->hdr.version != (uint16_t)MW_WIRE_VERSION) {
        return MW_E_VERSION;
    }
    if ((in_range(p->road_wheel_urad, -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD) == 0) ||
        (in_range(p->accel_mm_s2, -MW_ACCEL_MAX_MM_S2, MW_ACCEL_MAX_MM_S2) == 0)) {
        return MW_E_RANGE;
    }
    for (i = 0u; i < MW_PRED_N; i++) {
        if ((in_range(p->pred_d_mm[i], -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM) == 0) ||
            (in_range(p->pred_sigma_mm[i], 0, MW_SIGMA_MAX_MM) == 0)) {
            return MW_E_RANGE;
        }
    }
    if ((p->flags & ~MW_RSC_F_KNOWN) != 0u) {
        return MW_E_FLAGS;
    }
    max_lane = ((n_lanes >= 1) && (n_lanes <= MW_CORE_N_LANES_MAX)) ? (n_lanes - 1) : -1;
    if ((p->target_lane != MW_LANE_SHOULDER) && (in_range(p->target_lane, 0, max_lane) == 0)) {
        return MW_E_LANE;
    }
    return MW_OK;
}

/* ==== Pure helpers (exposed for tests and proofs) ==== */

/* dv^2 / (2 (g - dv * 0.4 s - 2 m)) with dv = v_rear - v_ego. Impossible
 * geometry (overlap, or the rear car inside the reaction distance)
 * saturates to INT32_MAX, which every caller treats as "reject". */
int32_t mw_rear_decel_required_mm_s2(int64_t gap_mm, int32_t v_rear_mm_s, int32_t v_ego_mm_s)
{
    const int64_t g = clamp_i64(gap_mm, -((int64_t)1 << 40), (int64_t)1 << 40);
    const int64_t vr = clamp_i64((int64_t)v_rear_mm_s, -(int64_t)MW_SPEED_MAX_MM_S, (int64_t)MW_SPEED_MAX_MM_S);
    const int64_t ve = clamp_i64((int64_t)v_ego_mm_s, -(int64_t)MW_SPEED_MAX_MM_S, (int64_t)MW_SPEED_MAX_MM_S);
    const int64_t dv = vr - ve;
    int64_t room;
    if (g < (int64_t)MW_REAR_MIN_GAP_MM) {
        return INT32_MAX;
    }
    if (dv <= 0) {
        return 0;
    }
    room = g - ((dv * (int64_t)MW_REAR_REACT_MS) / 1000) - (int64_t)MW_REAR_MIN_GAP_MM;
    if (room <= 0) {
        return INT32_MAX;
    }
    return sat_i32((dv * dv) / (2 * room));
}

/* v^2 (delta / L - kappa): v^2 * delta_urad / (1e6 L_mm) - v^2 * kappa_upm / 1e9. */
int32_t mw_lat_accel_mm_s2(int32_t speed_mm_s, int32_t road_wheel_urad, int32_t curv_upm)
{
    const int64_t v = clamp_i64((int64_t)speed_mm_s, -(int64_t)MW_SPEED_MAX_MM_S, (int64_t)MW_SPEED_MAX_MM_S);
    const int64_t v2 = v * v;
    const int64_t steer = (v2 * (int64_t)road_wheel_urad) / ((int64_t)1000000 * (int64_t)MW_WHEELBASE_MM);
    const int64_t road = (v2 * (int64_t)curv_upm) / (int64_t)1000000000;
    return sat_i32(steer - road);
}

/* ==== Input sanitiser ==== */

static uint32_t age_add(uint32_t a, uint32_t b)
{
    return ((0xFFFFFFFFu - a) < b) ? 0xFFFFFFFFu : (a + b);
}

static void make_view(const mw_core_in_t *in, mw_view_t *w)
{
    const mw_driver_prop_t *dp = &in->driver;
    int64_t vl;
    w->s = clamp_i64(in->ego.s_mm, -MW_CORE_S_ABS_MAX_MM, MW_CORE_S_ABS_MAX_MM);
    w->d = clamp_i32(in->ego.d_mm, -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM);
    w->psi = clamp_i32(in->ego.heading_urad, -MW_CORE_HEADING_MAX_URAD, MW_CORE_HEADING_MAX_URAD);
    w->v = clamp_i32(in->ego.speed_mm_s, 0, MW_SPEED_MAX_MM_S);
    vl = ((int64_t)w->v * (int64_t)w->psi) / 1000000;
    w->v_lat = sat_i32(vl);
    w->kappa = clamp_i32(in->road.curv_upm[0], -MW_CORE_CURV_MAX_UPM, MW_CORE_CURV_MAX_UPM);
    w->lane_w = clamp_i32(in->road.lane_width_mm, MW_CORE_LANE_W_MIN_MM, MW_CORE_LANE_W_MAX_MM);
    w->sh_w = clamp_i32(in->road.shoulder_width_mm, 0, MW_CORE_SHOULDER_W_MAX_MM);
    w->n_lanes = clamp_i32(in->road.n_lanes, 1, MW_CORE_N_LANES_MAX);
    w->sh_ok = clamp_i32(in->road.shoulder_ok_mm, 0, MW_CORE_SHOULDER_OK_MAX_MM);
    w->lane = lane_of(w->d, w->lane_w, w->n_lanes);
    w->e = w->d - lane_centre(w->lane, w->lane_w, w->sh_w);
    w->n_t = (in->n_targets > MW_MAX_TARGETS) ? MW_MAX_TARGETS : in->n_targets;

    w->drv_ok = ((mw_validate_driver_prop(dp) == MW_OK) && (in->driver_alive != 0u) &&
                 ((dp->flags & MW_DRV_F_INPUT_VALID) != 0u) &&
                 (age_add(in->driver_age_ms, dp->sample_age_ms) <= MW_DRIVER_STALE_MS)) ? 1u : 0u;
    w->hw = (w->drv_ok != 0u) ? dp->hand_wheel_mrad : 0;
    w->hw_rate = (w->drv_ok != 0u) ? dp->hand_wheel_rate_mrad_s : 0;
    w->score_ok = ((w->drv_ok != 0u) && ((dp->flags & MW_DRV_F_SCORE_VALID) != 0u)) ? 1u : 0u;
    w->score = (w->score_ok != 0u) ? dp->mind_score_pm : MW_PM_MAX;
    w->rsc_ok = ((mw_validate_rescue_prop(&in->rescue, w->n_lanes) == MW_OK) &&
                 (in->rescue_alive != 0u) && (in->rescue_age_ms <= MW_RESCUE_STALE_MS)) ? 1u : 0u;
}

/* ==== Traffic ==== */

typedef struct mw_tgt_view {
    int64_t ds;            /* target centre minus ego centre, along the road */
    int32_t d;
    int32_t v;
    int32_t half_len;      /* target half length + ego half length */
    int32_t _pad0;
} mw_tgt_view_t;

static void tgt_view(const mw_target_t *t, const mw_view_t *w, mw_tgt_view_t *o)
{
    const int64_t ts = clamp_i64(t->s_mm, -MW_CORE_S_ABS_MAX_MM, MW_CORE_S_ABS_MAX_MM);
    o->ds = ts - w->s;
    o->d = clamp_i32(t->d_mm, -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM);
    o->v = clamp_i32(t->speed_mm_s, 0, MW_SPEED_MAX_MM_S);
    o->half_len = (clamp_i32(t->length_mm, 0, MW_CORE_TGT_LEN_MAX_MM) + MW_CORE_EGO_LENGTH_MM) / 2;
}

static uint32_t in_lane(int32_t d, int32_t lane, const mw_view_t *w)
{
    const int32_t c = lane_centre(lane, w->lane_w, w->sh_w);
    const int32_t half = (lane < 0) ? (w->sh_w / 2) : (w->lane_w / 2);
    return (abs_sat(d - c) < half) ? 1u : 0u;
}

/* A vehicle in `lane` overlapping the ego +/- MW_CORE_SIDE_WINDOW_MM. */
static uint32_t lane_busy_alongside(const mw_core_in_t *in, const mw_view_t *w, int32_t lane)
{
    uint32_t i;
    uint32_t busy = 0u;
    mw_tgt_view_t t;
    for (i = 0u; i < MW_MAX_TARGETS; i++) {
        if (i < w->n_t) {
            tgt_view(&in->targets[i], w, &t);
            if ((in_lane(t.d, lane, w) != 0u) &&
                (clamp_i64((t.ds < 0) ? -t.ds : t.ds, 0, (int64_t)1 << 40) <
                 ((int64_t)t.half_len + MW_CORE_SIDE_WINDOW_MM))) {
                busy = 1u;
            }
        }
    }
    return busy;
}

/* Lane-change check for `lane`: the worst braking a vehicle behind would
 * need (INT32_MAX for a vehicle alongside), and whether a vehicle ahead in
 * that lane is too close (gap < 10 m or < 3 s of closing). */
static int32_t lane_check(const mw_core_in_t *in, const mw_view_t *w, int32_t lane,
                          uint32_t *front_blocked)
{
    uint32_t i;
    int32_t worst = 0;
    int32_t req;
    int64_t gap;
    int64_t need;
    mw_tgt_view_t t;
    *front_blocked = 0u;
    for (i = 0u; i < MW_MAX_TARGETS; i++) {
        tgt_view(&in->targets[i], w, &t);
        if ((i < w->n_t) && (in_lane(t.d, lane, w) != 0u)) {
            if (t.ds < 0) {
                gap = -t.ds - (int64_t)t.half_len;
                req = mw_rear_decel_required_mm_s2(gap, t.v, w->v);
            } else {
                gap = t.ds - (int64_t)t.half_len;
                req = (gap < 0) ? INT32_MAX : 0;
                need = (int64_t)MW_CORE_LC_FRONT_MIN_MM +
                       ((((int64_t)w->v - (int64_t)t.v) > 0) ?
                        ((((int64_t)w->v - (int64_t)t.v) * (int64_t)MW_CORE_LC_FRONT_TTC_MS) / 1000) : 0);
                if (gap < need) {
                    *front_blocked = 1u;
                }
            }
            worst = (req > worst) ? req : worst;
        }
    }
    return worst;
}

/* Emergency braking: a vehicle ahead overlapping the ego's path with a
 * time-to-collision under MW_AEB_TTC_MS. Returns the braking to apply
 * (positive mm/s^2, at most MW_AEB_DECEL_MAX_MM_S2), or 0. */
static int32_t aeb_decel(const mw_core_in_t *in, const mw_view_t *w)
{
    uint32_t i;
    int32_t worst = 0;
    int64_t gap;
    int64_t closing;
    int64_t req;
    int32_t half_w;
    mw_tgt_view_t t;
    for (i = 0u; i < MW_MAX_TARGETS; i++) {
        tgt_view(&in->targets[i], w, &t);
        half_w = (clamp_i32(in->targets[i].width_mm, 0, MW_CORE_TGT_W_MAX_MM) + MW_CORE_EGO_WIDTH_MM) / 2;
        if ((i < w->n_t) && (t.ds >= 0) && (abs_sat(t.d - w->d) < half_w)) {
            gap = t.ds - (int64_t)t.half_len;
            closing = (int64_t)w->v - (int64_t)t.v;
            if (closing > 0) {
                if (gap <= 0) {
                    req = MW_AEB_DECEL_MAX_MM_S2;
                } else if ((gap * 1000) < (closing * (int64_t)MW_AEB_TTC_MS)) {
                    req = (closing * closing * 3) / (4 * gap);     /* 1.5 x v^2 / (2 g) */
                    req = clamp_i64(req, MW_R79_RMF_DECEL_MAX_MM_S2, MW_AEB_DECEL_MAX_MM_S2);
                } else {
                    req = 0;
                }
                worst = (req > (int64_t)worst) ? (int32_t)req : worst;
            }
        }
    }
    return worst;
}

/* ==== Lateral control ==== */

/* Road-wheel angle that adds lateral acceleration `a` (mm/s^2): a L / v^2. */
static int32_t rw_for_accel(int32_t a_mm_s2, int32_t v_mm_s)
{
    const int64_t v = (v_mm_s < MW_CORE_V_MIN_STEER_MM_S) ? MW_CORE_V_MIN_STEER_MM_S : v_mm_s;
    return sat_i32(((int64_t)a_mm_s2 * (int64_t)MW_WHEELBASE_MM * 1000000) / (v * v));
}

/* Road-wheel angle that follows the road curvature: L * kappa. */
static int32_t rw_for_curve(int32_t kappa_upm)
{
    return (int32_t)(((int64_t)kappa_upm * (int64_t)MW_WHEELBASE_MM) / 1000);
}

/* PD on lateral error and lateral speed, as extra lateral acceleration. */
static int32_t pd_accel(int32_t err_mm, int32_t v_lat, int32_t ke_pm, int32_t kv_pm, int32_t lim)
{
    const int64_t a = -(((int64_t)err_mm * ke_pm) + ((int64_t)v_lat * kv_pm)) / 1000;
    return (int32_t)clamp_i64(a, -(int64_t)lim, (int64_t)lim);
}

/* Fallback: centre on d_target, curvature feedforward, extra lateral
 * acceleration within +/- lim. */
static int32_t fallback_rw(const mw_view_t *w, int32_t d_target, int32_t lim)
{
    const int32_t a = pd_accel(w->d - d_target, w->v_lat, MW_CORE_FB_KE_PM, MW_CORE_FB_KV_PM, lim);
    return sat_i32((int64_t)rw_for_curve(w->kappa) + (int64_t)rw_for_accel(a, w->v));
}

/* Driver support: gain g_pm (0..1000) of a bounded PD toward d_ref. With
 * edge_only, nothing happens inside +/- MW_CORE_SUP_EDGE_MM of d_ref, so the
 * support never answers a question or resists a 10 cm answer. */
static int32_t support_rw(const mw_view_t *w, int32_t d_ref, int32_t g_pm, uint32_t edge_only)
{
    int32_t err = w->d - d_ref;
    int32_t a;
    if (edge_only != 0u) {
        if (abs_sat(err) <= MW_CORE_SUP_EDGE_MM) {
            return 0;
        }
        err = err - (sign_i32(err) * MW_CORE_SUP_EDGE_MM);
    }
    a = pd_accel(err, w->v_lat, MW_CORE_SUP_KE_PM, MW_CORE_SUP_KV_PM, MW_CORE_SUP_LAT_MAX_MM_S2);
    a = (int32_t)(((int64_t)a * clamp_i32(g_pm, 0, 1000)) / 1000);
    return (w->v < MW_CORE_V_MIN_STEER_MM_S) ? 0 : rw_for_accel(a, w->v);
}

/* ==== Steering question ==== */

/* Side rule: never toward a vehicle alongside; random when centred
 * (|offset| <= MW_Q_CENTRED_MM); otherwise toward the lane centre. */
static uint32_t pick_side(const mw_core_in_t *in, const mw_view_t *w, uint32_t bits)
{
    const uint32_t left = ((w->lane + 1) <= (w->n_lanes - 1)) ? lane_busy_alongside(in, w, w->lane + 1) : 0u;
    const uint32_t right = lane_busy_alongside(in, w, w->lane - 1);
    uint32_t side;
    if (left != right) {
        side = (left != 0u) ? MW_CUE_RIGHT : MW_CUE_LEFT;
    } else if (abs_sat(w->e) <= MW_Q_CENTRED_MM) {
        side = ((bits & 1u) != 0u) ? MW_CUE_LEFT : MW_CUE_RIGHT;
    } else {
        side = (w->e > 0) ? MW_CUE_RIGHT : MW_CUE_LEFT;
    }
    return side;
}

static void q_begin(const mw_core_in_t *in, const mw_view_t *w, mw_core_state_t *st)
{
    st->q_side = pick_side(in, w, st->lfsr ^ in->rand32);
    st->q_d0_mm = w->d;
    st->q_hw0_mrad = w->hw;
    st->q_started = 0u;
    st->q_reversals = 0u;
    st->q_last_sign = 0;
    st->counters[MW_CNT_Q_ASKED]++;
}

static void q_end(mw_core_state_t *st, uint32_t q2, uint32_t reason)
{
    const uint32_t start = (st->q_started >= MW_CORE_QS_DONE) ? 0u : (st->q_started & MW_CORE_QS_START_MASK);
    st->q_started = MW_CORE_QS_DONE | ((q2 != 0u) ? MW_CORE_QS_Q2 : 0u) |
                    (start << MW_CORE_QS_START_SHIFT) | (reason & MW_CORE_QS_REASON_MASK);
    st->counters[(reason == 0u) ? MW_CNT_Q_PASSED : MW_CNT_Q_FAILED]++;
}

static uint32_t q_running(const mw_core_state_t *st)
{
    return ((st->q_side != MW_CUE_NONE) && ((st->q_started & MW_CORE_QS_DONE) == 0u)) ? 1u : 0u;
}

#define MW_QR_RUNNING  0xFFu
#define MW_QR_PASS     0u        /* otherwise a MW_Q_FAIL_* reason */

/* One tick of a running question; q_e = ms since the cue. */
static uint32_t q_step(mw_core_state_t *st, const mw_view_t *w, uint32_t q_e)
{
    const int32_t sg = (st->q_side == MW_CUE_LEFT) ? 1 : -1;
    const int32_t move = (w->d - clamp_i32(st->q_d0_mm, -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM)) * sg;
    const int32_t hw = (w->drv_ok != 0u) ? w->hw : clamp_i32(st->q_hw0_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD);
    const int32_t rate = w->hw_rate * sg;
    int32_t rel;
    int32_t s;
    if (q_e < MW_CORE_Q_ANTICIPATE_MS) {
        st->q_hw0_mrad = hw;             /* earlier motion is not a response */
        return MW_QR_RUNNING;
    }
    if (abs_sat(w->hw_rate) > MW_CORE_JERK_MRAD_S) {
        return MW_Q_FAIL_OSCILLATION;
    }
    if (st->q_started == 0u) {
        rel = (hw - clamp_i32(st->q_hw0_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD)) * sg;
        if (rel < 0) {
            st->q_hw0_mrad = hw;         /* reference = most-away point */
            rel = 0;
        }
        if (rel >= MW_Q_MIN_HW_DEFLECT_MRAD) {
            st->q_started = q_e + 1u;
            st->q_last_sign = 1;
        } else if (move <= -MW_CORE_Q_WRONG_MM) {
            return MW_Q_FAIL_WRONG_SIDE;
        } else if (q_e >= MW_Q_INIT_WINDOW_MS) {
            return MW_Q_FAIL_NO_START;
        } else {
            return MW_QR_RUNNING;
        }
    } else {
        s = (rate > MW_CORE_RATE_DEADBAND_MRAD_S) ? 1 : ((rate < -MW_CORE_RATE_DEADBAND_MRAD_S) ? -1 : 0);
        if (s != 0) {
            if (s != st->q_last_sign) {
                st->q_reversals++;
            }
            st->q_last_sign = s;
        }
        if (st->q_reversals > MW_Q_MAX_REVERSALS) {
            return MW_Q_FAIL_OSCILLATION;
        }
    }
    if (move >= MW_Q_MIN_MOVE_MM) {
        return MW_QR_PASS;
    }
    return (q_e >= MW_Q_COMPLETE_WINDOW_MS) ? MW_Q_FAIL_NO_MOVE : MW_QR_RUNNING;
}

/* ==== Purposeful input ====
 * Used only while no question runs: q_hw0_mrad holds the gesture's start
 * position, q_last_sign its direction, purposeful_ms its duration.
 * Returns 1 once a smooth one-direction gesture of >= PURP_DEFLECT has
 * lasted MW_HANDBACK_HOLD_MS. A reversal, a jerk or lost input resets it.
 * Motion of >= PURP_RATE_MIN against a gesture that has made no progress
 * (the wheel at or behind its start) starts a new gesture that way: a slow
 * gesture is not absorbed by an earlier twitch's timer (finding F2). */
static uint32_t purposeful_step(mw_core_state_t *st, const mw_view_t *w)
{
    const int32_t rate = w->hw_rate;
    const int32_t dir = sign_i32(st->q_last_sign);
    int32_t dev;
    if ((w->drv_ok == 0u) || (abs_sat(rate) > MW_CORE_JERK_MRAD_S) ||
        ((st->purposeful_ms != 0u) && ((rate * dir) < -MW_CORE_RATE_DEADBAND_MRAD_S))) {
        st->purposeful_ms = 0u;
        st->q_last_sign = 0;
        st->q_hw0_mrad = w->hw;
        return 0u;
    }
    dev = (w->hw - clamp_i32(st->q_hw0_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD)) * dir;
    if ((st->purposeful_ms == 0u) || (dir == 0) ||
        (((rate * dir) <= -MW_CORE_PURP_RATE_MIN_MRAD_S) && (dev <= 0))) {
        st->q_hw0_mrad = w->hw;
        st->q_last_sign = 0;
        st->purposeful_ms = 0u;
        if (abs_sat(rate) >= MW_CORE_PURP_RATE_MIN_MRAD_S) {
            st->purposeful_ms = 1u;
            st->q_last_sign = sign_i32(rate);
        }
        return 0u;
    }
    if (st->purposeful_ms < 0x7FFFFFFFu) {
        st->purposeful_ms++;
    }
    return ((st->purposeful_ms >= MW_HANDBACK_HOLD_MS) && (dev >= MW_CORE_PURP_DEFLECT_MRAD)) ? 1u : 0u;
}

static void purposeful_reset(mw_core_state_t *st, const mw_view_t *w)
{
    st->purposeful_ms = 0u;
    st->q_last_sign = 0;
    st->q_hw0_mrad = w->hw;
}

/* ==== Rescue AI earned authority ==== */

static void pred_clear(mw_core_state_t *st)
{
    uint32_t i;
    for (i = 0u; i < MW_PRED_RING_N; i++) {
        st->pred[i].valid = 0u;
    }
    st->pred_head = 0u;
}

static void trust_add(mw_core_state_t *st, int32_t delta)
{
    st->ai_trust_pm = clamp_i32(sat_i32((int64_t)st->ai_trust_pm + delta), 0, MW_PM_MAX);
}

/* Score every prediction that has come due against the measured position.
 * pred[].valid holds 1 + horizon index. A miss is worse than the horizon's
 * tolerance or 3 sigma. */
static void pred_check(mw_core_state_t *st, const mw_view_t *w, uint32_t tick)
{
    static const int32_t tol[MW_PRED_N] = { MW_CORE_PRED_TOL_H0_MM, MW_AI_PRED_TOL_MM, MW_CORE_PRED_TOL_H2_MM };
    uint32_t i;
    uint32_t h;
    int32_t miss;
    int32_t lim;
    for (i = 0u; i < MW_PRED_RING_N; i++) {
        h = st->pred[i].valid;
        if ((h >= 1u) && (h <= MW_PRED_N) && (reached(tick, st->pred[i].due_tick) != 0u)) {
            miss = abs_sat(w->d - clamp_i32(st->pred[i].d_pred_mm, -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM));
            lim = clamp_i32(st->pred[i].sigma_mm, 0, MW_SIGMA_MAX_MM) * 3;
            lim = (lim < tol[h - 1u]) ? lim : tol[h - 1u];
            trust_add(st, (miss > lim) ? -MW_CORE_AI_MISS_PM : MW_CORE_AI_HIT_PM);
            st->pred[i].valid = 0u;
        }
    }
}

/* Store the three predictions of a fresh proposal (age <= 10 ms), at most
 * one proposal per MW_CORE_PRED_SPACING_MS, so 64 entries cover 500 ms. */
static void pred_store(mw_core_state_t *st, const mw_core_in_t *in)
{
    static const uint32_t hor[MW_PRED_N] = { MW_PRED_H0_MS, MW_PRED_H1_MS, MW_PRED_H2_MS };
    const mw_pred_rec_t *last = &st->pred[(st->pred_head + MW_PRED_RING_N - 1u) % MW_PRED_RING_N];
    uint32_t i;
    uint32_t k;
    if (in->rescue_age_ms > MW_CORE_PRED_FRESH_MS) {
        return;
    }
    if ((last->valid != 0u) &&
        (elapsed_ms(in->tick, last->due_tick - MW_PRED_H2_MS) < MW_CORE_PRED_SPACING_MS)) {
        return;
    }
    for (i = 0u; i < MW_PRED_N; i++) {
        k = st->pred_head % MW_PRED_RING_N;
        st->pred[k].due_tick = in->tick + hor[i] - in->rescue_age_ms;
        st->pred[k].d_pred_mm = in->rescue.pred_d_mm[i];
        st->pred[k].sigma_mm = in->rescue.pred_sigma_mm[i];
        st->pred[k].valid = i + 1u;
        st->pred_head = (k + 1u) % MW_PRED_RING_N;
    }
}

static void ai_demote(mw_core_state_t *st, uint32_t tick, uint32_t *ev, uint32_t why)
{
    *ev |= why;
    st->ai_demoted_until = tick + MW_AI_DEMOTE_MS;
    st->counters[MW_CNT_AI_DEMOTIONS]++;
}

/* RESCUE or FALLBACK for this intervention tick. `first` = the RMF_START tick. */
static uint32_t ai_authority(mw_core_state_t *st, const mw_core_in_t *in, const mw_view_t *w,
                             uint32_t first, uint32_t *ev)
{
    uint32_t auth = MW_AUTH_FALLBACK;
    if (in->rescue_alive != 0u) {
        pred_check(st, w, in->tick);
        if (w->rsc_ok != 0u) {
            pred_store(st, in);
        }
    }
    if ((first == 0u) && (st->authority == MW_AUTH_RESCUE)) {
        if (in->rescue_alive == 0u) {
            st->ai_trust_pm = (st->ai_trust_pm < MW_CORE_AI_GONE_TRUST_PM) ? st->ai_trust_pm : MW_CORE_AI_GONE_TRUST_PM;
            pred_clear(st);
            ai_demote(st, in->tick, ev, MW_EV_AI_GONE);
        } else if (w->rsc_ok == 0u) {
            ai_demote(st, in->tick, ev, MW_EV_AI_STALE);
        } else if (st->ai_trust_pm < MW_AI_TRUST_MIN_PM) {
            ai_demote(st, in->tick, ev, MW_EV_AI_DEMOTED);
        } else {
            auth = MW_AUTH_RESCUE;
        }
    } else if ((w->rsc_ok != 0u) && (reached(in->tick, st->ai_demoted_until) != 0u) &&
               (st->ai_trust_pm >= ((first != 0u) ? MW_AI_TRUST_MIN_PM : MW_CORE_AI_RESTORE_PM))) {
        auth = MW_AUTH_RESCUE;
        if (first == 0u) {
            *ev |= MW_EV_AI_RESTORED;
        }
    } else {
        auth = MW_AUTH_FALLBACK;
    }
    return auth;
}

/* ==== Phases ==== */

#define MW_CORE_Q_REFRACTORY_MS        10000u     /* no score-triggered question this soon after one */

static void to_normal(mw_core_state_t *st, uint32_t tick)
{
    st->phase = MW_PH_NORMAL;
    st->authority = MW_AUTH_DRIVER;
    st->phase_t0 = tick;
    st->low_score_t0 = 0u;
    st->lc_active = 0u;
}

static void handback(mw_core_state_t *st, uint32_t tick, uint32_t *ev)
{
    to_normal(st, tick);
    st->q_side = MW_CUE_NONE;
    st->counters[MW_CNT_HANDBACKS]++;
    *ev |= MW_EV_HANDBACK;
}

static void rmf_start(const mw_core_in_t *in, const mw_view_t *w, mw_core_state_t *st, uint32_t *ev)
{
    st->phase = MW_PH_RMF_HOLD;
    st->phase_t0 = in->tick;
    st->rmf_t0 = in->tick;
    st->lc_active = 0u;
    st->lc_target_lane = MW_CORE_LANE_UNSET;
    st->ai_trust_pm = (in->rescue_alive != 0u) ? MW_AI_TRUST_INIT_PM : MW_CORE_AI_GONE_TRUST_PM;
    st->ai_demoted_until = in->tick;
    pred_clear(st);
    purposeful_reset(st, w);
    st->counters[MW_CNT_TAKEOVERS]++;
    *ev |= MW_EV_RMF_START;
}

/* NORMAL, ASK1, ASK2. Returns 1 when the driver is confirmed unavailable:
 * Q1 failed, Q2 failed, the spoken check-in got no purposeful answer, and
 * at least MW_CORE_WARN_TO_RMF_MS passed since the first warning (rmf_t0). */
static uint32_t ask_logic(const mw_core_in_t *in, const mw_view_t *w, mw_core_state_t *st, uint32_t *ev)
{
    const uint32_t tick = in->tick;
    /* Score-triggered questions wait for a laterally steady car (a cue during
     * a lane change would fail an alert driver on momentum alone), for at
     * most MW_CORE_Q_DEFER_MAX_MS. */
    const uint32_t steady = (abs_sat(w->v_lat) <= MW_CORE_Q_STEADY_MM_S) ? 1u : 0u;
    const uint32_t low_long = ((st->low_score_t0 != 0u) &&
                               (elapsed_ms(tick, st->low_score_t0) >= MW_SCORE_ASK_HOLD_MS) &&
                               ((steady != 0u) || (elapsed_ms(tick, st->low_score_t0) >=
                                                   (MW_SCORE_ASK_HOLD_MS + MW_CORE_Q_DEFER_MAX_MS))) &&
                               (w->v >= MW_CORE_Q_MIN_SPEED_MM_S) &&
                               (elapsed_ms(tick, st->phase_t0) >= MW_CORE_Q_REFRACTORY_MS)) ? 1u : 0u;
    uint32_t r;
    uint32_t confirmed = 0u;
    if (st->phase == MW_PH_NORMAL) {
        if ((w->drv_ok == 0u) || (low_long != 0u)) {
            *ev |= (w->drv_ok == 0u) ? (MW_EV_DRIVER_STALE | MW_EV_Q1_START) : MW_EV_Q1_START;
            st->phase = MW_PH_ASK1;
            st->phase_t0 = tick;
            st->rmf_t0 = tick;                       /* first warning */
            q_begin(in, w, st);
        }
    } else if (st->phase == MW_PH_ASK1) {
        r = q_step(st, w, elapsed_ms(tick, st->phase_t0));
        if (r != MW_QR_RUNNING) {
            q_end(st, 0u, r);
            *ev |= (r == MW_QR_PASS) ? MW_EV_Q1_PASS : MW_EV_Q1_FAIL;
            if (r == MW_QR_PASS) {
                to_normal(st, tick);
            } else {
                st->phase = MW_PH_ASK2;              /* pause, then Q2 + check-in */
                st->phase_t0 = tick;
            }
        }
    } else if ((st->q_started & (MW_CORE_QS_DONE | MW_CORE_QS_Q2)) == MW_CORE_QS_DONE) {
        if ((elapsed_ms(tick, st->phase_t0) >= MW_Q_PAUSE_MS) &&
            ((steady != 0u) || (w->drv_ok == 0u) ||
             (elapsed_ms(tick, st->phase_t0) >= (MW_Q_PAUSE_MS + MW_CORE_Q_DEFER_MAX_MS)))) {
            st->phase_t0 = tick - MW_Q_PAUSE_MS;     /* Q2's clock starts at its cue */
            q_begin(in, w, st);
            *ev |= MW_EV_Q2_START;
        }
    } else if ((st->q_started & MW_CORE_QS_DONE) == 0u) {
        r = q_step(st, w, elapsed_ms(tick, st->phase_t0 + MW_Q_PAUSE_MS));
        if (r != MW_QR_RUNNING) {
            q_end(st, 1u, r);
            *ev |= (r == MW_QR_PASS) ? MW_EV_Q2_PASS : MW_EV_Q2_FAIL;
            if (r == MW_QR_PASS) {
                to_normal(st, tick);
            } else {
                purposeful_reset(st, w);
            }
        }
    } else if (elapsed_ms(tick, st->rmf_t0) >= MW_CORE_WARN_TO_RMF_MS) {
        confirmed = 1u;
    } else if (purposeful_step(st, w) != 0u) {
        handback(st, tick, ev);                      /* the check-in was answered */
    } else {
        confirmed = 0u;
    }
    return confirmed;
}

/* The next lane toward the target stop area (the shoulder, right of lane 0). */
static int32_t next_lane_right(const mw_view_t *w)
{
    return (w->lane <= 0) ? MW_LANE_SHOULDER : (w->lane - 1);
}

static void lc_approve(mw_core_state_t *st, int32_t lane, uint32_t tick, uint32_t *ev)
{
    st->lc_active = 1u;
    st->lc_target_lane = lane;
    st->phase = MW_PH_RMF_LANE_CHANGE;
    st->phase_t0 = tick;
    *ev |= MW_EV_LC_APPROVED;
}

static void lc_abort(mw_core_state_t *st, const mw_view_t *w, uint32_t tick, uint32_t *ev, uint32_t why)
{
    st->lc_active = 0u;
    st->lc_target_lane = w->lane;
    st->phase = MW_PH_RMF_HOLD;
    st->phase_t0 = tick;
    st->counters[MW_CNT_LC_REJECTS] += (why != 0u) ? 1u : 0u;
    *ev |= why;
}

/* A lane-change request from the AI while it holds authority. Illegal
 * requests demote it at once (ARCHITECTURE.md 4.4). Returns the authority. */
static uint32_t ai_lc_request(const mw_core_in_t *in, const mw_view_t *w, mw_core_state_t *st,
                              uint32_t el, uint32_t *ev)
{
    const int32_t cand = next_lane_right(w);
    uint32_t front = 0u;
    uint32_t why = 0u;
    if (el < MW_R79_RMF_LC_DELAY_MS) {
        why = MW_EV_LC_REJECT_EARLY;
    } else if ((in->rescue.target_lane != cand) || (shoulder_reachable(w) == 0u)) {
        why = MW_EV_AI_DEMOTED;
    } else if (lane_check(in, w, cand, &front) > MW_R79_RMF_REAR_DECEL_MAX_MM_S2) {
        why = MW_EV_LC_REJECT_REAR;
    } else if (front == 0u) {
        lc_approve(st, cand, in->tick, ev);
    } else {
        why = 0u;                                    /* a car ahead in the gap: wait */
    }
    if (why != 0u) {
        st->counters[MW_CNT_LC_REJECTS] += (why != MW_EV_AI_DEMOTED) ? 1u : 0u;
        trust_add(st, -MW_CORE_AI_ILLEGAL_PM);
        ai_demote(st, in->tick, ev, why | MW_EV_AI_DEMOTED);
    }
    return (why != 0u) ? MW_AUTH_FALLBACK : MW_AUTH_RESCUE;
}

/* RMF_HOLD, RMF_LANE_CHANGE, RMF_STOPPING, RMF_STOPPED. Returns the authority. */
static uint32_t rmf_logic(const mw_core_in_t *in, const mw_view_t *w, mw_core_state_t *st,
                          uint32_t first, uint32_t *ev)
{
    const uint32_t tick = in->tick;
    const uint32_t el = elapsed_ms(tick, st->rmf_t0);
    uint32_t auth;
    uint32_t front = 0u;
    int32_t cand;
    if (purposeful_step(st, w) != 0u) {
        handback(st, tick, ev);
        return MW_AUTH_DRIVER;
    }
    if (st->phase == MW_PH_RMF_STOPPED) {
        return MW_AUTH_FALLBACK;                     /* the core holds the stopped car */
    }
    auth = ai_authority(st, in, w, first, ev);
    if ((auth == MW_AUTH_RESCUE) &&
        (abs_sat(mw_lat_accel_mm_s2(w->v, in->rescue.road_wheel_urad, w->kappa)) > MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2)) {
        trust_add(st, -MW_CORE_AI_ILLEGAL_PM);
        ai_demote(st, tick, ev, (st->phase == MW_PH_RMF_LANE_CHANGE) ?
                  (MW_EV_LC_REJECT_LAT | MW_EV_AI_DEMOTED) : MW_EV_AI_DEMOTED);
        auth = MW_AUTH_FALLBACK;
    }
    if ((el >= MW_R79_RMF_LC_DELAY_MS) && (st->lc_target_lane == MW_CORE_LANE_UNSET)) {
        /* Lane changes become legal: choose the target stop area once.
         * Later shoulder glitches only block approvals (and the wait times out). */
        st->lc_target_lane = w->lane;
        *ev |= MW_EV_LC_ALLOWED;
        if ((st->phase == MW_PH_RMF_HOLD) && (shoulder_reachable(w) == 0u)) {
            st->phase = MW_PH_RMF_STOPPING;          /* no shoulder: stop in lane */
            st->phase_t0 = tick;
        }
    }
    if (st->phase == MW_PH_RMF_HOLD) {
        if ((w->lane == MW_LANE_SHOULDER) ||
            (el >= (MW_R79_RMF_LC_DELAY_MS + MW_CORE_LC_WAIT_MAX_MS)) ||
            ((auth == MW_AUTH_RESCUE) && ((in->rescue.flags & MW_RSC_F_REQ_STOP) != 0u))) {
            st->phase = MW_PH_RMF_STOPPING;
            st->phase_t0 = tick;
        } else if (auth == MW_AUTH_RESCUE) {
            if ((in->rescue.flags & MW_RSC_F_REQ_LC) != 0u) {
                auth = ai_lc_request(in, w, st, el, ev);
            }
        } else if ((el >= MW_R79_RMF_LC_DELAY_MS) && (shoulder_reachable(w) != 0u)) {
            cand = next_lane_right(w);
            if ((lane_check(in, w, cand, &front) <= MW_R79_RMF_REAR_DECEL_MAX_MM_S2) && (front == 0u)) {
                lc_approve(st, cand, tick, ev);
            }
        } else {
            auth = MW_AUTH_FALLBACK;
        }
    } else if (st->phase == MW_PH_RMF_LANE_CHANGE) {
        if ((abs_sat(w->d - lane_centre(st->lc_target_lane, w->lane_w, w->sh_w)) <= MW_CORE_LC_ARRIVE_MM) &&
            (abs_sat(w->v_lat) <= MW_CORE_LC_ARRIVE_VLAT_MM_S)) {
            st->lc_active = 0u;
            st->phase = (st->lc_target_lane == MW_LANE_SHOULDER) ? MW_PH_RMF_STOPPING : MW_PH_RMF_HOLD;
            st->phase_t0 = tick;
        } else if (elapsed_ms(tick, st->phase_t0) >= MW_CORE_LC_MAX_MS) {
            lc_abort(st, w, tick, ev, 0u);
        } else {
            st->lc_active = 1u;
        }
    } else if (w->v < MW_RMF_STOP_SPEED_MM_S) {
        st->phase = MW_PH_RMF_STOPPED;
        st->phase_t0 = tick;
        *ev |= MW_EV_STOPPED;
    } else {
        st->phase = MW_PH_RMF_STOPPING;
    }
    return auth;
}

/* ==== Commands ==== */

static int32_t driver_rw(const mw_view_t *w, const mw_core_state_t *st)
{
    const int32_t centre = w->d - w->e;
    int32_t rw;
    int32_t g = 0;
    uint32_t edge = 0u;
    if (w->drv_ok != 0u) {
        rw = (int32_t)(((int64_t)w->hw * 100000) / MW_STEER_RATIO_X100);
    } else {
        rw = rw_for_curve(w->kappa);                 /* lost input: follow the road, support holds the lane */
        g = 1000;
    }
    if (st->phase == MW_PH_NORMAL) {
        if ((w->score_ok != 0u) && (w->score < MW_SCORE_SUPPORT_PM)) {
            /* 0 at MW_SCORE_SUPPORT_PM, full strength by MW_CORE_SUP_FULL_PM */
            g = ((MW_SCORE_SUPPORT_PM - w->score) * 1000) / (MW_SCORE_SUPPORT_PM - MW_CORE_SUP_FULL_PM);
            g = (g > 1000) ? 1000 : g;
        }
    } else {
        g = 1000;
        edge = q_running(st);                        /* a question: only the driver may answer */
    }
    return sat_i32((int64_t)rw + (int64_t)support_rw(w, centre, g, edge));
}

static int32_t fallback_cmd_rw(const mw_view_t *w, const mw_core_state_t *st)
{
    if ((st->phase == MW_PH_RMF_LANE_CHANGE) && (st->lc_active != 0u)) {
        return fallback_rw(w, lane_centre(st->lc_target_lane, w->lane_w, w->sh_w), MW_CORE_FB_LC_LAT_MAX_MM_S2);
    }
    return fallback_rw(w, w->d - w->e, MW_CORE_FB_LAT_MAX_MM_S2);
}

static int32_t rmf_accel(const mw_core_in_t *in, const mw_view_t *w, const mw_core_state_t *st, uint32_t auth)
{
    const int32_t ai = clamp_i32(in->rescue.accel_mm_s2, -MW_R79_RMF_DECEL_MAX_MM_S2, 0);
    int32_t a;
    if (st->phase == MW_PH_RMF_STOPPED) {
        a = -MW_CORE_STOPPED_HOLD_MM_S2;
    } else if (st->phase == MW_PH_RMF_STOPPING) {
        a = (auth == MW_AUTH_RESCUE) ? ((ai < -MW_CORE_STOPPING_MIN_DECEL) ? ai : -MW_CORE_STOPPING_MIN_DECEL)
                                     : -MW_RMF_DECEL_NOMINAL_MM_S2;
    } else if (auth == MW_AUTH_RESCUE) {
        a = ai;
    } else {
        a = (w->v > MW_CORE_RMF_LC_SPEED_MM_S) ? -MW_RMF_DECEL_NOMINAL_MM_S2 : 0;
    }
    return a;
}

/* ==== API ==== */

void mw_core_init(mw_core_state_t *st, uint32_t seed)
{
    uint32_t i;
    st->phase = MW_PH_NORMAL;
    st->authority = MW_AUTH_DRIVER;
    st->phase_t0 = 0u;
    st->low_score_t0 = 0u;
    st->q_side = MW_CUE_NONE;
    st->q_d0_mm = 0;
    st->q_hw0_mrad = 0;
    st->q_started = 0u;
    st->q_reversals = 0u;
    st->q_last_sign = 0;
    st->rmf_t0 = 0u;
    st->lc_target_lane = MW_CORE_LANE_UNSET;
    st->lc_active = 0u;
    st->last_road_wheel_urad = 0;
    st->ai_trust_pm = MW_AI_TRUST_INIT_PM;
    st->ai_demoted_until = 0u;
    st->purposeful_ms = 0u;
    st->lfsr = lfsr_step(seed ^ 0x9E3779B9u);
    for (i = 0u; i < MW_CNT_N; i++) {
        st->counters[i] = 0u;
    }
    for (i = 0u; i < MW_PRED_RING_N; i++) {
        st->pred[i].due_tick = 0u;
        st->pred[i].d_pred_mm = 0;
        st->pred[i].sigma_mm = 0;
    }
    pred_clear(st);
}

static uint32_t is_rmf(uint32_t phase)
{
    return ((phase >= MW_PH_RMF_HOLD) && (phase <= MW_PH_RMF_STOPPED)) ? 1u : 0u;
}

void mw_core_step(const mw_core_in_t *in, mw_core_state_t *st, mw_core_out_t *out)
{
    mw_view_t w;
    uint32_t ev = 0u;
    uint32_t first = 0u;
    uint32_t auth = MW_AUTH_DRIVER;
    uint32_t aeb_on = 0u;
    uint32_t front = 0u;
    uint32_t el;
    int32_t rw;
    int32_t accel;
    int32_t last;
    int32_t aeb;
    int32_t lat;
    int32_t rear = 0;
    int32_t lc_lane = MW_CORE_LANE_UNSET;

    make_view(in, &w);
    st->lfsr = lfsr_step(st->lfsr);
    if (st->phase > MW_PH_RMF_STOPPED) {
        to_normal(st, in->tick);                     /* unreachable: corrupt phase */
    }
    if ((w.score_ok != 0u) && (w.score < MW_SCORE_ASK_PM)) {
        st->low_score_t0 = (st->low_score_t0 != 0u) ? st->low_score_t0 : ((in->tick != 0u) ? in->tick : 1u);
    } else {
        st->low_score_t0 = 0u;
    }

    /* ---- Phase logic and authority (P2, P3, P4) ---- */
    if ((is_rmf(st->phase) == 0u) && (ask_logic(in, &w, st, &ev) != 0u)) {
        rmf_start(in, &w, st, &ev);
        first = 1u;
    }
    if (is_rmf(st->phase) != 0u) {
        auth = rmf_logic(in, &w, st, first, &ev);
    }
    st->authority = auth;

    /* ---- Commands: exactly one source per authority ---- */
    if (auth == MW_AUTH_RESCUE) {
        rw = in->rescue.road_wheel_urad;             /* validated: rsc_ok is required for RESCUE */
        accel = rmf_accel(in, &w, st, auth);
    } else if (auth == MW_AUTH_FALLBACK) {
        rw = fallback_cmd_rw(&w, st);
        accel = rmf_accel(in, &w, st, auth);
    } else {
        rw = driver_rw(&w, st);
        accel = (w.drv_ok != 0u) ?
                (((in->driver.accel_pedal_pm * MW_CORE_PEDAL_ACCEL_MAX_MM_S2) -
                  (in->driver.brake_pedal_pm * MW_R79_RMF_DECEL_MAX_MM_S2)) / 1000) : 0;
    }
    aeb = aeb_decel(in, &w);
    if (aeb > 0) {
        aeb_on = 1u;
        accel = (accel < -aeb) ? accel : -aeb;
    }

    /* ---- Final limits, enforced on what actually leaves the core ---- */
    accel = clamp_i32(accel, (aeb_on != 0u) ? -MW_AEB_DECEL_MAX_MM_S2 : -MW_R79_RMF_DECEL_MAX_MM_S2,
                      MW_CORE_PEDAL_ACCEL_MAX_MM_S2);                                 /* P5 */
    last = clamp_i32(st->last_road_wheel_urad, -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD);
    rw = clamp_i32(rw, last - MW_ROAD_WHEEL_STEP_MAX_URAD, last + MW_ROAD_WHEEL_STEP_MAX_URAD);
    rw = clamp_i32(rw, -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD);              /* P1 */
    lat = mw_lat_accel_mm_s2(w.v, rw, w.kappa);
    el = elapsed_ms(in->tick, st->rmf_t0);
    if (st->phase == MW_PH_RMF_LANE_CHANGE) {
        lc_lane = st->lc_target_lane;
    } else if ((st->phase == MW_PH_RMF_HOLD) && (el >= MW_R79_RMF_LC_DELAY_MS)) {
        lc_lane = next_lane_right(&w);
    } else {
        lc_lane = MW_CORE_LANE_UNSET;
    }
    rear = (lc_lane != MW_CORE_LANE_UNSET) ? lane_check(in, &w, lc_lane, &front) : 0;
    if (st->phase == MW_PH_RMF_LANE_CHANGE) {
        if (el < MW_R79_RMF_LC_DELAY_MS) {
            lc_abort(st, &w, in->tick, &ev, MW_EV_LC_REJECT_EARLY);                   /* P6 */
        } else if (abs_sat(lat) > MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2) {
            lc_abort(st, &w, in->tick, &ev, MW_EV_LC_REJECT_LAT);                     /* P6 */
        } else if (rear > MW_R79_RMF_REAR_DECEL_MAX_MM_S2) {
            lc_abort(st, &w, in->tick, &ev, MW_EV_LC_REJECT_REAR);                    /* P7 */
        } else {
            st->lc_active = 1u;
        }
    }
    st->last_road_wheel_urad = rw;

    /* ---- Outputs ---- */
    out->authority = auth;
    out->phase = st->phase;
    out->road_wheel_urad = rw;
    out->accel_mm_s2 = accel;
    out->events = ev;
    out->rear_decel_req_mm_s2 = rear;
    out->lc_lat_accel_mm_s2 = lat;
    out->ai_trust_pm = st->ai_trust_pm;
    out->aeb_active = aeb_on;
    out->lc_countdown_ms = ((st->phase == MW_PH_RMF_HOLD) && (el < MW_R79_RMF_LC_DELAY_MS)) ?
                           (MW_R79_RMF_LC_DELAY_MS - el) : 0u;
    out->cue = MW_CUE_NONE;
    out->q_elapsed_ms = 0u;
    if (((st->phase == MW_PH_ASK1) || (st->phase == MW_PH_ASK2)) && (q_running(st) != 0u)) {
        out->cue = st->q_side;
        out->q_elapsed_ms = elapsed_ms(in->tick, (st->phase == MW_PH_ASK1) ? st->phase_t0
                                                                           : (st->phase_t0 + MW_Q_PAUSE_MS));
    }

    out->hmi = 0u;
    if ((out->cue != MW_CUE_NONE) && (out->q_elapsed_ms < MW_CORE_CHIME_MS)) {
        out->hmi |= MW_HMI_CHIME;
    }
    if ((st->phase == MW_PH_ASK2) ||
        ((st->phase == MW_PH_NORMAL) && (w.score_ok != 0u) && (w.score < MW_SCORE_SUPPORT_PM))) {
        out->hmi |= MW_HMI_VOICE_CHECKIN;           /* slow decline: check-in and support only */
    }
    out->body = 0u;
    if (is_rmf(st->phase) != 0u) {
        out->hmi |= MW_HMI_TAKEOVER_BANNER;
        out->hmi |= (st->purposeful_ms != 0u) ? MW_HMI_HANDBACK_BANNER : 0u;
        out->body |= MW_BODY_HAZARDS;
    }
    if (st->phase == MW_PH_RMF_STOPPED) {
        el = elapsed_ms(in->tick, st->phase_t0);
        out->body |= MW_BODY_ECALL | MW_BODY_UNLOCK | MW_BODY_PARK;
        out->body |= ((el < MW_CORE_HORN_MS) && (((el / 500u) & 1u) == 0u)) ? MW_BODY_HORN : 0u;
    }
    out->body |= (accel < MW_CORE_BRAKE_LIGHT_MM_S2) ? MW_BODY_BRAKE_LIGHTS : 0u;
}
