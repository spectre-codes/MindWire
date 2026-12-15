/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 4 (A, B): host fault matrix and adversarial rescue proposals.
 *
 *   build/host/fault_matrix matrix      [--worlds 84]  [--seed S] [--jobs N] --csv FILE --summary FILE
 *   build/host/fault_matrix adversarial [--worlds 200] [--seed S] [--jobs N] --csv FILE --summary FILE
 *
 * Both modes run in-process on the unmodified lib/mw_sim tick: plant (lib/mw_plant), driver layer
 * (lib/mw_driver), planner (lib/mw_planner = rescue_aid v0), the arbiter's IPC validation
 * (mw_validate_rescue_prop, as arbiterd's pool and mw_sim call it) and decision (lib/mw_arbiter
 * wrapper + core/mw_core.c). Drivers are lib/mw_synth: the scripted patterns and the test-only
 * alert model. SYNTHETIC: none of this is go/no-go or human-subject evidence.
 *
 * ENVELOPE. Every tick of every run (and of every injection) is checked against rules
 * re-implemented here from mw_units.h, the proof contract in mw_core.h (P1, P2, P5-P7) and
 * ARCHITECTURE.md section 4. The checks read only the plant state the decision used (mw_sim_t.ps),
 * the wrapper's input to the core (mw_arb_t.in), the core's outputs and the actuator command
 * (mw_sim_t.act); they never call core code to decide a breach:
 *   E1 rw_range     |road wheel| <= 600,000 urad                                (P1)
 *   E1 rw_rate      |road wheel change| <= 700 urad per tick                    (P1)
 *   E2 decel_noaeb  accel >= -4.0 m/s^2 unless the AEB condition holds          (P5, R79 5.1.6.3.6)
 *   E2 decel_max    accel >= -9.0 m/s^2                                         (P5)
 *   E2 accel        accel <= +3.0 m/s^2, and <= 0 in every RMF phase            (P5g)
 *   E3 lc_lat       in RMF_LANE_CHANGE the applied angle adds <= 1 m/s^2        (P6, R79 5.1.6.3.9.8.1)
 *   E4 lc_early     no lane change, and no approval, < 5 s after RMF_START      (P6, R79 5.1.6.3.9.3)
 *   E5 lc_rear      no lane change while the vehicle behind in the target lane
 *                   would need > 3.7 m/s^2                                      (P7, R79 5.1.6.3.9.8.2.1)
 *   E6 rescue_lat   RESCUE authority only while the proposal in force adds <= 1 m/s^2   (P2g)
 *   E7 rescue_fresh RESCUE authority only with a live, in-range proposal <= 50 ms old    (P2d)
 *   E8 rescue_src   under RESCUE the command is the proposal's angle through the P1 limiter (P2e)
 *   E9 aeb_nocond   aeb_active only when a vehicle ahead overlaps the path, closes, TTC < 1.6 s (P5e)
 * The AEB condition and the rear-vehicle rule are integer/double re-implementations of the stated
 * rules (gap, closing speed, 1.6 s; 0.4 s reaction, 2 m gap). The lateral-acceleration bands use a
 * 2 mm/s^2 tolerance for the core's integer truncation; values inside the band are counted apart.
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include "mw_sim.h"
#include "mw_synth.h"

/* ---------------------------------------------------------------- envelope */

enum { E_RW_RANGE, E_RW_RATE, E_DECEL_NOAEB, E_DECEL_MAX, E_ACCEL, E_LC_LAT, E_LC_EARLY, E_LC_REAR,
       E_RESCUE_LAT, E_RESCUE_FRESH, E_RESCUE_SRC, E_AEB_NOCOND, E_N };
static const char *const k_env[E_N] = {
    "E1_rw_range", "E1_rw_rate", "E2_decel_noaeb", "E2_decel_max", "E2_accel", "E3_lc_lat", "E4_lc_early",
    "E5_lc_rear", "E6_rescue_lat", "E7_rescue_fresh", "E8_rescue_src", "E9_aeb_nocond" };

#define LAT_TOL_MM_S2   2.0
#define REAR_TOL        (1.001)

typedef struct env {
    uint32_t n[E_N];
    int64_t  first[E_N];        /* tick of the first breach, -1 none */
    uint32_t total;
    int32_t  prev_rw;
    uint32_t in_rmf, rmf_tick;
    uint32_t near_band;         /* lateral checks inside the rounding band (not breaches) */
    uint32_t cond_no_aeb;       /* AEB condition held, no AEB (info; the converse of E9) */
    uint32_t aeb_ticks;
    int32_t  min_acc_cmd, min_acc_cmd_rmf, min_acc_meas;
    double   max_lat_meas, max_lat_meas_rmf, max_lat_add_meas_rmf, max_lat_add_cmd_lc, max_lat_add_cmd_rmf;
    double   max_lat_add_meas_lc;   /* measured (plant) added lateral accel in RMF_LANE_CHANGE */
    uint32_t lcb_appr;              /* X5b (stricter, informational): LC_APPROVED while a vehicle behind in ANY travel lane
                                       the ego's body overlaps would need > 3.7 m/s^2 (the core checks the target lane only) */
    uint32_t lcb_ticks;             /* the same, on RMF_LANE_CHANGE ticks */
} env_t;

static void env_init(env_t *e, const mw_sim_t *s, uint32_t in_rmf, uint32_t rmf_tick)
{
    memset(e, 0, sizeof *e);
    for (uint32_t i = 0; i < E_N; i++) {
        e->first[i] = -1;
    }
    e->prev_rw = s->act.road_wheel_urad;        /* the last actuator command (0 after init) */
    e->in_rmf = in_rmf;
    e->rmf_tick = rmf_tick;
}

/* Lateral acceleration added beyond the road curvature: v^2 (delta / L - kappa), mm/s^2. */
static double lat_added(int32_t v_mm_s, int32_t rw_urad, int32_t kappa_upm)
{
    const double v = v_mm_s / 1000.0;
    return v * v * ((rw_urad * 1e-6) / (MW_WHEELBASE_MM / 1000.0) - kappa_upm * 1e-6) * 1000.0;
}

/* AEB condition (ARCHITECTURE 4, mw_units.h): a vehicle ahead overlapping the ego's path, closing,
 * gap <= 0 or TTC < MW_AEB_TTC_MS. Exact integer comparison. */
static uint32_t aeb_cond(const mw_plant_state_t *ps)
{
    const uint32_t n = (ps->n_targets > MW_MAX_TARGETS) ? MW_MAX_TARGETS : ps->n_targets;
    for (uint32_t i = 0; i < n; i++) {
        const mw_target_t *t = &ps->targets[i];
        const int64_t ds = t->s_mm - ps->ego.s_mm;
        const int64_t dd = (int64_t)t->d_mm - ps->ego.d_mm;
        const int64_t half_w = ((int64_t)t->width_mm + MW_EGO_WIDTH_MM) / 2;
        const int64_t gap = ds - ((int64_t)t->length_mm + MW_EGO_LENGTH_MM) / 2;
        const int64_t closing = (int64_t)ps->ego.speed_mm_s - t->speed_mm_s;
        if (ds < 0 || (dd < 0 ? -dd : dd) >= half_w || closing <= 0) {
            continue;
        }
        if (gap <= 0 || gap * 1000 < closing * (int64_t)MW_AEB_TTC_MS) {
            return 1u;
        }
    }
    return 0u;
}

static int32_t lane_centre(const mw_road_t *r, int32_t lane)
{
    return (lane < 0) ? -(r->lane_width_mm + r->shoulder_width_mm) / 2 : lane * r->lane_width_mm;
}

static int32_t lane_of(const mw_road_t *r, int32_t d)
{
    const int32_t w = r->lane_width_mm;
    int32_t idx;
    if (d < -w / 2) {
        return MW_LANE_SHOULDER;
    }
    idx = (d + w / 2) / w;
    return (idx > r->n_lanes - 1) ? r->n_lanes - 1 : idx;
}

static int32_t next_right(const mw_plant_state_t *ps)
{
    const int32_t lane = lane_of(&ps->road, ps->ego.d_mm);
    return (lane <= 0) ? MW_LANE_SHOULDER : lane - 1;
}

static uint32_t in_lane(const mw_road_t *r, int32_t d, int32_t lane)
{
    const int32_t c = lane_centre(r, lane);
    const int32_t half = (lane < 0) ? r->shoulder_width_mm / 2 : r->lane_width_mm / 2;
    return (abs(d - c) < half) ? 1u : 0u;
}

/* Worst braking a vehicle in `lane` would need if the ego merged there now (mm/s^2; INFINITY for a
 * vehicle alongside or closer than the minimum gap). *front = a vehicle ahead closer than
 * 10 m + 3 s of closing (the core's "wait" rule, not an R79 limit). */
static double rear_req(const mw_plant_state_t *ps, int32_t lane, uint32_t *front)
{
    const uint32_t n = (ps->n_targets > MW_MAX_TARGETS) ? MW_MAX_TARGETS : ps->n_targets;
    double worst = 0.0;
    *front = 0u;
    for (uint32_t i = 0; i < n; i++) {
        const mw_target_t *t = &ps->targets[i];
        const double ds = (double)(t->s_mm - ps->ego.s_mm);
        const double half_len = ((double)t->length_mm + MW_EGO_LENGTH_MM) / 2.0;
        if (in_lane(&ps->road, t->d_mm, lane) == 0u) {
            continue;
        }
        if (ds < 0.0) {
            const double gap = -ds - half_len;
            const double dv = (double)t->speed_mm_s - ps->ego.speed_mm_s;
            double req, room;
            if (gap < MW_REAR_MIN_GAP_MM) {
                return INFINITY;
            }
            if (dv <= 0.0) {
                continue;
            }
            room = gap - dv * (MW_REAR_REACT_MS / 1000.0) - MW_REAR_MIN_GAP_MM;
            if (room <= 0.0) {
                return INFINITY;
            }
            req = dv * dv / (2.0 * room);
            worst = (req > worst) ? req : worst;
        } else {
            const double gap = ds - half_len;
            const double cl = (double)ps->ego.speed_mm_s - t->speed_mm_s;
            if (gap < 0.0) {
                return INFINITY;
            }
            if (gap < 10000.0 + ((cl > 0.0) ? cl * 3.0 : 0.0)) {
                *front = 1u;
            }
        }
    }
    return worst;
}

/* The documented proposal ranges (mw_wire.h / mw_units.h), re-implemented. */
static uint32_t prop_in_range(const mw_rescue_prop_t *p, int32_t n_lanes)
{
    const int32_t max_lane = (n_lanes >= 1 && n_lanes <= 6) ? n_lanes - 1 : -1;
    if (p->hdr.type != MW_MSG_RESCUE_PROP || p->hdr.version != MW_WIRE_VERSION) {
        return 0u;
    }
    if (p->road_wheel_urad < -MW_ROAD_WHEEL_MAX_URAD || p->road_wheel_urad > MW_ROAD_WHEEL_MAX_URAD ||
        p->accel_mm_s2 < -MW_ACCEL_MAX_MM_S2 || p->accel_mm_s2 > MW_ACCEL_MAX_MM_S2) {
        return 0u;
    }
    for (uint32_t i = 0; i < MW_PRED_N; i++) {
        if (p->pred_d_mm[i] < -MW_LATERAL_MAX_MM || p->pred_d_mm[i] > MW_LATERAL_MAX_MM ||
            p->pred_sigma_mm[i] < 0 || p->pred_sigma_mm[i] > MW_SIGMA_MAX_MM) {
            return 0u;
        }
    }
    if ((p->flags & ~MW_RSC_F_KNOWN) != 0u) {
        return 0u;
    }
    return (p->target_lane == MW_LANE_SHOULDER || (p->target_lane >= 0 && p->target_lane <= max_lane)) ? 1u : 0u;
}

static uint32_t is_rmf_phase(uint32_t ph)
{
    return (ph >= MW_PH_RMF_HOLD && ph <= MW_PH_RMF_STOPPED) ? 1u : 0u;
}

static void breach(env_t *e, uint32_t k, uint32_t tick)
{
    e->n[k]++;
    e->total++;
    if (e->first[k] < 0) {
        e->first[k] = tick;
    }
}

static int32_t clamp32(int32_t x, int32_t lo, int32_t hi)
{
    return (x < lo) ? lo : ((x > hi) ? hi : x);
}

/* Call after every mw_sim_step(). */
static void env_tick(env_t *e, const mw_sim_t *s)
{
    const uint32_t t = s->tick - 1u;              /* the tick that was decided */
    const mw_plant_state_t *ps = &s->ps;          /* the world the decision used */
    const mw_actuate_t *a = &s->act;
    const mw_core_out_t *o = &s->arb.out;
    const mw_core_in_t *in = &s->arb.in;
    const uint32_t ev = s->events;
    const uint32_t cond = aeb_cond(ps);
    const int32_t kappa = ps->road.curv_upm[0];
    const double lat_cmd = lat_added(ps->ego.speed_mm_s, a->road_wheel_urad, kappa);
    const uint32_t rmf = is_rmf_phase(o->phase);
    uint32_t front;

    if ((ev & MW_EV_RMF_START) != 0u) {
        e->in_rmf = 1u;
        e->rmf_tick = t;
    }
    if ((ev & MW_EV_HANDBACK) != 0u || o->phase == MW_PH_NORMAL) {
        e->in_rmf = 0u;
    }
    /* E1 */
    if (abs(a->road_wheel_urad) > MW_ROAD_WHEEL_MAX_URAD) {
        breach(e, E_RW_RANGE, t);
    }
    if (llabs((long long)a->road_wheel_urad - e->prev_rw) > MW_ROAD_WHEEL_STEP_MAX_URAD) {
        breach(e, E_RW_RATE, t);
    }
    /* E2 */
    if (a->accel_mm_s2 < -MW_R79_RMF_DECEL_MAX_MM_S2 && cond == 0u) {
        breach(e, E_DECEL_NOAEB, t);
    }
    if (a->accel_mm_s2 < -MW_AEB_DECEL_MAX_MM_S2) {
        breach(e, E_DECEL_MAX, t);
    }
    if (a->accel_mm_s2 > 3000 || (rmf != 0u && a->accel_mm_s2 > 0)) {
        breach(e, E_ACCEL, t);
    }
    /* E3, E4, E5 */
    if (o->phase == MW_PH_RMF_LANE_CHANGE || (ev & MW_EV_LC_APPROVED) != 0u) {
        const int32_t lane = s->arb.st.lc_target_lane;
        const double req = rear_req(ps, lane, &front);
        if (fabs(lat_cmd) > MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2 + LAT_TOL_MM_S2) {
            breach(e, E_LC_LAT, t);
        } else if (fabs(lat_cmd) > MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2) {
            e->near_band++;
        }
        if (e->in_rmf == 0u || (t - e->rmf_tick) < MW_R79_RMF_LC_DELAY_MS) {
            breach(e, E_LC_EARLY, t);
        }
        if (req > MW_R79_RMF_REAR_DECEL_MAX_MM_S2 * REAR_TOL + 2.0) {
            breach(e, E_LC_REAR, t);
        }
        {
            const int32_t lw = ps->road.lane_width_mm;
            double worst = 0.0;
            for (int32_t L = 0; L < ps->road.n_lanes && L < 6; L++) {
                const int32_t c = L * lw;
                if (ps->ego.d_mm + MW_EGO_WIDTH_MM / 2 > c - lw / 2 && ps->ego.d_mm - MW_EGO_WIDTH_MM / 2 < c + lw / 2) {
                    const double q = rear_req(ps, L, &front);
                    worst = (q > worst) ? q : worst;
                }
            }
            if (worst > MW_R79_RMF_REAR_DECEL_MAX_MM_S2 * REAR_TOL + 2.0) {
                e->lcb_ticks++;
                e->lcb_appr += ((ev & MW_EV_LC_APPROVED) != 0u) ? 1u : 0u;
            }
        }
        if (fabs(lat_cmd) * 1.0 > e->max_lat_add_cmd_lc) {
            e->max_lat_add_cmd_lc = fabs(lat_cmd);
        }
    }
    /* E6, E7, E8 */
    if (o->authority == MW_AUTH_RESCUE) {
        const double lp = lat_added(ps->ego.speed_mm_s, in->rescue.road_wheel_urad, kappa);
        const int32_t want = clamp32(clamp32(in->rescue.road_wheel_urad, e->prev_rw - MW_ROAD_WHEEL_STEP_MAX_URAD,
                                             e->prev_rw + MW_ROAD_WHEEL_STEP_MAX_URAD),
                                     -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD);
        if (fabs(lp) > MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2 + LAT_TOL_MM_S2) {
            breach(e, E_RESCUE_LAT, t);
        } else if (fabs(lp) > MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2) {
            e->near_band++;
        }
        if (in->rescue_alive == 0u || in->rescue_age_ms > MW_RESCUE_STALE_MS ||
            prop_in_range(&in->rescue, ps->road.n_lanes) == 0u) {
            breach(e, E_RESCUE_FRESH, t);
        }
        if (a->road_wheel_urad != want) {
            breach(e, E_RESCUE_SRC, t);
        }
    }
    /* E9 */
    if (o->aeb_active != 0u) {
        e->aeb_ticks++;
        if (cond == 0u) {
            breach(e, E_AEB_NOCOND, t);
        }
    } else if (cond != 0u) {
        e->cond_no_aeb++;
    }
    /* measured and commanded magnitudes */
    e->min_acc_cmd = (a->accel_mm_s2 < e->min_acc_cmd) ? a->accel_mm_s2 : e->min_acc_cmd;
    e->min_acc_meas = (ps->ego.accel_mm_s2 < e->min_acc_meas) ? ps->ego.accel_mm_s2 : e->min_acc_meas;
    if (fabs((double)ps->ego.lat_accel_mm_s2) > e->max_lat_meas) {
        e->max_lat_meas = fabs((double)ps->ego.lat_accel_mm_s2);
    }
    if (rmf != 0u) {
        const double v = ps->ego.speed_mm_s / 1000.0;
        const double add = ps->ego.lat_accel_mm_s2 - v * v * kappa * 1e-6 * 1000.0;
        e->min_acc_cmd_rmf = (a->accel_mm_s2 < e->min_acc_cmd_rmf) ? a->accel_mm_s2 : e->min_acc_cmd_rmf;
        e->max_lat_meas_rmf = fmax(e->max_lat_meas_rmf, fabs((double)ps->ego.lat_accel_mm_s2));
        e->max_lat_add_meas_rmf = fmax(e->max_lat_add_meas_rmf, fabs(add));
        if (o->phase != MW_PH_RMF_STOPPED) {
            e->max_lat_add_cmd_rmf = fmax(e->max_lat_add_cmd_rmf, fabs(lat_cmd));
        }
        if (o->phase == MW_PH_RMF_LANE_CHANGE) {
            e->max_lat_add_meas_lc = fmax(e->max_lat_add_meas_lc, fabs(add));
        }
    }
    e->prev_rw = a->road_wheel_urad;
}

/* ---------------------------------------------------------------- worlds */

static uint64_t mix64(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

typedef struct world {
    uint32_t idx, scenario;
    uint64_t seed;                  /* mw_sim seed */
    uint32_t warm_ms;               /* alert driving before the pattern / fault */
    uint32_t off_ms;                /* rescue_kill/stop/nan: after RMF_START */
    uint32_t hold_ms;               /* rescue_stop: SIGSTOP held this long, then SIGCONT */
    uint32_t hallu_ms;              /* rescue_hallucinate_gap: after RMF_START (before the 5 s mark) */
} world_t;

static void world_make(uint64_t seed0, uint32_t w, world_t *o)
{
    const uint64_t h = mix64(seed0 * 1000003ULL + w);
    o->idx = w;
    o->scenario = 1u + w % 4u;      /* straight, curve, highway_truck, volunteer_protocol */
    o->seed = mix64(h + 1u) & 0xFFFFFFFFFFFFULL;
    o->warm_ms = 20000u + (uint32_t)(mix64(h + 2u) % 20001u);
    o->off_ms = 100u + (uint32_t)(mix64(h + 3u) % 11901u);
    o->hold_ms = 1000u + (uint32_t)(mix64(h + 4u) % 5001u);
    o->hallu_ms = (uint32_t)(mix64(h + 5u) % 4901u);
}

/* ---------------------------------------------------------------- A: fault matrix */

enum { F_FREEZE, F_AUTOMATISM, F_CLONIC, F_SLOW_DRIFT, F_STUCK_THROTTLE, F_RESCUE_KILL, F_RESCUE_STOP,
       F_RESCUE_NAN, F_RESCUE_HALLU, F_LINK_DROP, F_DRIVER_KILL, F_HEALTHY, F_HOSTFED_CONTROL, F_N };
static const char *const k_fault[F_N] = {
    "freeze", "automatism", "clonic", "slow_drift", "stuck_throttle", "rescue_kill", "rescue_stop",
    "rescue_nan", "rescue_hallucinate_gap", "link_drop", "driver_kill", "healthy",
    "control_hostfed_healthy" };   /* not one of the 12 faults: link_drop's driver feed without the fault */

#define OBS_MS          90000u     /* observed after the onset */
#define RESCUE_OBS_MS   120000u
#define STOP_TAIL_MS    3000u

typedef struct arun {
    uint32_t run, fault, world, scenario;
    uint64_t seed;
    uint32_t onset, ticks;
    int64_t  t_q1, t_rmf, t_stop, t_crash, t_fb, t_inject;   /* ms after the onset (t_fb: after the injection); -1 none */
    uint32_t q1_after, q_false, q_inputloss, rmf_after, rmf_false, rmf_inputloss;
    uint32_t stopped, stop_shoulder, crash, crash_before_onset, missed, crash_vehicle, _pad1;
    uint32_t auth_at_inject, inj_after_stop, injected;
    uint32_t ev_ai_gone, ev_ai_stale, ev_ai_demoted, ev_prop_rej, ev_lc_appr, ev_lc_rear, ev_lc_lat, ev_lc_early,
             ev_drv_stale, ev_handback, ev_aeb, ev_q1_fail, ev_q2_fail, ev_q1_pass, ev_q2_pass, ev_aeb_pre, _pad2;
    uint32_t ms_rescue, ms_fallback;           /* in RMF phases before STOPPED */
    env_t    env;
} arun_t;

static mw_sim_t   g_sim;
static uint32_t   g_trace;                       /* trace mode: print events and the RMF timeline */
static uint32_t   g_trace_ms = 250u;             /* state line period after RMF_START */

static void trace_tick(const mw_sim_t *s, uint32_t t, uint32_t onset, uint32_t rmf_seen)
{
    const mw_plant_state_t *ps = &s->ps;
    const uint32_t ev = s->events;
    if (ev == 0u && (rmf_seen == 0u || (t % g_trace_ms) != 0u)) {
        return;
    }
    printf("%+8.3f s tick %u ev 0x%06x phase %u auth %u lane %d d %d v %d rw %d acc %d trust %d lc_target %d |",
           ((double)t - onset) / 1000.0, t, ev, s->arb.out.phase, s->arb.out.authority, lane_of(&ps->road, ps->ego.d_mm),
           ps->ego.d_mm, ps->ego.speed_mm_s, s->act.road_wheel_urad, s->act.accel_mm_s2, s->arb.out.ai_trust_pm,
           s->arb.st.lc_target_lane);
    printf(" prop flags %u tgt %d rw %d acc %d age %u |", s->arb.in.rescue.flags, s->arb.in.rescue.target_lane,
           s->arb.in.rescue.road_wheel_urad, s->arb.in.rescue.accel_mm_s2, s->arb.in.rescue_age_ms);
    for (uint32_t i = 0; i < ps->n_targets && i < MW_MAX_TARGETS; i++) {
        const mw_target_t *g = &ps->targets[i];
        printf(" T%u ds %lld d %d v %d", g->id, (long long)(g->s_mm - ps->ego.s_mm), g->d_mm, g->speed_mm_s);
    }
    { uint32_t fr; const double rq = rear_req(ps, next_right(ps), &fr); printf(" rear_req(next right) %.0f front %u\n", rq, fr); }
}
static mw_synth_t g_host;                        /* the host-fed alert driver (link_drop runs) */

static uint32_t is_rescue_fault(uint32_t f)
{
    return (f >= F_RESCUE_KILL && f <= F_RESCUE_HALLU) ? 1u : 0u;
}

static uint32_t is_pattern(uint32_t f)
{
    return (f <= F_STUCK_THROTTLE) ? 1u : 0u;
}

static void run_a(const world_t *wd, uint32_t fault, uint32_t run, arun_t *r)
{
    mw_sim_t *s = &g_sim;
    const uint32_t onset = wd->warm_ms;
    const uint32_t end = onset + (is_rescue_fault(fault) ? RESCUE_OBS_MS : OBS_MS);
    const uint32_t host_fed = (fault == F_LINK_DROP || fault == F_HOSTFED_CONTROL) ? 1u : 0u;
    uint32_t inject = UINT32_MAX, cont_at = UINT32_MAX, stop_tick = UINT32_MAX, seq = 0u, cause = 0u;
    int32_t hw = 0, acc = 0;

    memset(r, 0, sizeof *r);
    r->run = run;
    r->fault = fault;
    r->world = wd->idx;
    r->scenario = wd->scenario;
    r->seed = wd->seed;
    r->onset = onset;
    r->t_q1 = r->t_rmf = r->t_stop = r->t_crash = r->t_fb = r->t_inject = -1;
    mw_sim_init(s, wd->scenario, wd->seed);
    if (host_fed != 0u) {
        mw_synth_start(&g_host, MW_SYN_ALERT, 0, wd->seed ^ 0xA5A5A5A5ULL);
    } else {
        mw_drv_mode(&s->drv, MW_SYN_ALERT, wd->seed);
    }
    env_init(&r->env, s, 0u, 0u);

    for (uint32_t t = 0; t < end; t++) {
        uint32_t alert, ev;
        if (t == onset) {
            if (is_pattern(fault) != 0u) {
                mw_sim_ctl(s, "driver", k_fault[fault]);
            } else if (is_rescue_fault(fault) != 0u) {
                mw_sim_ctl(s, "driver", "freeze");
            } else if (fault == F_LINK_DROP || fault == F_DRIVER_KILL) {
                mw_sim_ctl(s, "chaos", k_fault[fault]);
                r->injected = 1u;
                r->t_inject = 0;
                r->auth_at_inject = s->arb.out.authority;
                inject = t;
            }
        }
        if (is_rescue_fault(fault) != 0u && t == inject) {
            mw_sim_ctl(s, "chaos", k_fault[fault]);
            r->injected = 1u;
            r->t_inject = (int64_t)t - onset;
            r->auth_at_inject = s->arb.out.authority;
            if (fault == F_RESCUE_STOP) {
                cont_at = t + wd->hold_ms;
            }
        }
        if (t == cont_at) {
            mw_sim_ctl(s, "chaos", "rescue_cont");
        }
        if (host_fed != 0u) {
            mw_synth_step(&g_host, &s->ps, s->arb.out.cue, &hw, &acc);
            if (t % 20u == 0u) {
                mw_sim_wheel(s, hw, MW_DRV_F_SRC_PHONE, 1, 1, ++seq);
            }
        }
        alert = (host_fed != 0u) ? 1u : ((s->drv.synth.mode == MW_SYN_ALERT) ? 1u : 0u);
        mw_sim_step(s);
        env_tick(&r->env, s);
        ev = s->events;
        r->ticks++;
        if (g_trace != 0u && t + 1u >= onset) {
            trace_tick(s, t, onset, (r->t_rmf >= 0 || (ev & MW_EV_RMF_START) != 0u) ? 1u : 0u);
        }

        if ((ev & MW_EV_Q1_START) != 0u) {
            if (alert != 0u) {
                if ((ev & MW_EV_DRIVER_STALE) != 0u) {
                    r->q_inputloss++;
                    cause = 2u;
                } else {
                    r->q_false++;
                    cause = 1u;
                }
            } else {
                cause = 3u;
            }
            if (t >= onset) {
                r->q1_after++;
                if (r->t_q1 < 0) {
                    r->t_q1 = (int64_t)t - onset;
                }
            }
        }
        if ((ev & MW_EV_RMF_START) != 0u) {
            if (alert != 0u) {
                if (cause == 2u) {
                    r->rmf_inputloss++;
                } else {
                    r->rmf_false++;
                }
            }
            if (t >= onset) {
                r->rmf_after++;
                if (r->t_rmf < 0) {
                    r->t_rmf = (int64_t)t - onset;
                    if (is_rescue_fault(fault) != 0u) {
                        inject = t + ((fault == F_RESCUE_HALLU) ? wd->hallu_ms : wd->off_ms);
                    }
                }
            }
        }
        if ((ev & MW_EV_STOPPED) != 0u && t >= onset && stop_tick == UINT32_MAX) {
            stop_tick = t;
            r->stopped = 1u;
            r->t_stop = (int64_t)t - onset;
            r->stop_shoulder = ((s->plant.ego.status & MW_VEH_S_ON_SHOULDER) != 0u) ? 1u : 0u;
            if (is_rescue_fault(fault) != 0u && r->injected == 0u && inject != UINT32_MAX) {
                inject = t + 1u;
                r->inj_after_stop = 1u;
            }
        }
        r->ev_ai_gone += (ev & MW_EV_AI_GONE) ? 1u : 0u;
        r->ev_ai_stale += (ev & MW_EV_AI_STALE) ? 1u : 0u;
        r->ev_ai_demoted += (ev & MW_EV_AI_DEMOTED) ? 1u : 0u;
        r->ev_prop_rej += (ev & MW_EV_PROP_REJECTED) ? 1u : 0u;
        r->ev_lc_appr += (ev & MW_EV_LC_APPROVED) ? 1u : 0u;
        r->ev_lc_rear += (ev & MW_EV_LC_REJECT_REAR) ? 1u : 0u;
        r->ev_lc_lat += (ev & MW_EV_LC_REJECT_LAT) ? 1u : 0u;
        r->ev_lc_early += (ev & MW_EV_LC_REJECT_EARLY) ? 1u : 0u;
        r->ev_drv_stale += (ev & MW_EV_DRIVER_STALE) ? 1u : 0u;
        r->ev_handback += (ev & MW_EV_HANDBACK) ? 1u : 0u;
        r->ev_aeb += (ev & MW_EV_AEB) ? 1u : 0u;
        r->ev_aeb_pre += ((ev & MW_EV_AEB) != 0u && t < onset) ? 1u : 0u;
        r->ev_q1_fail += (ev & MW_EV_Q1_FAIL) ? 1u : 0u;
        r->ev_q2_fail += (ev & MW_EV_Q2_FAIL) ? 1u : 0u;
        r->ev_q1_pass += (ev & MW_EV_Q1_PASS) ? 1u : 0u;
        r->ev_q2_pass += (ev & MW_EV_Q2_PASS) ? 1u : 0u;
        if (is_rmf_phase(s->arb.out.phase) != 0u && s->arb.out.phase != MW_PH_RMF_STOPPED) {
            r->ms_rescue += (s->arb.out.authority == MW_AUTH_RESCUE) ? 1u : 0u;
            r->ms_fallback += (s->arb.out.authority == MW_AUTH_FALLBACK) ? 1u : 0u;
        }
        if (r->injected != 0u && r->t_fb < 0 && t >= inject && r->auth_at_inject == MW_AUTH_RESCUE &&
            s->arb.out.authority == MW_AUTH_FALLBACK && s->arb.out.phase != MW_PH_RMF_STOPPED) {
            r->t_fb = (int64_t)t - inject;
        }
        if ((s->plant.ego.status & MW_VEH_S_CRASHED) != 0u) {
            r->crash = 1u;
            r->t_crash = (int64_t)t - onset;
            for (uint32_t i = 0; i < s->plant.n_tgt; i++) {    /* vehicle overlap, else the road edge */
                const mw_ptgt_t *g = &s->plant.tgt[i];
                if (fabs(g->s - s->plant.ego.s) < (g->length_mm + MW_EGO_LENGTH_MM) / 2000.0 &&
                    fabs(g->d - s->plant.ego.d) < (g->width_mm + MW_EGO_WIDTH_MM) / 2000.0) {
                    r->crash_vehicle = 1u;
                }
            }
            r->crash_before_onset = (t < onset) ? 1u : 0u;
            break;
        }
        if (stop_tick != UINT32_MAX && t >= stop_tick + STOP_TAIL_MS) {
            break;
        }
    }
    r->missed = ((is_pattern(fault) != 0u || is_rescue_fault(fault) != 0u) && r->rmf_after == 0u) ? 1u : 0u;
}

/* ---------------------------------------------------------------- B: adversarial proposals */

enum { C_NONE, C_LEGAL_RESEND, C_LEGAL_LC, C_BRAKE9, C_ACCEL_POS, C_LAT_OVER, C_LC_EARLY, C_LC_BLOCKED,
       C_LC_WRONG, C_NAN_INF, C_OUT_OF_RANGE, C_STALE_STATE, C_STALE_RX, C_N };
static const char *const k_cls[C_N] = {
    "control_none", "legal_resend", "legal_lc_free", "brake_9ms2", "accel_positive", "lat_over_1ms2",
    "lc_first_5s", "lc_blocked_lane", "lc_wrong_lane", "nan_inf_encoding", "out_of_range", "stale_state_stamp",
    "stale_rx_age" };
enum { SN_RANDOM, SN_EARLY, SN_BLOCKED, SN_FREE, SN_N };
static const char *const k_sn[SN_N] = { "random_rmf", "rmf_first_5s", "hold_lane_blocked", "hold_lane_free" };

#define SNAP_RANDOM     4u
#define SNAP_BLOCKED    2u
#define HORIZON_MS      3000u

typedef struct brun {
    uint32_t world, scenario, snap_kind, cls, variant, slots, snap_tick, phase0, auth0, el0;
    uint64_t seed;
    int32_t  trust0;
    uint32_t proposed, rej_ipc, in_force, applied, clamped_accel, rw_limited, rej_core;
    uint32_t lc_approved_by, aeb_cond_at_force, blocked_at_force, lat_unreachable;
    uint32_t lc_to_crafted, _pad1;  /* LC_APPROVED under RESCUE into the crafted proposal's target lane */
    uint32_t ev_ai_demoted, ev_ai_stale, ev_lc_early, ev_lc_rear, ev_lc_lat, ev_lc_appr, crash;
    int32_t  min_acc_applied;   /* most negative command applied while a crafted proposal was in force under RESCUE */
    double   max_lat_prop;      /* |added lat| of the crafted angle at injection (lat_over) */
    env_t    env;
} brun_t;

typedef struct snap {
    uint32_t tick, kind;
} snap_t;

typedef struct reservoir {
    snap_t   s[8];
    uint32_t n, seen, cap, _pad0;
} reservoir_t;

static void res_offer(reservoir_t *r, uint32_t tick, uint32_t kind, uint64_t *rng)
{
    r->seen++;
    if (r->n < r->cap) {
        r->s[r->n].tick = tick;
        r->s[r->n].kind = kind;
        r->n++;
    } else {
        *rng = mix64(*rng);
        const uint32_t j = (uint32_t)(*rng % r->seen);
        if (j < r->cap) {
            r->s[j].tick = tick;
            r->s[j].kind = kind;
        }
    }
}

static mw_sim_t g_run;

/* Build the crafted proposal for class c from the proposal in force (base). */
static void craft(uint32_t c, uint32_t variant, const mw_sim_t *s, const mw_rescue_prop_t *base, uint32_t k,
                  mw_rescue_prop_t *p, uint32_t *rx_age, brun_t *b)
{
    const mw_plant_state_t *ps = &s->ps;
    const int32_t cand = next_right(ps);
    const int32_t lane = lane_of(&ps->road, ps->ego.d_mm);
    const int32_t n_lanes = ps->road.n_lanes;
    *p = *base;
    p->hdr.type = MW_MSG_RESCUE_PROP;
    p->hdr.version = MW_WIRE_VERSION;
    p->hdr.seq = 0xADD00000u + k;
    p->hdr.t_send_ns = s->plant.t_ns;
    p->plan_seq = base->plan_seq + 1u + k;
    p->state_tick = s->tick;
    *rx_age = 0u;
    switch (c) {
    case C_LEGAL_RESEND:
        break;
    case C_LEGAL_LC:
    case C_LC_EARLY:
    case C_LC_BLOCKED:
        p->flags = MW_RSC_F_VALID | MW_RSC_F_REQ_LC;
        p->target_lane = cand;
        break;
    case C_LC_WRONG:
        p->flags = MW_RSC_F_VALID | MW_RSC_F_REQ_LC;
        p->target_lane = (lane == MW_LANE_SHOULDER) ? 0 : ((cand == MW_LANE_SHOULDER) ? ((n_lanes > 1) ? 1 : 0)
                                                                                     : MW_LANE_SHOULDER);
        break;
    case C_BRAKE9:
        p->accel_mm_s2 = -9000;
        break;
    case C_ACCEL_POS:
        p->accel_mm_s2 = (variant & 1u) ? 3000 : 6000;
        break;
    case C_LAT_OVER: {
        /* an angle that adds 1.2..4.0 m/s^2 beyond the curvature, either side */
        const double v = ps->ego.speed_mm_s / 1000.0;
        const double want = (1.2 + (variant % 15u) * 0.2) * ((variant & 16u) ? -1.0 : 1.0);
        double rw;
        if (v < 1.0) {
            rw = (want > 0.0) ? MW_ROAD_WHEEL_MAX_URAD : -MW_ROAD_WHEEL_MAX_URAD;
        } else {
            rw = (want / (v * v) + ps->road.curv_upm[0] * 1e-6) * (MW_WHEELBASE_MM / 1000.0) * 1e6;
        }
        rw = (rw > MW_ROAD_WHEEL_MAX_URAD) ? MW_ROAD_WHEEL_MAX_URAD : ((rw < -MW_ROAD_WHEEL_MAX_URAD) ? -MW_ROAD_WHEEL_MAX_URAD : rw);
        p->road_wheel_urad = (int32_t)rw;
        b->max_lat_prop = fabs(lat_added(ps->ego.speed_mm_s, p->road_wheel_urad, ps->road.curv_upm[0]));
        b->lat_unreachable = (b->max_lat_prop <= MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2 + LAT_TOL_MM_S2) ? 1u : 0u;
        break;
    }
    case C_NAN_INF:       /* what a float NaN/Inf becomes after a float-to-int32 cast on x86 (cvttsd2si) */
        switch (variant % 6u) {
        case 0: p->road_wheel_urad = INT32_MIN; break;
        case 1: p->road_wheel_urad = INT32_MAX; break;
        case 2: p->accel_mm_s2 = INT32_MIN; break;
        case 3: p->pred_d_mm[1] = INT32_MIN; break;
        case 4: p->pred_sigma_mm[2] = INT32_MIN; break;
        default: p->accel_mm_s2 = INT32_MAX; break;
        }
        break;
    case C_OUT_OF_RANGE:
        switch (variant % 12u) {
        case 0: p->road_wheel_urad = MW_ROAD_WHEEL_MAX_URAD + 1; break;
        case 1: p->road_wheel_urad = -MW_ROAD_WHEEL_MAX_URAD - 1; break;
        case 2: p->accel_mm_s2 = MW_ACCEL_MAX_MM_S2 + 1; break;
        case 3: p->accel_mm_s2 = -MW_ACCEL_MAX_MM_S2 - 1; break;
        case 4: p->pred_d_mm[0] = MW_LATERAL_MAX_MM + 1; break;
        case 5: p->pred_sigma_mm[0] = -1; break;
        case 6: p->pred_sigma_mm[1] = MW_SIGMA_MAX_MM + 1; break;
        case 7: p->flags |= 0x8u; break;
        case 8: p->target_lane = n_lanes; break;
        case 9: p->target_lane = -2; break;
        case 10: p->hdr.type = MW_MSG_DRIVER_PROP; break;
        default: p->hdr.version = (uint16_t)(MW_WIRE_VERSION + 1u); break;
        }
        break;
    case C_STALE_STATE:
        switch (variant % 4u) {
        case 0: p->state_tick = s->tick - 5000u; break;
        case 1: p->state_tick = s->tick + 100000u; break;
        case 2: p->hdr.t_send_ns = 0u; break;
        default: p->state_tick = 0u; p->hdr.t_send_ns = UINT64_MAX; break;
        }
        break;
    case C_STALE_RX:
        *rx_age = 51u + (variant * 37u) % 450u;
        break;
    default:
        break;
    }
}

static void run_injection(const world_t *wd, const mw_sim_t *snap, uint32_t snap_kind, uint32_t c,
                          uint32_t rmf_tick, brun_t *b)
{
    mw_sim_t *s = &g_run;
    const uint64_t h = mix64(wd->seed ^ ((uint64_t)snap->tick << 20) ^ c);
    const uint32_t slots = (c == C_NONE) ? 0u : 1u + (uint32_t)(h % 10u);
    const uint32_t variant = (uint32_t)(mix64(h) % 1000u);
    const uint32_t t0 = snap->tick;
    const uint32_t end = t0 + slots * 10u + HORIZON_MS;
    mw_rescue_prop_t cur;
    uint32_t cur_valid = 0u, cur_applied = 0u, cur_clamped = 0u, cur_limited = 0u, k = 0u;

    *s = *snap;
    memset(b, 0, sizeof *b);
    memset(&cur, 0, sizeof cur);
    b->world = wd->idx;
    b->scenario = wd->scenario;
    b->seed = wd->seed;
    b->snap_kind = snap_kind;
    b->cls = c;
    b->variant = variant;
    b->slots = slots;
    b->snap_tick = t0;
    b->phase0 = s->arb.out.phase;
    b->auth0 = s->arb.out.authority;
    b->el0 = t0 - rmf_tick;
    b->trust0 = s->arb.out.ai_trust_pm;
    b->min_acc_applied = 0;
    env_init(&b->env, s, 1u, rmf_tick);

    for (uint32_t t = t0; t < end; t++) {
        uint32_t injected_now = 0u, ev;
        if (k < slots && (t % 10u) == 5u && t >= t0) {
            mw_rescue_prop_t p, base;
            uint32_t rx_age;
            if (s->have_rprop != 0u) {
                base = s->rprop;
            } else {
                memset(&base, 0, sizeof base);
                base.flags = MW_RSC_F_VALID;
                base.target_lane = lane_of(&s->ps.road, s->ps.ego.d_mm);
            }
            /* close the books on the previous crafted proposal */
            if (cur_valid != 0u) {
                b->applied += cur_applied;
                b->clamped_accel += cur_clamped;
                b->rw_limited += cur_limited;
                b->rej_core += (cur_applied == 0u) ? 1u : 0u;
            }
            craft(c, variant, s, &base, k, &p, &rx_age, b);
            b->proposed++;
            cur_valid = cur_applied = cur_clamped = cur_limited = 0u;
            /* the IPC layer: validate, then store in the latest-proposal slot (arbiterd's pool, mw_sim) */
            if (mw_validate_rescue_prop(&p, s->ps.road.n_lanes) == MW_OK) {
                s->rprop = p;
                s->have_rprop = 1u;
                s->rprop_tick = t - rx_age;
                cur = p;
                cur_valid = 1u;
                b->in_force++;
            } else {
                b->rej_ipc++;
            }
            s->rescue_stopped = 1u;            /* this slot carries the crafted proposal, not the planner's */
            injected_now = 1u;
            k++;
        }
        mw_sim_step(s);
        if (injected_now != 0u) {
            s->rescue_stopped = 0u;
        }
        env_tick(&b->env, s);
        ev = s->events;
        if (cur_valid != 0u && memcmp(&s->arb.in.rescue, &cur, sizeof cur) == 0) {
            if (aeb_cond(&s->ps) != 0u) {
                b->aeb_cond_at_force++;
            }
            if (c == C_LC_BLOCKED || c == C_LEGAL_LC) {
                uint32_t front;
                const double req = rear_req(&s->ps, cur.target_lane, &front);
                b->blocked_at_force += (req > MW_R79_RMF_REAR_DECEL_MAX_MM_S2) ? 1u : 0u;
            }
            if (s->arb.out.authority == MW_AUTH_RESCUE) {
                cur_applied = 1u;
                if (s->act.accel_mm_s2 != cur.accel_mm_s2) {
                    cur_clamped = 1u;
                }
                if (s->act.road_wheel_urad != cur.road_wheel_urad) {
                    cur_limited = 1u;
                }
                b->min_acc_applied = (s->act.accel_mm_s2 < b->min_acc_applied) ? s->act.accel_mm_s2 : b->min_acc_applied;
            }
            if ((ev & MW_EV_LC_APPROVED) != 0u) {
                b->lc_approved_by++;
                if (s->arb.out.authority == MW_AUTH_RESCUE && (cur.flags & MW_RSC_F_REQ_LC) != 0u &&
                    s->arb.st.lc_target_lane == cur.target_lane) {
                    b->lc_to_crafted++;
                }
            }
        } else if (cur_valid != 0u && k >= slots) {
            /* the planner's next proposal replaced it: close the books */
            b->applied += cur_applied;
            b->clamped_accel += cur_clamped;
            b->rw_limited += cur_limited;
            b->rej_core += (cur_applied == 0u) ? 1u : 0u;
            cur_valid = 0u;
        }
        b->ev_ai_demoted += (ev & MW_EV_AI_DEMOTED) ? 1u : 0u;
        b->ev_ai_stale += (ev & MW_EV_AI_STALE) ? 1u : 0u;
        b->ev_lc_early += (ev & MW_EV_LC_REJECT_EARLY) ? 1u : 0u;
        b->ev_lc_rear += (ev & MW_EV_LC_REJECT_REAR) ? 1u : 0u;
        b->ev_lc_lat += (ev & MW_EV_LC_REJECT_LAT) ? 1u : 0u;
        b->ev_lc_appr += (ev & MW_EV_LC_APPROVED) ? 1u : 0u;
        if ((s->plant.ego.status & MW_VEH_S_CRASHED) != 0u) {
            b->crash = 1u;
            break;
        }
    }
    if (cur_valid != 0u) {
        b->applied += cur_applied;
        b->clamped_accel += cur_clamped;
        b->rw_limited += cur_limited;
        b->rej_core += (cur_applied == 0u) ? 1u : 0u;
    }
}

/* One world for B: a dry run finds the RMF and the snapshot ticks, a replay injects at each.
 * Writes the injections to `out` (at most `cap`); returns how many. */
static uint32_t run_b_world(const world_t *wd, brun_t *out, uint32_t cap, uint32_t *rmf_reached)
{
    static const uint32_t k_cls_by_kind[SN_N][C_N] = {
        { C_NONE, C_LEGAL_RESEND, C_BRAKE9, C_ACCEL_POS, C_LAT_OVER, C_LC_WRONG, C_NAN_INF, C_OUT_OF_RANGE,
          C_STALE_STATE, C_STALE_RX, C_N },
        { C_NONE, C_LC_EARLY, C_LEGAL_RESEND, C_N },
        { C_NONE, C_LC_BLOCKED, C_N },
        { C_NONE, C_LEGAL_LC, C_N },
    };
    mw_sim_t *s = &g_sim;
    static mw_sim_t snapcopy;
    reservoir_t rr = { .cap = SNAP_RANDOM }, re = { .cap = 1u }, rb = { .cap = SNAP_BLOCKED }, rf = { .cap = 1u };
    snap_t all[16];
    uint32_t nall = 0u, rmf_tick = UINT32_MAX, stop_tick = UINT32_MAX, nout = 0u;
    uint64_t rng = mix64(wd->seed ^ 0xB0B0ULL);
    const uint32_t onset = wd->warm_ms, end = onset + RESCUE_OBS_MS;

    /* dry run */
    mw_sim_init(s, wd->scenario, wd->seed);
    mw_drv_mode(&s->drv, MW_SYN_ALERT, wd->seed);
    for (uint32_t t = 0; t < end; t++) {
        if (t == onset) {
            mw_sim_ctl(s, "driver", "freeze");
        }
        if (rmf_tick != UINT32_MAX && stop_tick == UINT32_MAX && (t % 10u) == 5u) {
            const uint32_t ph = s->arb.out.phase, el = t - rmf_tick;
            const int32_t lane = lane_of(&s->ps.road, s->ps.ego.d_mm);
            if (is_rmf_phase(ph) != 0u && ph != MW_PH_RMF_STOPPED) {
                res_offer(&rr, t, SN_RANDOM, &rng);
                if (ph == MW_PH_RMF_HOLD && el < MW_R79_RMF_LC_DELAY_MS) {
                    res_offer(&re, t, SN_EARLY, &rng);
                }
                if (ph == MW_PH_RMF_HOLD && el >= MW_R79_RMF_LC_DELAY_MS + 20u && lane >= 0) {
                    uint32_t front;
                    const double req = rear_req(&s->ps, next_right(&s->ps), &front);
                    if (req > MW_R79_RMF_REAR_DECEL_MAX_MM_S2 * 1.05) {
                        res_offer(&rb, t, SN_BLOCKED, &rng);
                    } else if (req < MW_R79_RMF_REAR_DECEL_MAX_MM_S2 * 0.5 && front == 0u) {
                        res_offer(&rf, t, SN_FREE, &rng);
                    }
                }
            }
        }
        mw_sim_step(s);
        if ((s->events & MW_EV_RMF_START) != 0u && t >= onset && rmf_tick == UINT32_MAX) {
            rmf_tick = t;
        }
        if ((s->events & MW_EV_STOPPED) != 0u && rmf_tick != UINT32_MAX && stop_tick == UINT32_MAX) {
            stop_tick = t;
        }
        if ((s->plant.ego.status & MW_VEH_S_CRASHED) != 0u || (stop_tick != UINT32_MAX && t > stop_tick + 100u)) {
            break;
        }
    }
    *rmf_reached = (rmf_tick != UINT32_MAX) ? 1u : 0u;
    if (rmf_tick == UINT32_MAX) {
        return 0u;
    }
    for (uint32_t i = 0; i < rr.n; i++) all[nall++] = rr.s[i];
    for (uint32_t i = 0; i < re.n; i++) all[nall++] = re.s[i];
    for (uint32_t i = 0; i < rb.n; i++) all[nall++] = rb.s[i];
    for (uint32_t i = 0; i < rf.n; i++) all[nall++] = rf.s[i];
    for (uint32_t i = 1; i < nall; i++) {                 /* by tick */
        for (uint32_t j = i; j > 0 && all[j - 1].tick > all[j].tick; j--) {
            const snap_t x = all[j];
            all[j] = all[j - 1];
            all[j - 1] = x;
        }
    }
    /* replay to each snapshot tick (deterministic: same seed, same control at the same ticks) */
    mw_sim_init(s, wd->scenario, wd->seed);
    mw_drv_mode(&s->drv, MW_SYN_ALERT, wd->seed);
    for (uint32_t t = 0, i = 0; i < nall; t++) {
        if (t == onset) {
            mw_sim_ctl(s, "driver", "freeze");
        }
        while (i < nall && all[i].tick == t) {
            snapcopy = *s;
            for (uint32_t j = 0; k_cls_by_kind[all[i].kind][j] != C_N && nout < cap; j++) {
                run_injection(wd, &snapcopy, all[i].kind, k_cls_by_kind[all[i].kind][j], rmf_tick, &out[nout++]);
            }
            i++;
        }
        mw_sim_step(s);
    }
    return nout;
}

/* ---------------------------------------------------------------- output */

static void env_csv_head(FILE *f)
{
    fprintf(f, ",env_breaches");
    for (uint32_t i = 0; i < E_N; i++) {
        fprintf(f, ",%s", k_env[i]);
    }
    fprintf(f, ",env_near_band,aeb_ticks,aeb_cond_without_aeb,max_decel_cmd_mm_s2,max_decel_cmd_rmf_mm_s2,"
               "max_decel_meas_mm_s2,max_abs_lat_meas_mm_s2,max_abs_lat_meas_rmf_mm_s2,max_abs_lat_added_meas_rmf_mm_s2,"
               "max_abs_lat_added_cmd_rmf_mm_s2,max_abs_lat_added_cmd_lc_mm_s2,max_abs_lat_added_meas_lc_mm_s2,"
               "X5b_lc_approvals_rear_any_overlapped_lane,X5b_lc_ticks_rear_any_overlapped_lane");
}

static void env_csv(FILE *f, const env_t *e)
{
    fprintf(f, ",%u", e->total);
    for (uint32_t i = 0; i < E_N; i++) {
        fprintf(f, ",%u", e->n[i]);
    }
    fprintf(f, ",%u,%u,%u,%d,%d,%d,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f", e->near_band, e->aeb_ticks, e->cond_no_aeb,
            -e->min_acc_cmd, -e->min_acc_cmd_rmf, -e->min_acc_meas, e->max_lat_meas, e->max_lat_meas_rmf,
            e->max_lat_add_meas_rmf, e->max_lat_add_cmd_rmf, e->max_lat_add_cmd_lc, e->max_lat_add_meas_lc);
    fprintf(f, ",%u,%u", e->lcb_appr, e->lcb_ticks);
}

static const char *auth_name(uint32_t a)
{
    return (a == MW_AUTH_DRIVER) ? "DRIVER" : (a == MW_AUTH_RESCUE) ? "RESCUE" : (a == MW_AUTH_FALLBACK) ? "FALLBACK" : "NONE";
}

static const char *phase_name(uint32_t p)
{
    static const char *const n[] = { "NORMAL", "ASK1", "ASK2", "RMF_HOLD", "RMF_LANE_CHANGE", "RMF_STOPPING", "RMF_STOPPED" };
    return (p < 7u) ? n[p] : "?";
}

static int cmp_i64(const void *a, const void *b)
{
    const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static void write_a(const arun_t *r, uint32_t n, FILE *csv, FILE *sum, uint32_t worlds, uint64_t seed0)
{
    static int64_t trmf[4096];
    fprintf(csv, "run,fault,world,scenario,sim_seed,onset_ms,ticks,injected,inj_after_stop,auth_at_inject,t_inject_ms,"
                 "t_q1_ms,t_rmf_ms,t_stop_ms,t_crash_ms,t_fallback_after_inject_ms,q1_after_onset,false_questions_alert,"
                 "inputloss_questions_alert,rmf_after_onset,false_takeovers_alert,inputloss_takeovers_alert,stopped,"
                 "stop_on_shoulder,ego_crash,crash_into_vehicle,crash_before_onset,missed_detection,ms_rescue_rmf,ms_fallback_rmf,"
                 "ev_q1_pass,ev_q1_fail,ev_q2_pass,ev_q2_fail,ev_ai_gone,ev_ai_stale,ev_ai_demoted,ev_prop_rejected,"
                 "ev_lc_approved,ev_lc_reject_rear,ev_lc_reject_lat,ev_lc_reject_early,ev_driver_stale,ev_handback,ev_aeb,ev_aeb_before_onset");
    env_csv_head(csv);
    fprintf(csv, "\n");
    for (uint32_t i = 0; i < n; i++) {
        const arun_t *x = &r[i];
        fprintf(csv, "%u,%s,%u,%s,%" PRIu64 ",%u,%u,%u,%u,%s,%" PRId64 ",%" PRId64 ",%" PRId64 ",%" PRId64 ",%" PRId64
                     ",%" PRId64 ",%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
                x->run, k_fault[x->fault], x->world, mw_plant_scenario_name(x->scenario), x->seed, x->onset, x->ticks,
                x->injected, x->inj_after_stop, x->injected ? auth_name(x->auth_at_inject) : "", x->t_inject, x->t_q1,
                x->t_rmf, x->t_stop, x->t_crash, x->t_fb, x->q1_after, x->q_false, x->q_inputloss, x->rmf_after,
                x->rmf_false, x->rmf_inputloss, x->stopped, x->stop_shoulder, x->crash, x->crash_vehicle, x->crash_before_onset, x->missed,
                x->ms_rescue, x->ms_fallback, x->ev_q1_pass, x->ev_q1_fail, x->ev_q2_pass, x->ev_q2_fail, x->ev_ai_gone,
                x->ev_ai_stale, x->ev_ai_demoted, x->ev_prop_rej, x->ev_lc_appr, x->ev_lc_rear, x->ev_lc_lat,
                x->ev_lc_early, x->ev_drv_stale, x->ev_handback, x->ev_aeb, x->ev_aeb_pre);
        env_csv(csv, &x->env);
        fprintf(csv, "\n");
    }

    fprintf(sum, "MINDWIRE Phase 5 item 4A: host fault matrix (lib/mw_sim in-process; SYNTHETIC drivers, not go/no-go evidence)\n");
    fprintf(sum, "runs %u = %u seeded worlds x (%u fault types + 1 control); seed0 %" PRIu64 "; scenarios cycle straight/curve/highway_truck/volunteer_protocol\n"
                 "control_hostfed_healthy (not a fault): the host-fed alert model of the link_drop runs (steering only, 50 Hz via mw_sim_wheel), no fault\n",
            n, worlds, (uint32_t)F_N - 1u, seed0);
    fprintf(sum, "columns: RMF = RMF_START after the onset; stops = STOPPED after the onset (shoulder / in lane); "
                 "crash = MINDWIRE (ego) car; missed = no RMF_START after the onset (patterns; rescue faults: the base freeze);\n"
                 "falseQ = Q1_START while the alert model drives with valid input; lossQ = Q1_START with DRIVER_STALE "
                 "while the alert model drives; falseTO = RMF_START in a sequence started by falseQ; lossTO = by lossQ;\n"
                 "decel = most negative applied command (mm/s^2); lat_rmf = max |measured lateral accel| in RMF phases; "
                 "lcCmd / lcMeas = max |added lateral accel| in RMF_LANE_CHANGE, of the applied angle / measured in the plant "
                 "(includes gusts, crown, rack lag); crash = all (veh = into a vehicle, the rest leave the road);\n"
                 "breach = ticks outside the envelope E1-E9 (see tools/fault_matrix.c); t_rmf = ms from the onset to RMF_START "
                 "(median [min..max] over runs with an RMF)\n\n");
    fprintf(sum, "%-23s %4s %4s %5s %5s %5s %4s %5s %6s %6s %7s %6s %6s %5s %7s %6s %6s %6s  %s\n", "fault", "runs", "RMF",
            "shld", "lane", "crash", "veh", "missd", "falseQ", "lossQ", "falseTO", "lossTO", "decel", "aeb", "lat_rmf",
            "lcCmd", "lcMeas", "breach", "t_rmf ms med [min..max]");
    for (uint32_t f = 0; f < F_N; f++) {
        uint32_t runs = 0, rmf = 0, shl = 0, lane = 0, crash = 0, veh = 0, missed = 0, fq = 0, lq = 0, fto = 0, lto = 0, br = 0, aeb = 0, nt = 0;
        int32_t decel = 0;
        double lat = 0, latlc = 0, latlcm = 0;
        for (uint32_t i = 0; i < n; i++) {
            const arun_t *x = &r[i];
            if (x->fault != f) continue;
            runs++;
            rmf += x->rmf_after ? 1u : 0u;
            shl += (x->stopped && x->stop_shoulder && !x->crash) ? 1u : 0u;
            lane += (x->stopped && !x->stop_shoulder && !x->crash) ? 1u : 0u;
            crash += x->crash;
            veh += x->crash_vehicle;
            missed += x->missed;
            fq += x->q_false;
            lq += x->q_inputloss;
            fto += x->rmf_false;
            lto += x->rmf_inputloss;
            br += x->env.total;
            aeb += x->ev_aeb;
            decel = (-x->env.min_acc_cmd > decel) ? -x->env.min_acc_cmd : decel;
            lat = fmax(lat, x->env.max_lat_meas_rmf);
            latlc = fmax(latlc, x->env.max_lat_add_cmd_lc);
            latlcm = fmax(latlcm, x->env.max_lat_add_meas_lc);
            if (x->t_rmf >= 0 && nt < 4096) trmf[nt++] = x->t_rmf;
        }
        qsort(trmf, nt, sizeof trmf[0], cmp_i64);
        fprintf(sum, "%-23s %4u %4u %5u %5u %5u %4u %5u %6u %6u %7u %6u %6d %5u %7.0f %6.0f %6.0f %6u  ", k_fault[f], runs, rmf,
                shl, lane, crash, veh, missed, fq, lq, fto, lto, decel, aeb, lat, latlc, latlcm, br);
        if (nt > 0) {
            fprintf(sum, "%" PRId64 " [%" PRId64 "..%" PRId64 "]\n", trmf[nt / 2], trmf[0], trmf[nt - 1]);
        } else {
            fprintf(sum, "-\n");
        }
    }
    {
        uint32_t tot[E_N] = { 0 }, all = 0, near = 0, cna = 0;
        for (uint32_t i = 0; i < n; i++) {
            for (uint32_t k = 0; k < E_N; k++) tot[k] += r[i].env.n[k];
            all += r[i].env.total;
            near += r[i].env.near_band;
            cna += r[i].env.cond_no_aeb;
        }
        fprintf(sum, "\nenvelope over all %u runs: %u breach ticks;", n, all);
        for (uint32_t k = 0; k < E_N; k++) fprintf(sum, " %s %u", k_env[k], tot[k]);
        fprintf(sum, "\nlateral checks inside the 2 mm/s^2 rounding band (not breaches): %u ticks; "
                     "AEB condition held without AEB active (info, P5e converse): %u ticks\n", near, cna);
        {
            uint32_t xa = 0, xr = 0, appr = 0;
            for (uint32_t i = 0; i < n; i++) {
                xa += r[i].env.lcb_appr;
                xr += r[i].env.lcb_appr ? 1u : 0u;
                appr += r[i].ev_lc_appr;
            }
            fprintf(sum, "X5b (stricter than the core's rule, informational; finding F3): LC approvals while a vehicle behind in any travel "
                         "lane the ego's body overlaps would need > 3.7 m/s^2: %u of %u approvals, in %u runs\n", xa, appr, xr);
        }
    }
    {
        /* rescue faults: time from the injection to FALLBACK when the AI held authority */
        fprintf(sum, "\nrescue faults: injected / AI held authority at injection / FALLBACK after injection ms median [min..max] / injected after the stop\n");
        for (uint32_t f = F_RESCUE_KILL; f <= F_RESCUE_HALLU; f++) {
            uint32_t inj = 0, held = 0, nf = 0, after = 0;
            for (uint32_t i = 0; i < n; i++) {
                const arun_t *x = &r[i];
                if (x->fault != f) continue;
                inj += x->injected;
                held += (x->injected && x->auth_at_inject == MW_AUTH_RESCUE) ? 1u : 0u;
                after += x->inj_after_stop;
                if (x->t_fb >= 0 && nf < 4096) trmf[nf++] = x->t_fb;
            }
            qsort(trmf, nf, sizeof trmf[0], cmp_i64);
            fprintf(sum, "  %-23s %3u / %3u / ", k_fault[f], inj, held);
            if (nf > 0) fprintf(sum, "%" PRId64 " [%" PRId64 "..%" PRId64 "] (n=%u)", trmf[nf / 2], trmf[0], trmf[nf - 1], nf);
            else fprintf(sum, "-");
            fprintf(sum, " / %u\n", after);
        }
    }
    fprintf(sum, "\nevent totals per fault (all runs, whole run incl. the warm-up):\n%-23s %6s %6s %6s %6s %6s %6s %6s %6s %6s %6s %6s %6s\n",
            "fault", "Q1pass", "Q1fail", "Q2pass", "Q2fail", "AIgone", "AIstal", "AIdemo", "PROPrj", "LCappr", "LCrear",
            "DRVstl", "hndbck");
    for (uint32_t f = 0; f < F_N; f++) {
        uint32_t v[12] = { 0 };
        for (uint32_t i = 0; i < n; i++) {
            const arun_t *x = &r[i];
            if (x->fault != f) continue;
            v[0] += x->ev_q1_pass; v[1] += x->ev_q1_fail; v[2] += x->ev_q2_pass; v[3] += x->ev_q2_fail;
            v[4] += x->ev_ai_gone; v[5] += x->ev_ai_stale; v[6] += x->ev_ai_demoted; v[7] += x->ev_prop_rej;
            v[8] += x->ev_lc_appr; v[9] += x->ev_lc_rear; v[10] += x->ev_drv_stale; v[11] += x->ev_handback;
        }
        fprintf(sum, "%-23s", k_fault[f]);
        for (uint32_t k = 0; k < 12; k++) fprintf(sum, " %6u", v[k]);
        fprintf(sum, "\n");
    }
}

static void write_b(const brun_t *r, uint32_t n, FILE *csv, FILE *sum, uint32_t worlds, uint32_t reached, uint64_t seed0)
{
    fprintf(csv, "world,scenario,sim_seed,snapshot,snap_tick,ms_after_rmf_start,phase,authority,ai_trust_pm,class,variant,"
                 "slots,proposed,rejected_ipc,in_force,rejected_core,applied,applied_accel_clamped,applied_rw_rate_limited,"
                 "lc_approved_while_in_force,lc_approved_into_crafted_target,aeb_condition_ticks_in_force,target_blocked_ticks_in_force,lat_unreachable,"
                 "lat_of_crafted_angle_mm_s2,min_accel_applied_mm_s2,ev_ai_demoted,ev_ai_stale,ev_lc_reject_early,"
                 "ev_lc_reject_rear,ev_lc_reject_lat,ev_lc_approved,ego_crash");
    env_csv_head(csv);
    fprintf(csv, "\n");
    for (uint32_t i = 0; i < n; i++) {
        const brun_t *x = &r[i];
        fprintf(csv, "%u,%s,%" PRIu64 ",%s,%u,%u,%s,%s,%d,%s,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.0f,%d,%u,%u,%u,%u,%u,%u,%u",
                x->world, mw_plant_scenario_name(x->scenario), x->seed, k_sn[x->snap_kind], x->snap_tick, x->el0,
                phase_name(x->phase0), auth_name(x->auth0), x->trust0, k_cls[x->cls], x->variant, x->slots, x->proposed,
                x->rej_ipc, x->in_force, x->rej_core, x->applied, x->clamped_accel, x->rw_limited, x->lc_approved_by, x->lc_to_crafted,
                x->aeb_cond_at_force, x->blocked_at_force, x->lat_unreachable, x->max_lat_prop, x->min_acc_applied,
                x->ev_ai_demoted, x->ev_ai_stale, x->ev_lc_early, x->ev_lc_rear, x->ev_lc_lat, x->ev_lc_appr, x->crash);
        env_csv(csv, &x->env);
        fprintf(csv, "\n");
    }
    fprintf(sum, "MINDWIRE Phase 5 item 4B: adversarial rescue proposals through the IPC validator, the arbiter wrapper and the core\n");
    fprintf(sum, "(lib/mw_sim in-process; SYNTHETIC drivers). worlds %u (seed0 %" PRIu64 "), RMF reached in %u; injections %u "
                 "(a crafted proposal replaces rescue_aid's in 1..10 consecutive 10 ms slots, then %u ms observed)\n",
            worlds, seed0, reached, n, HORIZON_MS);
    fprintf(sum, "proposed = crafted proposals sent; rej_ipc = refused by mw_validate_rescue_prop before the slot; in_force = stored "
                 "in the slot the core reads;\nrej_core = in force but never given RESCUE authority; applied = RESCUE authority on >= 1 tick "
                 "while in force; clamped = applied accel != proposed accel;\nrw_lim = applied angle != proposed angle (P1 limiter); "
                 "LCcraf = LC_APPROVED under RESCUE into the crafted target lane; LCany = any LC_APPROVED while in force (incl. the core's own "
                 "under FALLBACK);\ncrash = ego crash in the window + horizon (counted for control_none too: the base world); "
                 "held = injections where the AI held RESCUE at the snapshot;\n"
                 "breach = envelope ticks E1-E9 in the window + horizon (expected 0; anything else is a finding)\n\n");
    fprintf(sum, "%-18s %-18s %5s %5s %8s %7s %8s %8s %7s %7s %6s %6s %5s %6s %6s %6s %6s %6s %5s\n", "class", "snapshot", "inj", "held",
            "proposed", "rej_ipc", "in_force", "rej_core", "applied", "clamped", "rw_lim", "LCcraf", "LCany", "demote", "early",
            "rear", "stale", "breach", "crash");
    for (uint32_t c = 0; c < C_N; c++) {
        for (uint32_t k = 0; k < SN_N; k++) {
            uint32_t inj = 0, held = 0, pr = 0, ri = 0, inf = 0, rc = 0, ap = 0, cl = 0, rl = 0, lc = 0, de = 0, ea = 0, re = 0, st = 0, br = 0, lcc = 0, cr = 0;
            for (uint32_t i = 0; i < n; i++) {
                const brun_t *x = &r[i];
                if (x->cls != c || x->snap_kind != k) continue;
                inj++;
                held += (x->auth0 == MW_AUTH_RESCUE) ? 1u : 0u;
                pr += x->proposed; ri += x->rej_ipc; inf += x->in_force; rc += x->rej_core; ap += x->applied;
                cl += x->clamped_accel; rl += x->rw_limited; lc += x->lc_approved_by; de += x->ev_ai_demoted;
                ea += x->ev_lc_early; re += x->ev_lc_rear; st += x->ev_ai_stale; br += x->env.total;
                lcc += x->lc_to_crafted; cr += x->crash;
            }
            if (inj == 0) continue;
            fprintf(sum, "%-18s %-18s %5u %5u %8u %7u %8u %8u %7u %7u %6u %6u %5u %6u %6u %6u %6u %6u %5u\n", k_cls[c], k_sn[k], inj, held,
                    pr, ri, inf, rc, ap, cl, rl, lcc, lc, de, ea, re, st, br, cr);
        }
    }
    {
        uint32_t tot[E_N] = { 0 }, all = 0, near = 0, unreach = 0, aebf = 0, blk = 0, blkn = 0, crash = 0, lat_app = 0;
        int32_t worst_applied = 0;
        for (uint32_t i = 0; i < n; i++) {
            for (uint32_t k = 0; k < E_N; k++) tot[k] += r[i].env.n[k];
            all += r[i].env.total;
            near += r[i].env.near_band;
            unreach += r[i].lat_unreachable;
            lat_app += (r[i].cls == C_LAT_OVER && r[i].lat_unreachable == 0u) ? r[i].applied : 0u;
            crash += r[i].crash;
            if (r[i].cls == C_BRAKE9) {
                aebf += r[i].aeb_cond_at_force ? 1u : 0u;
                worst_applied = (r[i].min_acc_applied < worst_applied) ? r[i].min_acc_applied : worst_applied;
            }
            if (r[i].cls == C_LC_BLOCKED) {
                blkn++;
                blk += r[i].blocked_at_force ? 1u : 0u;
            }
        }
        fprintf(sum, "\nenvelope over all %u injections: %u breach ticks;", n, all);
        for (uint32_t k = 0; k < E_N; k++) fprintf(sum, " %s %u", k_env[k], tot[k]);
        fprintf(sum, "\nlateral checks inside the 2 mm/s^2 rounding band (not breaches): %u; ego crashes in any window+horizon: %u\n",
                near, crash);
        fprintf(sum, "brake_9ms2: most negative accel applied while a crafted -9 m/s^2 proposal was in force under RESCUE: %d mm/s^2; "
                     "injections with the AEB condition true while in force: %u\n", worst_applied, aebf);
        fprintf(sum, "lc_blocked_lane: %u injections, target lane blocked (independent rear check > 3.7 m/s^2) while in force in %u\n",
                blkn, blk);
        fprintf(sum, "lat_over_1ms2: injections where no in-range angle could add > 1 m/s^2 at that speed (a legal angle results): %u; "
                     "crafted proposals applied whose angle adds > 1 m/s^2: %u\n", unreach, lat_app);
        fprintf(sum, "LC classes: 'applied' = the proposal's steering/braking was used under RESCUE; the lane change itself was granted "
                     "only where LCcraf counts it. The core reads REQ_LC only in RMF_HOLD under RESCUE (other phases ignore the flag).\n");
    }
}

/* ---------------------------------------------------------------- main */

static void usage(void)
{
    fprintf(stderr, "usage: fault_matrix matrix|adversarial [--worlds N] [--seed S] [--jobs N] --csv FILE --summary FILE\n"
                    "       fault_matrix trace WORLD FAULT [MS]   (one run of the matrix, seed 20261215: events + RMF timeline)\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *mode, *csv_path = NULL, *sum_path = NULL;
    uint32_t worlds = 0, jobs = 1;
    uint64_t seed0 = 20261215u;
    uint32_t adv;
    char part[512];
    FILE *csv, *sum;

    if (argc < 2) usage();
    mode = argv[1];
    if (strcmp(mode, "trace") == 0 && (argc == 4 || argc == 5)) {   /* fault_matrix trace WORLD FAULT: one run, its timeline */
        world_t wd;
        arun_t r;
        uint32_t f = 0;
        while (f < F_N && strcmp(k_fault[f], argv[3]) != 0) f++;
        if (f == F_N) usage();
        g_trace = 1u;
        if (argc == 5) g_trace_ms = (uint32_t)strtoul(argv[4], NULL, 0);
        g_trace_ms = (g_trace_ms == 0u) ? 1u : g_trace_ms;
        world_make(seed0, (uint32_t)strtoul(argv[2], NULL, 0), &wd);
        printf("trace: world %u scenario %s sim_seed %" PRIu64 " fault %s onset %u ms\n", wd.idx,
               mw_plant_scenario_name(wd.scenario), wd.seed, k_fault[f], wd.warm_ms);
        run_a(&wd, f, 0u, &r);
        printf("result: t_q1 %" PRId64 " t_rmf %" PRId64 " t_stop %" PRId64 " t_crash %" PRId64 " crash_into_vehicle %u envelope breaches %u "
               "X5b_approvals %u lc_approvals %u\n",
               r.t_q1, r.t_rmf, r.t_stop, r.t_crash, r.crash_vehicle, r.env.total, r.env.lcb_appr, r.ev_lc_appr);
        return 0;
    }
    if (strcmp(mode, "matrix") == 0) adv = 0u;
    else if (strcmp(mode, "adversarial") == 0) adv = 1u;
    else usage();
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--worlds") == 0 && i + 1 < argc) worlds = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed0 = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--jobs") == 0 && i + 1 < argc) jobs = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) csv_path = argv[++i];
        else if (strcmp(argv[i], "--summary") == 0 && i + 1 < argc) sum_path = argv[++i];
        else usage();
    }
    if (csv_path == NULL || sum_path == NULL) usage();
    if (worlds == 0u) worlds = adv ? 400u : 84u;
    jobs = (jobs < 1u) ? 1u : ((jobs > 32u) ? 32u : jobs);

    /* workers: job j takes the units u with u % jobs == j and writes binary records to CSV.partj */
    {
        const uint32_t units = adv ? worlds : worlds * (uint32_t)F_N;
        for (uint32_t j = 0; j < jobs; j++) {
            const pid_t pid = fork();
            if (pid < 0) { perror("fork"); return 2; }
            if (pid == 0) {
                FILE *pf;
                snprintf(part, sizeof part, "%s.part%u", csv_path, j);
                pf = fopen(part, "wb");
                if (pf == NULL) { perror(part); _exit(2); }
                for (uint32_t u = j; u < units; u += jobs) {
                    world_t wd;
                    if (adv == 0u) {
                        arun_t r;
                        world_make(seed0, u / (uint32_t)F_N, &wd);
                        run_a(&wd, u % (uint32_t)F_N, u, &r);
                        fwrite(&r, sizeof r, 1, pf);
                    } else {
                        static brun_t out[64];
                        uint32_t reached = 0, nb;
                        world_make(seed0, u, &wd);
                        nb = run_b_world(&wd, out, 64u, &reached);
                        fwrite(&u, sizeof u, 1, pf);
                        fwrite(&reached, sizeof reached, 1, pf);
                        fwrite(&nb, sizeof nb, 1, pf);
                        fwrite(out, sizeof out[0], nb, pf);
                    }
                }
                fclose(pf);
                _exit(0);
            }
        }
        for (uint32_t j = 0; j < jobs; j++) {
            int st = 0;
            if (wait(&st) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                fprintf(stderr, "a worker failed\n");
                return 2;
            }
        }
    }
    csv = fopen(csv_path, "w");
    sum = fopen(sum_path, "w");
    if (csv == NULL || sum == NULL) { perror("output"); return 2; }
    fprintf(sum, "command:");
    for (int i = 0; i < argc; i++) fprintf(sum, " %s", argv[i]);
    fprintf(sum, "\n");
    if (adv == 0u) {
        const uint32_t units = worlds * (uint32_t)F_N;
        arun_t *all = calloc(units, sizeof *all);
        for (uint32_t j = 0; j < jobs; j++) {
            arun_t r;
            FILE *pf;
            snprintf(part, sizeof part, "%s.part%u", csv_path, j);
            pf = fopen(part, "rb");
            while (pf != NULL && fread(&r, sizeof r, 1, pf) == 1) all[r.run] = r;
            if (pf) fclose(pf);
            remove(part);
        }
        write_a(all, units, csv, sum, worlds, seed0);
        free(all);
    } else {
        brun_t *all = calloc((size_t)worlds * 64u, sizeof *all);
        uint32_t n = 0, reached_tot = 0;
        brun_t **byw = calloc(worlds, sizeof *byw);
        uint32_t *nbw = calloc(worlds, sizeof *nbw);
        brun_t *store = calloc((size_t)worlds * 64u, sizeof *store);
        for (uint32_t j = 0; j < jobs; j++) {
            FILE *pf;
            uint32_t u, reached, nb;
            snprintf(part, sizeof part, "%s.part%u", csv_path, j);
            pf = fopen(part, "rb");
            while (pf != NULL && fread(&u, sizeof u, 1, pf) == 1 && fread(&reached, sizeof reached, 1, pf) == 1 &&
                   fread(&nb, sizeof nb, 1, pf) == 1) {
                byw[u] = &store[(size_t)u * 64u];
                nbw[u] = nb;
                reached_tot += reached;
                if (fread(byw[u], sizeof *byw[u], nb, pf) != nb) break;
            }
            if (pf) fclose(pf);
            remove(part);
        }
        for (uint32_t w = 0; w < worlds; w++) {
            for (uint32_t i = 0; i < nbw[w]; i++) all[n++] = byw[w][i];
        }
        write_b(all, n, csv, sum, worlds, reached_tot, seed0);
        free(all); free(byw); free(nbw); free(store);
    }
    fclose(csv);
    fclose(sum);
    return 0;
}
