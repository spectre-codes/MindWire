/* SPDX-License-Identifier: MIT
 * MINDWIRE: scripted driver patterns. Portable C11 + <math.h>.
 *
 * Crisis patterns (ctl "driver" commands; the UI must label them synthetic):
 *   freeze          hands hold, then the grip relaxes and the wheel recentres
 *   automatism      slow purposeless wandering, unrelated to the road
 *   clonic          rhythmic 3.5 Hz jerks around the last angle
 *   slow_drift      still steering, but with a growing delay and a falling gain
 *   stuck_throttle  freeze with the accelerator held down
 * Test-only (never selectable by ctl):
 *   alert           a preview lane keeper with human delay and noise that
 *                   makes scheduled lane changes and hard swerves and answers
 *                   the steering cue; used to self-test the go/no-go tooling,
 *                   never as go/no-go evidence.
 * Owner: Track A.
 */
#ifndef MW_SYNTH_H
#define MW_SYNTH_H

#include <stdint.h>
#include "mw_wire.h"

#define MW_SYN_LIVE            0u
#define MW_SYN_FREEZE          1u
#define MW_SYN_AUTOMATISM      2u
#define MW_SYN_CLONIC          3u
#define MW_SYN_SLOW_DRIFT      4u
#define MW_SYN_STUCK_THROTTLE  5u
#define MW_SYN_ALERT           6u

#define MW_SYN_DELAY_N         2048u   /* 2 s of 1 ms history for delayed control */

typedef struct mw_synth {
    uint32_t mode;
    uint32_t t_ms;              /* since the pattern started */
    uint64_t rng;
    double   hw0;               /* hand wheel when the pattern started */
    double   hw;                /* current output, mrad */
    double   noise;             /* filtered noise state */
    double   delay_d[MW_SYN_DELAY_N];   /* lateral error history (slow_drift, alert) */
    double   delay_psi[MW_SYN_DELAY_N];
    uint32_t head;
    /* alert driver: manoeuvres and cue answers */
    uint32_t next_manoeuvre_ms;
    uint32_t man_kind;          /* 0 none, 1 lane change, 2 swerve */
    uint32_t man_t0;
    int32_t  target_lane;
    int32_t  swerve_dir;        /* signed swerve amplitude, mrad */
    uint32_t cue_seen_ms;       /* t_ms the current cue was first seen; 0 = none */
    uint32_t last_cue;
    uint32_t react_ms;
    uint32_t _pad0;
} mw_synth_t;

void        mw_synth_start(mw_synth_t *s, uint32_t mode, int32_t hw_now_mrad, uint64_t seed);
/* One 1 ms step. cue = MW_CUE_* currently shown (the alert model answers it).
 * Writes the hand wheel and the pedal (pm): > 0 accelerator, < 0 brake. */
void        mw_synth_step(mw_synth_t *s, const mw_plant_state_t *ps, uint32_t cue,
                          int32_t *hw_mrad, int32_t *accel_pm);
uint32_t    mw_synth_mode_id(const char *name);    /* MW_SYN_LIVE if unknown */
const char *mw_synth_mode_name(uint32_t mode);

#endif /* MW_SYNTH_H */
