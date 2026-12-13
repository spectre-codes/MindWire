/* SPDX-License-Identifier: MIT
 * Gate 0: worst gap between consecutive 1 kHz timer pulses on QNX 8.0.
 *
 *   gate0_tick [seconds=10] [priority=65] [cpu_mask=0x1]
 *
 * A SCHED_FIFO thread pinned to cpu_mask waits for a 1 ms periodic timer
 * pulse (timer_create + SIGEV_PULSE + TIMER_PRECISE) and timestamps each one
 * with ClockCycles(). Gaps are computed as signed differences (trap #12) and
 * reported as worst consecutive gap, not as a tick count, because QNX queues
 * missed pulses and a count would hide starvation (trap #36).
 * Results are QEMU/KVM numbers, not bare-metal WCET.
 */
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/syspage.h>

#define PULSE_CODE_TICK   (_PULSE_CODE_MINAVAIL + 1)
#define BUCKET_NS         10000u      /* 10 us histogram buckets */
#define N_BUCKETS         2001u       /* 0 .. 20 ms, last bucket = overflow */

static uint32_t hist[N_BUCKETS];

static uint64_t percentile_ns(uint64_t count, uint32_t permille)
{
    uint64_t target = (count * permille + 999u) / 1000u;
    uint64_t seen = 0u;
    for (uint32_t i = 0u; i < N_BUCKETS; i++) {
        seen += hist[i];
        if (seen >= target) {
            return (uint64_t)(i + 1u) * BUCKET_NS;
        }
    }
    return (uint64_t)N_BUCKETS * BUCKET_NS;
}

int main(int argc, char **argv)
{
    unsigned seconds = (argc > 1) ? (unsigned)strtoul(argv[1], NULL, 0) : 10u;
    int prio = (argc > 2) ? (int)strtol(argv[2], NULL, 0) : 65;
    unsigned mask = (argc > 3) ? (unsigned)strtoul(argv[3], NULL, 0) : 0x1u;
    if ((seconds == 0u) || (seconds > 3600u)) {
        seconds = 10u;
    }

    struct sched_param sp = { .sched_priority = prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != EOK) {
        fprintf(stderr, "pthread_setschedparam(SCHED_FIFO, %d): %s\n", prio, strerror(rc));
        return 1;
    }
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)mask) == -1) {
        perror("ThreadCtl(_NTO_TCTL_RUNMASK)");
        return 1;
    }

    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (chid == -1) {
        perror("ChannelCreate");
        return 1;
    }
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("ConnectAttach");
        return 1;
    }

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, PULSE_CODE_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) {
        perror("timer_create");
        return 1;
    }
    /* Designated initialisers: QNX orders it_value before it_interval (trap #25). */
    struct itimerspec its = {
        .it_value    = { .tv_sec = 0, .tv_nsec = 1000000 },
        .it_interval = { .tv_sec = 0, .tv_nsec = 1000000 },
    };
    if (timer_settime(tid, (int)TIMER_PRECISE, &its, NULL) == -1) {
        perror("timer_settime");
        return 1;
    }

    struct _clockperiod cp;
    memset(&cp, 0, sizeof cp);
    (void)ClockPeriod(CLOCK_REALTIME, NULL, &cp, 0);

    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    const uint64_t wanted = (uint64_t)seconds * 1000u;
    uint64_t n = 0u, worst_ns = 0u, over_1500us = 0u, over_2ms = 0u, negative = 0u;
    uint64_t prev = 0u;

    while (n <= wanted) {
        struct _pulse p;
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) {
            perror("MsgReceivePulse");
            return 1;
        }
        if (p.code != PULSE_CODE_TICK) {
            continue;
        }
        uint64_t now = ClockCycles();
        if (n > 0u) {
            int64_t dc = (int64_t)(now - prev);   /* signed: never trust an unsigned wrap */
            if (dc < 0) {
                negative++;
                dc = 0;
            }
            uint64_t ns = ((uint64_t)dc * 1000000000u) / cps;
            if (ns > worst_ns) {
                worst_ns = ns;
            }
            if (ns > 1500000u) {
                over_1500us++;
            }
            if (ns > 2000000u) {
                over_2ms++;
            }
            uint64_t b = ns / BUCKET_NS;
            hist[(b < (N_BUCKETS - 1u)) ? b : (N_BUCKETS - 1u)]++;
        }
        prev = now;
        n++;
    }

    uint64_t gaps = n - 1u;
    printf("gate0_tick: QNX 1 kHz pulse loop, %u s, SCHED_FIFO %d, cpu mask 0x%x\n", seconds, prio, mask);
    printf("clock period        %" PRIu64 " ns\n", (uint64_t)cp.nsec);
    printf("cycles per second   %" PRIu64 "\n", cps);
    printf("gaps measured       %" PRIu64 "\n", gaps);
    printf("p50 gap   <= %8.3f ms\n", (double)percentile_ns(gaps, 500u) / 1e6);
    printf("p99 gap   <= %8.3f ms\n", (double)percentile_ns(gaps, 990u) / 1e6);
    printf("p99.9 gap <= %8.3f ms\n", (double)percentile_ns(gaps, 999u) / 1e6);
    printf("worst gap    %8.3f ms\n", (double)worst_ns / 1e6);
    printf("gaps > 1.5 ms       %" PRIu64 "\n", over_1500us);
    printf("gaps > 2.0 ms       %" PRIu64 "\n", over_2ms);
    printf("negative deltas     %" PRIu64 "\n", negative);
    printf("note: QEMU/KVM timing includes host jitter; this is not bare-metal WCET.\n");
    return 0;
}
