/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2(b): TRACE harness for CBMC (bounded model checking from mw_core_init).
 *
 * mw_core_init(any seed), then MWP_K steps; the first tick is nondeterministic (wrap included) and
 * each later tick is the previous + 1 (the wrapper contract). Every step gets a fresh, completely
 * nondeterministic mw_core_in_t (tick excepted). On every step:
 *   - every per-tick property (mwp_check_step) and S,
 *   - every history property over the ghost record (mwp_check_history: H1 question sequence, H2 RMF
 *     only after Q1 fail + Q2 fail + >= 5 s, H3 lane change >= 5 s after RMF start, H4 handback),
 *   - the history invariant J (so J is also checked on real executions up to depth MWP_K).
 * -DMWP_REACH_PHASE=<n> adds "phase n is never reached" on every step. It is EXPECTED TO FAIL when
 * phase n is reachable within MWP_K steps: CBMC then prints a witness trace (non-vacuity check).
 * -DMWP_TRACE_NO_TARGETS assumes n_targets == 0 on every step (a stated input restriction used only
 * to push the depth further; the history properties do not read targets).
 */
#include "mw_proof.h"

#ifndef MWP_K
#define MWP_K 2
#endif

int main(void)
{
    mw_core_state_t st;
    mw_core_state_t pre;
    mw_core_out_t out;
    mwp_ghost_t g;
    mwp_ghost_t g2;
    uint32_t seed;
    uint32_t t0;
    uint32_t k;

    mw_core_init(&st, seed);
    mwp_ghost_init(&g, t0 - 1u);
    MWP_ASSERT(mwp_inv(&st, &g), "J-base: J holds after mw_core_init");
    for (k = 0u; k < (uint32_t)MWP_K; k++) {
        mw_core_in_t in;                 /* fresh nondet input every step */
        in.tick = t0 + k;
#ifdef MWP_TRACE_NO_TARGETS
        MWP_ASSUME(in.n_targets == 0u);
#endif
        pre = st;
        mw_core_step(&in, &st, &out);
        mwp_check_step(&pre, &in, &st, &out);
        mwp_ghost_step(&g, &in, &out, &g2);
        mwp_check_history(&pre, &g, &in, &st, &out, &g2);
        g = g2;
#ifdef MWP_REACH_PHASE
        MWP_ASSERT(out.phase != (uint32_t)(MWP_REACH_PHASE), "REACH phase not reached (expected to FAIL = witness)");
#endif
    }
    return 0;
}
