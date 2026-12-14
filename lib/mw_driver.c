/* SPDX-License-Identifier: MIT
 * MINDWIRE: the driver layer. See lib/mw_driver.h.
 */
#include <string.h>
#include "mw_driver.h"
#include "mw_core.h"          /* MW_AGE_NONE */
#include "mw_units.h"
#ifdef MW_HAS_MIND_NET
#include <math.h>
#include "mw_nn.h"
#include "generated/mw_model_mind.h"   /* Track B: include/generated/, found through -Iinclude */
#endif

static uint32_t drv_rand(mw_drv_t *d)
{
    d->rng ^= d->rng >> 12;
    d->rng ^= d->rng << 25;
    d->rng ^= d->rng >> 27;
    return (uint32_t)((d->rng * 0x2545F4914F6CDD1DULL) >> 32);
}

void mw_drv_init(mw_drv_t *d, uint64_t seed)
{
    memset(d, 0, sizeof *d);
    mw_score_init(&d->score);
    d->rng = (seed != 0u) ? seed : 0x5851F42D4C957F2DULL;
    d->synth.mode = MW_SYN_LIVE;
    d->eyes_open = 1u;
    d->face_seen = 1u;
    d->score_pm = 1000;
#ifdef MW_HAS_MIND_NET
    d->net_valid = (mw_nn_validate(&MW_MODEL_MIND, MW_MODEL_MIND_POOL,
                                   (uint32_t)(sizeof MW_MODEL_MIND_POOL / sizeof MW_MODEL_MIND_POOL[0])) == 0 &&
                    mw_nn_expect(&MW_MODEL_MIND, MW_MODEL_ID_MIND, MW_MIND_IN_STEPS, MW_MIND_IN_FEATURES,
                                 MW_MIND_OUT_FEATURES) == 0 &&
                    mw_nn_scratch_need(&MW_MODEL_MIND) <= MW_DRV_NET_SCRATCH) ? 1u : 0u;
#endif
}

void mw_drv_wheel(mw_drv_t *d, uint32_t tick, int32_t wheel_mrad, uint32_t src_flag,
                  int32_t eyes, int32_t face, uint32_t host_seq)
{
    d->hw_live = (wheel_mrad > MW_HAND_WHEEL_MAX_MRAD) ? MW_HAND_WHEEL_MAX_MRAD
               : ((wheel_mrad < -MW_HAND_WHEEL_MAX_MRAD) ? -MW_HAND_WHEEL_MAX_MRAD : wheel_mrad);
    d->sample_tick = tick;
    d->have_sample = 1u;
    d->src_flag = src_flag;
    d->eyes_open = (eyes < 0) ? 1u : (uint32_t)(eyes != 0);   /* no camera data: today's eye check passes */
    d->face_seen = (face < 0) ? 1u : (uint32_t)(face != 0);
    d->host_seq = host_seq;
}

void mw_drv_mode(mw_drv_t *d, uint32_t mode, uint64_t seed)
{
    if (mode == MW_SYN_LIVE) {
        d->synth.mode = MW_SYN_LIVE;
    } else {
        mw_synth_start(&d->synth, mode, d->hw_out, seed);
    }
}

static uint32_t next_gap(mw_drv_t *d)
{
    const uint32_t span = (d->probe_max_ms > d->probe_min_ms) ? d->probe_max_ms - d->probe_min_ms : 0u;
    return d->probe_min_ms + ((span != 0u) ? drv_rand(d) % span : 0u);
}

void mw_drv_probes(mw_drv_t *d, uint32_t tick, uint32_t min_ms, uint32_t max_ms)
{
    d->probe_min_ms = min_ms;
    d->probe_max_ms = max_ms;
    d->probe_on = 0u;
    d->probe_next = (min_ms != 0u) ? (tick + next_gap(d)) | 1u : 0u;
}

#ifdef MW_HAS_MIND_NET
/* Offset from the current lane centre (shoulder included), as the recordings log it. */
static int32_t lane_err_mm(const mw_plant_state_t *ps)
{
    const int32_t w = ps->road.lane_width_mm, dd = ps->ego.d_mm;
    int32_t lane;
    if (w <= 0) {
        return 0;
    }
    lane = (dd < -w / 2) ? -1 : (dd + w / 2) / w;
    lane = (lane > ps->road.n_lanes - 1) ? ps->road.n_lanes - 1 : lane;
    return dd - ((lane < 0) ? -(w + ps->road.shoulder_width_mm) / 2 : lane * w);
}

/* Called on every proposal tick with fresh input; returns the fused score. */
static int32_t mind_net_fuse(mw_drv_t *d, uint32_t tick, const mw_plant_state_t *ps, int32_t classical)
{
    if (d->net_valid == 0u) {
        return classical;
    }
    if ((tick % MW_DRV_NET_SAMPLE_MS) == 0u) {
        int32_t *row = d->net_ring[d->net_head];
        float in[MW_MIND_IN_STEPS * MW_MIND_IN_FEATURES], out[MW_MIND_OUT_FEATURES];
        row[MW_MIND_F_HW_MRAD] = d->hw_out;
        row[MW_MIND_F_HW_RATE] = d->rate;
        row[MW_MIND_F_LANE_ERR_MM] = lane_err_mm(ps);
        row[MW_MIND_F_HEADING_URAD] = ps->ego.heading_urad;
        row[MW_MIND_F_CURV_1S_UPM] = ps->road.curv_upm[2];          /* MW_CURV_T2_MS = 1000 ms ahead */
        row[MW_MIND_F_SPEED_MM_S] = ps->ego.speed_mm_s;
        d->net_head = (d->net_head + 1u) % MW_MIND_IN_STEPS;
        d->net_n = (d->net_n < MW_MIND_IN_STEPS) ? d->net_n + 1u : MW_MIND_IN_STEPS;
        d->net_ok = 0u;
        if (d->net_n == MW_MIND_IN_STEPS) {
            for (uint32_t t = 0u; t < MW_MIND_IN_STEPS; t++) {       /* oldest first: net_head is the oldest row */
                const int32_t *r = d->net_ring[(d->net_head + t) % MW_MIND_IN_STEPS];
                for (uint32_t f = 0u; f < MW_MIND_IN_FEATURES; f++) {
                    in[t * MW_MIND_IN_FEATURES + f] = (float)r[f];
                }
            }
            d->net_runs++;
            if (mw_nn_forward(&MW_MODEL_MIND, MW_MODEL_MIND_POOL, in, out, d->net_scratch, MW_DRV_NET_SCRATCH) ==
                    MW_NN_OK && out[MW_MIND_O_LOGVAR] <= MW_DRV_NET_LOGVAR_MAX) {
                const double pm = 1000.0 / (1.0 + exp(-(double)out[MW_MIND_O_LOGIT]));
                d->net_pm = (pm <= 0.0) ? 0 : ((pm >= 1000.0) ? 1000 : (int32_t)lround(pm));
                d->net_ok = 1u;
            }
        }
    }
    return (d->net_ok != 0u && d->net_pm < classical) ? d->net_pm : classical;
}
#endif

/* Age of the held sample at this tick, from the signed (serial-number) difference tick - sample_tick.
 * driver_detd stamps a sample with the newest plant tick, then steps the ticks it missed after a late
 * wake-up, so the sample can be a few ticks AHEAD of the tick being stepped. That sample is fresh:
 * age 0, the same rule as arbiterd's RX_AHEAD_MAX. Before this rule the unsigned difference wrapped
 * to a huge age and the proposal lost INPUT_VALID (finding F1, docs/PHASE5_NOTES.md). A sample more
 * than MW_DRV_AHEAD_MAX ahead is from another world: no usable sample (reported 1,000,000 ms, as before). */
static uint32_t sample_age(const mw_drv_t *d, uint32_t tick)
{
    const uint32_t a = tick - d->sample_tick;              /* mod 2^32 */
    if (d->have_sample == 0u) {
        return MW_AGE_NONE;
    }
    if (a < 0x80000000u) {
        return a;                                          /* at or after the stamp */
    }
    return ((0u - a) <= MW_DRV_AHEAD_MAX) ? 0u : MW_AGE_NONE;   /* ahead by (0 - a) ticks */
}

int mw_drv_step(mw_drv_t *d, uint32_t tick, uint64_t t_ns, const mw_plant_state_t *ps,
                uint32_t cue, uint32_t phase, uint32_t events, uint32_t *probe_started)
{
    const uint32_t synthetic = (d->synth.mode != MW_SYN_LIVE) ? 1u : 0u;
    const uint32_t age = sample_age(d, tick);
    uint32_t fresh = ((d->have_sample != 0u) && (age <= MW_DRIVER_STALE_MS)) ? 1u : 0u;
    const uint32_t k = tick % MW_DRV_RATE_WIN_MS;
    mw_driver_prop_t *p = &d->prop;
    int64_t r;
    (void)events;
    *probe_started = 0u;
    if (synthetic != 0u) {
        mw_synth_step(&d->synth, ps, cue, &d->hw_out, &d->accel_pm);
        fresh = 1u;
    } else {
        d->hw_out = d->hw_live;
        d->accel_pm = 0;
    }
    r = ((int64_t)d->hw_out - d->hw_hist[k]) * 1000 / (int64_t)MW_DRV_RATE_WIN_MS;
    d->rate = (int32_t)((r > MW_HW_RATE_MAX_MRAD_S) ? MW_HW_RATE_MAX_MRAD_S
                      : ((r < -MW_HW_RATE_MAX_MRAD_S) ? -MW_HW_RATE_MAX_MRAD_S : r));
    d->hw_hist[k] = d->hw_out;
    if ((tick % MW_DRV_PROP_MS) != 0u) {
        return 0;
    }
    if (fresh != 0u) {
        d->score_pm = mw_score_update(&d->score, d->hw_out, d->rate, ps);
#ifdef MW_HAS_MIND_NET
        d->score_pm = mind_net_fuse(d, tick, ps, d->score_pm);
#endif
    }
#ifdef MW_HAS_MIND_NET
    else {
        d->net_n = 0u;                                       /* stale input: start a new window */
        d->net_ok = 0u;
    }
#endif
    if (d->probe_on != 0u && phase != MW_PH_NORMAL) {
        d->probe_on = 0u;                                    /* the question started: release */
        d->probe_next = (tick + next_gap(d)) | 1u;
    } else if (d->probe_on == 0u && d->probe_next != 0u && phase == MW_PH_NORMAL &&
               (tick - d->probe_next) < 0x80000000u) {
        d->probe_on = 1u;
        d->probe_count++;
        *probe_started = 1u;
    }
    memset(p, 0, sizeof *p);
    p->hdr.type = MW_MSG_DRIVER_PROP;
    p->hdr.version = MW_WIRE_VERSION;
    p->hdr.seq = ++d->seq;
    p->hdr.t_send_ns = t_ns;
    p->hand_wheel_mrad = d->hw_out;
    p->hand_wheel_rate_mrad_s = d->rate;
    p->accel_pedal_pm = (d->accel_pm > 0) ? ((d->accel_pm < 1000) ? d->accel_pm : 1000) : 0;
    p->brake_pedal_pm = (d->accel_pm < 0) ? ((-d->accel_pm < 1000) ? -d->accel_pm : 1000) : 0;
    p->mind_score_pm = (d->probe_on != 0u) ? 0 : d->score_pm;
    p->flags = ((fresh != 0u) ? MW_DRV_F_INPUT_VALID : 0u) |
               ((mw_score_valid(&d->score) != 0) ? MW_DRV_F_SCORE_VALID : 0u) |
               ((d->eyes_open != 0u) ? MW_DRV_F_EYES_OPEN : 0u) |
               ((d->face_seen != 0u) ? MW_DRV_F_FACE_SEEN : 0u) |
               ((synthetic != 0u) ? MW_DRV_F_SRC_SYNTH : d->src_flag);
    p->sample_age_ms = (synthetic != 0u) ? 0u : ((age > 1000000u) ? 1000000u : age);
    p->host_seq = d->host_seq;
    return 1;
}
