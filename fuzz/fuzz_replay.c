/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: libFuzzer target for the replay loader of the host runner
 * (load_replay() + the run_replay() dispatch in host/sim/mw_hostsim.c).
 * host/ is frozen and load_replay() is static, so this file #includes the UNCHANGED mw_hostsim.c with
 * main renamed; nothing in host/ is edited. Two macros are set around the include: `main` (renamed) and
 * `fprintf` (stderr lines such as "ctl ... rejected" are dropped while fuzzing; MWF_VERBOSE=1 keeps them).
 * Per input (one recording file, read through fmemopen):
 *   1. load_replay(): header (seed, probes, scenario), end marker, rec_step / t_host_ms scheduling
 *   2. a fresh world (mw_sim_init with the loaded seed/scenario/probes, as sim_setup() does, key reused)
 *   3. run_replay()'s loop: every line due at the current step goes through mw_nj_parse() and
 *      apply_wheel()/apply_ctl(), then one do_step(), for at most FZ_REPLAY_STEPS steps; lines left after
 *      the step budget are still parsed and applied (without stepping), so every loaded line is exercised.
 * Properties: no ASan/UBSan report, no abort, the loader returns each line it kept, in file order.
 * The step budget is the only deviation from run_replay() (a recording can schedule 2^64 steps).
 */
#define _GNU_SOURCE 1
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static int fz_verbose = 0;
static int fz_fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    int r;
    if (f == stderr && !fz_verbose) {
        return 0;
    }
    va_start(ap, fmt);
    r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

#define fprintf fz_fprintf
#define main mw_hostsim_main
#include "../host/sim/mw_hostsim.c"
#undef main
#undef fprintf

#include "fz_common.h"

#define FZ_REPLAY_STEPS 256u

static int fz_ready = 0;

static void fz_init_once(void)
{
    if (fz_ready) {
        return;
    }
    fz_verbose = (getenv("MWF_VERBOSE") != NULL);
    for (int i = 0; i < MAX_CLIENTS; i++) {     /* as main(): no clients */
        G.input.c[i].fd = -1;
        G.telem.c[i].fd = -1;
    }
    G.key_det = 1u;
    G.key_seed_set = 1u;
    G.key_seed = 1u;
    key_setup();                                /* once: Ed25519 key derivation is the slow part */
    fz_ready = 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    rline_t *lines = NULL;
    uint64_t end_step = 0u, budget = FZ_REPLAY_STEPS;
    size_t n, i = 0u;
    FILE *f;
    fz_init_once();
    if (size == 0u) {
        return 0;
    }
    f = fmemopen((void *)(uintptr_t)data, size, "r");
    FZ_CHECK(f != NULL, "fmemopen");
    G.seed = 1u;                                /* run_replay()'s defaults before the header */
    G.scenario = MW_SCN_STRAIGHT;
    G.probe_min_ms = 0u;
    G.probe_max_ms = 0u;
    G.synthetic_alert = 0u;
    n = load_replay(f, &lines, &end_step);
    fclose(f);
    FZ_CHECK(n == 0u || lines != NULL, "loader: lines array for n > 0");
    for (size_t k = 0u; k < n; k++) {
        FZ_CHECK(lines[k].text != NULL, "loader: every kept line has text");
        FZ_CHECK(strncmp(lines[k].text, "{\"t\":\"wheel\"", 12u) == 0 || strncmp(lines[k].text, "{\"t\":\"ctl\"", 10u) == 0,
                 "loader keeps only wheel and ctl lines");
    }
    if (end_step == 0u) {
        end_step = (n > 0u) ? lines[n - 1u].step + 1000u : 0u;
    }
    /* sim_setup() without the key derivation (the key is the same for every input) */
    G.started = 0u;
    G.steps = 0u;
    G.events_pub = 0u;
    G.last_src = 0u;
    mw_sim_init(&G.sim, G.scenario, G.seed);
    mw_drv_probes(&G.sim.drv, 0u, G.probe_min_ms, G.probe_max_ms);
    if (G.synthetic_alert) {
        mw_drv_mode(&G.sim.drv, MW_SYN_ALERT, G.seed);
        G.started = 1u;
    }
    mw_evchain_init(&G.chain);
    mw_evchain_set_key(&G.chain, &G.key);
    /* run_replay()'s loop, with a step budget */
    while ((G.steps < end_step || (!G.started && i < n)) && budget > 0u) {
        while (i < n && lines[i].step <= G.steps) {
            mw_nj_wheel_t w;
            mw_nj_ctl_t c;
            const int k = mw_nj_parse(lines[i].text, strlen(lines[i].text), &w, &c);
            if (k == MW_NJ_WHEEL) {
                apply_wheel(&w);
            } else if (k == MW_NJ_CTL) {
                apply_ctl(&c, 0);
            }
            i++;
        }
        if (!G.started) {
            if (i >= n) {
                break;
            }
            G.steps = lines[i].step;
            continue;
        }
        do_step();
        budget--;
    }
    for (; i < n; i++) {                        /* past the budget: parse and apply the rest */
        mw_nj_wheel_t w;
        mw_nj_ctl_t c;
        const int k = mw_nj_parse(lines[i].text, strlen(lines[i].text), &w, &c);
        if (k == MW_NJ_WHEEL) {
            apply_wheel(&w);
        } else if (k == MW_NJ_CTL) {
            apply_ctl(&c, 0);
        }
    }
    for (size_t k = 0u; k < n; k++) {
        free(lines[k].text);
    }
    free(lines);
    return 0;
}
