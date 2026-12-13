/* SPDX-License-Identifier: MIT
 * MINDWIRE hogd (QNX 8.0): fault injection for "cpu_hog_on". One busy thread
 * per CPU at SCHED_FIFO priority 10-14 (default 14, the worst case allowed),
 * uid 1000. The control loops (65, 64), the arbiter's IPC pool (20), io-sock
 * (21), driver_detd (19), supervisord (18), telemetryd (15) and rescue_aid's
 * sporadic normal priority (16) all sit above it; the evidence thread (12)
 * and anything at the default priority 10 (shells, sshd) do not, so hogd
 * stops itself after --seconds as a safety net.
 *
 *   hogd [--prio 10..14] [--cpus MASK] [--seconds N]
 * Owner: Track A.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile uint64_t g_spin[32];

static void *hog(void *arg)
{
    const unsigned cpu = (unsigned)(uintptr_t)arg;
    (void)mw_qx_self_runmask(1u << cpu);
    for (;;) {
        g_spin[cpu]++;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int prio = MW_PRIO_HOG_MAX, seconds = 60, started = 0;
    unsigned cpus = 0xFu;
    pthread_attr_t pa;
    struct sched_param sp;
    mw_qx_init("hogd");
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--prio") == 0 && i + 1 < argc) {
            prio = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--cpus") == 0 && i + 1 < argc) {
            cpus = (unsigned)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            seconds = atoi(argv[++i]);
        } else {
            fprintf(stderr, "usage: hogd [--prio 10..14] [--cpus MASK] [--seconds N]\n");
            return 2;
        }
    }
    prio = (prio < MW_PRIO_HOG_MIN) ? MW_PRIO_HOG_MIN : ((prio > MW_PRIO_HOG_MAX) ? MW_PRIO_HOG_MAX : prio);
    seconds = (seconds < 1) ? 1 : ((seconds > 600) ? 600 : seconds);
    /* the main thread only sleeps and must outrank its own hogs to stop them */
    if (mw_qx_self_sched(SCHED_FIFO, MW_PRIO_SUPERVISOR) != 0) {
        return 1;
    }
    pthread_attr_init(&pa);
    pthread_attr_setdetachstate(&pa, PTHREAD_CREATE_DETACHED);
    pthread_attr_setinheritsched(&pa, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&pa, SCHED_FIFO);
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    pthread_attr_setschedparam(&pa, &sp);
    if (mw_qx_drop((uid_t)MW_UID_AI, 0) != 0) {
        return 1;
    }
    for (unsigned cpu = 0u; cpu < 32u; cpu++) {
        pthread_t tid;
        if ((cpus & (1u << cpu)) == 0u) {
            continue;
        }
        if (pthread_create(&tid, &pa, hog, (void *)(uintptr_t)cpu) == EOK) {
            started++;
        }
    }
    pthread_attr_destroy(&pa);
    mw_qx_log("%d busy threads at SCHED_FIFO %d (cpus 0x%x), uid %d, stopping after %d s", started, prio, cpus,
              (int)getuid(), seconds);
    (void)sleep((unsigned)seconds);
    mw_qx_log("time limit reached, exiting");
    return 0;
}
