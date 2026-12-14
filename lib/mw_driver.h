/* SPDX-License-Identifier: MIT
 * MINDWIRE: the driver layer (driver_detd's logic, portable C11): holds the
 * newest host wheel sample for the 1 kHz loop, filters the hand-wheel rate,
 * runs the advisory score and the scripted patterns, and builds a driver
 * proposal every 10 ms (100 Hz).
 *
 * Probe questions (go/no-go and volunteer protocol): at random times the
 * layer reports a score of 0 until the core starts Q1, then releases it.
 * The core cannot tell a probe from a real low score, so the real path is
 * exercised. The runner logs each probe so the analysis can separate them.
 *
 * mind_net (only when built with -DMW_HAS_MIND_NET, i.e. Track B's
 * include/generated/mw_model_mind.h exists): every 50 ms (20 Hz) while the
 * input is fresh, one row of the 6 HANDOFF C.1 features is pushed into a
 * 64-step ring; once 64 rows are in, the net runs on the window (oldest first)
 * and score_pm = 1000 * sigmoid(logit). It is fused in the safe direction
 * only: the advisory score becomes min(classical, net). The net is ignored
 * (classical score alone) when the model failed mw_nn_validate(), the window
 * is not full, the forward pass failed (NaN/Inf), or logvar > MW_DRV_NET_LOGVAR_MAX.
 * Stale input empties the ring. The advisory score can only trigger a question.
 * Without the define the code and the struct are exactly the classical ones.
 * Owner: Track A.
 */
#ifndef MW_DRIVER_H
#define MW_DRIVER_H

#include <stdint.h>
#include "mw_wire.h"
#include "mw_score.h"
#include "mw_synth.h"
#ifdef MW_HAS_MIND_NET
#include "mw_weights_abi.h"
#endif

#define MW_DRV_RATE_WIN_MS   40u       /* rate = change over this window */
#define MW_DRV_PROP_MS       10u       /* proposal period */
#define MW_DRV_AHEAD_MAX     50u       /* a sample stamped up to this many ticks ahead is age 0 (F1) */

#ifdef MW_HAS_MIND_NET
#define MW_DRV_NET_SAMPLE_MS  (1000u / MW_MIND_SAMPLE_HZ)   /* 50 ms */
#define MW_DRV_NET_LOGVAR_MAX 2.0f                         /* above: too unsure, ignored */
#define MW_DRV_NET_SCRATCH    8192u                        /* floats; larger models are rejected */
#endif

typedef struct mw_drv {
    mw_score_t       score;
    mw_synth_t       synth;
    mw_driver_prop_t prop;            /* last proposal built */
    uint64_t         rng;
    int32_t          hw_hist[MW_DRV_RATE_WIN_MS];
    int32_t          hw_live;         /* newest host sample */
    int32_t          hw_out;          /* hand wheel applied this tick */
    int32_t          rate;
    int32_t          accel_pm;
    int32_t          score_pm;
    uint32_t         sample_tick;     /* tick the newest sample arrived */
    uint32_t         have_sample;
    uint32_t         src_flag;        /* MW_DRV_F_SRC_* of the live input */
    uint32_t         eyes_open;       /* 1 if the message said so or had no camera data */
    uint32_t         face_seen;
    uint32_t         host_seq;
    uint32_t         seq;
    uint32_t         probe_on;        /* forcing a low score until Q1 starts */
    uint32_t         probe_next;      /* tick of the next probe; 0 = probes off */
    uint32_t         probe_min_ms;
    uint32_t         probe_max_ms;
    uint32_t         probe_count;
    uint32_t         _pad0;
#ifdef MW_HAS_MIND_NET
    int32_t          net_ring[MW_MIND_IN_STEPS][MW_MIND_IN_FEATURES];   /* raw units, see mw_weights_abi.h */
    uint32_t         net_head;        /* next row to write */
    uint32_t         net_n;           /* rows since the ring was last emptied (saturates at 64) */
    uint32_t         net_valid;       /* the compiled-in model passed mw_nn_validate() */
    uint32_t         net_ok;          /* net_pm is usable */
    int32_t          net_pm;          /* last net score */
    uint32_t         net_runs;
    float            net_scratch[MW_DRV_NET_SCRATCH];
#endif
} mw_drv_t;

void mw_drv_init(mw_drv_t *d, uint64_t seed);
/* A host wheel sample arrived. eyes/face: 1 true, 0 false, -1 not sent. */
void mw_drv_wheel(mw_drv_t *d, uint32_t tick, int32_t wheel_mrad, uint32_t src_flag,
                  int32_t eyes, int32_t face, uint32_t host_seq);
/* Switch to a scripted pattern (MW_SYN_*) or back to live input. */
void mw_drv_mode(mw_drv_t *d, uint32_t mode, uint64_t seed);
/* Probe questions every min..max ms (0, 0 = off), first one after min. */
void mw_drv_probes(mw_drv_t *d, uint32_t tick, uint32_t min_ms, uint32_t max_ms);
/* 1 ms step. cue/phase/events are the core's outputs of the previous tick.
 * Returns 1 when a new proposal was built into d->prop (every 10 ms), and
 * sets *probe_started when a probe began on this tick. */
int  mw_drv_step(mw_drv_t *d, uint32_t tick, uint64_t t_ns, const mw_plant_state_t *ps,
                 uint32_t cue, uint32_t phase, uint32_t events, uint32_t *probe_started);

#endif /* MW_DRIVER_H */
