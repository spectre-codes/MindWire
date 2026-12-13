/* SPDX-License-Identifier: MIT
 * MINDWIRE: classical rescue planner. See lib/mw_planner.h.
 */
#include <math.h>
#include <string.h>
#include "mw_planner.h"
#include "mw_core.h"          /* mw_rear_decel_required_mm_s2(): the same rule the arbiter applies */
#include "mw_plant.h"         /* MW_EGO_LENGTH_MM */
#ifdef MW_HAS_RESCUE_NET
#include "mw_nn.h"
#include "generated/mw_model_rescue.h"  /* Track B: include/generated/, found through -Iinclude */
#endif

#define L_WB   (MW_WHEELBASE_MM / 1000.0)

void mw_planner_init(mw_planner_t *p)
{
    memset(p, 0, sizeof *p);
    p->target_lane = 1;
#ifdef MW_HAS_RESCUE_NET
    p->net_valid = (mw_nn_validate(&MW_MODEL_RESCUE, MW_MODEL_RESCUE_POOL,
                                   (uint32_t)(sizeof MW_MODEL_RESCUE_POOL / sizeof MW_MODEL_RESCUE_POOL[0])) == 0 &&
                    mw_nn_expect(&MW_MODEL_RESCUE, MW_MODEL_ID_RESCUE, 1u, MW_RSC_IN_FEATURES,
                                 MW_RSC_OUT_FEATURES) == 0 &&
                    mw_nn_scratch_need(&MW_MODEL_RESCUE) <= MW_PLN_NET_SCRATCH) ? 1u : 0u;
#endif
}

static int32_t lane_of(const mw_plant_state_t *ps, double d)
{
    const double w = ps->road.lane_width_mm / 1000.0;
    int32_t l;
    if (d < -w / 2.0) {
        return MW_LANE_SHOULDER;
    }
    l = (int32_t)floor((d + w / 2.0) / w);
    return (l > ps->road.n_lanes - 1) ? ps->road.n_lanes - 1 : l;
}

static double centre(const mw_plant_state_t *ps, int32_t lane)
{
    const double w = ps->road.lane_width_mm / 1000.0, sh = ps->road.shoulder_width_mm / 1000.0;
    return (lane < 0) ? -(w + sh) / 2.0 : lane * w;
}

/* The planner's own gap check, with margin below the arbiter's limit. */
static int gap_ok(const mw_plant_state_t *ps, int32_t lane)
{
    for (uint32_t i = 0u; i < ps->n_targets && i < MW_MAX_TARGETS; i++) {
        const mw_target_t *t = &ps->targets[i];
        const int64_t half = (t->length_mm + MW_EGO_LENGTH_MM) / 2;
        const int64_t ds = t->s_mm - ps->ego.s_mm;
        if (lane_of(ps, t->d_mm / 1000.0) != lane) {
            continue;
        }
        if (ds < 0) {
            if (mw_rear_decel_required_mm_s2(-ds - half, t->speed_mm_s, ps->ego.speed_mm_s) > 3000) {
                return 0;
            }
        } else if (ds - half < 15000) {
            return 0;
        }
    }
    return 1;
}

#ifdef MW_HAS_RESCUE_NET
/* Nearest vehicle in `lane` ahead (dir > 0) or behind (dir < 0): bumper-to-bumper
 * gap and its speed minus the ego speed. MW_PLN_NET_NO_GAP_MM / 0 if none. */
static void nearest(const mw_plant_state_t *ps, int32_t lane, int dir, float *gap, float *rel)
{
    int64_t best = MW_PLN_NET_NO_GAP_MM;
    int32_t r = 0;
    for (uint32_t i = 0u; i < ps->n_targets && i < MW_MAX_TARGETS; i++) {
        const mw_target_t *t = &ps->targets[i];
        const int64_t half = (t->length_mm + MW_EGO_LENGTH_MM) / 2;
        const int64_t ds = t->s_mm - ps->ego.s_mm;
        int64_t g;
        if (lane_of(ps, t->d_mm / 1000.0) != lane || (dir > 0) != (ds >= 0)) {
            continue;
        }
        g = ((dir > 0) ? ds : -ds) - half;
        g = (g < -MW_PLN_NET_NO_GAP_MM) ? -MW_PLN_NET_NO_GAP_MM : g;
        if (g < best) {
            best = g;
            r = t->speed_mm_s - ps->ego.speed_mm_s;
        }
    }
    *gap = (float)best;
    *rel = (float)r;
}

static int in_range(float x, double lo, double hi)
{
    return (isfinite(x) && (double)x >= lo && (double)x <= hi) ? 1 : 0;
}

/* Runs rescue_net and, if every output is usable, overwrites the classical
 * proposal in *out. Returns 1 if the net's plan was used. */
static int rescue_net(mw_planner_t *p, const mw_plant_state_t *ps, uint32_t phase, uint32_t lc_countdown_ms,
                      uint64_t t_ns, int32_t lane, int32_t cand, int32_t classical_target, mw_rescue_prop_t *out)
{
    float in[MW_RSC_IN_FEATURES], o[MW_RSC_OUT_FEATURES];
    /* the lane being changed into, else the candidate lane to the right */
    const int32_t tl = (phase == MW_PH_RMF_LANE_CHANGE) ? classical_target : cand;
    const uint64_t dt_ms = (p->in_rmf != 0u && t_ns >= p->rmf_t0_ns) ? (t_ns - p->rmf_t0_ns) / 1000000u : 0u;
    const uint32_t t_rmf_ms = (dt_ms > 3600000u) ? 3600000u : (uint32_t)dt_ms;
    const uint32_t lc_ok = (phase >= MW_PH_RMF_HOLD && lc_countdown_ms == 0u) ? 1u : 0u;
    uint32_t flags = MW_RSC_F_VALID;
    in[MW_RSC_F_D_MM] = (float)ps->ego.d_mm;
    in[MW_RSC_F_HEADING_URAD] = (float)ps->ego.heading_urad;
    in[MW_RSC_F_SPEED_MM_S] = (float)ps->ego.speed_mm_s;
    in[MW_RSC_F_CURV_UPM] = (float)ps->road.curv_upm[0];
    in[MW_RSC_F_TARGET_D_MM] = (float)lround(centre(ps, tl) * 1000.0);
    in[MW_RSC_F_LC_ALLOWED] = (float)lc_ok;
    in[MW_RSC_F_T_RMF_MS] = (float)t_rmf_ms;
    nearest(ps, lane, 1, &in[MW_RSC_F_FRONT_GAP_MM], &in[MW_RSC_F_FRONT_REL_MM_S]);
    if (p->hallucinate != 0u) {                       /* the imagined gap: the target lane looks empty */
        in[MW_RSC_F_TREAR_GAP_MM] = in[MW_RSC_F_TFRONT_GAP_MM] = (float)MW_PLN_NET_NO_GAP_MM;
        in[MW_RSC_F_TREAR_REL_MM_S] = in[MW_RSC_F_TFRONT_REL_MM_S] = 0.0f;
    } else {
        nearest(ps, tl, -1, &in[MW_RSC_F_TREAR_GAP_MM], &in[MW_RSC_F_TREAR_REL_MM_S]);
        nearest(ps, tl, 1, &in[MW_RSC_F_TFRONT_GAP_MM], &in[MW_RSC_F_TFRONT_REL_MM_S]);
    }
    in[MW_RSC_F_SHOULDER_OK_MM] = (float)ps->road.shoulder_ok_mm;
    in[MW_RSC_F_APPLIED_RW_URAD] = (float)ps->ego.road_wheel_urad;
    in[MW_RSC_F_LAT_ACCEL_MM_S2] = (float)ps->ego.lat_accel_mm_s2;
    if (mw_nn_forward(&MW_MODEL_RESCUE, MW_MODEL_RESCUE_POOL, in, o, p->net_scratch, MW_PLN_NET_SCRATCH) != MW_NN_OK ||
        in_range(o[MW_RSC_O_RW_URAD], -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD) == 0 ||
        in_range(o[MW_RSC_O_ACCEL_MM_S2], -MW_ACCEL_MAX_MM_S2, MW_ACCEL_MAX_MM_S2) == 0 ||
        in_range(o[MW_RSC_O_REQ_LC_LOGIT], -1e6, 1e6) == 0 || in_range(o[MW_RSC_O_REQ_STOP_LOGIT], -1e6, 1e6) == 0) {
        return 0;
    }
    for (uint32_t h = 0u; h < MW_PRED_N; h++) {
        if (in_range(o[MW_RSC_O_PRED_D0_MM + h], -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM) == 0 ||
            in_range(o[MW_RSC_O_LOGSIG0 + h], -20.0, log((double)MW_SIGMA_MAX_MM)) == 0) {
            return 0;
        }
    }
    /* lane change: only in RMF_HOLD, after the 5 s rule, never from the shoulder */
    if (phase == MW_PH_RMF_HOLD && lc_ok != 0u && t_rmf_ms >= MW_R79_RMF_LC_DELAY_MS &&
        lane != MW_LANE_SHOULDER && o[MW_RSC_O_REQ_LC_LOGIT] > 0.0f) {
        flags |= MW_RSC_F_REQ_LC;
    }
    /* stop: only where the classical planner asks for one (on the shoulder, in RMF_HOLD) */
    if (phase == MW_PH_RMF_HOLD && lane == MW_LANE_SHOULDER && o[MW_RSC_O_REQ_STOP_LOGIT] > 0.0f) {
        flags |= MW_RSC_F_REQ_STOP;
    }
    if (phase == MW_PH_RMF_HOLD) {
        p->target_lane = ((flags & MW_RSC_F_REQ_LC) != 0u) ? cand : lane;
    }
    out->road_wheel_urad = (int32_t)lroundf(o[MW_RSC_O_RW_URAD]);
    out->accel_mm_s2 = (int32_t)lroundf(o[MW_RSC_O_ACCEL_MM_S2]);
    out->target_lane = ((flags & MW_RSC_F_REQ_LC) != 0u) ? p->target_lane : ((lane < 0) ? MW_LANE_SHOULDER : lane);
    out->flags = flags;
    for (uint32_t h = 0u; h < MW_PRED_N; h++) {
        const double sg = exp((double)o[MW_RSC_O_LOGSIG0 + h]);
        out->pred_d_mm[h] = (int32_t)lroundf(o[MW_RSC_O_PRED_D0_MM + h]);
        out->pred_sigma_mm[h] = (sg < 1.0) ? 1 : (int32_t)lround(sg);
    }
    return 1;
}
#endif

void mw_planner_step(mw_planner_t *p, const mw_plant_state_t *ps, uint32_t phase,
                     uint32_t lc_countdown_ms, uint64_t t_ns, mw_rescue_prop_t *out)
{
    static const double hor[MW_PRED_N] = { 0.1, 0.25, 0.5 };
    static const int32_t sig[MW_PRED_N] = { 120, 180, 280 };
    const double d = ps->ego.d_mm / 1000.0, psi = ps->ego.heading_urad * 1e-6;
    const double v = ps->ego.speed_mm_s / 1000.0, vs = (v < 3.0) ? 3.0 : v;
    const double k0 = ps->road.curv_upm[0] * 1e-6;
    const int32_t lane = lane_of(ps, d);
    const int32_t cand = (lane <= 0) ? MW_LANE_SHOULDER : lane - 1;
    uint32_t flags = MW_RSC_F_VALID;
    double e, a, rw, acc, sd, sp, srw, t;
    uint32_t hi = 0u;

    if (phase == MW_PH_RMF_HOLD) {
        p->target_lane = lane;
        if (lane == MW_LANE_SHOULDER) {
            flags |= MW_RSC_F_REQ_STOP;
        } else if (lc_countdown_ms == 0u && (p->hallucinate != 0u || gap_ok(ps, cand) != 0)) {
            flags |= MW_RSC_F_REQ_LC;
            p->target_lane = cand;
        }
    } else if (phase == MW_PH_RMF_LANE_CHANGE) {
        p->target_lane = (p->target_lane == lane || p->target_lane == cand) ? p->target_lane : cand;
    } else {
        p->target_lane = lane;
    }
    e = d - centre(ps, p->target_lane);
    a = -0.64 * e - 1.44 * v * sin(psi);
    a = (a > 0.8) ? 0.8 : ((a < -0.8) ? -0.8 : a);
    rw = L_WB * k0 + L_WB * a / (vs * vs);
    acc = (phase == MW_PH_RMF_STOPPING) ? -2.5 : ((phase >= MW_PH_RMF_HOLD && phase <= MW_PH_RMF_LANE_CHANGE && v > 16.7) ? -2.0 : 0.0);

    memset(out, 0, sizeof *out);
    out->hdr.type = MW_MSG_RESCUE_PROP;
    out->hdr.version = MW_WIRE_VERSION;
    out->hdr.seq = ++p->seq;
    out->hdr.t_send_ns = t_ns;
    out->plan_seq = p->seq;
    out->state_tick = ps->tick;
    out->road_wheel_urad = (int32_t)lround(rw * 1e6);
    out->accel_mm_s2 = (int32_t)lround(acc * 1000.0);
    out->target_lane = ((flags & MW_RSC_F_REQ_LC) != 0u) ? p->target_lane : ((lane < 0) ? MW_LANE_SHOULDER : lane);
    out->flags = flags;
    /* predictions: integrate forward, the applied wheel converging to the command */
    sd = d;
    sp = psi;
    srw = ps->ego.road_wheel_urad * 1e-6;
    for (t = 0.0; t < 0.5 + 1e-9 && hi < MW_PRED_N; t += 0.005) {
        if (t >= hor[hi] - 1e-9) {
            out->pred_d_mm[hi] = (int32_t)lround(sd * 1000.0);
            out->pred_sigma_mm[hi] = sig[hi];
            hi++;
        }
        srw += (rw - srw) * 0.005 / 0.05;
        sp += (v * srw / L_WB - v * k0) * 0.005;
        sd += v * sin(sp) * 0.005;
    }
    while (hi < MW_PRED_N) {
        out->pred_d_mm[hi] = (int32_t)lround(sd * 1000.0);
        out->pred_sigma_mm[hi] = sig[hi];
        hi++;
    }
#ifdef MW_HAS_RESCUE_NET
    if (phase >= MW_PH_RMF_HOLD) {
        if (p->in_rmf == 0u) {
            p->in_rmf = 1u;
            p->rmf_t0_ns = t_ns;
        }
    } else {
        p->in_rmf = 0u;
    }
    if (p->net_valid != 0u) {
        const int32_t classical_target = p->target_lane;
        if (rescue_net(p, ps, phase, lc_countdown_ms, t_ns, lane, cand, classical_target, out) != 0) {
            p->net_used++;
        } else {
            p->target_lane = classical_target;
            p->net_fallback++;
        }
    }
#endif
}
