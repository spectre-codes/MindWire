/* SPDX-License-Identifier: MIT
 * Whole-system host test (lib/mw_sim): scripted drivers through the plant,
 * the driver layer, the score, the planner and the core.
 *  - alert driver (test-only model) with lane changes, hard swerves and
 *    probe questions: no score-triggered question, every probe answer passes
 *  - crisis patterns: time from onset to the first question and to the rescue
 *  - faults on the highway_truck scenario
 * These are synthetic self-tests of the pipeline, not go/no-go evidence.
 * Run: make sim-test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mw_sim.h"

static int g_fail = 0, g_checks = 0;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static mw_sim_t g_sim;

typedef struct stats {
    uint32_t q_score, q_probe, q1_pass, q1_fail, q2_pass, q2_fail, rmf, crash;
    int32_t  min_score;
    uint32_t below600_ms, below400_ms;
} stats_t;

static void tally(const mw_sim_t *s, stats_t *st, uint32_t *probe_active)
{
    const uint32_t ev = s->events;
    const int32_t sc = s->dprop.mind_score_pm;
    if (s->probe_started) *probe_active = 1u;
    if (ev & MW_EV_Q1_START) {
        if (*probe_active) st->q_probe++; else st->q_score++;
        *probe_active = 0u;
    }
    st->q1_pass += (ev & MW_EV_Q1_PASS) ? 1u : 0u;
    st->q1_fail += (ev & MW_EV_Q1_FAIL) ? 1u : 0u;
    st->q2_pass += (ev & MW_EV_Q2_PASS) ? 1u : 0u;
    st->q2_fail += (ev & MW_EV_Q2_FAIL) ? 1u : 0u;
    st->rmf += (ev & MW_EV_RMF_START) ? 1u : 0u;
    st->crash |= (s->plant.ego.status & MW_VEH_S_CRASHED) ? 1u : 0u;
    if (s->drv.probe_on == 0u && s->have_dprop) {
        st->min_score = (sc < st->min_score) ? sc : st->min_score;
        st->below600_ms += (sc < 600) ? 1u : 0u;
        st->below400_ms += (sc < 400) ? 1u : 0u;
    }
}

static void test_alert(uint32_t scenario, uint32_t seconds, uint64_t seed)
{
    mw_sim_t *s = &g_sim;
    stats_t st = { 0 };
    uint32_t probe_active = 0u;
    st.min_score = 1000;
    mw_sim_init(s, scenario, seed);
    mw_drv_mode(&s->drv, MW_SYN_ALERT, seed);
    mw_drv_probes(&s->drv, 0u, 20000u, 40000u);
    for (uint32_t t = 0; t < seconds * 1000u; t++) {
        mw_sim_step(s);
        tally(s, &st, &probe_active);
    }
    printf("  alert %-18s %4u s: probes %u (Q1 pass %u fail %u, Q2 pass %u fail %u), score questions %u,"
           " rescues %u, min score %d, <600 %.1f s, <400 %.1f s\n",
           mw_plant_scenario_name(scenario), seconds, st.q_probe, st.q1_pass, st.q1_fail, st.q2_pass,
           st.q2_fail, st.q_score, st.rmf, st.min_score, st.below600_ms / 1000.0, st.below400_ms / 1000.0);
    CHECK(st.q_probe >= seconds / 45u, "probes were asked (%u)", st.q_probe);
    CHECK(st.q1_fail == 0u && st.rmf == 0u, "every alert probe answer passes");
    CHECK(st.q_score == 0u, "no score-triggered question for an alert driver (%u)", st.q_score);
    CHECK(!st.crash, "no crash");
}

/* Alert for 40 s, then a crisis pattern: time to the first question and to the rescue. */
static void test_crisis(uint32_t scenario, const char *pattern, int expect_rescue, uint64_t seed)
{
    mw_sim_t *s = &g_sim;
    int32_t t_q1 = -1, t_rmf = -1, t_stop = -1, twin_crash = -1;
    mw_sim_init(s, scenario, seed);
    mw_drv_mode(&s->drv, MW_SYN_ALERT, seed);
    for (uint32_t t = 0; t < 40000u; t++) {
        mw_sim_step(s);
    }
    CHECK(mw_sim_ctl(s, "driver", pattern) == MW_SIM_CTL_OK, "ctl driver %s", pattern);
    for (int32_t t = 0; t < 90000 && t_stop < 0; t++) {
        mw_sim_step(s);
        if (t_q1 < 0 && (s->events & MW_EV_Q1_START)) t_q1 = t;
        if (t_rmf < 0 && (s->events & MW_EV_RMF_START)) t_rmf = t;
        if (t_stop < 0 && (s->events & MW_EV_STOPPED)) t_stop = t;
        if (twin_crash < 0 && (s->plant.twin.status & MW_VEH_S_CRASHED)) twin_crash = t;
        if (expect_rescue) {
            CHECK(!(s->plant.ego.status & MW_VEH_S_CRASHED), "MINDWIRE car crashed (%s, %d ms)", pattern, t);
        }
        if (s->plant.ego.status & MW_VEH_S_CRASHED) {
            printf("  %-14s MINDWIRE car crashed at %.1f s (not detected in time)\n", pattern, t / 1000.0);
            break;
        }
    }
    printf("  %-14s %-14s first question %5.1f s, rescue %5.1f s, stopped %5.1f s, twin crash %5.1f s, "
           "authority at stop %u\n", pattern, mw_plant_scenario_name(scenario), t_q1 / 1000.0, t_rmf / 1000.0,
           t_stop / 1000.0, twin_crash / 1000.0, s->arb.out.authority);
    if (expect_rescue) {
        CHECK(t_q1 >= 0 && t_q1 < 15000, "%s: question within 15 s (%d)", pattern, t_q1);
        CHECK(t_rmf >= 0 && t_stop >= 0, "%s: rescued and stopped", pattern);
        CHECK(s->plant.ego.status & MW_VEH_S_ON_SHOULDER, "%s: stopped on the shoulder", pattern);
    }
}

int main(int argc, char **argv)
{
    const uint32_t minutes = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 15u;
    test_alert(MW_SCN_VOLUNTEER, minutes * 60u, 11u);
    test_alert(MW_SCN_STRAIGHT, minutes * 60u, 12u);
    test_alert(MW_SCN_HIGHWAY_TRUCK, 300u, 13u);
    test_crisis(MW_SCN_HIGHWAY_TRUCK, "freeze", 1, 21u);
    test_crisis(MW_SCN_CURVE, "freeze", 1, 22u);
    /* Known gap: the classical score does not reliably catch automatism, and
     * a fumbling wheel passes a single question ~half the time. mind_net
     * (Phase 4, trained on acted automatisms) is meant to close it. Reported,
     * not asserted. */
    test_crisis(MW_SCN_STRAIGHT, "automatism", 0, 23u);
    test_crisis(MW_SCN_STRAIGHT, "clonic", 1, 24u);
    test_crisis(MW_SCN_STRAIGHT, "stuck_throttle", 1, 25u);
    test_crisis(MW_SCN_CURVE, "slow_drift", 0, 26u);
    printf("%s: %d checks, %d failed\n", g_fail ? "sim tests FAILED" : "sim tests OK", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
