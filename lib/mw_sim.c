/* SPDX-License-Identifier: MIT
 * MINDWIRE: whole-system tick for the host. See lib/mw_sim.h.
 */
#include <string.h>
#include "mw_sim.h"

#define RESPAWN_MS     1500u
#define NAN_MS         1000u
#define LINK_DROP_MS   3000u

static uint32_t sim_rand(mw_sim_t *s)
{
    s->rng ^= s->rng >> 12;
    s->rng ^= s->rng << 25;
    s->rng ^= s->rng >> 27;
    return (uint32_t)((s->rng * 0x2545F4914F6CDD1DULL) >> 32);
}

static uint32_t before(uint32_t now, uint32_t until)
{
    return ((until - now) - 1u < 0x7FFFFFFFu) ? 1u : 0u;      /* now < until, wrap-safe */
}

void mw_sim_init(mw_sim_t *s, uint32_t scenario, uint64_t seed)
{
    memset(s, 0, sizeof *s);
    s->seed = seed;
    s->rng = seed ^ 0xD1B54A32D192ED03ULL;
    s->scenario = scenario;
    mw_plant_init(&s->plant, scenario, seed + 1u);
    mw_drv_init(&s->drv, seed + 2u);
    mw_arb_init(&s->arb, (uint32_t)(seed + 3u));
    mw_planner_init(&s->planner);
    mw_plant_publish(&s->plant, &s->ps);
}

uint32_t mw_sim_rescue_alive(const mw_sim_t *s)
{
    return (s->rescue_dead_until == 0u || !before(s->tick, s->rescue_dead_until)) ? 1u : 0u;
}

void mw_sim_wheel(mw_sim_t *s, int32_t wheel_mrad, uint32_t src_flag, int32_t eyes, int32_t face, uint32_t seq)
{
    if (s->link_drop_until != 0u && before(s->tick, s->link_drop_until)) {
        return;                                    /* link_drop: the host link is down */
    }
    s->input_src = src_flag;
    mw_drv_wheel(&s->drv, s->tick, wheel_mrad, src_flag, eyes, face, seq);
}

int mw_sim_ctl(mw_sim_t *s, const char *cmd, const char *arg)
{
    uint32_t id;
    if (strcmp(cmd, "scenario") == 0) {
        const uint32_t pmin = s->drv.probe_min_ms, pmax = s->drv.probe_max_ms;
        id = mw_plant_scenario_id(arg);
        if (id == 0u) {
            return MW_SIM_CTL_BAD;
        }
        mw_sim_init(s, id, s->seed);
        mw_drv_probes(&s->drv, 0u, pmin, pmax);
        return MW_SIM_CTL_OK;
    }
    if (strcmp(cmd, "driver") == 0) {
        if (strcmp(arg, "live") == 0) {
            mw_drv_mode(&s->drv, MW_SYN_LIVE, 0u);
            return MW_SIM_CTL_OK;
        }
        if (strncmp(arg, "replay:", 7u) == 0) {
            return MW_SIM_CTL_RUNNER;
        }
        id = mw_synth_mode_id(arg);
        if (id == MW_SYN_LIVE) {
            return MW_SIM_CTL_BAD;
        }
        mw_drv_mode(&s->drv, id, s->seed + s->tick);
        return MW_SIM_CTL_OK;
    }
    if (strcmp(cmd, "record") == 0) {
        return MW_SIM_CTL_RUNNER;
    }
    if (strcmp(cmd, "chaos") != 0) {
        return MW_SIM_CTL_BAD;
    }
    if (strcmp(arg, "rescue_kill") == 0) {
        s->rescue_dead_until = (s->tick + RESPAWN_MS) | 1u;    /* supervisord respawns it */
        s->rescue_restarts++;
        s->have_rprop = 0u;
    } else if (strcmp(arg, "rescue_stop") == 0) {
        s->rescue_stopped = 1u;
    } else if (strcmp(arg, "rescue_cont") == 0) {
        s->rescue_stopped = 0u;
    } else if (strcmp(arg, "rescue_nan") == 0) {
        s->nan_until = (s->tick + NAN_MS) | 1u;
    } else if (strcmp(arg, "rescue_hallucinate_gap") == 0) {
        s->planner.hallucinate = 1u;
    } else if (strcmp(arg, "driver_kill") == 0) {
        s->driver_dead_until = (s->tick + RESPAWN_MS) | 1u;
        s->have_dprop = 0u;
    } else if (strcmp(arg, "link_drop") == 0) {
        s->link_drop_until = (s->tick + LINK_DROP_MS) | 1u;
    } else if (strcmp(arg, "cpu_hog_on") == 0 || strcmp(arg, "cpu_hog_off") == 0 ||
               strcmp(arg, "breakout_probe") == 0) {
        return MW_SIM_CTL_NOOP;                    /* QNX-only: priorities and the jail */
    } else {
        return MW_SIM_CTL_BAD;
    }
    return MW_SIM_CTL_OK;
}

void mw_sim_step(mw_sim_t *s)
{
    const uint32_t t = s->tick;
    uint32_t ev_ipc = 0u, probe = 0u, driver_alive, rescue_alive;
    mw_rescue_prop_t rp;

    mw_plant_publish(&s->plant, &s->ps);

    /* driver_detd: 100 Hz proposals, validated by the arbiter's IPC layer */
    driver_alive = (s->driver_dead_until != 0u && before(t, s->driver_dead_until)) ? 0u : 1u;
    if (driver_alive != 0u) {
        s->driver_dead_until = 0u;
        if (mw_drv_step(&s->drv, t, s->plant.t_ns, &s->ps, s->arb.out.cue, s->arb.out.phase,
                        s->arb.events, &probe) != 0) {
            if (mw_validate_driver_prop(&s->drv.prop) == MW_OK) {
                s->dprop = s->drv.prop;
                s->have_dprop = 1u;
                s->dprop_tick = t;
            } else {
                ev_ipc |= MW_EV_PROP_REJECTED;
                s->arb.st.counters[MW_CNT_PROP_REJECTS]++;
            }
        }
    }

    /* rescue_aid: 100 Hz, offset 5 ms from the driver; killed, frozen or garbage on command */
    rescue_alive = mw_sim_rescue_alive(s);
    if (s->rescue_dead_until != 0u && rescue_alive != 0u) {
        s->rescue_dead_until = 0u;                   /* respawned: a fresh process */
        mw_planner_init(&s->planner);
    }
    if (rescue_alive != 0u && s->rescue_stopped == 0u && (t % 10u) == 5u) {
        mw_planner_step(&s->planner, &s->ps, s->arb.out.phase, s->arb.out.lc_countdown_ms, s->plant.t_ns, &rp);
        if (s->nan_until != 0u && before(t, s->nan_until)) {
            rp.road_wheel_urad = INT32_MIN;          /* what a NaN becomes after a bad cast */
            rp.pred_sigma_mm[1] = -1;
        }
        if (mw_validate_rescue_prop(&rp, s->ps.road.n_lanes) == MW_OK) {
            s->rprop = rp;
            s->have_rprop = 1u;
            s->rprop_tick = t;
        } else {
            ev_ipc |= MW_EV_PROP_REJECTED;
            s->arb.st.counters[MW_CNT_PROP_REJECTS]++;
        }
    }
    if (rescue_alive == 0u) {
        s->have_rprop = 0u;
    }

    mw_arb_step(&s->arb, t, sim_rand(s), &s->ps,
                (s->have_dprop != 0u) ? &s->dprop : NULL, t - s->dprop_tick, driver_alive,
                (s->have_rprop != 0u) ? &s->rprop : NULL, t - s->rprop_tick, rescue_alive,
                s->plant.t_ns, &s->act);
    s->events = s->arb.events | ev_ipc;
    s->probe_started = probe;
    if ((s->events & (MW_EV_HANDBACK | MW_EV_STOPPED)) != 0u) {
        s->planner.hallucinate = 0u;                 /* the fault lasts one intervention */
    }
    mw_plant_step(&s->plant, &s->act);
    s->tick++;
}
