/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2(a), P2 second half: "the steering command comes only from that source".
 * Two runs of mw_core_step() from the SAME state (any S state) with inputs that are identical except
 * for the fields of the source(s) not in authority, which are independently nondeterministic in run 2.
 * Build with -DMWP_NI_MODE=1, 2 or 3:
 *   1 (DRIVER)   run 2 changes the whole rescue side (proposal, age, alive). If run 1 ends in DRIVER,
 *                run 2 ends in DRIVER with the same road-wheel and acceleration command.
 *   2 (RESCUE)   run 2 changes the whole driver side (proposal, age, alive). If run 1 ends in RESCUE,
 *                run 2 ends in RESCUE or DRIVER (only a handback can change it); if both end in
 *                RESCUE, the commands are equal.
 *   3 (FALLBACK) run 2 changes both sides. If both runs end in FALLBACK with the same events and the same
 *                lane-change decision (phase, lc_active, lc_target_lane), the commands are equal. The
 *                proposals may change WHICH decision is taken (an AI request can be refused, a demotion
 *                can happen); given the decision, neither proposal's values reach the command.
 */
#include "mw_proof.h"

#ifndef MWP_NI_MODE
#error "define MWP_NI_MODE as 1, 2 or 3"
#endif

int main(void)
{
    mw_core_state_t st1;
    mw_core_state_t st2;
    mw_core_in_t in1;
    mw_core_in_t in2;
    mw_core_out_t o1;
    mw_core_out_t o2;
    mw_driver_prop_t d2;
    mw_rescue_prop_t r2;
    uint32_t d2_age, d2_alive, r2_age, r2_alive;

    MWP_ASSUME(mwp_state_sane(&st1));
    st2 = st1;
    in2 = in1;
#if (MWP_NI_MODE == 1) || (MWP_NI_MODE == 3)
    in2.rescue = r2;
    in2.rescue_age_ms = r2_age;
    in2.rescue_alive = r2_alive;
#endif
#if (MWP_NI_MODE == 2) || (MWP_NI_MODE == 3)
    in2.driver = d2;
    in2.driver_age_ms = d2_age;
    in2.driver_alive = d2_alive;
#endif
    mw_core_step(&in1, &st1, &o1);
    mw_core_step(&in2, &st2, &o2);

#if MWP_NI_MODE == 1
    MWP_ASSERT((o1.authority != MW_AUTH_DRIVER) ||
               ((o2.authority == MW_AUTH_DRIVER) && (o2.road_wheel_urad == o1.road_wheel_urad) &&
                (o2.accel_mm_s2 == o1.accel_mm_s2)),
               "P2-N1 under DRIVER the rescue side cannot change the authority or the command");
#elif MWP_NI_MODE == 2
    MWP_ASSERT((o1.authority != MW_AUTH_RESCUE) ||
               (o2.authority == MW_AUTH_RESCUE) || (o2.authority == MW_AUTH_DRIVER),
               "P2-N2a under RESCUE the driver side can only hand back, never force FALLBACK");
    MWP_ASSERT(!((o1.authority == MW_AUTH_RESCUE) && (o2.authority == MW_AUTH_RESCUE)) ||
               ((o2.road_wheel_urad == o1.road_wheel_urad) && (o2.accel_mm_s2 == o1.accel_mm_s2)),
               "P2-N2b under RESCUE the driver side cannot change the command");
#elif MWP_NI_MODE == 3
    MWP_ASSERT(!((o1.authority == MW_AUTH_FALLBACK) && (o2.authority == MW_AUTH_FALLBACK) &&
                 (o1.events == o2.events) && (st1.phase == st2.phase) && (st1.lc_active == st2.lc_active) &&
                 (st1.lc_target_lane == st2.lc_target_lane)) ||
               ((o2.road_wheel_urad == o1.road_wheel_urad) && (o2.accel_mm_s2 == o1.accel_mm_s2)),
               "P2-N3 under FALLBACK, given the decision, neither proposal reaches the command");
#else
#error "MWP_NI_MODE must be 1, 2 or 3"
#endif
    return 0;
}
