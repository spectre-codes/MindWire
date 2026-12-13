/* SPDX-License-Identifier: MIT
 * MINDWIRE: classical advisory score ("is the steering still answering the
 * road?"), the driver_detd part that needs no neural model. Portable C11.
 *
 * Evidence comes only from the driver's own hand wheel, never from the car's
 * path, so lane-keeping support cannot make a frozen driver look alert:
 *  - unanswered demand: the path predicted 1 s ahead under the driver's own
 *    steering leaves this driver's comfort band, and the hand wheel does not
 *    turn the correcting way within the grace time
 *  - stillness: no hand-wheel movement >= 5 mrad for several seconds
 *  - oscillation: >= 4 fast reversals within 1 s (clonic jerks)
 *  - recovery: recent movement, no open demand, no oscillation
 * A per-driver model learns in the first minutes: recursive least squares of
 * the hand wheel on [1, curvature 1 s ahead, lane error, heading] (its
 * normalised residual is logged for the Phase 4 fusion with mind_net), and
 * the driver's own lateral wander, which sets the comfort band.
 * The score is advisory: it can only trigger a question.
 * Owner: Track A.
 */
#ifndef MW_SCORE_H
#define MW_SCORE_H

#include <stdint.h>
#include "mw_wire.h"

#define MW_SCORE_DT_S          0.01      /* update at 100 Hz */
#define MW_SCORE_WARMUP_S      3.0       /* no valid score before this much input */

typedef struct mw_score {
    double   score;            /* 0..1000 */
    double   t_s;              /* seconds of fresh input */
    double   th[4];            /* RLS parameters */
    double   P[4][4];
    double   res_var;          /* EWMA of the squared residual */
    double   res_z;            /* last normalised residual (logged) */
    double   res_e;            /* 4 s average of res_z^2 */
    double   dem_max_s;        /* longest open demand so far (diagnostic) */
    double   wander_var;       /* EWMA of lane error^2 (per-driver band) */
    double   a_dist;           /* estimated lateral disturbance, m/s^2 */
    double   y_p;              /* last predicted path error, m */
    double   hw_lo, hw_hi;     /* movement window */
    double   still_s;          /* time since the last >= 5 mrad movement (logged) */
    double   win_s;            /* age of the movement window */
    double   unsettled_s;      /* time since a lane-line crossing without settling */
    double   settle_s;         /* time the car has looked settled */
    double   hw_neutral;       /* 2 s baseline of the hand wheel (intent reference) */
    double   d_s, psi_s;       /* driver-only shadow of the lateral state */
    double   y_p_ref;          /* |predicted error vs the demand's lane| 0.5 s ago */
    double   dem_c;            /* centre of the lane the open demand refers to */
    double   yp_hist[50];
    int32_t  lane_prev;
    int32_t  intent;           /* the driver is steering into the predicted deviation */
    double   demand_s;         /* time the current demand has been open */
    double   ans_ref;          /* hand wheel at the most wrong point of the demand */
    double   rev_t[4];         /* times of the last fast reversals */
    double   osc_s;            /* time left in the oscillation penalty */
    int32_t  demand_sign;      /* sign of y_p while a demand is open; 0 = none */
    int32_t  answered;
    int32_t  last_sign;        /* sign of the last fast hand-wheel motion */
    uint32_t n_upd;
} mw_score_t;

void    mw_score_init(mw_score_t *s);
/* One 10 ms update with fresh input. Returns the score in pm. */
int32_t mw_score_update(mw_score_t *s, int32_t hw_mrad, int32_t hw_rate_mrad_s, const mw_plant_state_t *ps);
int32_t mw_score_valid(const mw_score_t *s);
double  mw_score_band_m(const mw_score_t *s);

#endif /* MW_SCORE_H */
