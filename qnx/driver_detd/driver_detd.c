/* SPDX-License-Identifier: MIT
 * MINDWIRE driver_detd (QNX 8.0): the driver's side of the steering service.
 *
 *   driver_detd [--port N] [--probes MIN_S-MAX_S] [--seed N]
 *
 * TCP 7001 receives wheel NDJSON from the host bridge (lib/mw_ndjson, strict
 * parser; nothing is ever sent back). The driver layer (lib/mw_driver: sample
 * hold, rate filter, advisory score, scripted patterns, probes) steps once per
 * plant tick, reading the world state through a read-only grant, and sends a
 * driver proposal to arbiterd every 10 ms (MW_DCMD_STEER_DRIVER).
 *
 * The first wheel sample (or a scripted pattern) in a held world: step once
 * at the held tick, send that proposal, then ask plantd to run, so the core
 * never starts on a world without driver input (that would be lost input).
 *
 * supervisord drives faults with signals only:
 *   SIGRTMIN+0 value = MW_SYN_* mode (0 = live input)
 *   SIGRTMIN+1 value = ms to ignore the host link (link_drop)
 * Priority 19, CPU 2, uid 1001. Owner: Track A.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "mw_driver.h"
#include "mw_ndjson.h"
#include "mw_plant.h"
#include "mw_synth.h"

#define MAX_CLIENTS    4
#define IN_CAP         16384u
#define SOCK_POLL_MS   2u
#define HELD_NS        50000000u        /* world tick unchanged this long = held */
#define RUN_RETRY_NS   100000000u
#define STEP_CATCHUP   20u

typedef struct client {
    int    fd;
    int    discard;
    size_t len;
    char   in[IN_CAP];
} client_t;

static struct {
    mw_drv_t         drv;
    mw_qx_plant_t    plant;
    mw_plant_state_t ps;
    mw_qx_timer_t    timer;
    mw_qx_gap_t      gap;
    sigset_t         sigs;
    int              steer_fd;
    int              lfd;
    int              port;
    client_t         c[MAX_CLIENTS];
    uint64_t         seed;
    uint64_t         link_drop_until_ns;
    uint64_t         tick_change_ns;
    uint64_t         last_run_ns;
    uint32_t         probe_min_ms, probe_max_ms, probes_forced;
    uint32_t         stepped, stepped_tick;
    uint32_t         cue, phase, events;
    uint32_t         dropped, rejected;
} G;

static int synthetic(void)
{
    return G.drv.synth.mode != MW_SYN_LIVE;
}

/* ---- Host link ---- */

static int listen_on(int port)
{
    struct sockaddr_in a;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        mw_qx_log("socket: %s", strerror(errno));
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);           /* QEMU user networking forwards to the guest address */
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 4) != 0) {
        mw_qx_log("bind/listen :%d: %s", port, strerror(errno));
        close(fd);
        return -1;
    }
    (void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

static void client_close(client_t *c)
{
    if (c->fd >= 0) {
        close(c->fd);
        mw_qx_log("client on %d closed", G.port);
    }
    c->fd = -1;
    c->len = 0u;
    c->discard = 0;
}

static void handle_line(const char *line, size_t len, uint32_t *got)
{
    mw_nj_wheel_t w;
    mw_nj_ctl_t c;
    const int k = mw_nj_parse(line, len, &w, &c);
    if (k == MW_NJ_WHEEL) {
        if (mw_qx_now_ns() < G.link_drop_until_ns) {
            return;                                /* link_drop: the host link is "down" */
        }
        mw_drv_wheel(&G.drv, G.ps.tick, w.wheel_mrad, w.src_flag, w.eyes_open, w.face, w.seq);
        *got = 1u;
    } else if (len > 0u) {
        G.dropped++;
        mw_qx_log(":%d dropped a line (%s): %.120s", G.port,
                  (k == MW_NJ_ERR_SYNTAX) ? "syntax" : (k == MW_NJ_ERR_TYPE || k > 0) ? "wrong port" : "schema",
                  line);
    }
}

static uint32_t poll_link(void)
{
    uint32_t got = 0u;
    for (;;) {                                     /* accept */
        int fd = accept(G.lfd, NULL, NULL), slot = -1;
        if (fd < 0) {
            break;
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            slot = (slot < 0 && G.c[i].fd < 0) ? i : slot;
        }
        if (slot < 0) {
            close(fd);
            continue;
        }
        (void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        G.c[slot].fd = fd;
        G.c[slot].len = 0u;
        G.c[slot].discard = 0;
        mw_qx_log("client on %d", G.port);
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {        /* complete lines */
        client_t *c = &G.c[i];
        while (c->fd >= 0) {
            const ssize_t r = recv(c->fd, c->in + c->len, IN_CAP - c->len, 0);
            size_t start = 0u;
            if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                client_close(c);
                break;
            }
            if (r < 0) {
                break;
            }
            c->len += (size_t)r;
            for (size_t k = 0u; k < c->len; k++) {
                if (c->in[k] == '\n') {
                    c->in[k] = '\0';
                    if (!c->discard) {
                        handle_line(c->in + start, k - start, &got);
                    }
                    c->discard = 0;
                    start = k + 1u;
                }
            }
            memmove(c->in, c->in + start, c->len - start);
            c->len -= start;
            if (c->len > MW_NJ_LINE_MAX) {           /* over-long line: drop it up to its newline */
                c->discard = 1;
                c->len = 0u;
            }
        }
    }
    return got;
}

/* ---- Signals from supervisord (polled, never async) ---- */

static void poll_signals(void)
{
    const struct timespec zero = { 0, 0 };
    siginfo_t si;
    while (sigtimedwait(&G.sigs, &si, &zero) > 0) {
        const int off = si.si_signo - SIGRTMIN;
        const int val = si.si_value.sival_int;
        if (off == MW_QX_SIGOFF_DRIVER_MODE) {
            const uint32_t mode = (val > 0 && val <= (int)MW_SYN_STUCK_THROTTLE) ? (uint32_t)val : MW_SYN_LIVE;
            mw_drv_mode(&G.drv, mode, G.seed + G.ps.tick);
            mw_qx_log("driver mode %s%s", mw_synth_mode_name(mode), (mode != MW_SYN_LIVE) ? " (synthetic)" : "");
        } else if (off == MW_QX_SIGOFF_LINK_DROP) {
            const uint32_t ms = (val > 0 && val < 60000) ? (uint32_t)val : MW_QX_LINK_DROP_MS;
            G.link_drop_until_ns = mw_qx_now_ns() + (uint64_t)ms * 1000000u;
            mw_qx_log("link_drop %u ms", ms);
        }
    }
}

/* ---- Proposals ---- */

static void send_proposal(void)
{
    mw_status_t st;
    int rc = devctl(G.steer_fd, MW_DCMD_STEER_DRIVER, &G.drv.prop, sizeof G.drv.prop, NULL);
    if (rc != EOK && G.rejected++ % 100u == 0u) {
        mw_qx_log("driver proposal: %s", strerror(rc));
    }
    /* the core's cue and phase for the next steps (probes, the test-only alert model) */
    if (devctl(G.steer_fd, MW_DCMD_STEER_STATUS, &st, sizeof st, NULL) == EOK) {
        G.cue = st.cue;
        G.phase = st.phase;
        G.events = st.events;
    }
}

/* A new world (scenario reset, or this process just started). The driver
 * layer starts afresh, but keeps its input mode: supervisord orders modes
 * by signal (FIFO), "scenario" queues "live" first as mw_sim_ctl() does,
 * so it does not matter whether a mode arrives before or after the reset
 * is seen here; after a driver_kill respawn supervisord re-sends it. */
static void world_reset(void)
{
    const uint32_t mode = G.drv.synth.mode;
    mw_drv_init(&G.drv, G.seed ^ G.ps.tick);
    if (mode != MW_SYN_LIVE) {
        mw_drv_mode(&G.drv, mode, G.seed + G.ps.tick);
    }
    if (G.probes_forced != 0u || G.ps.scenario == MW_SCN_VOLUNTEER) {
        const uint32_t lo = (G.probes_forced != 0u) ? G.probe_min_ms : 20000u;
        const uint32_t hi = (G.probes_forced != 0u) ? G.probe_max_ms : 40000u;
        mw_drv_probes(&G.drv, G.ps.tick, lo, hi);
    }
    G.stepped = 0u;
    G.cue = MW_CUE_NONE;
    G.phase = MW_PH_NORMAL;
    G.events = 0u;
}

static void loop(void)
{
    uint32_t have_ps = 0u, last_tick = 0u, last_scn = 0u;
    uint64_t loops = 0u;
    for (;;) {
        mw_plant_state_t ps;
        uint32_t got = 0u, built = 0u, probe = 0u;
        uint64_t now;
        if (mw_qx_timer_wait(&G.timer) != 0) {
            mw_qx_log("timer: %s", strerror(errno));
            exit(1);
        }
        mw_qx_gap_tick(&G.gap);
        now = mw_qx_now_ns();
        poll_signals();
        if (mw_qx_plant_read(&G.plant, &ps) != 0) {
            G.ps = ps;
        } else if (have_ps == 0u) {
            continue;
        }
        if (have_ps == 0u || G.ps.tick < last_tick || G.ps.scenario != last_scn) {
            if (have_ps != 0u) {
                mw_qx_log("world reset (%s)", mw_plant_scenario_name(G.ps.scenario));
            }
            have_ps = 1u;
            world_reset();
            G.tick_change_ns = now;
        } else if (G.ps.tick != last_tick) {
            G.tick_change_ns = now;
        }
        last_tick = G.ps.tick;
        last_scn = G.ps.scenario;
        if (loops++ % SOCK_POLL_MS == 0u) {
            got = poll_link();
        }
        if (G.stepped == 0u) {
            /* held or fresh world: one step at this tick once there is input */
            if (G.drv.have_sample != 0u || synthetic()) {
                built = (uint32_t)mw_drv_step(&G.drv, G.ps.tick, G.ps.t_ns, &G.ps, G.cue, G.phase, G.events, &probe);
                G.stepped = 1u;
                G.stepped_tick = G.ps.tick;
            }
        } else if (G.ps.tick != G.stepped_tick) {
            uint32_t n = G.ps.tick - G.stepped_tick;
            n = (n > STEP_CATCHUP) ? STEP_CATCHUP : n;
            for (uint32_t t = G.ps.tick - n + 1u; t != G.ps.tick + 1u; t++) {
                built |= (uint32_t)mw_drv_step(&G.drv, t, G.ps.t_ns, &G.ps, G.cue, G.phase, G.events, &probe);
            }
            G.stepped_tick = G.ps.tick;
        }
        if (probe != 0u) {
            mw_qx_log("probe question %u", G.drv.probe_count);
        }
        if (built != 0u) {
            send_proposal();
        }
        /* a held world with a driver: ask plantd to run (after the proposal above) */
        if (G.stepped != 0u && (got != 0u || synthetic()) && now - G.tick_change_ns > HELD_NS &&
            now - G.last_run_ns > RUN_RETRY_NS) {
            G.last_run_ns = now;
            if (devctl(G.plant.fd, MW_QDCMD_PLANT_RUN, NULL, 0, NULL) == EOK) {
                mw_qx_log("run requested at tick %u (%s)", G.ps.tick, synthetic() ? "scripted pattern" : "first input");
            }
        }
        if (loops % 10000u == 0u) {
            mw_qx_log("1 kHz loop: worst gap %.3f ms, >2 ms %llu; lines dropped %u, proposals refused %u",
                      (double)G.gap.worst_ns / 1e6, (unsigned long long)G.gap.late, G.dropped, G.rejected);
        }
    }
}

static void usage(void)
{
    fprintf(stderr, "usage: driver_detd [--port N] [--probes MIN_S-MAX_S] [--seed N]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    mw_qx_init("driver_detd");
    G.port = MW_PORT_INPUT;
    G.seed = mw_qx_now_ns();
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            G.port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--probes") == 0 && i + 1 < argc) {
            unsigned lo = 0u, hi = 0u;
            if (sscanf(argv[++i], "%u-%u", &lo, &hi) != 2 || lo == 0u || hi < lo) {
                usage();
            }
            G.probe_min_ms = lo * 1000u;
            G.probe_max_ms = hi * 1000u;
            G.probes_forced = 1u;
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            G.seed = strtoull(argv[++i], NULL, 0);
        } else {
            usage();
        }
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        G.c[i].fd = -1;
    }
    signal(SIGPIPE, SIG_IGN);
    sigemptyset(&G.sigs);
    sigaddset(&G.sigs, SIGRTMIN + MW_QX_SIGOFF_DRIVER_MODE);
    sigaddset(&G.sigs, SIGRTMIN + MW_QX_SIGOFF_LINK_DROP);
    if (pthread_sigmask(SIG_BLOCK, &G.sigs, NULL) != EOK) {
        mw_qx_log("pthread_sigmask failed");
        return 1;
    }
    mw_drv_init(&G.drv, G.seed);
    if (mw_qx_self_runmask(MW_CPU_DRIVER) != 0 || mw_qx_self_sched(SCHED_FIFO, MW_PRIO_DRIVER) != 0 ||
        mw_qx_timer_start(&G.timer, MW_TICK_NS, MW_PRIO_DRIVER, 0u) != 0 ||
        mw_qx_drop((uid_t)MW_UID_DRIVER, 0) != 0) {
        mw_qx_log("setup failed");
        return 1;
    }
    if (mw_qx_plant_open(&G.plant, 5000) != 0) {
        return 1;
    }
    G.steer_fd = mw_qx_open_retry(MW_PATH_STEER, O_RDWR, 5000);
    if (G.steer_fd < 0) {
        mw_qx_log("open(%s): %s", MW_PATH_STEER, strerror(errno));
        return 1;
    }
    G.lfd = listen_on(G.port);
    if (G.lfd < 0) {
        return 1;
    }
    mw_qx_gap_init(&G.gap);
    mw_qx_log("wheel input on :%d; prio %d cpu 2; uid %d", G.port, MW_PRIO_DRIVER, (int)getuid());
    loop();
    return 0;
}
