/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2: CBMC proof library (Track A). Not part of the product.
 *
 * Shared by every harness in proofs/:
 *   - mwp_state_sane()  S: the state-sanity predicate for the one-step harness. It is written here,
 *                          not in core/, and the step harness checks that it is inductive (S holds
 *                          after mw_core_init and after one step from any S state with any input).
 *   - mwp_check_step()  every per-tick property (P1, P2, P3 one-step parts, P4 lemmas, P5, P6, P7,
 *                          output ranges), for one step pre -> post.
 *   - mwp_ghost_*, mwp_inv(), mwp_check_history()   history properties (question sequence, RMF only
 *                          after Q1 fail + Q2 fail + >= 5 s, LC >= 5 s after RMF start, handback)
 *                          over a ghost record kept by the harness, and J: the invariant that makes
 *                          them inductive.
 * Spec values are taken from the frozen public headers (mw_units.h, mw_wire.h) or, where the contract
 * is only written in prose (HANDOFF B.2: ">= 5 s after the first warning"), stated here as MWP_SPEC_*.
 * Core-private values that the predicates must mirror are MWP_CORE_*; proofs/check_constants.sh
 * compares them with core/mw_core.c before every run.
 *
 * Build: -DMWP_CBMC under CBMC (assert/assume are __CPROVER_*); without it the same code is a plain C
 * checker used by proofs/selftest.c on concrete random traces (a quick sanity check, not a proof).
 */
#ifndef MW_PROOF_H
#define MW_PROOF_H

#include <stdint.h>
#include "mw_units.h"
#include "mw_wire.h"
#include "mw_core.h"

#ifdef MWP_CBMC
#define MWP_ASSERT(c, msg)  __CPROVER_assert((c) != 0, msg)
#define MWP_ASSUME(c)       __CPROVER_assume((c) != 0)
#else
extern unsigned long mwp_fail_count;
void mwp_fail(const char *msg);
#define MWP_ASSERT(c, msg)  do { if (!(c)) { mwp_fail(msg); } } while (0)
#define MWP_ASSUME(c)       ((void)0)
#endif

/* ---- Spec values written only in prose (HANDOFF B.2, ARCHITECTURE.md 4) ---- */
#define MWP_SPEC_WARN_TO_RMF_MS      5000u   /* RMF >= 5 s after the first warning */

/* ---- Core-private values mirrored by the predicates (checked by check_constants.sh) ---- */
#define MWP_CORE_LANE_UNSET          (-100)
#define MWP_CORE_N_LANES_MAX         6
#define MWP_CORE_QS_DONE             0x80000000u
#define MWP_CORE_QS_Q2               0x40000000u
#define MWP_CORE_QS_REASON_MASK      0xFFu
#define MWP_CORE_JERK_MRAD_S         6000
#define MWP_CORE_RATE_DEADBAND_MRAD_S 120
#define MWP_CORE_PURP_RATE_MIN_MRAD_S 60
#define MWP_CORE_PURP_DEFLECT_MRAD   60
#define MWP_CORE_PEDAL_ACCEL_MAX_MM_S2 3000
#define MWP_CORE_STOPPING_MIN_DECEL  1000
#define MWP_CORE_S_ABS_MAX_MM        ((int64_t)1 << 50)
#define MWP_CORE_TGT_LEN_MAX_MM      30000
#define MWP_CORE_TGT_W_MAX_MM        4000
#define MWP_CORE_EGO_LENGTH_MM       4700
#define MWP_CORE_EGO_WIDTH_MM        1850
#define MWP_CORE_CURV_MAX_UPM        20000
#define MWP_CORE_BRAKE_LIGHT_MM_S2   (-1000)

/* ---- Small spec helpers ---- */
int32_t  mwp_clamp_i32(int32_t x, int32_t lo, int32_t hi);
int64_t  mwp_clamp_i64(int64_t x, int64_t lo, int64_t hi);
uint32_t mwp_elapsed(uint32_t now, uint32_t t0);     /* wrapping 1 ms tick, a backward jump = 0 */
int      mwp_is_rmf(uint32_t phase);
int      mwp_phase_edge_ok(uint32_t from, uint32_t to);
int      mwp_driver_ok(const mw_core_in_t *in);     /* valid, alive, INPUT_VALID, age <= 200 ms */
int      mwp_rescue_ok(const mw_core_in_t *in);     /* valid for the clamped lane count, alive, age <= 50 ms */
int32_t  mwp_rate_limit(int32_t target, int32_t last);
int      mwp_aeb_threat(const mw_core_in_t *in);    /* a predicted collision: overlap ahead, TTC < 1.6 s */

/* ---- S: state sanity (one-step harness) ---- */
int mwp_state_sane(const mw_core_state_t *st);

/* ---- Per-tick properties, one step pre -> post ---- */
void mwp_check_step(const mw_core_state_t *pre, const mw_core_in_t *in,
                    const mw_core_state_t *post, const mw_core_out_t *out);

/* ---- History: ghost record, invariant J, history properties ---- */
typedef struct mwp_ghost {
    uint32_t t;            /* tick of the last step */
    uint32_t warned;       /* a Q1_START happened */
    uint32_t q1_fail;      /* since the last Q1_START */
    uint32_t q2_start;
    uint32_t q2_fail;
    uint32_t rmf;          /* an RMF_START happened */
    uint64_t since_warn;   /* true ms since the last Q1_START (not wrapped; saturates at 2^62) */
    uint64_t since_rmf;    /* true ms since the last RMF_START (saturates at 2^62) */
    uint64_t drv_run;      /* consecutive ticks with valid, jerk-free driver input, ending now (sat.) */
} mwp_ghost_t;

void mwp_ghost_init(mwp_ghost_t *g, uint32_t t);
void mwp_ghost_step(const mwp_ghost_t *g, const mw_core_in_t *in, const mw_core_out_t *out, mwp_ghost_t *g2);
int  mwp_inv(const mw_core_state_t *st, const mwp_ghost_t *g);
void mwp_check_history(const mw_core_state_t *pre, const mwp_ghost_t *g, const mw_core_in_t *in,
                       const mw_core_state_t *post, const mw_core_out_t *out, const mwp_ghost_t *g2);

#endif /* MW_PROOF_H */
