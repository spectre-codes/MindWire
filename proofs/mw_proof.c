/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2: CBMC proof library (see mw_proof.h). Not part of the product.
 * Every assertion text starts with its property id; docs/PROOFS.md maps the ids to P1-P8.
 */
#include "mw_proof.h"

#ifndef MWP_CBMC
#include <stdio.h>
unsigned long mwp_fail_count;
void mwp_fail(const char *msg)
{
    if (mwp_fail_count < 20u) {
        fprintf(stderr, "  FAIL %s\n", msg);
    }
    mwp_fail_count++;
}
#endif

/* ==== Spec helpers ==== */

int32_t mwp_clamp_i32(int32_t x, int32_t lo, int32_t hi)
{
    return (x < lo) ? lo : ((x > hi) ? hi : x);
}

int64_t mwp_clamp_i64(int64_t x, int64_t lo, int64_t hi)
{
    return (x < lo) ? lo : ((x > hi) ? hi : x);
}

uint32_t mwp_elapsed(uint32_t now, uint32_t t0)
{
    const uint32_t d = now - t0;
    return (d >= 0x80000000u) ? 0u : d;
}

int mwp_is_rmf(uint32_t phase)
{
    return (phase >= MW_PH_RMF_HOLD) && (phase <= MW_PH_RMF_STOPPED);
}

/* The documented phase graph (ARCHITECTURE.md 4, mw_wire.h): questions only from NORMAL, the
 * intervention only from ASK2, NORMAL again only by a pass or a handback. */
int mwp_phase_edge_ok(uint32_t from, uint32_t to)
{
    int ok;
    if (from == to) {
        ok = (from <= MW_PH_RMF_STOPPED);
    } else if (from == MW_PH_NORMAL) {
        ok = (to == MW_PH_ASK1);
    } else if (from == MW_PH_ASK1) {
        ok = (to == MW_PH_NORMAL) || (to == MW_PH_ASK2);
    } else if (from == MW_PH_ASK2) {
        /* RMF starts in RMF_HOLD; when the car is already on the shoulder (or the AI asks to stop at
         * once) the same tick moves on to RMF_STOPPING. Found by proofs/selftest.c, see PROOFS.md. */
        ok = (to == MW_PH_NORMAL) || (to == MW_PH_RMF_HOLD) || (to == MW_PH_RMF_STOPPING);
    } else if (from == MW_PH_RMF_HOLD) {
        /* RMF_HOLD -> RMF_STOPPED passes through RMF_STOPPING in the same tick (no shoulder when lane
         * changes become legal, car already below MW_RMF_STOP_SPEED_MM_S). Found by CBMC (P3b
         * counterexample, see PROOFS.md); P3k pins the exact conditions. */
        ok = (to == MW_PH_NORMAL) || (to == MW_PH_RMF_LANE_CHANGE) || (to == MW_PH_RMF_STOPPING) ||
             (to == MW_PH_RMF_STOPPED);
    } else if (from == MW_PH_RMF_LANE_CHANGE) {
        ok = (to == MW_PH_NORMAL) || (to == MW_PH_RMF_HOLD) || (to == MW_PH_RMF_STOPPING);
    } else if (from == MW_PH_RMF_STOPPING) {
        ok = (to == MW_PH_NORMAL) || (to == MW_PH_RMF_STOPPED);
    } else if (from == MW_PH_RMF_STOPPED) {
        ok = (to == MW_PH_NORMAL);
    } else {
        ok = 0;
    }
    return ok;
}

int mwp_driver_ok(const mw_core_in_t *in)
{
    const uint32_t a = in->driver_age_ms;
    const uint32_t b = in->driver.sample_age_ms;
    const uint32_t age = ((0xFFFFFFFFu - a) < b) ? 0xFFFFFFFFu : (a + b);
    return (mw_validate_driver_prop(&in->driver) == MW_OK) && (in->driver_alive != 0u) &&
           ((in->driver.flags & MW_DRV_F_INPUT_VALID) != 0u) && (age <= MW_DRIVER_STALE_MS);
}

int mwp_rescue_ok(const mw_core_in_t *in)
{
    const int32_t n = mwp_clamp_i32(in->road.n_lanes, 1, MWP_CORE_N_LANES_MAX);
    return (mw_validate_rescue_prop(&in->rescue, n) == MW_OK) && (in->rescue_alive != 0u) &&
           (in->rescue_age_ms <= MW_RESCUE_STALE_MS);
}

int32_t mwp_rate_limit(int32_t target, int32_t last)
{
    const int32_t l = mwp_clamp_i32(last, -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD);
    const int32_t r = mwp_clamp_i32(target, l - MW_ROAD_WHEEL_STEP_MAX_URAD, l + MW_ROAD_WHEEL_STEP_MAX_URAD);
    return mwp_clamp_i32(r, -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD);
}

/* A predicted collision (mw_units.h MW_AEB_TTC_MS, ARCHITECTURE.md 4): one of the first
 * min(n_targets, MW_MAX_TARGETS) targets is ahead, overlaps the ego laterally, is closing, and the
 * bumper gap is gone or closes in under 1.6 s. Plant fields are sanitised exactly as documented in
 * mw_core.c (s +/- 2^50, d +/- MW_LATERAL_MAX_MM, speed 0..MW_SPEED_MAX_MM_S, length/width caps). */
int mwp_aeb_threat(const mw_core_in_t *in)
{
    const uint32_t n = (in->n_targets > MW_MAX_TARGETS) ? MW_MAX_TARGETS : in->n_targets;
    const int64_t es = mwp_clamp_i64(in->ego.s_mm, -MWP_CORE_S_ABS_MAX_MM, MWP_CORE_S_ABS_MAX_MM);
    const int32_t ed = mwp_clamp_i32(in->ego.d_mm, -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM);
    const int32_t ev = mwp_clamp_i32(in->ego.speed_mm_s, 0, MW_SPEED_MAX_MM_S);
    int found = 0;
    uint32_t i;
    for (i = 0u; i < MW_MAX_TARGETS; i++) {
        const mw_target_t *t = &in->targets[i];
        const int64_t ds = mwp_clamp_i64(t->s_mm, -MWP_CORE_S_ABS_MAX_MM, MWP_CORE_S_ABS_MAX_MM) - es;
        const int32_t dd = mwp_clamp_i32(t->d_mm, -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM) - ed;
        const int64_t closing = (int64_t)ev - (int64_t)mwp_clamp_i32(t->speed_mm_s, 0, MW_SPEED_MAX_MM_S);
        const int64_t half_len = (int64_t)((mwp_clamp_i32(t->length_mm, 0, MWP_CORE_TGT_LEN_MAX_MM) +
                                            MWP_CORE_EGO_LENGTH_MM) / 2);
        const int32_t half_w = (mwp_clamp_i32(t->width_mm, 0, MWP_CORE_TGT_W_MAX_MM) + MWP_CORE_EGO_WIDTH_MM) / 2;
        const int64_t gap = ds - half_len;
        if ((i < n) && (ds >= 0) && (((dd < 0) ? -dd : dd) < half_w) && (closing > 0) &&
            ((gap <= 0) || ((gap * 1000) < (closing * (int64_t)MW_AEB_TTC_MS)))) {
            found = 1;
        }
    }
    return found;
}

/* ==== S: state sanity ====
 * Every conjunct is inductive (the step harness asserts S on the post-state) and holds after
 * mw_core_init. Fields not named here (timers, counters, the prediction ring, q_hw0/q_d0, lfsr,
 * purposeful_ms, ...) may hold ANY value in the one-step harness. */
#define MWP_S_PARTS(X) \
    X(st->phase <= MW_PH_RMF_STOPPED, \
      "S1 phase is one of the 7 defined phases") \
    X((st->phase <= MW_PH_ASK2) ? (st->authority == MW_AUTH_DRIVER) \
                                : ((st->authority == MW_AUTH_RESCUE) || (st->authority == MW_AUTH_FALLBACK)), \
      "S2 authority is DRIVER exactly in NORMAL/ASK1/ASK2, else RESCUE or FALLBACK") \
    X(st->q_side <= MW_CUE_RIGHT, \
      "S3 q_side is NONE, LEFT or RIGHT") \
    X((st->last_road_wheel_urad >= -MW_ROAD_WHEEL_MAX_URAD) && (st->last_road_wheel_urad <= MW_ROAD_WHEEL_MAX_URAD), \
      "S4 last road-wheel command within +/-MW_ROAD_WHEEL_MAX_URAD") \
    X((st->lc_active == 1u) ? (st->phase == MW_PH_RMF_LANE_CHANGE) \
                            : ((st->lc_active == 0u) && (st->phase != MW_PH_RMF_LANE_CHANGE)), \
      "S5 lc_active is 0/1 and is 1 exactly in RMF_LANE_CHANGE") \
    X((st->lc_target_lane == MWP_CORE_LANE_UNSET) || \
      ((st->lc_target_lane >= MW_LANE_SHOULDER) && (st->lc_target_lane <= (MWP_CORE_N_LANES_MAX - 1))), \
      "S6 lc_target_lane is UNSET, the shoulder or a lane index 0..5") \
    X((st->phase != MW_PH_RMF_LANE_CHANGE) || \
      ((st->lc_target_lane >= MW_LANE_SHOULDER) && (st->lc_target_lane <= (MWP_CORE_N_LANES_MAX - 2))), \
      "S7 during a lane change the target is the shoulder or lane 0..4 (one lane right of the ego)") \
    X((st->ai_trust_pm >= 0) && (st->ai_trust_pm <= MW_PM_MAX), \
      "S8 ai_trust_pm within 0..1000") \
    X((st->phase != MW_PH_ASK2) || \
      ((st->q_started & (MWP_CORE_QS_DONE | MWP_CORE_QS_Q2)) != (MWP_CORE_QS_DONE | MWP_CORE_QS_Q2)) || \
      ((st->q_started & MWP_CORE_QS_REASON_MASK) != 0u), \
      "S9 in the ASK2 check-in, Q2's recorded result is a failure")

int mwp_state_sane(const mw_core_state_t *st)
{
    int ok = 1;
#define MWP_AND(c, m) ok = ok && (c);
    MWP_S_PARTS(MWP_AND)
#undef MWP_AND
    return ok;
}

static void mwp_state_sane_assert(const mw_core_state_t *st)
{
#define MWP_CHK(c, m) MWP_ASSERT(c, "S-ind: " m);
    MWP_S_PARTS(MWP_CHK)
#undef MWP_CHK
}

/* ==== Per-tick properties ==== */

void mwp_check_step(const mw_core_state_t *pre, const mw_core_in_t *in,
                    const mw_core_state_t *post, const mw_core_out_t *out)
{
    const uint32_t ev = out->events;
    const int drv = mwp_driver_ok(in);
    const int32_t hw = drv ? in->driver.hand_wheel_mrad : 0;
    const int32_t rate = drv ? in->driver.hand_wheel_rate_mrad_s : 0;
    const int jerkfree = (rate >= -MWP_CORE_JERK_MRAD_S) && (rate <= MWP_CORE_JERK_MRAD_S);
    const int32_t dir = (pre->q_last_sign > 0) ? 1 : ((pre->q_last_sign < 0) ? -1 : 0);
    const int32_t dev = (hw - mwp_clamp_i32(pre->q_hw0_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD)) * dir;
    const uint32_t ms = pre->purposeful_ms;
    const int pre_rmf = mwp_is_rmf(pre->phase);
    const int post_rmf = mwp_is_rmf(out->phase);
    const int64_t drw = (int64_t)out->road_wheel_urad - (int64_t)pre->last_road_wheel_urad;
    const uint32_t el_pre = mwp_elapsed(in->tick, pre->rmf_t0);
    const uint32_t el_post = mwp_elapsed(in->tick, post->rmf_t0);
    const uint32_t qs_checkin = MWP_CORE_QS_DONE | MWP_CORE_QS_Q2;
    const int32_t a = out->accel_mm_s2;

    /* ---- P1: road-wheel range and rate ---- */
    MWP_ASSERT((out->road_wheel_urad >= -MW_ROAD_WHEEL_MAX_URAD) && (out->road_wheel_urad <= MW_ROAD_WHEEL_MAX_URAD),
               "P1a |road_wheel_urad| <= MW_ROAD_WHEEL_MAX_URAD");
    MWP_ASSERT((drw >= -(int64_t)MW_ROAD_WHEEL_STEP_MAX_URAD) && (drw <= (int64_t)MW_ROAD_WHEEL_STEP_MAX_URAD),
               "P1b road_wheel_urad changes by at most MW_ROAD_WHEEL_STEP_MAX_URAD per tick");
    MWP_ASSERT(post->last_road_wheel_urad == out->road_wheel_urad,
               "P1c the stored last command is the command output (P1b chains across ticks)");

    /* ---- P2: one authority, commands from that source only ---- */
    MWP_ASSERT((out->authority == MW_AUTH_DRIVER) || (out->authority == MW_AUTH_RESCUE) ||
               (out->authority == MW_AUTH_FALLBACK), "P2a authority is exactly one of DRIVER, RESCUE, FALLBACK");
    MWP_ASSERT(out->authority == post->authority, "P2b output authority equals the stored authority");
    MWP_ASSERT((out->authority == MW_AUTH_DRIVER) == (out->phase <= MW_PH_ASK2),
               "P2c DRIVER authority exactly in NORMAL/ASK1/ASK2");
    MWP_ASSERT((out->authority != MW_AUTH_RESCUE) || mwp_rescue_ok(in),
               "P2d RESCUE only with a valid, fresh (<= 50 ms) proposal from a live rescue_aid");
    MWP_ASSERT((out->authority != MW_AUTH_RESCUE) ||
               (out->road_wheel_urad == mwp_rate_limit(in->rescue.road_wheel_urad, pre->last_road_wheel_urad)),
               "P2e under RESCUE the command is the rescue proposal's road-wheel angle, rate-limited (P1)");
    MWP_ASSERT((out->authority != MW_AUTH_RESCUE) || (out->ai_trust_pm >= MW_AI_TRUST_MIN_PM),
               "P2f RESCUE only with earned trust >= MW_AI_TRUST_MIN_PM");
#ifndef MWP_NO_P2G
    MWP_ASSERT((out->authority != MW_AUTH_RESCUE) ||
               ((mw_lat_accel_mm_s2(mwp_clamp_i32(in->ego.speed_mm_s, 0, MW_SPEED_MAX_MM_S), in->rescue.road_wheel_urad,
                                    mwp_clamp_i32(in->road.curv_upm[0], -MWP_CORE_CURV_MAX_UPM, MWP_CORE_CURV_MAX_UPM)) >= -MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2) &&
                (mw_lat_accel_mm_s2(mwp_clamp_i32(in->ego.speed_mm_s, 0, MW_SPEED_MAX_MM_S), in->rescue.road_wheel_urad,
                                    mwp_clamp_i32(in->road.curv_upm[0], -MWP_CORE_CURV_MAX_UPM, MWP_CORE_CURV_MAX_UPM)) <= MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2)),
               "P2g RESCUE only while the proposal adds <= 1 m/s^2 lateral acceleration");
#endif

    /* ---- P3: authority leaves DRIVER only ASK1 -> ASK2 -> RMF_HOLD (one-step part) ---- */
    MWP_ASSERT((pre->authority != MW_AUTH_DRIVER) || (out->authority == MW_AUTH_DRIVER) ||
               (((ev & MW_EV_RMF_START) != 0u) && (pre->phase == MW_PH_ASK2) &&
                ((pre->q_started & qs_checkin) == qs_checkin) &&
                ((pre->q_started & MWP_CORE_QS_REASON_MASK) != 0u) &&
                (el_pre >= MWP_SPEC_WARN_TO_RMF_MS) &&
                ((out->phase == MW_PH_RMF_HOLD) || (out->phase == MW_PH_RMF_STOPPING))),
               "P3a DRIVER -> other only from the ASK2 check-in after Q2 failed, >= 5 s after the first warning");
    MWP_ASSERT(mwp_phase_edge_ok(pre->phase, out->phase), "P3b every phase change is an edge of the documented graph");
    MWP_ASSERT(!((pre->phase == MW_PH_RMF_HOLD) && (out->phase == MW_PH_RMF_STOPPED)) ||
               (((ev & MW_EV_LC_ALLOWED) != 0u) && ((ev & MW_EV_STOPPED) != 0u) &&
                (mwp_clamp_i32(in->ego.speed_mm_s, 0, MW_SPEED_MAX_MM_S) < MW_RMF_STOP_SPEED_MM_S) &&
                (el_post >= MW_R79_RMF_LC_DELAY_MS)),
               "P3k RMF_HOLD -> RMF_STOPPED in one tick only at the 5 s mark (LC_ALLOWED), already stopped");
    MWP_ASSERT(((ev & MW_EV_RMF_START) != 0u) == ((pre->phase <= MW_PH_ASK2) && post_rmf),
               "P3c RMF_START is raised exactly when the intervention starts");
    MWP_ASSERT(((ev & MW_EV_RMF_START) == 0u) || (post->rmf_t0 == in->tick),
               "P3d the intervention clock (rmf_t0) starts at the RMF_START tick");
    MWP_ASSERT(!(pre_rmf && post_rmf) || (post->rmf_t0 == pre->rmf_t0),
               "P3e the intervention clock never restarts inside an intervention");
    MWP_ASSERT(((ev & MW_EV_Q1_START) == 0u) ||
               ((pre->phase == MW_PH_NORMAL) && (out->phase == MW_PH_ASK1) && (post->rmf_t0 == in->tick)),
               "P3f Q1 starts only from NORMAL, and starts the first-warning clock");
    MWP_ASSERT(!(((pre->phase == MW_PH_ASK1) || (pre->phase == MW_PH_ASK2)) &&
                 ((out->phase == MW_PH_ASK1) || (out->phase == MW_PH_ASK2))) || (post->rmf_t0 == pre->rmf_t0),
               "P3g the first-warning clock never restarts while asking");
    MWP_ASSERT(((ev & MW_EV_Q2_START) == 0u) ||
               ((pre->phase == MW_PH_ASK2) &&
                ((pre->q_started & (MWP_CORE_QS_DONE | MWP_CORE_QS_Q2)) == MWP_CORE_QS_DONE)),
               "P3h Q2 starts only in ASK2 after Q1 ended (the pause)");
    MWP_ASSERT(((ev & (MW_EV_Q1_PASS | MW_EV_Q1_FAIL)) == 0u) || (pre->phase == MW_PH_ASK1),
               "P3i Q1 results only in ASK1");
    MWP_ASSERT(((ev & (MW_EV_Q2_PASS | MW_EV_Q2_FAIL)) == 0u) ||
               ((pre->phase == MW_PH_ASK2) && ((pre->q_started & MWP_CORE_QS_DONE) == 0u)),
               "P3j Q2 results only while Q2 runs");

    /* ---- P4: handback (soundness + the lemmas of the liveness argument; P4f added with the F2 fix) ---- */
    MWP_ASSERT(!(pre_rmf && (out->authority == MW_AUTH_DRIVER)) ||
               (((ev & MW_EV_HANDBACK) != 0u) && drv && jerkfree && (dir != 0) && (ms >= (MW_HANDBACK_HOLD_MS - 1u)) &&
                (dev >= MWP_CORE_PURP_DEFLECT_MRAD) && ((rate * dir) >= -MWP_CORE_RATE_DEADBAND_MRAD_S) &&
                (out->phase == MW_PH_NORMAL)),
               "P4a RMF -> DRIVER only by HANDBACK: valid jerk-free input, gesture timer >= 300 ms, deflection >= 60 mrad");
    MWP_ASSERT(!(pre_rmf && drv && jerkfree && (dir != 0) && (ms >= (MW_HANDBACK_HOLD_MS - 1u)) &&
                 ((rate * dir) >= -MWP_CORE_RATE_DEADBAND_MRAD_S) && (dev >= MWP_CORE_PURP_DEFLECT_MRAD)) ||
               ((out->authority == MW_AUTH_DRIVER) && ((ev & MW_EV_HANDBACK) != 0u) && (out->phase == MW_PH_NORMAL)),
               "P4b lemma fire: a held gesture (timer >= 299 before the tick, deflection >= 60) hands back this tick");
    MWP_ASSERT(!(pre_rmf && drv && jerkfree && (dir != 0) && (ms >= 1u) && (ms < 0x7FFFFFFFu) &&
                 ((rate * dir) >= -MWP_CORE_RATE_DEADBAND_MRAD_S) &&
                 !(((rate * dir) <= -MWP_CORE_PURP_RATE_MIN_MRAD_S) && (dev <= 0))) ||
               (out->authority == MW_AUTH_DRIVER) ||
               (post_rmf && (post->purposeful_ms == (ms + 1u)) && (post->q_last_sign == pre->q_last_sign) &&
                (post->q_hw0_mrad == pre->q_hw0_mrad)),
               "P4c lemma continue: a gesture that does not reverse (and is not restarted, P4f) keeps its anchor and "
               "its timer counts +1 ms");
    MWP_ASSERT(!(pre_rmf && drv && (((rate >= MWP_CORE_PURP_RATE_MIN_MRAD_S) && (rate <= MWP_CORE_JERK_MRAD_S)) ||
                                    ((rate <= -MWP_CORE_PURP_RATE_MIN_MRAD_S) && (rate >= -MWP_CORE_JERK_MRAD_S))) &&
                 ((ms == 0u) || (dir == 0))) ||
               (post_rmf && (post->purposeful_ms == 1u) && (post->q_last_sign == ((rate > 0) ? 1 : -1)) &&
                (post->q_hw0_mrad == hw)),
               "P4d lemma start: from rest, wheel motion >= 60 mrad/s starts a gesture (timer 1, anchor = this position)");
    MWP_ASSERT(!(pre_rmf && drv && jerkfree && (dir != 0) && (ms >= 1u) && ((rate * dir) < -MWP_CORE_RATE_DEADBAND_MRAD_S)) ||
               (post_rmf && (post->purposeful_ms == 0u)),
               "P4e lemma reset: a reversal faster than 120 mrad/s resets the gesture (the next tick starts a new one)");
    MWP_ASSERT(!(pre_rmf && drv && jerkfree && (dir != 0) && (ms >= 1u) &&
                 ((rate * dir) >= -MWP_CORE_RATE_DEADBAND_MRAD_S) && ((rate * dir) <= -MWP_CORE_PURP_RATE_MIN_MRAD_S) &&
                 (dev <= 0)) ||
               (post_rmf && (out->authority != MW_AUTH_DRIVER) && (post->purposeful_ms == 1u) &&
                (post->q_last_sign == -dir) && (post->q_hw0_mrad == hw)),
               "P4f lemma restart (F2 fix): motion of 60..120 mrad/s against a gesture with no progress (deflection <= 0) "
               "starts a new gesture that way (timer 1, anchor = this position, no handback)");

    /* ---- P5: longitudinal limits ---- */
    MWP_ASSERT((out->aeb_active != 0u) || (a >= -MW_R79_RMF_DECEL_MAX_MM_S2),
               "P5a without AEB, braking <= MW_R79_RMF_DECEL_MAX_MM_S2 (4 m/s^2)");
    MWP_ASSERT(a >= -MW_AEB_DECEL_MAX_MM_S2, "P5b braking never exceeds MW_AEB_DECEL_MAX_MM_S2 (9 m/s^2)");
    MWP_ASSERT(a <= MWP_CORE_PEDAL_ACCEL_MAX_MM_S2, "P5c acceleration <= 3 m/s^2 (code-level output range)");
    MWP_ASSERT((out->aeb_active == 0u) || (out->aeb_active == 1u), "P5d aeb_active is 0 or 1");
    MWP_ASSERT((out->aeb_active != 0u) == (mwp_aeb_threat(in) != 0),
               "P5e AEB is active exactly when a collision is predicted (overlap ahead, closing, TTC < 1.6 s)");
    MWP_ASSERT((out->aeb_active == 0u) || (a <= -MW_R79_RMF_DECEL_MAX_MM_S2),
               "P5f AEB brakes at least 4 m/s^2 (code-level)");
    MWP_ASSERT(!post_rmf || (a <= 0), "P5g during an intervention the core never accelerates");
    MWP_ASSERT(!((out->phase == MW_PH_RMF_STOPPING) || (out->phase == MW_PH_RMF_STOPPED)) ||
               (a <= -MWP_CORE_STOPPING_MIN_DECEL),
               "P5h RMF_STOPPING/STOPPED brake at least 1 m/s^2 (code-level)");

    /* ---- P6, P7: lane changes ---- */
    MWP_ASSERT((out->phase != MW_PH_RMF_LANE_CHANGE) || (el_post >= MW_R79_RMF_LC_DELAY_MS),
               "P6a no lane change during the first MW_R79_RMF_LC_DELAY_MS (5 s) of the intervention clock");
    MWP_ASSERT((out->phase != MW_PH_RMF_LANE_CHANGE) ||
               ((out->lc_lat_accel_mm_s2 >= -MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2) &&
                (out->lc_lat_accel_mm_s2 <= MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2)),
               "P6b during a lane change |lc_lat_accel_mm_s2| <= 1 m/s^2");
    MWP_ASSERT((out->lc_countdown_ms <= MW_R79_RMF_LC_DELAY_MS) &&
               ((out->lc_countdown_ms == 0u) || (out->phase == MW_PH_RMF_HOLD)),
               "P6c lane-change countdown within 0..5000 ms, non-zero only in RMF_HOLD");
    MWP_ASSERT((out->phase != MW_PH_RMF_LANE_CHANGE) || (out->rear_decel_req_mm_s2 <= MW_R79_RMF_REAR_DECEL_MAX_MM_S2),
               "P7 no lane change while the vehicle behind would need > 3.7 m/s^2");

    /* ---- Output ranges and body/HMI rules ---- */
    MWP_ASSERT((out->phase <= MW_PH_RMF_STOPPED) && (out->phase == post->phase), "O1 phase defined, equals the stored phase");
    MWP_ASSERT((out->cue <= MW_CUE_RIGHT) &&
               ((out->cue == MW_CUE_NONE) || (out->phase == MW_PH_ASK1) || (out->phase == MW_PH_ASK2)),
               "O2 cue is NONE/LEFT/RIGHT and shown only in ASK1/ASK2");
    MWP_ASSERT((out->cue != MW_CUE_NONE) ? (out->q_elapsed_ms < MW_Q_COMPLETE_WINDOW_MS) : (out->q_elapsed_ms == 0u),
               "O3 question clock < 3000 ms while a cue is shown, 0 otherwise");
    MWP_ASSERT((out->ai_trust_pm >= 0) && (out->ai_trust_pm <= MW_PM_MAX) && (out->ai_trust_pm == post->ai_trust_pm),
               "O4 ai_trust_pm within 0..1000");
    MWP_ASSERT(((out->hmi & ~0xFu) == 0u) && ((out->body & ~0x3Fu) == 0u) && ((ev >> 19) == 0u),
               "O5 hmi, body, events use only defined bits (AEB/PROP_REJECTED events are the wrapper's)");
    MWP_ASSERT(!post_rmf || (((out->body & MW_BODY_HAZARDS) != 0u) && ((out->hmi & MW_HMI_TAKEOVER_BANNER) != 0u)),
               "O6 hazard lights and takeover banner during every intervention tick");
    MWP_ASSERT(((out->body & (MW_BODY_UNLOCK | MW_BODY_ECALL | MW_BODY_PARK | MW_BODY_HORN)) == 0u) ||
               (out->phase == MW_PH_RMF_STOPPED),
               "O7 unlock, eCall, park and horn only in RMF_STOPPED");
    MWP_ASSERT((out->phase != MW_PH_RMF_STOPPED) ||
               ((out->body & (MW_BODY_UNLOCK | MW_BODY_ECALL | MW_BODY_PARK | MW_BODY_HAZARDS)) ==
                (MW_BODY_UNLOCK | MW_BODY_ECALL | MW_BODY_PARK | MW_BODY_HAZARDS)),
               "O8 RMF_STOPPED: hazards, eCall, unlock and park are all on");
    MWP_ASSERT(((out->body & MW_BODY_HAZARDS) == 0u) || post_rmf, "O9 hazard lights only during an intervention");
    MWP_ASSERT(((out->body & MW_BODY_BRAKE_LIGHTS) != 0u) == (a < MWP_CORE_BRAKE_LIGHT_MM_S2), "O10 brake lights exactly when braking > 1 m/s^2");

    /* ---- S is inductive ---- */
    mwp_state_sane_assert(post);
}

/* ==== History ==== */

void mwp_ghost_init(mwp_ghost_t *g, uint32_t t)
{
    g->t = t;
    g->warned = 0u;
    g->q1_fail = 0u;
    g->q2_start = 0u;
    g->q2_fail = 0u;
    g->rmf = 0u;
    g->since_warn = 0u;
    g->since_rmf = 0u;
    g->drv_run = 0u;
}

/* Ghost counters saturate at 2^62 ms (about 146 million years), so +1 never wraps and J stays
 * inductive; a saturated counter is far above every bound the properties compare it with. */
#define MWP_GHOST_SAT     ((uint64_t)1 << 62)
static uint64_t mwp_inc(uint64_t x)
{
    return (x >= MWP_GHOST_SAT) ? MWP_GHOST_SAT : (x + 1u);
}

void mwp_ghost_step(const mwp_ghost_t *g, const mw_core_in_t *in, const mw_core_out_t *out, mwp_ghost_t *g2)
{
    const uint32_t ev = out->events;
    const int ok = mwp_driver_ok(in) && (in->driver.hand_wheel_rate_mrad_s >= -MWP_CORE_JERK_MRAD_S) &&
                   (in->driver.hand_wheel_rate_mrad_s <= MWP_CORE_JERK_MRAD_S);
    *g2 = *g;
    g2->t = in->tick;
    g2->drv_run = ok ? mwp_inc(g->drv_run) : 0u;
    if ((ev & MW_EV_Q1_START) != 0u) {
        g2->warned = 1u;
        g2->q1_fail = 0u;
        g2->q2_start = 0u;
        g2->q2_fail = 0u;
        g2->since_warn = 0u;
    } else {
        g2->since_warn = mwp_inc(g->since_warn);
    }
    if ((ev & MW_EV_Q1_FAIL) != 0u) {
        g2->q1_fail = 1u;
    }
    if ((ev & MW_EV_Q2_START) != 0u) {
        g2->q2_start = 1u;
    }
    if ((ev & MW_EV_Q2_FAIL) != 0u) {
        g2->q2_fail = 1u;
    }
    if ((ev & MW_EV_RMF_START) != 0u) {
        g2->rmf = 1u;
        g2->since_rmf = 0u;
    } else {
        g2->since_rmf = mwp_inc(g->since_rmf);
    }
}

/* J: the history invariant. ASK phases keep the first-warning tick in rmf_t0 and the ghost flags of
 * this question sequence; RMF phases keep the RMF_START tick; the gesture timer never exceeds the run
 * of valid jerk-free driver ticks. */
#define MWP_LO32(x)       ((uint32_t)((x) & 0xFFFFFFFFu))
#define MWP_ASKING(st)    (((st)->phase == MW_PH_ASK1) || ((st)->phase == MW_PH_ASK2))
#define MWP_QS(st)        ((st)->q_started & (MWP_CORE_QS_DONE | MWP_CORE_QS_Q2))
#define MWP_PAUSE(st)     (((st)->phase == MW_PH_ASK2) && (MWP_QS(st) == MWP_CORE_QS_DONE))
#define MWP_Q2RUN(st)     (((st)->phase == MW_PH_ASK2) && (((st)->q_started & MWP_CORE_QS_DONE) == 0u))
#define MWP_CHECKIN(st)   (((st)->phase == MW_PH_ASK2) && (MWP_QS(st) == (MWP_CORE_QS_DONE | MWP_CORE_QS_Q2)))
#define MWP_J_PARTS(X) \
    X(mwp_state_sane(st), "J0 S holds") \
    X((g->since_warn <= MWP_GHOST_SAT) && (g->since_rmf <= MWP_GHOST_SAT) && (g->drv_run <= MWP_GHOST_SAT), \
      "J1 ghost counters within their saturation bound") \
    X(!MWP_ASKING(st) || ((g->warned != 0u) && ((g->since_warn >= MWP_GHOST_SAT) || \
                                                (st->rmf_t0 == (uint32_t)(g->t - MWP_LO32(g->since_warn))))), \
      "J2 while asking, rmf_t0 is the tick of the first warning") \
    X((st->phase != MW_PH_ASK1) || ((g->q2_start == 0u) && (g->q2_fail == 0u)), \
      "J3 in ASK1 no Q2 has started in this sequence") \
    X((st->phase != MW_PH_ASK2) || (g->q1_fail != 0u), "J4 in ASK2, Q1 of this sequence failed") \
    X(!MWP_PAUSE(st) || ((g->q2_start == 0u) && (g->q2_fail == 0u)), "J5 in the pause, Q2 has not started") \
    X(!MWP_Q2RUN(st) || ((g->q2_start != 0u) && (g->q2_fail == 0u)), "J6 while Q2 runs, Q2 has started and not failed") \
    X(!MWP_CHECKIN(st) || ((g->q2_start != 0u) && (g->q2_fail != 0u)), "J7 in the check-in, Q2 failed") \
    X(!mwp_is_rmf(st->phase) || ((g->rmf != 0u) && ((g->since_rmf >= MWP_GHOST_SAT) || \
                                                    (st->rmf_t0 == (uint32_t)(g->t - MWP_LO32(g->since_rmf))))), \
      "J8 during an intervention, rmf_t0 is the tick of RMF_START") \
    X(!(mwp_is_rmf(st->phase) || MWP_CHECKIN(st)) || ((uint64_t)st->purposeful_ms <= g->drv_run), \
      "J9 in the check-in and the intervention, the gesture timer <= the run of valid jerk-free driver ticks")

int mwp_inv(const mw_core_state_t *st, const mwp_ghost_t *g)
{
    int ok = 1;
#define MWP_AND(c, m) ok = ok && (c);
    MWP_J_PARTS(MWP_AND)
#undef MWP_AND
    return ok;
}

static void mwp_inv_assert(const mw_core_state_t *st, const mwp_ghost_t *g)
{
#define MWP_CHK(c, m) MWP_ASSERT(c, "J-ind: " m);
    MWP_J_PARTS(MWP_CHK)
#undef MWP_CHK
}

void mwp_check_history(const mw_core_state_t *pre, const mwp_ghost_t *g, const mw_core_in_t *in,
                       const mw_core_state_t *post, const mw_core_out_t *out, const mwp_ghost_t *g2)
{
    const uint32_t ev = out->events;
    (void)in;
    MWP_ASSERT(((ev & MW_EV_Q1_START) == 0u) || (pre->phase == MW_PH_NORMAL), "H1a Q1 starts only from NORMAL");
    MWP_ASSERT(((ev & (MW_EV_Q1_PASS | MW_EV_Q1_FAIL)) == 0u) || ((pre->phase == MW_PH_ASK1) && (g->warned != 0u)),
               "H1b a Q1 result only after a Q1 start");
    MWP_ASSERT(((ev & MW_EV_Q2_START) == 0u) || ((g->q1_fail != 0u) && (g->q2_start == 0u)),
               "H1c Q2 starts only after Q1 of the same sequence failed, once");
    MWP_ASSERT(((ev & (MW_EV_Q2_PASS | MW_EV_Q2_FAIL)) == 0u) || ((g->q2_start != 0u) && (g->q2_fail == 0u)),
               "H1d a Q2 result only after a Q2 start, once");
    MWP_ASSERT(((ev & MW_EV_RMF_START) == 0u) ||
               ((g->q1_fail != 0u) && (g->q2_fail != 0u) && (g2->since_warn >= MWP_SPEC_WARN_TO_RMF_MS)),
               "H2 RMF starts only after Q1 failed, Q2 failed, and >= 5 s (true ms) after the first warning");
    MWP_ASSERT((pre->authority != MW_AUTH_DRIVER) || (out->authority == MW_AUTH_DRIVER) || ((ev & MW_EV_RMF_START) != 0u),
               "H2b authority leaves DRIVER only with RMF_START");
    MWP_ASSERT((out->phase != MW_PH_RMF_LANE_CHANGE) || ((g2->rmf != 0u) && (g2->since_rmf >= MW_R79_RMF_LC_DELAY_MS)),
               "H3 a lane change only >= 5 s (true ms) after RMF_START");
    MWP_ASSERT(((ev & MW_EV_HANDBACK) == 0u) || (g2->drv_run >= MW_HANDBACK_HOLD_MS),
               "H4 a handback only after >= 300 consecutive ms of valid, jerk-free driver input");
    MWP_ASSERT((pre->authority == MW_AUTH_DRIVER) || (out->authority != MW_AUTH_DRIVER) || ((ev & MW_EV_HANDBACK) != 0u),
               "H4b authority returns to DRIVER only with HANDBACK");
    mwp_inv_assert(post, g2);
}
