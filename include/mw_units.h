/* SPDX-License-Identifier: MIT
 * MINDWIRE: fixed-point units, limits and timing constants.
 *
 * Pure C11 (only <stdint.h>). Used by the proven decision core, the QNX
 * daemons, host tests, fuzzers and the WebAssembly build.
 * Owner: Track A. Any change bumps MW_WIRE_VERSION in mw_wire.h.
 */
#ifndef MW_UNITS_H
#define MW_UNITS_H

#include <stdint.h>

/* ---- Units used by every wire field and every core variable -------------
 *   length        millimetres            _mm     int32 (int64 for road position s)
 *   hand wheel    milliradians           _mrad   int32
 *   road wheel, heading, yaw (fine angles)
 *                 microradians           _urad   int32  (1 mrad of road wheel at
 *                                                        110 km/h is ~0.33 m/s^2)
 *   speed         millimetres / second   _mm_s   int32
 *   acceleration  millimetres / second^2 _mm_s2  int32
 *   curvature     micro-inverse-metres   _upm    int32  (1 upm = 1e-6 / m)
 *   time          milliseconds in the core, nanoseconds in wire timestamps
 *   score         per-mille              _pm     int32  (0..1000)
 * Floats never cross a process boundary.
 * ------------------------------------------------------------------------- */

/* ---- Clock ---- */
#define MW_TICK_HZ                        1000u
#define MW_TICK_NS                        1000000u

/* ---- UN R79 Risk Mitigation Function limits (docs/ARCHITECTURE.md §5).
 *      R79 asks the RMF to "aim to avoid" the two lane-change limits;
 *      MINDWIRE enforces them as hard limits. ---- */
#define MW_R79_RMF_DECEL_MAX_MM_S2        4000    /* 5.1.6.3.6: planned braking   */
#define MW_R79_RMF_LC_DELAY_MS            5000u   /* 5.1.6.3.9.3                  */
#define MW_R79_RMF_LC_LAT_ACCEL_MAX_MM_S2 1000    /* 5.1.6.3.9.8.1                */
#define MW_R79_RMF_REAR_DECEL_MAX_MM_S2   3700    /* 5.1.6.3.9.8.2.1              */

/* Rear-vehicle check: the vehicle behind reacts after this delay and must keep
 * at least this gap (design choice, documented). */
#define MW_REAR_REACT_MS                  400u
#define MW_REAR_MIN_GAP_MM                2000

/* ---- Emergency braking path (the only path allowed past 4 m/s^2) ---- */
#define MW_AEB_TTC_MS                     1600u
#define MW_AEB_DECEL_MAX_MM_S2            9000

/* ---- Rescue profile ---- */
#define MW_RMF_DECEL_NOMINAL_MM_S2        2500
#define MW_RMF_STOP_SPEED_MM_S            100     /* below this the car counts as stopped */

/* ---- Steering question (starting values; tuned on volunteer data) ---- */
#define MW_Q_INIT_WINDOW_MS               1500u   /* phase A: start steering toward the cue */
#define MW_Q_COMPLETE_WINDOW_MS           3000u   /* phase B: car moved toward the cue     */
#define MW_Q_MIN_MOVE_MM                  100
#define MW_Q_CENTRED_MM                   250     /* random side only inside this band     */
#define MW_Q_MIN_HW_DEFLECT_MRAD          15      /* hand-wheel move that counts as a start */
#define MW_Q_MAX_REVERSALS                2u      /* more direction reversals = oscillating */
#define MW_Q_PAUSE_MS                     500u    /* between a failed Q1 and Q2             */

/* ---- Mind score (advisory: it can only trigger a question, never a takeover) ---- */
#define MW_SCORE_SUPPORT_PM               600     /* below: stronger lane-keeping support */
#define MW_SCORE_ASK_PM                   400     /* below for MW_SCORE_ASK_HOLD_MS: ask  */
#define MW_SCORE_ASK_HOLD_MS              1000u

/* ---- Handback: purposeful driver input during the rescue ---- */
#define MW_HANDBACK_HOLD_MS               300u

/* ---- Input staleness ---- */
#define MW_DRIVER_STALE_MS                200u
#define MW_RESCUE_STALE_MS                50u

/* ---- Rescue AI earned authority ---- */
#define MW_AI_TRUST_INIT_PM               500
#define MW_AI_TRUST_MIN_PM                300     /* below: the fallback controller steers */
#define MW_AI_PRED_TOL_MM                 300     /* allowed miss at the 250 ms horizon    */
#define MW_AI_DEMOTE_MS                   2000u   /* minimum time in fallback after demotion */

/* ---- Vehicle (mid-size car, linear single-track model) ---- */
#define MW_WHEELBASE_MM                   2850
#define MW_STEER_RATIO_X100               1500    /* 15.00 : 1 */
#define MW_ROAD_WHEEL_MAX_URAD            600000  /* ~34 degrees */
#define MW_ROAD_WHEEL_RATE_MAX_URAD_S     700000
#define MW_ROAD_WHEEL_STEP_MAX_URAD       (MW_ROAD_WHEEL_RATE_MAX_URAD_S / 1000)  /* per tick */
#define MW_HAND_WHEEL_MAX_MRAD            9000    /* road-wheel max times steering ratio */

/* ---- Validation ranges ---- */
#define MW_SPEED_MAX_MM_S                 60000
#define MW_ACCEL_MAX_MM_S2                12000
#define MW_HW_RATE_MAX_MRAD_S             20000
#define MW_LATERAL_MAX_MM                 20000
#define MW_SIGMA_MAX_MM                   10000
#define MW_PM_MAX                         1000

#endif /* MW_UNITS_H */
