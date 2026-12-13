/* SPDX-License-Identifier: MIT
 * MINDWIRE: arbiter wrapper glue. See lib/mw_arbiter.h.
 */
#include <stddef.h>
#include <string.h>
#include "mw_arbiter.h"
#include "mw_plant.h"                 /* MW_EGO_LENGTH_MM */

/* Must match the encoding in core/mw_core.c (tests/test_plant.c checks it). */
#define Q_DONE         0x80000000u
#define Q_START_SHIFT  8u
#define Q_START_MASK   0xFFFFu
#define Q_REASON_MASK  0xFFu

void mw_arb_init(mw_arb_t *a, uint32_t seed)
{
    memset(a, 0, sizeof *a);
    mw_core_init(&a->st, seed);
}

uint32_t mw_arb_q_reason(const mw_core_state_t *st)
{
    return ((st->q_started & Q_DONE) != 0u) ? (st->q_started & Q_REASON_MASK) : 0u;
}

int32_t mw_arb_q_start_ms(const mw_core_state_t *st)
{
    uint32_t s = ((st->q_started & Q_DONE) != 0u) ? ((st->q_started >> Q_START_SHIFT) & Q_START_MASK)
                                                  : st->q_started;
    return (s == 0u || s > 60000u) ? -1 : (int32_t)(s - 1u);
}

static int32_t lane_of(const mw_road_t *r, int32_t d)
{
    const int32_t w = (r->lane_width_mm > 0) ? r->lane_width_mm : 3500;
    const int32_t n = (r->n_lanes > 0) ? r->n_lanes : 1;
    int32_t idx;
    if (d < -w / 2) {
        return MW_LANE_SHOULDER;
    }
    idx = (d + w / 2) / w;
    return (idx > n - 1) ? n - 1 : idx;
}

static int32_t lane_centre(const mw_road_t *r, int32_t lane)
{
    const int32_t w = (r->lane_width_mm > 0) ? r->lane_width_mm : 3500;
    return (lane < 0) ? -(w + r->shoulder_width_mm) / 2 : lane * w;
}

void mw_arb_step(mw_arb_t *a, uint32_t tick, uint32_t rand32, const mw_plant_state_t *ps,
                 const mw_driver_prop_t *dp, uint32_t driver_age_ms, uint32_t driver_alive,
                 const mw_rescue_prop_t *rp, uint32_t rescue_age_ms, uint32_t rescue_alive,
                 uint64_t t_ns, mw_actuate_t *act)
{
    mw_core_in_t *in = &a->in;
    uint32_t ev;
    memset(in, 0, sizeof *in);
    in->tick = tick;
    in->rand32 = rand32;
    in->ego = ps->ego;
    in->road = ps->road;
    in->n_targets = (ps->n_targets > MW_MAX_TARGETS) ? MW_MAX_TARGETS : ps->n_targets;
    memcpy(in->targets, ps->targets, sizeof in->targets);
    if (dp != NULL) {
        in->driver = *dp;
    }
    in->driver_age_ms = (dp != NULL) ? driver_age_ms : MW_AGE_NONE;
    in->driver_alive = driver_alive;
    if (rp != NULL) {
        in->rescue = *rp;
    }
    in->rescue_age_ms = (rp != NULL) ? rescue_age_ms : MW_AGE_NONE;
    in->rescue_alive = rescue_alive;

    mw_core_step(in, &a->st, &a->out);

    ev = a->out.events;
    if ((a->out.aeb_active != 0u) && (a->aeb_prev == 0u)) {
        ev |= MW_EV_AEB;
    }
    a->aeb_prev = a->out.aeb_active;
    if ((ev & MW_EV_Q1_START) != 0u) {
        a->first_warning_tick = tick;
    }
    a->events = ev;

    memset(act, 0, sizeof *act);
    act->hdr.type = MW_MSG_ACTUATE;
    act->hdr.version = MW_WIRE_VERSION;
    act->hdr.seq = ++a->seq;
    act->hdr.t_send_ns = t_ns;
    act->arbiter_tick = tick;
    act->authority = a->out.authority;
    act->road_wheel_urad = a->out.road_wheel_urad;
    act->accel_mm_s2 = a->out.accel_mm_s2;
    act->body = a->out.body;
    act->twin_flags = (dp != NULL) ? dp->flags : 0u;
    act->twin_hand_wheel_mrad = (dp != NULL) ? dp->hand_wheel_mrad : 0;
    act->twin_accel_pedal_pm = (dp != NULL) ? dp->accel_pedal_pm : 0;
}

/* Nearest vehicle behind the ego in `lane`: gap (mm) and closing speed. */
static void rear_vehicle(const mw_core_in_t *in, int32_t lane, int32_t *gap, int32_t *closing)
{
    int64_t best = INT32_MAX;
    *gap = INT32_MAX;
    *closing = 0;
    for (uint32_t i = 0u; i < in->n_targets && i < MW_MAX_TARGETS; i++) {
        const mw_target_t *t = &in->targets[i];
        int64_t g = (in->ego.s_mm - MW_EGO_LENGTH_MM / 2) - (t->s_mm + t->length_mm / 2);
        if (lane_of(&in->road, t->d_mm) == lane && t->s_mm < in->ego.s_mm && g < best) {
            best = g;
            *gap = (g < INT32_MIN) ? INT32_MIN : (int32_t)g;
            *closing = t->speed_mm_s - in->ego.speed_mm_s;
        }
    }
}

void mw_arb_event_values(const mw_arb_t *a, uint32_t ev_bit, int32_t v[8])
{
    const mw_core_in_t *in = &a->in;
    const mw_core_state_t *st = &a->st;
    const int32_t lane = lane_of(&in->road, in->ego.d_mm);
    const int32_t off = in->ego.d_mm - lane_centre(&in->road, lane);
    const int32_t sg = (st->q_side == MW_CUE_LEFT) ? 1 : -1;
    const int32_t move = (in->ego.d_mm - st->q_d0_mm) * sg;
    const uint32_t bit = 1u << (ev_bit & 31u);
    int32_t tl;
    memset(v, 0, 8u * sizeof v[0]);
    if (bit & (MW_EV_Q1_START | MW_EV_Q2_START)) {
        v[0] = (int32_t)st->q_side; v[1] = off; v[2] = in->driver.mind_score_pm; v[3] = in->driver.hand_wheel_mrad;
    } else if (bit & (MW_EV_Q1_PASS | MW_EV_Q2_PASS)) {
        v[0] = mw_arb_q_start_ms(st); v[1] = move; v[2] = (int32_t)st->q_reversals;
    } else if (bit & (MW_EV_Q1_FAIL | MW_EV_Q2_FAIL)) {
        v[0] = (int32_t)mw_arb_q_reason(st); v[1] = mw_arb_q_start_ms(st); v[2] = move; v[3] = (int32_t)st->q_reversals;
    } else if (bit & MW_EV_RMF_START) {
        v[0] = in->ego.speed_mm_s; v[1] = lane; v[2] = off; v[3] = (int32_t)(in->tick - a->first_warning_tick);
    } else if (bit & (MW_EV_LC_ALLOWED | MW_EV_LC_APPROVED | MW_EV_LC_REJECT_REAR | MW_EV_LC_REJECT_LAT |
                      MW_EV_LC_REJECT_EARLY)) {
        /* approved: the chosen lane; allowed or rejected: the next lane toward the shoulder */
        tl = (bit & MW_EV_LC_APPROVED) ? st->lc_target_lane : ((lane <= 0) ? MW_LANE_SHOULDER : lane - 1);
        v[0] = tl;
        rear_vehicle(in, tl, &v[1], &v[2]);
        v[3] = a->out.rear_decel_req_mm_s2; v[4] = a->out.lc_lat_accel_mm_s2;
    } else if (bit & (MW_EV_AI_DEMOTED | MW_EV_AI_RESTORED | MW_EV_AI_STALE | MW_EV_AI_GONE)) {
        v[0] = st->ai_trust_pm; v[1] = 0; v[2] = (int32_t)((in->rescue_age_ms > 1000000u) ? 1000000u : in->rescue_age_ms);
    } else if (bit & MW_EV_DRIVER_STALE) {
        v[0] = (int32_t)((in->driver_age_ms > 1000000u) ? 1000000u : in->driver_age_ms);
        v[1] = (int32_t)((in->driver.sample_age_ms > 1000000u) ? 1000000u : in->driver.sample_age_ms);
        v[2] = (int32_t)in->driver_alive; v[3] = (int32_t)in->driver.flags;
    } else if (bit & MW_EV_HANDBACK) {
        v[0] = (int32_t)st->purposeful_ms; v[1] = in->driver.hand_wheel_mrad; v[2] = off;
    } else if (bit & MW_EV_STOPPED) {
        v[0] = lane; v[1] = (int32_t)(in->tick - st->rmf_t0); v[2] = (lane == MW_LANE_SHOULDER) ? 1 : 0;
    } else if (bit & MW_EV_AEB) {
        v[0] = in->ego.speed_mm_s; v[1] = a->out.accel_mm_s2;
    }
}
