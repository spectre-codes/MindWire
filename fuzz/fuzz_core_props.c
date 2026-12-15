/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: PROPERTY fuzzer for the unmodified core (core/mw_core.c).
 * Bytes -> a sequence of up to FZ_MAX_STEPS (2,000) mw_core_in_t values, stepped from mw_core_init().
 * On EVERY step it evaluates, at run time, the same predicates the CBMC harnesses assert
 * (proofs/mw_proof.c, compiled without MWP_CBMC; a failed predicate aborts = a finding):
 *   - mwp_check_step(): P1a-c, P2a-g (P2g: RESCUE only while the proposal adds <= 1 m/s^2 lateral
 *     acceleration), P3a-k, P4a-f, P5a-h (P5e: AEB active exactly when a collision is predicted),
 *     P6a-c, P7, O1-O10
 *   - S (mwp_state_sane) on the post-state
 *   - P8a-d on the two proposals of this step (the predicates of proofs/harness_validators.c)
 *   - history mode only (tick += 1 on every step): H1a-d, H2, H2b, H3, H4, H4b (mwp_check_history) and
 *     the invariant J (mwp_inv) after every step, against a ghost record started at mw_core_init()
 *   - D1 every 8th step: the step is a function of (state, input) and writes every output field
 *     (a second step from the same pre-state, outputs pre-filled differently, must give identical bytes)
 * P2g and P5e have no CBMC verdict (docs/PROOFS.md); here they are checked on concrete fuzzed traces,
 * which is testing, not a proof.
 *
 * Input encoding (little-endian):
 *   byte 0   mode: bit 0 = 0 history mode (tick += 1 always), 1 = jump mode (op 12 moves the tick by any
 *            amount, backwards included; history/J are then NOT checked because they assume tick += 1);
 *            bit 1 = physics (ego/targets move with their speed, the hand wheel integrates its rate)
 *   1..4     mw_core_init seed;   5..8  first tick
 *   then ops: 1 byte (low nibble = opcode, high nibble = repeat index into REP[]), then the op's bytes;
 *   the input is held and stepped REP[] times. Opcodes: 0 hold, 1 raw bytes into the input struct (any
 *   field, any bits), 2 hand wheel + rate, 3 driver flags/alive/age, 4 driver score, 5 rescue angle/accel/
 *   lane/flags, 6 rescue alive/age, 7 ego d/speed/heading, 8 road, 9 one target, 10 n_targets (raw),
 *   11 rescue predictions, 12 tick jump (jump mode), 13 message headers, 14 pedals, 15 rand32.
 * MWF_STATS=1 prints coverage of phases/events at exit (the stats pass over the final corpus).
 */
#include "fz_common.h"
#include "mw_proof.h"

#define FZ_MAX_STEPS 2000u

static const uint16_t REP[16] = { 1, 1, 1, 1, 2, 3, 5, 8, 13, 21, 34, 55, 100, 200, 400, 1000 };
static const uint32_t DAGE[8] = { 0u, 10u, 40u, 199u, 200u, 201u, 1000u, MW_AGE_NONE };
static const uint32_t RAGE[8] = { 0u, 1u, 10u, 49u, 50u, 51u, 200u, MW_AGE_NONE };
static const uint32_t DSRC[4] = { MW_DRV_F_SRC_PHONE, MW_DRV_F_SRC_MOUSE, MW_DRV_F_SRC_SYNTH, 0u };
static const int32_t SHOK[4] = { 0, 1000, 60000, 500000 };

/* ---- stats (MWF_STATS) ---- */
static struct {
    uint64_t inputs, steps, hist_steps, jump_steps, phase[7], rescue, aeb, threat, ev_q1, ev_q2, ev_rmf, ev_lc,
        ev_hb, ev_fb, drv_ok, rsc_ok, hist_deep;
} S;
static int stats_on = -1;

static void stats_print(void)
{
    fprintf(stderr,
            "MWF_STATS inputs %llu steps %llu (history %llu, jump %llu)\n"
            "MWF_STATS phase ticks: NORMAL %llu ASK1 %llu ASK2 %llu HOLD %llu LANE_CHANGE %llu STOPPING %llu STOPPED %llu\n"
            "MWF_STATS RESCUE ticks (P2g antecedent) %llu; aeb_active ticks %llu, predicted-collision ticks %llu (P5e both sides)\n"
            "MWF_STATS events: Q1_START %llu Q2_START %llu RMF_START %llu LC_APPROVED %llu HANDBACK %llu AI fallback %llu\n"
            "MWF_STATS valid proposals: driver %llu rescue %llu; history-mode steps in ASK2 %llu\n",
            (unsigned long long)S.inputs, (unsigned long long)S.steps, (unsigned long long)S.hist_steps,
            (unsigned long long)S.jump_steps, (unsigned long long)S.phase[0], (unsigned long long)S.phase[1],
            (unsigned long long)S.phase[2], (unsigned long long)S.phase[3], (unsigned long long)S.phase[4],
            (unsigned long long)S.phase[5], (unsigned long long)S.phase[6], (unsigned long long)S.rescue,
            (unsigned long long)S.aeb, (unsigned long long)S.threat, (unsigned long long)S.ev_q1,
            (unsigned long long)S.ev_q2, (unsigned long long)S.ev_rmf, (unsigned long long)S.ev_lc,
            (unsigned long long)S.ev_hb, (unsigned long long)S.ev_fb, (unsigned long long)S.drv_ok,
            (unsigned long long)S.rsc_ok, (unsigned long long)S.hist_deep);
}

/* ---- P8 (proofs/harness_validators.c, same predicates) ---- */
static int in_rng(int32_t x, int32_t lo, int32_t hi)
{
    return (x >= lo) && (x <= hi);
}

static void check_p8(const mw_core_in_t *in)
{
    mw_driver_prop_t dp = in->driver, dcopy = in->driver;
    mw_rescue_prop_t rp = in->rescue, rcopy = in->rescue;
    const int32_t n_lanes = in->road.n_lanes;
    const uint32_t src = dp.flags & (MW_DRV_F_SRC_PHONE | MW_DRV_F_SRC_MOUSE | MW_DRV_F_SRC_REPLAY | MW_DRV_F_SRC_SYNTH);
    const int32_t rd = mw_validate_driver_prop(&dp);
    const int32_t rr = mw_validate_rescue_prop(&rp, n_lanes);
    int dr, rr_ok, lane_ok;
    dr = (dp.hdr.type == MW_MSG_DRIVER_PROP) && (dp.hdr.version == MW_WIRE_VERSION) &&
         in_rng(dp.hand_wheel_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD) &&
         in_rng(dp.hand_wheel_rate_mrad_s, -MW_HW_RATE_MAX_MRAD_S, MW_HW_RATE_MAX_MRAD_S) &&
         in_rng(dp.accel_pedal_pm, 0, MW_PM_MAX) && in_rng(dp.brake_pedal_pm, 0, MW_PM_MAX) &&
         in_rng(dp.mind_score_pm, 0, MW_PM_MAX) && ((dp.flags & ~MW_DRV_F_KNOWN) == 0u) &&
         ((src == 0u) || (src == MW_DRV_F_SRC_PHONE) || (src == MW_DRV_F_SRC_MOUSE) || (src == MW_DRV_F_SRC_REPLAY) ||
          (src == MW_DRV_F_SRC_SYNTH));
    FZ_CHECK(memcmp(&dp, &dcopy, sizeof dp) == 0, "P8a driver validator does not write its argument");
    FZ_CHECK((rd != MW_OK) || dr, "P8b driver: accepted => every field in range");
    FZ_CHECK(!dr || (rd == MW_OK), "P8c driver: every field in range => accepted");
    FZ_CHECK((rd == MW_OK) || (rd == MW_E_TYPE) || (rd == MW_E_VERSION) || (rd == MW_E_RANGE) || (rd == MW_E_FLAGS),
             "P8d driver: documented code");
    lane_ok = (rp.target_lane == MW_LANE_SHOULDER) ||
              ((n_lanes >= 1) && (n_lanes <= MWP_CORE_N_LANES_MAX) && (rp.target_lane >= 0) && (rp.target_lane < n_lanes));
    rr_ok = (rp.hdr.type == MW_MSG_RESCUE_PROP) && (rp.hdr.version == MW_WIRE_VERSION) &&
            in_rng(rp.road_wheel_urad, -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD) &&
            in_rng(rp.accel_mm_s2, -MW_ACCEL_MAX_MM_S2, MW_ACCEL_MAX_MM_S2) && ((rp.flags & ~MW_RSC_F_KNOWN) == 0u) &&
            lane_ok;
    for (uint32_t i = 0u; i < MW_PRED_N; i++) {
        rr_ok = rr_ok && in_rng(rp.pred_d_mm[i], -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM) &&
                in_rng(rp.pred_sigma_mm[i], 0, MW_SIGMA_MAX_MM);
    }
    FZ_CHECK(memcmp(&rp, &rcopy, sizeof rp) == 0, "P8a rescue validator does not write its argument");
    FZ_CHECK((rr != MW_OK) || rr_ok, "P8b rescue: accepted => every field in range, lane valid");
    FZ_CHECK(!rr_ok || (rr == MW_OK), "P8c rescue: every field in range => accepted");
    FZ_CHECK((rr == MW_OK) || (rr == MW_E_TYPE) || (rr == MW_E_VERSION) || (rr == MW_E_RANGE) || (rr == MW_E_FLAGS) ||
             (rr == MW_E_LANE), "P8d rescue: documented code");
    if (stats_on) {
        S.drv_ok += (rd == MW_OK);
        S.rsc_ok += (rr == MW_OK);
    }
}

/* ---- the world the ops edit ---- */
static void baseline(mw_core_in_t *in)
{
    memset(in, 0, sizeof *in);
    in->ego.speed_mm_s = 25000;
    in->road.lane_width_mm = 3500;
    in->road.shoulder_width_mm = 3000;
    in->road.n_lanes = 2;
    in->road.shoulder_ok_mm = 500000;
    in->road.speed_limit_mm_s = 33000;
    in->driver.hdr.type = (uint16_t)MW_MSG_DRIVER_PROP;
    in->driver.hdr.version = (uint16_t)MW_WIRE_VERSION;
    in->driver.flags = MW_DRV_F_INPUT_VALID | MW_DRV_F_SCORE_VALID | MW_DRV_F_SRC_PHONE;
    in->driver.mind_score_pm = 900;
    in->driver_alive = 1u;
    in->rescue.hdr.type = (uint16_t)MW_MSG_RESCUE_PROP;
    in->rescue.hdr.version = (uint16_t)MW_WIRE_VERSION;
    in->rescue.flags = MW_RSC_F_VALID;
    in->rescue.target_lane = 0;
    for (uint32_t i = 0u; i < MW_PRED_N; i++) {
        in->rescue.pred_sigma_mm[i] = 100;
    }
    in->rescue_alive = 1u;
}

static int64_t wrap_add64(int64_t a, int64_t b)
{
    return (int64_t)((uint64_t)a + (uint64_t)b);
}

static int32_t sat32(int64_t x)
{
    return (x > INT32_MAX) ? INT32_MAX : (x < INT32_MIN) ? INT32_MIN : (int32_t)x;
}

static void physics(mw_core_in_t *in, int64_t *hw_acc)
{
    uint32_t n = (in->n_targets < MW_MAX_TARGETS) ? in->n_targets : MW_MAX_TARGETS;
    in->ego.s_mm = wrap_add64(in->ego.s_mm, in->ego.speed_mm_s / 1000);
    for (uint32_t i = 0u; i < n; i++) {
        in->targets[i].s_mm = wrap_add64(in->targets[i].s_mm, in->targets[i].speed_mm_s / 1000);
    }
    *hw_acc += in->driver.hand_wheel_rate_mrad_s;
    in->driver.hand_wheel_mrad = sat32((int64_t)in->driver.hand_wheel_mrad + *hw_acc / 1000);
    *hw_acc %= 1000;
}

/* ---- one checked step ---- */
typedef struct run {
    mw_core_state_t st;
    mwp_ghost_t     g;
    int             hist;
    uint32_t        step;
} run_t;

static void step_checked(run_t *R, const mw_core_in_t *in)
{
    static mw_core_state_t pre, st2;
    mw_core_out_t out, out2;
    mwp_ghost_t g2;
    const unsigned long f0 = mwp_fail_count;
    check_p8(in);
    pre = R->st;
    memset(&out, 0xA5, sizeof out);
    mw_core_step(in, &R->st, &out);
    mwp_check_step(&pre, in, &R->st, &out);
    if (!mwp_state_sane(&R->st)) {
        mwp_fail("S-ind: the post-state breaks S");
    }
    if (R->hist) {
        mwp_ghost_step(&R->g, in, &out, &g2);
        mwp_check_history(&pre, &R->g, in, &R->st, &out, &g2);
        if (!mwp_inv(&R->st, &g2)) {
            mwp_fail("J-ind: the invariant J is false after the step");
        }
        R->g = g2;
    }
    if ((R->step & 7u) == 0u) {
        st2 = pre;
        memset(&out2, 0x5A, sizeof out2);
        mw_core_step(in, &st2, &out2);
        FZ_CHECK(memcmp(&st2, &R->st, sizeof st2) == 0, "D1 same (state, input) -> same next state");
        FZ_CHECK(memcmp(&out2, &out, sizeof out) == 0, "D1 same (state, input) -> same output, every field written");
    }
    if (mwp_fail_count != f0) {
        fprintf(stderr, "FUZZ PROPERTY FAILED at step %u, tick %u, phase %u -> %u, authority %u, events 0x%x (%s mode)\n",
                R->step, in->tick, pre.phase, out.phase, out.authority, out.events, R->hist ? "history" : "jump");
        abort();
    }
    if (stats_on) {
        S.steps++;
        S.hist_steps += (R->hist != 0);
        S.jump_steps += (R->hist == 0);
        S.phase[(out.phase <= 6u) ? out.phase : 0u]++;
        S.rescue += (out.authority == MW_AUTH_RESCUE);
        S.aeb += (out.aeb_active != 0u);
        S.threat += (mwp_aeb_threat(in) != 0);
        S.ev_q1 += ((out.events & MW_EV_Q1_START) != 0u);
        S.ev_q2 += ((out.events & MW_EV_Q2_START) != 0u);
        S.ev_rmf += ((out.events & MW_EV_RMF_START) != 0u);
        S.ev_lc += ((out.events & MW_EV_LC_APPROVED) != 0u);
        S.ev_hb += ((out.events & MW_EV_HANDBACK) != 0u);
        S.ev_fb += ((out.events & (MW_EV_AI_GONE | MW_EV_AI_STALE | MW_EV_AI_DEMOTED)) != 0u);
        S.hist_deep += (R->hist && out.phase == MW_PH_ASK2);
    }
    R->step++;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static run_t R;
    static mw_core_in_t in;
    fz_rd_t r = { data, size };
    uint8_t mode;
    uint32_t seed, tick;
    int phys;
    int64_t hw_acc = 0;
    if (stats_on < 0) {
        stats_on = (getenv("MWF_STATS") != NULL);
        if (stats_on) {
            atexit(stats_print);
        }
    }
    if (!fz_u8(&r, &mode) || !fz_u32(&r, &seed) || !fz_u32(&r, &tick)) {
        return 0;
    }
    S.inputs += (stats_on != 0);
    R.hist = ((mode & 1u) == 0u);
    phys = ((mode & 2u) != 0u);
    R.step = 0u;
    mw_core_init(&R.st, seed);
    mwp_ghost_init(&R.g, tick - 1u);
    FZ_CHECK(mwp_state_sane(&R.st), "S-base: S holds after mw_core_init");
    FZ_CHECK(mwp_inv(&R.st, &R.g), "J-base: J holds after mw_core_init");
    tick -= 1u;
    baseline(&in);
    while (R.step < FZ_MAX_STEPS) {
        uint8_t op, b, c8;
        uint16_t a, v;
        uint32_t jump = 1u, rep, k;
        if (!fz_u8(&r, &op)) {
            break;
        }
        switch (op & 15u) {
        case 0u:
            break;
        case 1u: {                                   /* raw bytes anywhere in the input struct */
            uint8_t tmp[8];
            uint32_t len, off;
            if (!fz_u16(&r, &a) || !fz_u8(&r, &b)) {
                return 0;
            }
            len = 1u + (b & 7u);
            if (!fz_take(&r, tmp, len)) {
                return 0;
            }
            off = (uint32_t)a % (uint32_t)sizeof in;
            len = (off + len <= sizeof in) ? len : (uint32_t)(sizeof in - off);
            memcpy((uint8_t *)&in + off, tmp, len);
            break;
        }
        case 2u:
            if (!fz_u16(&r, &a) || !fz_u16(&r, &v)) {
                return 0;
            }
            in.driver.hand_wheel_mrad = (int16_t)a;
            in.driver.hand_wheel_rate_mrad_s = (int16_t)v;
            break;
        case 3u:
            if (!fz_u8(&r, &b)) {
                return 0;
            }
            in.driver.flags = ((b & 1u) ? MW_DRV_F_INPUT_VALID : 0u) | ((b & 2u) ? MW_DRV_F_SCORE_VALID : 0u) |
                              DSRC[(b >> 2) & 3u];
            in.driver_alive = (b >> 4) & 1u;
            in.driver_age_ms = DAGE[(b >> 5) & 7u];
            break;
        case 4u:
            if (!fz_u16(&r, &a)) {
                return 0;
            }
            in.driver.mind_score_pm = (int32_t)(a % 1201u) - 100;
            break;
        case 5u:
            if (!fz_u16(&r, &a) || !fz_u16(&r, &v) || !fz_u8(&r, &b) || !fz_u8(&r, &c8)) {
                return 0;
            }
            in.rescue.road_wheel_urad = (int32_t)(int16_t)a * 20;
            in.rescue.accel_mm_s2 = (int16_t)v;
            in.rescue.target_lane = (int8_t)b;
            in.rescue.flags = c8;
            break;
        case 6u:
            if (!fz_u8(&r, &b)) {
                return 0;
            }
            in.rescue_alive = b & 1u;
            in.rescue_age_ms = RAGE[(b >> 1) & 7u];
            break;
        case 7u: {
            uint16_t h;
            if (!fz_u16(&r, &a) || !fz_u16(&r, &v) || !fz_u16(&r, &h)) {
                return 0;
            }
            in.ego.d_mm = (int16_t)a;
            in.ego.speed_mm_s = v;
            in.ego.heading_urad = (int32_t)(int16_t)h * 8;
            break;
        }
        case 8u:
            if (!fz_u8(&r, &b) || !fz_u8(&r, &c8) || !fz_u16(&r, &a) || !fz_u16(&r, &v)) {
                return 0;
            }
            in.road.n_lanes = (int8_t)b;
            in.road.lane_width_mm = 2000 + (int32_t)c8 * 20;
            in.road.shoulder_ok_mm = ((a & 0x8000u) != 0u) ? (int32_t)(a & 0x7FFFu) * 100 : SHOK[a & 3u];
            for (k = 0u; k < MW_CURV_N; k++) {
                in.road.curv_upm[k] = (int16_t)v;
            }
            break;
        case 9u: {
            uint16_t sp;
            mw_target_t *t;
            if (!fz_u8(&r, &b) || !fz_u16(&r, &a) || !fz_u8(&r, &c8) || !fz_u16(&r, &sp)) {
                return 0;
            }
            t = &in.targets[b & 7u];
            t->s_mm = wrap_add64(in.ego.s_mm, (int64_t)(int16_t)a * 4);
            t->d_mm = (int32_t)(int8_t)c8 * 875;
            t->speed_mm_s = sp;
            t->length_mm = 4500;
            t->width_mm = 1800;
            if (in.n_targets <= (b & 7u)) {
                in.n_targets = (b & 7u) + 1u;
            }
            break;
        }
        case 10u:
            if (!fz_u8(&r, &b)) {
                return 0;
            }
            in.n_targets = b;
            break;
        case 11u:
            if (!fz_u16(&r, &a) || !fz_u16(&r, &v)) {
                return 0;
            }
            for (k = 0u; k < MW_PRED_N; k++) {
                in.rescue.pred_d_mm[k] = sat32((int64_t)in.ego.d_mm + (int64_t)(int16_t)a * (int64_t)(k + 1u));
                in.rescue.pred_sigma_mm[k] = v;
            }
            break;
        case 12u:
            if (!fz_u16(&r, &a)) {
                return 0;
            }
            if (!R.hist) {
                jump = (a < 0xF000u) ? a : (uint32_t)(0u - (uint32_t)(a & 0x0FFFu) * 16u);
            }
            break;
        case 13u:
            if (!fz_u8(&r, &b)) {
                return 0;
            }
            in.driver.hdr.type = (uint16_t)((b & 1u) ? MW_MSG_DRIVER_PROP : (b >> 4));
            in.driver.hdr.version = (uint16_t)((b & 2u) ? MW_WIRE_VERSION : 0u);
            in.rescue.hdr.type = (uint16_t)((b & 4u) ? MW_MSG_RESCUE_PROP : (b >> 4));
            in.rescue.hdr.version = (uint16_t)((b & 8u) ? MW_WIRE_VERSION : 0u);
            break;
        case 14u:
            if (!fz_u16(&r, &a) || !fz_u16(&r, &v)) {
                return 0;
            }
            in.driver.accel_pedal_pm = (int16_t)a;
            in.driver.brake_pedal_pm = (int16_t)v;
            break;
        default:
            if (!fz_u32(&r, &in.rand32)) {
                return 0;
            }
            break;
        }
        rep = REP[op >> 4];
        for (k = 0u; k < rep && R.step < FZ_MAX_STEPS; k++) {
            tick += (k == 0u) ? jump : 1u;
            in.tick = tick;
            if (phys) {
                physics(&in, &hw_acc);
            }
            step_checked(&R, &in);
        }
    }
    return 0;
}
