/* SPDX-License-Identifier: MIT
 * MINDWIRE: one tick of the whole Phase 3 system in one process, for the
 * host runner, tests and replays: plantd (lib/mw_plant), driver_detd
 * (lib/mw_driver), rescue_aid (lib/mw_planner), the arbiter's IPC
 * validation and decision (lib/mw_arbiter + core), and the supervisor's
 * fault commands emulated on the host. Deterministic for a seed, so a
 * recording of wheel samples and control lines replays bit for bit.
 * Owner: Track A.
 */
#ifndef MW_SIM_H
#define MW_SIM_H

#include <stdint.h>
#include "mw_plant.h"
#include "mw_driver.h"
#include "mw_arbiter.h"
#include "mw_planner.h"

#define MW_SIM_CTL_OK        0
#define MW_SIM_CTL_NOOP      1    /* accepted; no effect on the host (QNX-only fault) */
#define MW_SIM_CTL_RUNNER    2    /* the runner handles it (record, replay) */
#define MW_SIM_CTL_BAD       (-1)

typedef struct mw_sim {
    mw_plant_t       plant;
    mw_drv_t         drv;
    mw_arb_t         arb;
    mw_planner_t     planner;
    mw_plant_state_t ps;              /* state the decision of this tick used */
    mw_driver_prop_t dprop;           /* latest validated proposals ("IPC" store) */
    mw_rescue_prop_t rprop;
    mw_actuate_t     act;
    uint64_t         seed;
    uint64_t         rng;
    uint32_t         tick;
    uint32_t         scenario;
    uint32_t         have_dprop, dprop_tick;
    uint32_t         have_rprop, rprop_tick;
    uint32_t         events;          /* this tick: core + wrapper + IPC */
    uint32_t         probe_started;   /* a probe question began this tick */
    uint32_t         rescue_dead_until, rescue_stopped, nan_until;
    uint32_t         driver_dead_until, link_drop_until;
    uint32_t         rescue_restarts;
    uint32_t         input_src;       /* MW_DRV_F_SRC_* of the live input */
    uint32_t         _pad0;
} mw_sim_t;

void mw_sim_init(mw_sim_t *s, uint32_t scenario, uint64_t seed);
/* A host wheel sample (schema "wheel"). eyes/face: 1, 0, or -1 if absent. */
void mw_sim_wheel(mw_sim_t *s, int32_t wheel_mrad, uint32_t src_flag, int32_t eyes, int32_t face, uint32_t seq);
/* A control line (schema "ctl"). Returns MW_SIM_CTL_*. */
int  mw_sim_ctl(mw_sim_t *s, const char *cmd, const char *arg);
void mw_sim_step(mw_sim_t *s);
uint32_t mw_sim_rescue_alive(const mw_sim_t *s);

#endif /* MW_SIM_H */
