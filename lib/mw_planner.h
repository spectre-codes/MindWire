/* SPDX-License-Identifier: MIT
 * MINDWIRE: classical rescue planner (rescue_aid's first planner, before
 * rescue_net). Portable C11 + <math.h>. It sees only the physical state and
 * the arbiter's published status (phase, lane-change countdown), never its
 * own rejected commands. It predicts its path at +100/+250/+500 ms.
 * `hallucinate` makes it ignore traffic in the target lane (the "imagined
 * gap" fault); the arbiter must reject the resulting lane change.
 *
 * rescue_net (only when built with -DMW_HAS_RESCUE_NET, i.e. Track B's
 * include/generated/mw_model_rescue.h exists): the classical plan is always
 * computed first. The net gets the 16 HANDOFF C.1 inputs (MW_RSC_F_*, defined
 * in mw_planner.c) and its 10 outputs replace the road wheel, the acceleration,
 * the three predictions and their sigmas (sigma_mm = exp(logsig)) only if the
 * model passed mw_nn_validate(), the forward pass succeeded and every output is
 * finite and inside the wire ranges; otherwise the classical plan is sent
 * unchanged. Its lane-change request counts only in RMF_HOLD with the 5 s
 * countdown over (never in the first 5 s); its stop request only where the
 * classical planner would ask for one. Without the define the code and the
 * struct are exactly the classical ones.
 * Owner: Track A.
 */
#ifndef MW_PLANNER_H
#define MW_PLANNER_H

#include <stdint.h>
#include "mw_wire.h"

#ifdef MW_HAS_RESCUE_NET
#define MW_PLN_NET_SCRATCH   2048u    /* floats; larger models are rejected */
#define MW_PLN_NET_NO_GAP_MM 200000   /* gap input when no vehicle is in that lane (and its rel speed = 0) */
#endif

typedef struct mw_planner {
    uint32_t seq;
    uint32_t hallucinate;
    int32_t  target_lane;     /* lane it steers to; MW_LANE_SHOULDER included */
    uint32_t _pad0;
#ifdef MW_HAS_RESCUE_NET
    uint64_t rmf_t0_ns;       /* t_ns of the first step in an RMF phase */
    uint32_t in_rmf;
    uint32_t net_valid;       /* the compiled-in model passed mw_nn_validate() */
    uint32_t net_used;        /* steps whose proposal came from the net */
    uint32_t net_fallback;    /* steps where the net failed and the classical plan was sent */
    float    net_scratch[MW_PLN_NET_SCRATCH];
#endif
} mw_planner_t;

void mw_planner_init(mw_planner_t *p);
/* Build a proposal from the plant state and the arbiter's status. */
void mw_planner_step(mw_planner_t *p, const mw_plant_state_t *ps, uint32_t phase,
                     uint32_t lc_countdown_ms, uint64_t t_ns, mw_rescue_prop_t *out);

#endif /* MW_PLANNER_H */
