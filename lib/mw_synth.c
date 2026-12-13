/* SPDX-License-Identifier: MIT
 * MINDWIRE: scripted driver patterns. See lib/mw_synth.h.
 */
#include <math.h>
#include <string.h>
#include "mw_synth.h"
#include "mw_units.h"

#define TWO_PI   6.283185307179586
#define L_WB     (MW_WHEELBASE_MM / 1000.0)
#define SR       (MW_STEER_RATIO_X100 / 100.0)

static const char *const k_modes[] = { "live", "freeze", "automatism", "clonic", "slow_drift",
                                       "stuck_throttle", "alert" };

uint32_t mw_synth_mode_id(const char *name)
{
    for (uint32_t i = 1u; i < 6u; i++) {            /* "alert" is not selectable by name */
        if (name != NULL && strcmp(name, k_modes[i]) == 0) {
            return i;
        }
    }
    return MW_SYN_LIVE;
}

const char *mw_synth_mode_name(uint32_t mode)
{
    return (mode <= MW_SYN_ALERT) ? k_modes[mode] : k_modes[0];
}

static double urand(mw_synth_t *s)
{
    s->rng ^= s->rng >> 12;
    s->rng ^= s->rng << 25;
    s->rng ^= s->rng >> 27;
    return ((double)((s->rng * 0x2545F4914F6CDD1DULL) >> 11) + 0.5) / 9007199254740992.0;
}

/* Ornstein-Uhlenbeck noise, 1 ms step. */
static double ou(mw_synth_t *s, double sigma, double tau)
{
    double n = (urand(s) - 0.5) * 3.4641016151377544;   /* unit variance */
    s->noise += -s->noise / tau * 0.001 + sigma * sqrt(2.0 * 0.001 / tau) * n;
    return s->noise;
}

void mw_synth_start(mw_synth_t *s, uint32_t mode, int32_t hw_now_mrad, uint64_t seed)
{
    memset(s, 0, sizeof *s);
    s->mode = mode;
    s->rng = (seed != 0u) ? seed : 0x853C49E6748FEA9BULL;
    s->hw0 = hw_now_mrad;
    s->hw = hw_now_mrad;
    s->target_lane = -100;
    s->next_manoeuvre_ms = 15000u;
}

static double lane_w(const mw_plant_state_t *ps)
{
    return (ps->road.lane_width_mm > 0) ? ps->road.lane_width_mm / 1000.0 : 3.5;
}

static int32_t lane_now(const mw_plant_state_t *ps)
{
    const double w = lane_w(ps), d = ps->ego.d_mm / 1000.0;
    int32_t l = (int32_t)floor(d / w + 0.5);
    return (l < 0) ? 0 : ((l > ps->road.n_lanes - 1) ? ps->road.n_lanes - 1 : l);
}

/* Gap (m) and speed of the nearest vehicle ahead, and whether anything is
 * alongside or closing from behind, in `lane`. */
static void lane_scan(const mw_plant_state_t *ps, int32_t lane, double *gap_ahead, double *v_ahead, int *busy)
{
    const double w = lane_w(ps), s0 = ps->ego.s_mm / 1000.0, v0 = ps->ego.speed_mm_s / 1000.0;
    *gap_ahead = 1e9;
    *v_ahead = 0.0;
    *busy = 0;
    for (uint32_t i = 0u; i < ps->n_targets && i < MW_MAX_TARGETS; i++) {
        const mw_target_t *t = &ps->targets[i];
        const double ds = t->s_mm / 1000.0 - s0, half = (t->length_mm + 4700) / 2000.0;
        if (fabs(t->d_mm / 1000.0 - lane * w) > w / 2.0) {
            continue;
        }
        if (ds > 0.0 && ds - half < *gap_ahead) {
            *gap_ahead = ds - half;
            *v_ahead = t->speed_mm_s / 1000.0;
        }
        if (fabs(ds) < half + 12.0 || (ds < 0.0 && t->speed_mm_s / 1000.0 > v0 + (-ds - half) / 4.0)) {
            *busy = 1;
        }
    }
}

/* A careful driver's pedal: keep 1.8 s behind the car ahead, else 110 km/h. */
static int32_t follow_pedal(const mw_plant_state_t *ps, int32_t lane)
{
    const double v = ps->ego.speed_mm_s / 1000.0;
    double gap, va, a;
    int busy;
    lane_scan(ps, lane, &gap, &va, &busy);
    a = 0.4 * (30.556 - v);
    if (gap < 200.0) {
        double ag = 0.25 * (gap - 1.8 * v - 5.0) + 0.8 * (va - v);
        a = (ag < a) ? ag : a;
    }
    a = (a > 1.5) ? 1.5 : ((a < -4.0) ? -4.0 : a);
    return (a >= 0.0) ? (int32_t)lround(a / 3.0 * 1000.0) : (int32_t)lround(a / 4.0 * 1000.0);
}

/* Delayed preview lane keeper: hand wheel (mrad) that holds d_ref, seeing
 * the car delay_ms late (human reaction), with gain and accel limits. */
static double keeper(mw_synth_t *s, const mw_plant_state_t *ps, double d_ref, uint32_t delay_ms,
                     double gain, double a_max)
{
    const double v0 = ps->ego.speed_mm_s / 1000.0;
    const double v = (v0 < 3.0) ? 3.0 : v0;
    const uint32_t dl = (delay_ms < MW_SYN_DELAY_N - 1u) ? delay_ms : MW_SYN_DELAY_N - 1u;
    uint32_t k;
    double a, kff;
    s->delay_d[s->head] = ps->ego.d_mm / 1000.0;
    s->delay_psi[s->head] = ps->ego.heading_urad * 1e-6;
    k = (s->head + MW_SYN_DELAY_N - dl) % MW_SYN_DELAY_N;
    s->head = (s->head + 1u) % MW_SYN_DELAY_N;
    a = gain * (-0.35 * (s->delay_d[k] - d_ref) - 1.0 * v * sin(s->delay_psi[k]));
    a = (a > a_max) ? a_max : ((a < -a_max) ? -a_max : a);
    kff = 0.5 * (ps->road.curv_upm[0] + ps->road.curv_upm[2]) * 1e-6;
    return SR * (L_WB * kff + L_WB * a / (v * v)) * 1000.0;
}

static double d_ref_of(const mw_synth_t *s, const mw_plant_state_t *ps)
{
    return s->target_lane * lane_w(ps);
}

/* The test-only alert driver: lane keeping, manoeuvres, cue answers. */
static double alert_step(mw_synth_t *s, const mw_plant_state_t *ps, uint32_t cue)
{
    const double w = lane_w(ps), d = ps->ego.d_mm / 1000.0;
    const uint32_t t = s->t_ms;
    double d_ref, ff = 0.0, ease = 0.0;
    if (s->target_lane == -100) {
        s->target_lane = lane_now(ps);
    }
    if (s->man_kind == 0u && t >= s->next_manoeuvre_ms && cue == MW_CUE_NONE) {
        const int32_t other = (s->target_lane == 0) ? 1 : 0;
        double gap, va;
        int busy;
        lane_scan(ps, other, &gap, &va, &busy);
        if (urand(s) < 0.5 && ps->road.n_lanes >= 2) {
            if (busy || gap < 40.0) {
                s->next_manoeuvre_ms = t + 3000u;               /* mirror check failed: later */
                return keeper(s, ps, d_ref_of(s, ps), 250u, 1.0, 1.2) + ou(s, 1.2, 0.5);
            }
            s->man_kind = 1u;                                   /* lane change */
            s->target_lane = other;
        } else {
            s->man_kind = 2u;                                   /* hard swerve and back */
            s->man_t0 = t;
            s->swerve_dir = ((urand(s) < 0.5) ? 1 : -1) * (70 + (int32_t)(urand(s) * 40.0));   /* signed mrad */
        }
        s->next_manoeuvre_ms = t + 12000u + (uint32_t)(urand(s) * 12000.0);
    }
    d_ref = s->target_lane * w;
    if (s->man_kind == 1u && fabs(d - d_ref) < 0.3) {
        s->man_kind = 0u;
    }
    if (s->man_kind == 2u) {
        uint32_t ts = t - s->man_t0;
        if (ts < 1400u) {
            ff = (double)s->swerve_dir * sin(TWO_PI * ts / 1400.0);
        } else {
            s->man_kind = 0u;
        }
    }
    if (cue != MW_CUE_NONE && s->last_cue == MW_CUE_NONE) {
        s->cue_seen_ms = t + 1u;
        s->react_ms = 450u + (uint32_t)(urand(s) * 450.0);     /* 0.45 .. 0.9 s */
        s->man_kind = 0u;                                       /* drop the manoeuvre to answer */
        s->target_lane = lane_now(ps);
        d_ref = s->target_lane * w;
    }
    if (cue != MW_CUE_NONE && s->cue_seen_ms != 0u) {
        const double sg = (cue == MW_CUE_LEFT) ? 1.0 : -1.0;
        const uint32_t tc = t - (s->cue_seen_ms - 1u);
        if (tc >= s->react_ms) {
            const double u = (tc - s->react_ms) / 1000.0;
            d_ref += sg * 0.45;
            ease = sg * ((u < 0.25) ? 100.0 * u : ((u < 1.2) ? 25.0 : 0.0));
        }
    }
    s->last_cue = cue;
    return keeper(s, ps, d_ref, 250u, 1.0, 1.2) + ff + ease + ou(s, 1.2, 0.5);
}

void mw_synth_step(mw_synth_t *s, const mw_plant_state_t *ps, uint32_t cue, int32_t *hw_mrad, int32_t *accel_pm)
{
    const double t = s->t_ms / 1000.0;
    double target = s->hw, frac, sn;
    *accel_pm = 0;
    switch (s->mode) {
    case MW_SYN_FREEZE:
    case MW_SYN_STUCK_THROTTLE:
        target = s->hw0 * exp(-t / 12.0) + ou(s, 0.5, 0.06);    /* a tonic grip that slowly relaxes */
        *accel_pm = (s->mode == MW_SYN_STUCK_THROTTLE) ? 1000 : 0;
        s->hw = target;
        break;
    case MW_SYN_AUTOMATISM:
        target = s->hw0 * exp(-t / 12.0) + 14.0 * sin(TWO_PI * 0.13 * t) + 9.0 * sin(TWO_PI * 0.31 * t + 1.3) +
                 5.0 * sin(TWO_PI * 0.7 * t + 0.4) + ou(s, 1.0, 0.2);   /* fumbling, unrelated to the road */
        s->hw = target;
        break;
    case MW_SYN_CLONIC:
        sn = sin(TWO_PI * 3.5 * t);
        s->hw = s->hw0 + 40.0 * sn * fabs(sn) + ou(s, 1.0, 0.05);
        break;
    case MW_SYN_SLOW_DRIFT:
        frac = (t < 60.0) ? t / 60.0 : 1.0;
        target = keeper(s, ps, lane_now(ps) * lane_w(ps), 350u + (uint32_t)(1250.0 * frac),
                        1.0 - 0.6 * frac, 1.0) + ou(s, 1.0 + 3.0 * frac, 0.5);
        s->hw += (target - s->hw) * 0.001 / 0.15;
        break;
    case MW_SYN_ALERT:
        target = alert_step(s, ps, cue);
        s->hw += (target - s->hw) * 0.001 / 0.12;               /* arm lag */
        *accel_pm = follow_pedal(ps, lane_now(ps));
        break;
    default:
        break;
    }
    s->hw = (s->hw > MW_HAND_WHEEL_MAX_MRAD) ? MW_HAND_WHEEL_MAX_MRAD
          : ((s->hw < -MW_HAND_WHEEL_MAX_MRAD) ? -MW_HAND_WHEEL_MAX_MRAD : s->hw);
    *hw_mrad = (int32_t)lround(s->hw);
    s->t_ms++;
}
