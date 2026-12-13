/* SPDX-License-Identifier: MIT
 * MINDWIRE: portable plant model. See lib/mw_plant.h.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mw_plant.h"

#define DT              0.001
#define L_WB            (MW_WHEELBASE_MM / 1000.0)
#define V_MAX           50.0
#define TAU_RACK        0.05      /* s, steering actuator lag */
#define RACK_RATE_MAX   (MW_ROAD_WHEEL_RATE_MAX_URAD_S * 1e-6)
#define TAU_DRIVE       0.25      /* s, drive/brake lag */
#define CROWN           (-0.06)   /* m/s^2: the road sheds water to the right */
#define GUST_SIGMA      0.10      /* m/s^2 */
#define GUST_TAU        3.0       /* s */
#define CRASH_DECEL     15.0
#define CMD_STALE_MS    10u       /* no actuator command: plantd's own safe hold */
#define SHOULDER_OK_MM  2000000   /* usable shoulder ahead, everywhere in these scenarios */
#define TWIN_FAIL_MS    3000u     /* a failed check for this long starts the twin's EDSS */
#define TWIN_ACTIVE_MS  10000u
#define TWIN_OP_MRAD    5

static double rng_u(mw_plant_t *p)             /* uniform (0, 1) */
{
    p->rng ^= p->rng >> 12;
    p->rng ^= p->rng << 25;
    p->rng ^= p->rng >> 27;
    return ((double)((p->rng * 0x2545F4914F6CDD1DULL) >> 11) + 0.5) / 9007199254740992.0;
}

static double rng_n(mw_plant_t *p)             /* standard normal */
{
    double u1 = rng_u(p), u2 = rng_u(p);
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

/* Smooth piecewise curvature: straight, clothoid ramp, arc, ramp back. */
static double bend(double x, double start, double ramp, double arc, double k)
{
    double e = x - start;
    if (e < 0.0 || e > 2.0 * ramp + arc) {
        return 0.0;
    }
    if (e < ramp) {
        return k * e / ramp;
    }
    if (e < ramp + arc) {
        return k;
    }
    return k * (2.0 * ramp + arc - e) / ramp;
}

double mw_plant_curvature(const mw_plant_t *p, double s_m)
{
    double x;
    if (p->scenario == MW_SCN_CURVE || p->scenario == MW_SCN_VOLUNTEER) {
        x = fmod(s_m, 3000.0);
        x = (x < 0.0) ? x + 3000.0 : x;
        return bend(x, 400.0, 100.0, 400.0, 1.0 / 900.0) + bend(x, 1400.0, 100.0, 500.0, -1.0 / 1200.0);
    }
    if (p->scenario == MW_SCN_HIGHWAY_TRUCK) {
        x = fmod(s_m, 4000.0);
        x = (x < 0.0) ? x + 4000.0 : x;
        return bend(x, 2500.0, 150.0, 600.0, 1.0 / 2500.0);
    }
    return 0.0;
}

static const char *const k_names[] = { "none", "straight", "curve", "highway_truck", "volunteer_protocol" };

uint32_t mw_plant_scenario_id(const char *name)
{
    for (uint32_t i = 1u; i < 5u; i++) {
        if (name != NULL && strcmp(name, k_names[i]) == 0) {
            return i;
        }
    }
    return 0u;
}

const char *mw_plant_scenario_name(uint32_t id)
{
    return (id >= 1u && id <= 4u) ? k_names[id] : k_names[0];
}

static void add_tgt(mw_plant_t *p, double s, int lane, double v, uint32_t kind)
{
    mw_ptgt_t *t;
    if (p->n_tgt >= MW_MAX_TARGETS) {
        return;
    }
    t = &p->tgt[p->n_tgt];
    memset(t, 0, sizeof *t);
    t->s = s;
    t->d = lane * p->lane_w;
    t->v = v;
    t->v_set = v;
    t->kind = kind;
    t->id = p->n_tgt + 1u;
    t->length_mm = (kind == MW_TGT_TRUCK) ? 16500 : 4600;
    t->width_mm = (kind == MW_TGT_TRUCK) ? 2550 : 1850;
    p->n_tgt++;
}

static void car_init(mw_pcar_t *c, double d, double v)
{
    memset(c, 0, sizeof *c);
    c->d = d;
    c->v = v;
}

void mw_plant_init(mw_plant_t *p, uint32_t scenario, uint64_t seed)
{
    const double v0 = 30.556;                  /* 110 km/h */
    memset(p, 0, sizeof *p);
    p->scenario = (scenario >= 1u && scenario <= 4u) ? scenario : MW_SCN_STRAIGHT;
    p->rng = (seed != 0u) ? seed : 0x9E3779B97F4A7C15ULL;
    p->lane_w = 3.5;
    p->sh_w = 3.0;
    p->n_lanes = 2;
    car_init(&p->ego, p->lane_w, v0);          /* left lane: the rescue needs two lane changes */
    car_init(&p->twin, p->lane_w, v0);
    p->crown = CROWN;
    p->twin_checks = MW_TWIN_EYES | MW_TWIN_HANDS | MW_TWIN_ACTIVE;
    switch (p->scenario) {
    case MW_SCN_HIGHWAY_TRUCK:
        add_tgt(p, -9.0, 0, v0, MW_TGT_TRUCK);  /* 40 t truck in the right lane, in the blind spot */
        add_tgt(p, 180.0, 1, v0, MW_TGT_CAR);
        break;
    case MW_SCN_VOLUNTEER:
    case MW_SCN_CURVE:
        add_tgt(p, 120.0, 0, 25.0, MW_TGT_CAR);
        add_tgt(p, 420.0, 0, 24.0, MW_TGT_CAR);
        add_tgt(p, -150.0, 1, 33.0, MW_TGT_CAR);
        break;
    default:
        add_tgt(p, 90.0, 0, 26.0, MW_TGT_CAR);
        add_tgt(p, 300.0, 0, 25.0, MW_TGT_TRUCK);
        break;
    }
}

/* ---- Vehicle dynamics: kinematic single track in road coordinates ---- */

static void car_dyn(mw_plant_t *p, mw_pcar_t *c, double rw_cmd, double a_cmd, double dist)
{
    double drw, k;
    if ((c->status & MW_VEH_S_CRASHED) != 0u) {
        c->v = (c->v > CRASH_DECEL * DT) ? c->v - CRASH_DECEL * DT : 0.0;
        c->a = (c->v > 0.0) ? -CRASH_DECEL : 0.0;
        c->s += c->v * DT;
        c->yaw_rate = 0.0;
        c->lat_acc = 0.0;
        return;
    }
    drw = (rw_cmd - c->rw) * DT / TAU_RACK;
    drw = (drw > RACK_RATE_MAX * DT) ? RACK_RATE_MAX * DT : ((drw < -RACK_RATE_MAX * DT) ? -RACK_RATE_MAX * DT : drw);
    c->rw += drw;
    c->a += (a_cmd - c->a) * DT / TAU_DRIVE;
    k = mw_plant_curvature(p, c->s);
    c->yaw_rate = c->v * c->rw / L_WB + dist * c->v / (c->v * c->v + 1.0);
    c->psi += (c->yaw_rate - c->v * k) * DT;
    c->d += c->v * sin(c->psi) * DT;
    c->s += c->v * cos(c->psi) * DT;
    c->v += c->a * DT;
    c->v = (c->v < 0.0) ? 0.0 : ((c->v > V_MAX) ? V_MAX : c->v);
    c->lat_acc = c->v * c->yaw_rate;
}

static uint32_t overlaps(const mw_pcar_t *c, const mw_ptgt_t *t)
{
    return (fabs(t->s - c->s) < (t->length_mm + MW_EGO_LENGTH_MM) / 2000.0 &&
            fabs(t->d - c->d) < (t->width_mm + MW_EGO_WIDTH_MM) / 2000.0) ? 1u : 0u;
}

static void car_status(mw_plant_t *p, mw_pcar_t *c, uint32_t body, uint32_t is_ego)
{
    const double right_edge = -(p->lane_w / 2.0 + p->sh_w) - 0.3;
    const double left_edge = (p->n_lanes - 1) * p->lane_w + p->lane_w / 2.0 + 0.6;
    uint32_t st = c->status & (MW_VEH_S_CRASHED | MW_VEH_S_UNLOCKED | MW_VEH_S_ECALL_SENT);
    for (uint32_t i = 0u; i < p->n_tgt; i++) {
        st |= overlaps(c, &p->tgt[i]) ? MW_VEH_S_CRASHED : 0u;
    }
    st |= (c->d < right_edge || c->d > left_edge) ? MW_VEH_S_CRASHED : 0u;
    st |= ((body & MW_BODY_HAZARDS) != 0u) ? MW_VEH_S_HAZARDS : 0u;
    st |= (c->v < MW_RMF_STOP_SPEED_MM_S / 1000.0) ? MW_VEH_S_STOPPED : 0u;
    st |= (c->d < -p->lane_w / 2.0) ? MW_VEH_S_ON_SHOULDER : 0u;
    if (is_ego != 0u) {
        st |= ((body & MW_BODY_UNLOCK) != 0u) ? MW_VEH_S_UNLOCKED : 0u;
        st |= ((body & MW_BODY_ECALL) != 0u) ? MW_VEH_S_ECALL_SENT : 0u;
        st |= ((body & MW_BODY_PARK) != 0u) ? MW_VEH_S_PARKED : 0u;
    }
    c->status = st;
}

/* ---- Traffic: IDM car following in lane; the ego is a leader too ---- */

static double idm(double v, double v_set, double gap, double dv)
{
    const double a_max = 1.0, b = 2.0, s0 = 4.0, T = 1.2;
    double ss = s0 + v * T + v * dv / (2.0 * sqrt(a_max * b));
    double r = (v_set > 0.1) ? v / v_set : 1.0;
    double a = a_max * (1.0 - r * r * r * r - ((gap > 0.1) ? (ss * ss) / (gap * gap) : 100.0));
    return (a < -8.0) ? -8.0 : a;
}

static void traffic_step(mw_plant_t *p)
{
    for (uint32_t i = 0u; i < p->n_tgt; i++) {
        mw_ptgt_t *t = &p->tgt[i];
        double gap = 1e9, lead_v = t->v, a;
        for (uint32_t j = 0u; j < p->n_tgt; j++) {
            const mw_ptgt_t *o = &p->tgt[j];
            double g = o->s - t->s - (o->length_mm + t->length_mm) / 2000.0;
            if (j != i && fabs(o->d - t->d) < 1.5 && o->s > t->s && g < gap) {
                gap = g;
                lead_v = o->v;
            }
        }
        if (fabs(p->ego.d - t->d) < 1.6 && p->ego.s > t->s) {
            double g = p->ego.s - t->s - (MW_EGO_LENGTH_MM + t->length_mm) / 2000.0;
            if (g < gap) {
                gap = g;
                lead_v = p->ego.v;
            }
        }
        if (p->scenario == MW_SCN_HIGHWAY_TRUCK && t->id == 1u) {
            /* The truck paces in the ego's blind spot, and keeps pacing for
             * 6 s after the hazards come on; then it overtakes at 90 km/h. */
            t->v_set = (p->hazard_ms < 6000u) ? p->ego.v + 0.3 * ((p->ego.s - 9.0) - t->s) : 25.0;
            t->v_set = (t->v_set < 0.0) ? 0.0 : t->v_set;
        }
        a = idm(t->v, t->v_set, gap, t->v - lead_v);
        t->v += a * DT;
        t->v = (t->v < 0.0) ? 0.0 : t->v;
        t->s += t->v * DT;
        if (!(p->scenario == MW_SCN_HIGHWAY_TRUCK && t->id == 1u)) {
            if (t->s - p->ego.s < -250.0) {                /* keep traffic around the ego */
                t->s = p->ego.s + 350.0 + 150.0 * rng_u(p);
                t->v_set = (t->d < 0.5 * p->lane_w) ? 23.0 + 4.0 * rng_u(p) : 31.0 + 3.0 * rng_u(p);
                t->v = t->v_set;
            } else if (t->s - p->ego.s > 700.0) {
                t->s = p->ego.s - 200.0 - 100.0 * rng_u(p);
                t->v = t->v_set;
            }
        }
    }
}

/* ---- The red twin: today's checks, then stop in lane (EDSS-style) ---- */

static void twin_checks(mw_plant_t *p, const mw_actuate_t *c)
{
    const uint32_t f = c->twin_flags;
    uint32_t ck = 0u;
    if (abs(c->twin_hand_wheel_mrad - p->twin_op_ref_mrad) > TWIN_OP_MRAD || c->twin_accel_pedal_pm > 0) {
        p->twin_last_op_tick = p->tick;
        p->twin_op_ref_mrad = c->twin_hand_wheel_mrad;
    }
    ck |= ((f & MW_DRV_F_EYES_OPEN) != 0u && (f & MW_DRV_F_FACE_SEEN) != 0u) ? MW_TWIN_EYES : 0u;
    ck |= ((f & MW_DRV_F_INPUT_VALID) != 0u) ? MW_TWIN_HANDS : 0u;
    ck |= (p->tick - p->twin_last_op_tick < TWIN_ACTIVE_MS) ? MW_TWIN_ACTIVE : 0u;
    /* twin_fail_since holds tick + 1 of the first failed tick; 0 = all fine */
    if ((ck & (MW_TWIN_EYES | MW_TWIN_HANDS | MW_TWIN_ACTIVE)) == (MW_TWIN_EYES | MW_TWIN_HANDS | MW_TWIN_ACTIVE)) {
        p->twin_fail_since = 0u;
    } else if (p->twin_fail_since == 0u) {
        p->twin_fail_since = p->tick + 1u;
    }
    if ((p->twin_checks & MW_TWIN_EDSS) != 0u ||
        (p->twin_fail_since != 0u && (p->tick + 1u) - p->twin_fail_since >= TWIN_FAIL_MS)) {
        ck |= MW_TWIN_EDSS;
    }
    p->twin_checks = ck;
}

static double lane_keep_rw(const mw_plant_t *p, const mw_pcar_t *c)
{
    double lane = floor(c->d / p->lane_w + 0.5);
    double e, v = (c->v < 3.0) ? 3.0 : c->v, a;
    lane = (lane < 0.0) ? 0.0 : ((lane > p->n_lanes - 1) ? (double)(p->n_lanes - 1) : lane);
    e = c->d - lane * p->lane_w;
    a = -0.5 * e - 1.2 * c->v * sin(c->psi);
    a = (a > 1.0) ? 1.0 : ((a < -1.0) ? -1.0 : a);
    return L_WB * mw_plant_curvature(p, c->s) + L_WB * a / (v * v);
}

void mw_plant_step(mw_plant_t *p, const mw_actuate_t *cmd)
{
    const mw_actuate_t *c = &p->last;
    double dist, rw, a;
    if (cmd != NULL) {
        p->last = *cmd;
        p->cmd_stale_ms = 0u;
    } else if (p->cmd_stale_ms < 0xFFFFFFFFu) {
        p->cmd_stale_ms++;
    }
    p->hazard_ms = ((c->body & MW_BODY_HAZARDS) != 0u) ? ((p->hazard_ms < 0xFFFFFFFFu) ? p->hazard_ms + 1u : p->hazard_ms) : 0u;
    p->gust += -p->gust / GUST_TAU * DT + GUST_SIGMA * sqrt(2.0 * DT / GUST_TAU) * rng_n(p);
    dist = p->crown + p->gust;

    if (p->cmd_stale_ms > CMD_STALE_MS) {         /* arbiter silent: hold the lane, brake gently */
        rw = lane_keep_rw(p, &p->ego);
        a = (p->ego.v > 0.1) ? -1.5 : 0.0;
    } else {
        rw = c->road_wheel_urad * 1e-6;
        a = c->accel_mm_s2 / 1000.0;
    }
    car_dyn(p, &p->ego, rw, a, dist);
    p->ego.hand_wheel_mrad = c->twin_hand_wheel_mrad;

    twin_checks(p, c);
    if ((p->twin_checks & MW_TWIN_EDSS) != 0u) {
        rw = lane_keep_rw(p, &p->twin);
        a = (p->twin.v > 0.1) ? -2.5 : 0.0;
    } else {
        rw = c->twin_hand_wheel_mrad * 1e-3 / (MW_STEER_RATIO_X100 / 100.0);
        a = c->twin_accel_pedal_pm * 3.0 / 1000.0;
    }
    car_dyn(p, &p->twin, rw, a, dist);
    p->twin.hand_wheel_mrad = c->twin_hand_wheel_mrad;

    traffic_step(p);
    car_status(p, &p->ego, c->body, 1u);
    car_status(p, &p->twin, ((p->twin_checks & MW_TWIN_EDSS) != 0u) ? MW_BODY_HAZARDS : 0u, 0u);
    p->tick++;
    p->t_ns += MW_TICK_NS;
}

static int32_t to_i32(double x)
{
    return (x > 2147483647.0) ? INT32_MAX : ((x < -2147483648.0) ? INT32_MIN : (int32_t)lround(x));
}

static void pub_car(const mw_pcar_t *c, mw_vehicle_t *v)
{
    memset(v, 0, sizeof *v);
    v->s_mm = (int64_t)llround(c->s * 1000.0);
    v->d_mm = to_i32(c->d * 1000.0);
    v->heading_urad = to_i32(c->psi * 1e6);
    v->speed_mm_s = to_i32(c->v * 1000.0);
    v->accel_mm_s2 = to_i32(c->a * 1000.0);
    v->lat_accel_mm_s2 = to_i32(c->lat_acc * 1000.0);
    v->yaw_rate_urad_s = to_i32(c->yaw_rate * 1e6);
    v->road_wheel_urad = to_i32(c->rw * 1e6);
    v->hand_wheel_mrad = c->hand_wheel_mrad;
    v->status = c->status;
}

void mw_plant_publish(const mw_plant_t *p, mw_plant_state_t *out)
{
    static const double preview_s[MW_CURV_N] = { 0.0, 0.5, 1.0, 1.5, 2.0, 3.0 };
    memset(out, 0, sizeof *out);
    out->t_ns = p->t_ns;
    out->tick = p->tick;
    out->scenario = p->scenario;
    pub_car(&p->ego, &out->ego);
    pub_car(&p->twin, &out->twin);
    out->road.lane_width_mm = to_i32(p->lane_w * 1000.0);
    out->road.shoulder_width_mm = to_i32(p->sh_w * 1000.0);
    out->road.n_lanes = p->n_lanes;
    out->road.shoulder_ok_mm = SHOULDER_OK_MM;
    for (uint32_t i = 0u; i < MW_CURV_N; i++) {
        out->road.curv_upm[i] = to_i32(mw_plant_curvature(p, p->ego.s + p->ego.v * preview_s[i]) * 1e6);
    }
    out->road.speed_limit_mm_s = 30556;
    out->n_targets = p->n_tgt;
    for (uint32_t i = 0u; i < p->n_tgt && i < MW_MAX_TARGETS; i++) {
        const mw_ptgt_t *t = &p->tgt[i];
        out->targets[i].s_mm = (int64_t)llround(t->s * 1000.0);
        out->targets[i].d_mm = to_i32(t->d * 1000.0);
        out->targets[i].speed_mm_s = to_i32(t->v * 1000.0);
        out->targets[i].length_mm = t->length_mm;
        out->targets[i].width_mm = t->width_mm;
        out->targets[i].kind = t->kind;
        out->targets[i].id = t->id;
    }
}
