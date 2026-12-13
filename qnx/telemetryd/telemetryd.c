/* SPDX-License-Identifier: MIT
 * MINDWIRE telemetryd (QNX 8.0): the host link on TCP 7002.
 *
 *   telemetryd [--port N]
 *
 * Out (docs/telemetry_v1.schema.json, written by lib/mw_ndjson unchanged, so
 * the bridge sees the same bytes as from mw_hostsim):
 *   hello     on connect
 *   state     60 lines per simulated second (plant time); every ~17 ms while
 *             the world holds. World state from the read-only plant grant,
 *             arbiter status from MW_QDCMD_STEER_TELEM, twin checks from
 *             twin.status bits 8-10 (mw_qxwire.h; masked off before writing).
 *   evidence + event  for each record read from /dev/mindwire/evidence
 *   timing    1 Hz: arbiterd's control loop, signed ClockCycles() gaps
 *   proc      one line per process event (start, stop, continue, death,
 *             respawn), drained every 20 ms from supervisord's ring with
 *             MW_QDCMD_CTL_PROCS on /dev/mindwire/ctl (opened O_RDWR; mode
 *             0660). Each line is the whole table after that event. A new
 *             client gets the current table right after hello.
 * In: ctl lines, re-validated here (lib/mw_ndjson) and written to
 *     /dev/mindwire/ctl (supervisord). Anything else is dropped with a log line.
 * Priority 15, CPU 1, uid 1004. Owner: Track A.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "mw_ndjson.h"
#include "mw_plant.h"

#define MAX_CLIENTS     4
#define IN_CAP          16384u
#define OUT_CAP         (1u << 20)
#define LOOP_NS         2000000u        /* 500 Hz service loop */
#define HELD_NS         50000000u
#define HELD_STATE_NS   17000000u
#define PROC_POLL_LOOPS 10u             /* drain process events every 20 ms */
#define BUILD           "mindwire qnx phase4 wire v1"

typedef struct client {
    int    fd;
    int    discard;
    size_t in_len, out_len;
    char   in[IN_CAP];
    char  *out;
} client_t;

static struct {
    mw_qx_plant_t    plant;
    mw_qx_timer_t    timer;
    int              steer_fd, ev_fd, ctl_fd, lfd, port;
    client_t         c[MAX_CLIENTS];
    char             uname_s[257];
    uint32_t         dropped, ctl_ok, ctl_bad;
    mw_nj_proc_ent_t procs[MW_NJ_PROC_N];   /* the table the proc line reports, by MW_NJ_PROC_* */
    uint32_t         proc_known;            /* bit per entry seen */
    uint32_t         proc_dropped;          /* supervisord's ring overflow count, last seen */
} G;

/* ---- proc ---- */

/* the known entries, in MW_NJ_PROC_* order; returns the line length (0 = nothing known) */
static size_t proc_line(char *buf, size_t cap)
{
    mw_nj_proc_ent_t v[MW_NJ_PROC_N];
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < MW_NJ_PROC_N; i++) {
        if ((G.proc_known & (1u << i)) != 0u) {
            v[n++] = G.procs[i];
        }
    }
    return (n > 0u) ? mw_nj_proc(buf, cap, v, n) : 0u;
}

/* ---- Clients ---- */

static void client_close(client_t *c)
{
    if (c->fd >= 0) {
        close(c->fd);
        mw_qx_log("client on %d closed", G.port);
    }
    c->fd = -1;
    c->in_len = 0u;
    c->out_len = 0u;
    c->discard = 0;
}

static void client_send(client_t *c, const char *s, size_t n)
{
    if (c->fd < 0) {
        return;
    }
    if (c->out_len + n > OUT_CAP) {
        mw_qx_log("telemetry client too slow, dropped");
        client_close(c);
        return;
    }
    memcpy(c->out + c->out_len, s, n);
    c->out_len += n;
}

static void client_flush(client_t *c)
{
    while (c->fd >= 0 && c->out_len > 0u) {
        const ssize_t w = send(c->fd, c->out, c->out_len, 0);
        if (w > 0) {
            memmove(c->out, c->out + w, c->out_len - (size_t)w);
            c->out_len -= (size_t)w;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            return;
        } else {
            client_close(c);
        }
    }
}

static void emit(const char *line, size_t n)
{
    if (n == 0u) {
        return;
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_send(&G.c[i], line, n);
    }
}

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
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 4) != 0) {
        mw_qx_log("bind/listen :%d: %s", port, strerror(errno));
        close(fd);
        return -1;
    }
    (void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

/* ---- ctl in ---- */

static void handle_line(const char *line, size_t len)
{
    mw_nj_wheel_t w;
    mw_nj_ctl_t c;
    const int k = mw_nj_parse(line, len, &w, &c);
    if (k == MW_NJ_CTL) {
        if (G.ctl_fd < 0) {
            G.ctl_fd = open(MW_PATH_CTL, O_RDWR);
        }
        if (G.ctl_fd >= 0 && write(G.ctl_fd, line, len) == (ssize_t)len) {
            G.ctl_ok++;
        } else {
            G.ctl_bad++;
            mw_qx_log("ctl %s %s rejected by supervisord: %s", c.cmd, c.arg, strerror(errno));
        }
    } else if (len > 0u) {
        G.dropped++;
        mw_qx_log(":%d dropped a line (%s): %.120s", G.port,
                  (k == MW_NJ_ERR_SYNTAX) ? "syntax" : (k == MW_NJ_ERR_TYPE || k > 0) ? "wrong port" : "schema",
                  line);
    }
}

static void poll_clients(void)
{
    for (;;) {
        char hello[512];
        int one = 1, slot = -1;
        const int fd = accept(G.lfd, NULL, NULL);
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
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        G.c[slot].fd = fd;
        G.c[slot].in_len = 0u;
        G.c[slot].out_len = 0u;
        G.c[slot].discard = 0;
        mw_qx_log("client on %d", G.port);
        client_send(&G.c[slot], hello, mw_nj_hello(hello, sizeof hello, G.uname_s, BUILD));
        {
            char pl[MW_NJ_LINE_MAX];
            client_send(&G.c[slot], pl, proc_line(pl, sizeof pl));
        }
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_t *c = &G.c[i];
        while (c->fd >= 0) {
            const ssize_t r = recv(c->fd, c->in + c->in_len, IN_CAP - c->in_len, 0);
            size_t start = 0u;
            if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                client_close(c);
                break;
            }
            if (r < 0) {
                break;
            }
            c->in_len += (size_t)r;
            for (size_t k = 0u; k < c->in_len; k++) {
                if (c->in[k] == '\n') {
                    c->in[k] = '\0';
                    if (!c->discard) {
                        handle_line(c->in + start, k - start);
                    }
                    c->discard = 0;
                    start = k + 1u;
                }
            }
            memmove(c->in, c->in + start, c->in_len - start);
            c->in_len -= start;
            if (c->in_len > MW_NJ_LINE_MAX) {
                c->discard = 1;
                c->in_len = 0u;
            }
        }
    }
}

/* ---- Out ---- */

/* Process events from supervisord: one proc line per event, oldest first. EAGAIN
 * (supervisord busy with its table) and "nothing new" both just wait for the next poll. */
static void pump_procs(void)
{
    mw_qx_procs_t r;
    char line[MW_NJ_LINE_MAX];
    for (int rounds = 0; rounds < 4 && G.ctl_fd >= 0; rounds++) {
        memset(&r, 0, sizeof r);
        if (devctl(G.ctl_fd, MW_QDCMD_CTL_PROCS, &r, sizeof r, NULL) != EOK || r.n > MW_QX_PROC_MAX) {
            return;
        }
        if (r.dropped != G.proc_dropped) {
            mw_qx_log("supervisord dropped %u process events (ring full); the table catches up on the next ones",
                      r.dropped - G.proc_dropped);
            G.proc_dropped = r.dropped;
        }
        for (uint32_t i = 0u; i < r.n; i++) {
            const mw_qx_proc_ev_t *e = &r.ev[i];
            if (e->name >= MW_NJ_PROC_N || e->state >= MW_NJ_PST_N) {
                continue;
            }
            G.procs[e->name].name = e->name;
            G.procs[e->name].pid = e->pid;
            G.procs[e->name].state = e->state;
            G.procs[e->name].restarts = e->restarts;
            G.proc_known |= 1u << e->name;
            emit(line, proc_line(line, sizeof line));
        }
        if (r.pending == 0u) {
            return;
        }
    }
}

static void pump_evidence(void)
{
    mw_evidence_t rec[16];
    char line[MW_NJ_LINE_MAX];
    for (;;) {
        const ssize_t r = read(G.ev_fd, rec, sizeof rec);
        size_t n;
        if (r <= 0) {
            return;
        }
        n = (size_t)r / sizeof rec[0];
        for (size_t i = 0u; i < n; i++) {
            emit(line, mw_nj_evidence(line, sizeof line, &rec[i]));
            emit(line, mw_nj_event(line, sizeof line, rec[i].tick, rec[i].event, rec[i].v, (int64_t)rec[i].index));
        }
        if (n < sizeof rec / sizeof rec[0]) {
            return;
        }
    }
}

static const char *src_name(uint32_t f)
{
    return (f == MW_DRV_F_SRC_PHONE) ? "phone" : (f == MW_DRV_F_SRC_MOUSE) ? "mouse"
         : (f == MW_DRV_F_SRC_REPLAY) ? "replay" : "none";
}

static int emit_state(mw_plant_state_t *ps, mw_qx_telem_t *t)
{
    char line[MW_NJ_LINE_MAX];
    uint32_t twin, age;
    if (devctl(G.steer_fd, MW_QDCMD_STEER_TELEM, t, sizeof *t, NULL) != EOK) {
        return 0;
    }
    twin = mw_qx_twin_unpack(ps->twin.status);
    ps->twin.status &= MW_QX_VEH_S_KNOWN;                     /* exactly the bits mw_hostsim sends */
    if (t->drv_flags == 0u) {
        age = 1000000u;
    } else {
        const uint64_t a = (uint64_t)t->drv_sample_age_ms + t->st.driver_age_ms;
        age = (a > 1000000u) ? 1000000u : (uint32_t)a;
    }
    emit(line, mw_nj_state(line, sizeof line, ps, &t->st, twin, mw_plant_scenario_name(ps->scenario),
                           src_name(t->drv_src_last), age, (t->drv_flags & MW_DRV_F_SRC_SYNTH) != 0u));
    return 1;
}

static void loop(void)
{
    uint64_t last_tick_ns = 0u, last_state_ns = 0u, next_timing_ns = 0u, loops = 0u;
    uint32_t last_tick = 0xFFFFFFFFu, last_slot = 0xFFFFFFFFu;
    mw_qx_telem_t t;
    char line[512];
    memset(&t, 0, sizeof t);
    for (;;) {
        mw_plant_state_t ps;
        uint64_t now;
        if (mw_qx_timer_wait(&G.timer) != 0) {
            mw_qx_log("timer: %s", strerror(errno));
            exit(1);
        }
        now = mw_qx_now_ns();
        poll_clients();
        pump_evidence();
        if (loops % PROC_POLL_LOOPS == 0u) {
            pump_procs();
        }
        if (mw_qx_plant_read(&G.plant, &ps) != 0) {
            const uint32_t slot = (uint32_t)(((uint64_t)ps.tick * 60u) / 1000u);
            if (ps.tick != last_tick) {
                last_tick = ps.tick;
                last_tick_ns = now;
            }
            if (now - last_tick_ns <= HELD_NS) {
                if (slot != last_slot && emit_state(&ps, &t) != 0) {          /* 60 Hz in plant time */
                    last_slot = slot;
                    last_state_ns = now;
                }
            } else if (now - last_state_ns >= HELD_STATE_NS && emit_state(&ps, &t) != 0) {
                last_slot = slot;                                            /* the held world, for the UI */
                last_state_ns = now;
            }
        }
        if (now >= next_timing_ns) {
            next_timing_ns = now + 1000000000u;
            if (devctl(G.steer_fd, MW_QDCMD_STEER_TELEM, &t, sizeof t, NULL) == EOK) {
                emit(line, mw_nj_timing(line, sizeof line, t.st.ticks_total, t.st.ticks_late, t.st.tick_gap_worst_ns,
                                        t.st.tick_gap_p99_ns));
            }
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            client_flush(&G.c[i]);
        }
        if (++loops % 30000u == 0u) {
            mw_qx_log("lines dropped %u, ctl forwarded %u, ctl rejected %u; arbiter: evidence %u, queue drops %u",
                      G.dropped, G.ctl_ok, G.ctl_bad, t.ev_published, t.ev_dropped);
        }
    }
}

int main(int argc, char **argv)
{
    struct utsname u;
    mw_qx_init("telemetryd");
    G.port = MW_PORT_TELEM;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            G.port = atoi(argv[++i]);
        } else {
            fprintf(stderr, "usage: telemetryd [--port N]\n");
            return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    G.ctl_fd = -1;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        G.c[i].fd = -1;
        G.c[i].out = malloc(OUT_CAP);
        if (G.c[i].out == NULL) {
            mw_qx_log("malloc");
            return 1;
        }
    }
    if (uname(&u) == 0) {
        /* schema: uname maxLength 256; each part capped so the line always fits */
        snprintf(G.uname_s, sizeof G.uname_s, "%.40s %.40s %.40s %.60s %.20s", u.sysname, u.nodename, u.release,
                 u.version, u.machine);
    }
    if (mw_qx_self_runmask(MW_CPU_SERVICE) != 0 || mw_qx_self_sched(SCHED_FIFO, MW_PRIO_TELEM) != 0 ||
        mw_qx_timer_start(&G.timer, LOOP_NS, MW_PRIO_TELEM, 0u) != 0 ||
        mw_qx_drop((uid_t)MW_UID_TELEM, 0) != 0) {
        mw_qx_log("setup failed");
        return 1;
    }
    if (mw_qx_plant_open(&G.plant, 5000) != 0) {
        return 1;
    }
    G.steer_fd = mw_qx_open_retry(MW_PATH_STEER, O_RDONLY, 5000);
    G.ev_fd = mw_qx_open_retry(MW_PATH_EVIDENCE, O_RDONLY, 5000);
    G.ctl_fd = mw_qx_open_retry(MW_PATH_CTL, O_RDWR, 5000);
    if (G.steer_fd < 0 || G.ev_fd < 0) {
        mw_qx_log("open steer/evidence: %s", strerror(errno));
        return 1;
    }
    if (G.ctl_fd < 0) {
        mw_qx_log("open(%s): %s (ctl lines will be retried)", MW_PATH_CTL, strerror(errno));
    }
    G.lfd = listen_on(G.port);
    if (G.lfd < 0) {
        return 1;
    }
    mw_qx_log("telemetry + ctl on :%d; %s; prio %d cpu 1; uid %d", G.port, G.uname_s, MW_PRIO_TELEM, (int)getuid());
    loop();
    return 0;
}
