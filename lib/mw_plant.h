/* SPDX-License-Identifier: MIT
 * MINDWIRE: portable plant model (road, traffic, the MINDWIRE car and the
 * red twin that uses today's checks). Pure C11 + <math.h>; no OS calls, so
 * the host runner, QNX plantd and the WASM page share it.
 *
 * Model: kinematic single-track car in road coordinates (s along, d lateral
 * + left), rack and drive lags, a road crown and gusty crosswind (so a
 * frozen driver drifts, as on a real road), scripted traffic with simple
 * car following, crash and road-edge detection. Deterministic for a seed.
 * Owner: Track A.
 */
#ifndef MW_PLANT_H
#define MW_PLANT_H

#include <stdint.h>
#include "mw_units.h"
#include "mw_wire.h"

#define MW_EGO_LENGTH_MM         4700
#define MW_EGO_WIDTH_MM          1850

/* mw_plant_state_t.scenario */
#define MW_SCN_STRAIGHT          1u
#define MW_SCN_CURVE             2u
#define MW_SCN_HIGHWAY_TRUCK     3u
#define MW_SCN_VOLUNTEER         4u

/* Twin checks (the red car, modelled on production methods). */
#define MW_TWIN_EYES             (1u << 0)   /* camera: eyes on the road */
#define MW_TWIN_HANDS            (1u << 1)   /* hands on the wheel (input arriving) */
#define MW_TWIN_ACTIVE           (1u << 2)   /* a driving operation in the last 10 s */
#define MW_TWIN_EDSS             (1u << 3)   /* the twin's stop-in-lane system is acting */

typedef struct mw_pcar {
    double   s, d, psi, v, a;        /* m, m, rad, m/s, m/s^2 */
    double   rw;                     /* applied road wheel, rad */
    double   yaw_rate, lat_acc;
    uint32_t status;                 /* MW_VEH_S_* */
    int32_t  hand_wheel_mrad;
} mw_pcar_t;

typedef struct mw_ptgt {
    double   s, d, v, v_set;
    int32_t  length_mm, width_mm;
    uint32_t kind, id;
} mw_ptgt_t;

typedef struct mw_plant {
    uint32_t  scenario;
    uint32_t  tick;
    uint64_t  t_ns;
    uint64_t  rng;
    mw_pcar_t ego;
    mw_pcar_t twin;
    mw_ptgt_t tgt[MW_MAX_TARGETS];
    uint32_t  n_tgt;
    uint32_t  twin_checks;           /* MW_TWIN_* */
    uint32_t  twin_last_op_tick;     /* last driving operation seen by the twin */
    int32_t   twin_op_ref_mrad;
    uint32_t  twin_fail_since;       /* 1 + tick a check first failed; 0 = all fine */
    uint32_t  hazard_ms;             /* how long the ego's hazards have been on */
    double    gust;                  /* m/s^2, + left */
    double    crown;                 /* m/s^2, + left */
    double    lane_w, sh_w;          /* m */
    int32_t   n_lanes;
    uint32_t  cmd_stale_ms;          /* time since the last actuator command */
    mw_actuate_t last;               /* last actuator command applied */
} mw_plant_t;

void        mw_plant_init(mw_plant_t *p, uint32_t scenario, uint64_t seed);
/* One 1 ms step. cmd == NULL means no actuator command arrived this tick. */
void        mw_plant_step(mw_plant_t *p, const mw_actuate_t *cmd);
void        mw_plant_publish(const mw_plant_t *p, mw_plant_state_t *out);
double      mw_plant_curvature(const mw_plant_t *p, double s_m);   /* 1/m */
uint32_t    mw_plant_scenario_id(const char *name);                /* 0 if unknown */
const char *mw_plant_scenario_name(uint32_t id);

#endif /* MW_PLANT_H */
