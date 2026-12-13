/* SPDX-License-Identifier: MIT
 * MINDWIRE: classical advisory score. See lib/mw_score.h.
 */
#include <math.h>
#include <string.h>
#include "mw_score.h"
#include "mw_units.h"

/* Starting values; scripts/gonogo.py reports the margins to tune them. */
#define T_PREVIEW      1.5     /* s: path prediction horizon */
#define BAND_MIN       0.35    /* m: comfort band limits */
#define BAND_MAX       0.60
#define BAND_K         2.5     /* band = K x the driver's own lateral wander (1 sigma) */
#define ANSWER_MRAD    4.0     /* a correction this big answers an open demand */
#define GRACE_S        1.0     /* time an alert driver needs to answer */
#define MOVE_MRAD      5.0     /* movement that resets the stillness timer ... */
#define MOVE_WIN_S     1.5     /* ... when it happens within this window */
#define STILL_GRACE_S  3.5     /* logged only: stillness alone is not evidence */
#define INTENT_MRAD    8.0     /* steering this far past neutral, toward the deviation, is deliberate */
#define SETTLE_S       5.0     /* after a lane-line crossing, settle within this ... */
#define SETTLED_HOLD_S 1.5     /* ... and stay settled this long */
#define R_ERRATIC      200.0
#define SNAP_RAD       0.0003  /* applied vs driver road wheel: below this nobody else is steering */
#define SHRINK_M       0.10    /* predicted error down this much in 0.5 s = being corrected */
#define RES_TAU_S      4.0     /* averaging of the per-driver model's squared residual */
#define OSC_RATE       300.0   /* mrad/s: motion fast enough to count as a reversal */
#define OSC_WINDOW_S   1.0     /* 4 fast reversals inside this = oscillation (>= 2 Hz) */
#define OSC_HOLD_S     2.0
#define R_DEMAND       400.0   /* pm/s penalties and recovery */
#define R_STILL        200.0
#define R_OSC          400.0
#define R_UP           300.0
#define RLS_LAMBDA     0.9998

void mw_score_init(mw_score_t *s)
{
    memset(s, 0, sizeof *s);
    s->score = 1000.0;
    s->res_var = 400.0;                       /* (20 mrad)^2 */
    s->wander_var = 0.04;                     /* (0.2 m)^2 */
    s->th[1] = MW_STEER_RATIO_X100 / 100.0 * MW_WHEELBASE_MM / 1000.0;   /* mrad per (1/km) */
    for (int i = 0; i < 4; i++) {
        s->P[i][i] = 100.0;
        s->rev_t[i] = -100.0;
    }
}

int32_t mw_score_valid(const mw_score_t *s)
{
    return (s->t_s >= MW_SCORE_WARMUP_S) ? 1 : 0;
}

double mw_score_band_m(const mw_score_t *s)
{
    double b = BAND_K * sqrt(s->wander_var);
    return (b < BAND_MIN) ? BAND_MIN : ((b > BAND_MAX) ? BAND_MAX : b);
}

/* Recursive least squares: hand wheel ~ th . x. Returns the residual. */
static double rls(mw_score_t *s, const double x[4], double y)
{
    double Px[4], den = RLS_LAMBDA, err, k[4];
    for (int i = 0; i < 4; i++) {
        Px[i] = 0.0;
        for (int j = 0; j < 4; j++) {
            Px[i] += s->P[i][j] * x[j];
        }
        den += x[i] * Px[i];
    }
    err = y;
    for (int i = 0; i < 4; i++) {
        err -= s->th[i] * x[i];
        k[i] = Px[i] / den;
    }
    for (int i = 0; i < 4; i++) {
        s->th[i] += k[i] * err;
        for (int j = 0; j < 4; j++) {
            s->P[i][j] = (s->P[i][j] - k[i] * Px[j]) / RLS_LAMBDA;
        }
    }
    return err;
}

/* Offset from the centre of the lane (or shoulder) nearest to d. */
static double lane_err(double d, double w, double sh, int32_t n)
{
    double lane = floor(d / w + 0.5);
    double c;
    if (d < -w / 2.0 && sh > 0.0) {
        return d + (w + sh) / 2.0;
    }
    lane = (lane < 0.0) ? 0.0 : ((lane > n - 1) ? (double)(n - 1) : lane);
    c = lane * w;
    return d - c;
}

int32_t mw_score_update(mw_score_t *s, int32_t hw_mrad, int32_t hw_rate_mrad_s, const mw_plant_state_t *ps)
{
    const double dt = MW_SCORE_DT_S, L = MW_WHEELBASE_MM / 1000.0, SR = MW_STEER_RATIO_X100 / 100.0;
    const double v = ps->ego.speed_mm_s / 1000.0;
    const double w = (ps->road.lane_width_mm > 0) ? ps->road.lane_width_mm / 1000.0 : 3.5;
    const double sh = ps->road.shoulder_width_mm / 1000.0;
    const int32_t n = (ps->road.n_lanes > 0) ? ps->road.n_lanes : 1;
    const double hw = hw_mrad, rate = hw_rate_mrad_s;
    double d = ps->ego.d_mm / 1000.0, psi = ps->ego.heading_urad * 1e-6;
    const double k0 = ps->road.curv_upm[0] * 1e-6, k1 = ps->road.curv_upm[2] * 1e-6;   /* now, +1 s */
    double e, a_drv, d_p, y_p, band, pen = 0.0, x[4], res, hw_hold;
    int32_t sg;

    s->t_s += dt;
    s->n_upd++;
    if (v < 5.0) {
        return (int32_t)lround(s->score);       /* nothing to answer when (nearly) stopped */
    }
    /* lateral disturbance: measured yaw rate minus what the applied steering explains */
    s->a_dist += (v * (ps->ego.yaw_rate_urad_s * 1e-6 - v * ps->ego.road_wheel_urad * 1e-6 / L) - s->a_dist) * dt / 2.0;
    /* Driver-only shadow: where the car would be if only the driver steered.
     * It follows the real car while the applied wheel equals the driver's,
     * and runs on its own while lane-keeping support (or the rescue) adds
     * steering, so support never hides a driver who stopped steering. */
    if (fabs(ps->ego.road_wheel_urad * 1e-6 - hw * 1e-3 / SR) < SNAP_RAD || s->n_upd == 1u) {
        s->d_s = d;
        s->psi_s = psi;
    } else {
        s->psi_s += (v * hw * 1e-3 / SR / L - v * k0 + s->a_dist / v) * dt;
        s->d_s += v * sin(s->psi_s) * dt;
    }
    d = s->d_s;
    psi = s->psi_s;
    e = lane_err(d, w, sh, n);
    /* the path 1 s ahead under the driver's own steering only */
    a_drv = v * v * (hw * 1e-3 / SR / L - 0.5 * (k0 + k1)) + s->a_dist;
    d_p = d + v * sin(psi) * T_PREVIEW + 0.5 * a_drv * T_PREVIEW * T_PREVIEW;
    y_p = lane_err(d_p, w, sh, n);
    s->y_p = y_p;
    band = mw_score_band_m(s);
    hw_hold = SR * 1000.0 * L * (0.5 * (k0 + k1) - s->a_dist / (v * v));
    /* "the predicted error shrinks" is measured against the lane the demand
     * opened in, so a drift across a lane line cannot look like a correction */
    s->yp_hist[s->n_upd % 50u] = fabs(d_p - s->dem_c);
    s->y_p_ref = s->yp_hist[(s->n_upd + 1u) % 50u];

    /* stillness: movement = >= MOVE_MRAD inside one MOVE_WIN_S window, so a
     * slowly relaxing grip does not count as steering */
    s->hw_hi = (hw > s->hw_hi) ? hw : s->hw_hi;
    s->hw_lo = (hw < s->hw_lo) ? hw : s->hw_lo;
    s->win_s += dt;
    if (s->hw_hi - s->hw_lo >= MOVE_MRAD || s->n_upd == 1u) {
        s->still_s = 0.0;
        s->hw_lo = hw;
        s->hw_hi = hw;
        s->win_s = 0.0;
    } else {
        s->still_s += dt;
        if (s->win_s >= MOVE_WIN_S) {
            s->hw_lo = hw;
            s->hw_hi = hw;
            s->win_s = 0.0;
        }
    }
    /* who is causing the predicted deviation? neutral = the wheel that follows
     * the road and cancels the measured disturbance */
    /* intent = the wheel actively moved toward the deviation (vs its 2 s
     * baseline); a static offset or a relaxing grip is not intent */
    s->hw_neutral += (hw - s->hw_neutral) * dt / 2.0;
    s->intent = ((hw - s->hw_neutral) * ((y_p > 0.0) ? 1.0 : -1.0) >= INTENT_MRAD) ? 1 : 0;

    /* erratic: a lane-line crossing must settle in the new lane */
    {
        const int32_t ln = (int32_t)floor(d / w + 0.5);
        const int settled = (fabs(e) < 0.6 && fabs(v * sin(psi)) < 0.3);
        if (ln != s->lane_prev && s->n_upd > 1u) {
            s->unsettled_s = (s->unsettled_s > 0.0) ? s->unsettled_s : 1e-3;
            s->settle_s = 0.0;
        }
        s->lane_prev = ln;
        if (s->unsettled_s > 0.0) {
            s->settle_s = settled ? s->settle_s + dt : 0.0;
            s->unsettled_s = (s->settle_s >= SETTLED_HOLD_S) ? 0.0 : s->unsettled_s + dt;
            pen += (s->unsettled_s > SETTLE_S) ? R_ERRATIC : 0.0;
        }
    }

    /* unanswered drift */
    sg = (y_p > band) ? 1 : ((y_p < -band) ? -1 : 0);
    if (sg != 0 && sg != s->demand_sign) {
        /* A new demand. If the old one flipped unanswered (the predicted
         * path crossed a lane line), keep its clock: drifting across lanes
         * must not earn a fresh grace period. */
        const int keep = (s->demand_sign != 0 && !s->answered);
        s->demand_sign = sg;
        s->demand_s = keep ? s->demand_s : 0.0;
        s->ans_ref = hw;
        s->answered = 0;
        if (!keep) {
            s->dem_c = d_p - y_p;                  /* centre of the lane the demand refers to */
            for (int i = 0; i < 50; i++) {
                s->yp_hist[i] = fabs(y_p);
            }
        }
    } else if (sg == 0 && fabs(y_p) < 0.8 * band && fabs(v * sin(psi)) < 0.3) {
        s->demand_sign = 0;                        /* closed only once the drift has stopped */
    }
    if (s->demand_sign != 0) {
        double corr = (hw - s->ans_ref) * (double)(-s->demand_sign);
        s->demand_s += dt;
        if (corr < 0.0) {
            s->ans_ref = hw;                       /* steering further the wrong way */
        } else if (corr >= ANSWER_MRAD) {
            s->answered = 1;
        }
        if (s->intent) {
            s->answered = 1;                       /* steering into it on purpose (lane change, swerve) */
        }
        /* already answering: the wheel is past the angle that would hold the
         * drift (road + measured disturbance), or the predicted error shrinks */
        if ((hw - hw_hold) * (double)(-s->demand_sign) >= ANSWER_MRAD ||
            fabs(d_p - s->dem_c) < s->y_p_ref - SHRINK_M) {
            s->answered = 1;
        }
        pen += (!s->answered && s->demand_s > GRACE_S) ? R_DEMAND : 0.0;
        s->dem_max_s = (s->demand_s > s->dem_max_s) ? s->demand_s : s->dem_max_s;
    }

    /* oscillation: 4 fast reversals inside OSC_WINDOW_S */
    if (fabs(rate) > OSC_RATE) {
        int32_t ms = (rate > 0.0) ? 1 : -1;
        if (s->last_sign != 0 && ms != s->last_sign) {
            s->rev_t[0] = s->rev_t[1];
            s->rev_t[1] = s->rev_t[2];
            s->rev_t[2] = s->rev_t[3];
            s->rev_t[3] = s->t_s;
        }
        s->last_sign = ms;
    }
    if (s->rev_t[0] > 0.0 && s->rev_t[3] - s->rev_t[0] < OSC_WINDOW_S) {
        s->osc_s = OSC_HOLD_S;
        for (int i = 0; i < 4; i++) {
            s->rev_t[i] = -100.0;
        }
    }
    if (s->osc_s > 0.0) {
        s->osc_s -= dt;
        pen += R_OSC;
    }

    /* per-driver model, learned only while the driver looks alert */
    x[0] = 1.0;
    x[1] = k1 * 1000.0;
    x[2] = e;
    x[3] = psi * 100.0;
    if (pen == 0.0 && s->score > 800.0) {
        res = rls(s, x, hw);
        s->res_var += (res * res - s->res_var) * dt / 30.0;
        if (s->unsettled_s == 0.0 && s->demand_sign == 0 && !s->intent && fabs(e) < 1.0) {
            s->wander_var += (e * e - s->wander_var) * dt / 60.0;   /* calm lane keeping only */
        }
    } else {
        res = hw - (s->th[0] + s->th[1] * x[1] + s->th[2] * x[2] + s->th[3] * x[3]);
    }
    s->res_z = res / sqrt((s->res_var > 1.0) ? s->res_var : 1.0);
    s->res_e += ((s->res_z * s->res_z > 100.0 ? 100.0 : s->res_z * s->res_z) - s->res_e) * dt / RES_TAU_S;

    if (pen > 0.0) {
        s->score -= pen * dt;
    } else if (s->still_s < STILL_GRACE_S) {
        s->score += R_UP * dt;                     /* recovery needs fresh evidence of steering */
    }
    s->score = (s->score < 0.0) ? 0.0 : ((s->score > 1000.0) ? 1000.0 : s->score);
    return (int32_t)lround(s->score);
}
