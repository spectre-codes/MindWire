/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2(a): STEP harness for CBMC.
 *
 * One mw_core_step() from ANY state satisfying S (proofs/mw_proof.c: mwp_state_sane) with a
 * completely nondeterministic mw_core_in_t (every field, every bit: no input range is assumed, the
 * contract says "for every mw_core_in_t value"). Checked:
 *   - every per-tick property in mwp_check_step() (P1, P2, P3 one-step parts, P4 lemmas, P5, P6, P7,
 *     output ranges), and that S holds again afterwards (S-ind);
 *   - S after mw_core_init() for any seed (base case), so S covers every reachable state;
 *   - memory safety and absence of UB in that step: --bounds-check --pointer-check
 *     --signed-overflow-check --undefined-shift-check --conversion-check --div-by-zero-check, all loops
 *     fully unwound (--unwinding-assertions).
 * Fields S does not mention (timers, counters, prediction ring, gesture anchor, LFSR, ...) are
 * arbitrary. -DMWP_NO_P2G drops the costly P2g re-computation (used by mutant runs).
 */
#include "mw_proof.h"

int main(void)
{
    mw_core_state_t st;          /* nondet: CBMC leaves uninitialised locals unconstrained */
    mw_core_state_t pre;
    mw_core_state_t s0;
    mw_core_in_t in;
    mw_core_out_t out;
    uint32_t seed;

    /* Base case: S holds after init, for every seed. */
    mw_core_init(&s0, seed);
    MWP_ASSERT(mwp_state_sane(&s0), "S-base: S holds after mw_core_init for every seed");

    /* Step: any S state, any input. */
    MWP_ASSUME(mwp_state_sane(&st));
    pre = st;
    mw_core_step(&in, &st, &out);
    mwp_check_step(&pre, &in, &st, &out);
    return 0;
}
