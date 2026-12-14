/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2(b+): history properties by induction (closes the depth gap of the TRACE
 * harness: the deep phases need >= 5,001 ticks from init, far past any feasible BMC depth).
 *
 * Model: the core state plus a ghost record g (mw_proof.h) that the harness updates from the core's
 * events. J (mwp_inv) is the invariant. Two checks:
 *   base  J(mw_core_init(any seed), ghost_init(any t))                (harness_trace asserts it too)
 *   step  from ANY (state, ghost) satisfying J, with a completely nondeterministic input whose tick is
 *         g.t + 1 (the wrapper contract), one mw_core_step(): every history property H1-H4 holds on
 *         this step and J holds again.
 * If CBMC reports both as successful, then by induction on the number of steps H1-H4 hold on EVERY
 * step of EVERY execution from mw_core_init with tick += 1 (any length, any inputs, tick wrap
 * included). The per-tick properties and the UB checks are re-checked here under J as well.
 */
#include "mw_proof.h"

int main(void)
{
    mw_core_state_t st;
    mw_core_state_t pre;
    mw_core_state_t s0;
    mw_core_in_t in;
    mw_core_out_t out;
    mwp_ghost_t g;
    mwp_ghost_t g0;
    mwp_ghost_t g2;
    uint32_t seed;
    uint32_t t0;

    /* Base. */
    mw_core_init(&s0, seed);
    mwp_ghost_init(&g0, t0);
    MWP_ASSERT(mwp_inv(&s0, &g0), "J-base: J holds after mw_core_init for every seed and start tick");

    /* Step. */
    MWP_ASSUME(mwp_inv(&st, &g));
    MWP_ASSUME(in.tick == g.t + 1u);
    pre = st;
    mw_core_step(&in, &st, &out);
#ifndef MWP_INDUCT_HISTORY_ONLY
    mwp_check_step(&pre, &in, &st, &out);
#endif
    mwp_ghost_step(&g, &in, &out, &g2);
    mwp_check_history(&pre, &g, &in, &st, &out, &g2);
    return 0;
}
