/* SPDX-License-Identifier: MIT
 * MINDWIRE: the arbiter wrapper glue around the core, shared by the host
 * runner (Phase 2) and arbiterd (Phase 3). Pure C11, no OS calls.
 *  - builds mw_core_in_t from the plant state and the latest proposals
 *  - turns mw_core_out_t into the actuator command
 *  - raises the wrapper-owned events (AEB rising edge) and fills the
 *    evidence values of ARCHITECTURE.md section 9
 * Owner: Track A.
 */
#ifndef MW_ARBITER_H
#define MW_ARBITER_H

#include <stdint.h>
#include "mw_core.h"

typedef struct mw_arb {
    mw_core_in_t    in;
    mw_core_out_t   out;
    mw_core_state_t st;
    uint32_t        aeb_prev;
    uint32_t        first_warning_tick;   /* tick of the last Q1_START */
    uint32_t        events;               /* this tick, core + wrapper */
    uint32_t        seq;                  /* actuator sequence number */
    uint32_t        _pad0;
} mw_arb_t;

void mw_arb_init(mw_arb_t *a, uint32_t seed);

/* One 1 ms decision. Proposals are the latest validated ones (pass NULL for
 * none); ages are in ms (MW_AGE_NONE if never received). */
void mw_arb_step(mw_arb_t *a, uint32_t tick, uint32_t rand32, const mw_plant_state_t *ps,
                 const mw_driver_prop_t *dp, uint32_t driver_age_ms, uint32_t driver_alive,
                 const mw_rescue_prop_t *rp, uint32_t rescue_age_ms, uint32_t rescue_alive,
                 uint64_t t_ns, mw_actuate_t *act);

/* Evidence values v[0..7] for event bit index `ev_bit` raised this tick. */
void mw_arb_event_values(const mw_arb_t *a, uint32_t ev_bit, int32_t v[8]);

/* Question fields kept in the core state after a question ends. */
uint32_t mw_arb_q_reason(const mw_core_state_t *st);     /* 0 pass, 1..4 fail reason */
int32_t  mw_arb_q_start_ms(const mw_core_state_t *st);   /* -1 if never started */

#endif /* MW_ARBITER_H */
