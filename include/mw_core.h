/* SPDX-License-Identifier: MIT
 * MINDWIRE: the decision core API.
 *
 * core/mw_core.c is freestanding, single-threaded integer C: no OS headers,
 * no atomics, no heap, no floating point, no unbounded loops, no packed
 * structs. The same file is proven with CBMC, checked with cppcheck's
 * MISRA C:2012 addon, compiled for QNX (x86_64, aarch64le) and for WebAssembly.
 * The arbiter's IPC layer calls the validators before storing a proposal,
 * then calls mw_core_step() once per 1 ms tick.
 * Owner: Track A.
 *
 * ---- Proof contract (proofs/ checks each item with CBMC) -------------------
 *  For every mw_core_in_t value and every reachable mw_core_state_t:
 *  P1  out->road_wheel_urad is within +/-MW_ROAD_WHEEL_MAX_URAD and changes by
 *      at most MW_ROAD_WHEEL_STEP_MAX_URAD per tick, whatever the clients sent.
 *  P2  out->authority is exactly one of DRIVER, RESCUE, FALLBACK, and the
 *      steering command comes only from that source.
 *  P3  out->authority leaves DRIVER only after two failed questions and an
 *      ignored check-in (phases ASK1 -> ASK2 -> RMF_HOLD), never directly.
 *  P4  During an intervention, purposeful driver input held for
 *      MW_HANDBACK_HOLD_MS returns authority to DRIVER within one more tick.
 *  P5  If out->aeb_active == 0 then out->accel_mm_s2 >= -MW_R79_RMF_DECEL_MAX_MM_S2.
 *      Only the emergency-braking path (predicted collision) may brake harder,
 *      and never harder than MW_AEB_DECEL_MAX_MM_S2.
 *  P6  No lane change is active during the first MW_R79_RMF_LC_DELAY_MS of an
 *      intervention, and while one is active out->lc_lat_accel_mm_s2 stays
 *      within +/-MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2.
 *  P7  No lane change starts or continues while out->rear_decel_req_mm_s2
 *      exceeds MW_R79_RMF_REAR_DECEL_MAX_MM_S2.
 *  P8  mw_validate_*() read only inside their argument and accept a proposal
 *      only if every field is inside its documented range.
 *  Scope: these are properties of this code for all inputs. They do not prove
 *  that the sensors or the physics model are right.
 * -------------------------------------------------------------------------- */
#ifndef MW_CORE_H
#define MW_CORE_H

#include <stdint.h>
#include "mw_units.h"
#include "mw_wire.h"

/* ---- Return codes ---- */
#define MW_OK                    0
#define MW_E_TYPE                (-1)
#define MW_E_VERSION             (-2)
#define MW_E_RANGE               (-3)
#define MW_E_FLAGS               (-4)
#define MW_E_LANE                (-5)

#define MW_AGE_NONE              0xFFFFFFFFu   /* never received */
#define MW_PRED_RING_N           64u

/* ---- Inputs for one tick (filled by the arbiter wrapper) ---- */
typedef struct mw_core_in {
    uint32_t          tick;            /* arbiter 1 ms tick counter */
    uint32_t          rand32;          /* entropy for the cue side, from the wrapper */
    mw_vehicle_t      ego;             /* from the plant state */
    mw_road_t         road;
    uint32_t          n_targets;       /* clamped to MW_MAX_TARGETS by the core */
    uint32_t          _pad0;
    mw_target_t       targets[MW_MAX_TARGETS];
    mw_driver_prop_t  driver;          /* latest validated driver proposal */
    mw_rescue_prop_t  rescue;          /* latest validated rescue proposal */
    uint32_t          driver_age_ms;   /* MW_AGE_NONE if none yet */
    uint32_t          rescue_age_ms;
    uint32_t          driver_alive;    /* 1 while driver_detd holds its connection open */
    uint32_t          rescue_alive;    /* 0 as soon as io_close_ocb() reports rescue_aid gone */
} mw_core_in_t;

/* ---- State kept between ticks (statically allocated by the caller) ---- */
typedef struct mw_pred_rec {
    uint32_t due_tick;                 /* tick at which the prediction is checked */
    int32_t  d_pred_mm;
    int32_t  sigma_mm;
    uint32_t valid;
} mw_pred_rec_t;

typedef struct mw_core_state {
    uint32_t      phase;               /* MW_PH_* */
    uint32_t      authority;           /* MW_AUTH_* */
    uint32_t      phase_t0;            /* tick the current phase started */
    uint32_t      low_score_t0;        /* tick the score fell below MW_SCORE_ASK_PM; 0 = not low */
    uint32_t      q_side;              /* MW_CUE_* of the current question */
    int32_t       q_d0_mm;             /* lateral position when the question started */
    int32_t       q_hw0_mrad;          /* hand-wheel angle when the question started */
    uint32_t      q_started;           /* phase A seen */
    uint32_t      q_reversals;
    int32_t       q_last_sign;
    uint32_t      rmf_t0;              /* tick the intervention started */
    int32_t       lc_target_lane;      /* approved target lane */
    uint32_t      lc_active;
    int32_t       last_road_wheel_urad;
    int32_t       ai_trust_pm;
    uint32_t      ai_demoted_until;
    uint32_t      purposeful_ms;
    uint32_t      lfsr;
    uint32_t      pred_head;
    uint32_t      counters[MW_CNT_N];
    mw_pred_rec_t pred[MW_PRED_RING_N];
} mw_core_state_t;

/* ---- Outputs for one tick ---- */
typedef struct mw_core_out {
    uint32_t authority;                /* MW_AUTH_* */
    uint32_t phase;                    /* MW_PH_* */
    uint32_t cue;                      /* MW_CUE_* */
    uint32_t hmi;                      /* MW_HMI_* */
    int32_t  road_wheel_urad;
    int32_t  accel_mm_s2;
    uint32_t body;                     /* MW_BODY_* */
    uint32_t events;                   /* MW_EV_* raised this tick */
    uint32_t lc_countdown_ms;
    uint32_t q_elapsed_ms;
    int32_t  rear_decel_req_mm_s2;
    int32_t  lc_lat_accel_mm_s2;
    int32_t  ai_trust_pm;
    uint32_t aeb_active;
} mw_core_out_t;

/* ---- API ---- */
void    mw_core_init(mw_core_state_t *st, uint32_t seed);
void    mw_core_step(const mw_core_in_t *in, mw_core_state_t *st, mw_core_out_t *out);

int32_t mw_validate_driver_prop(const mw_driver_prop_t *p);
int32_t mw_validate_rescue_prop(const mw_rescue_prop_t *p, int32_t n_lanes);

/* Pure helpers, exposed for tests and proofs. */
/* Braking the vehicle behind would need if the ego merged in front of it now. */
int32_t mw_rear_decel_required_mm_s2(int64_t gap_mm, int32_t v_rear_mm_s, int32_t v_ego_mm_s);
/* Lateral acceleration added by steering beyond what the road curvature needs:
 * v^2 * (delta / wheelbase - curvature), saturated to int32. */
int32_t mw_lat_accel_mm_s2(int32_t speed_mm_s, int32_t road_wheel_urad, int32_t curv_upm);

#endif /* MW_CORE_H */
