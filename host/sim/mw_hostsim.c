/* SPDX-License-Identifier: MIT
 * MINDWIRE host sim runner (Linux). Runs the whole Phase 3 system in one
 * process at 1 kHz (lib/mw_sim: plant, driver layer, rescue planner, core)
 * and speaks the same TCP NDJSON as the QNX target:
 *   127.0.0.1:7001  in : wheel lines            (driver_detd's port)
 *   127.0.0.1:7002  out: hello, state (60 Hz), event, timing (1 Hz), evidence
 *                   in : ctl lines              (telemetryd's port)
 * per docs/telemetry_v1.schema.json, so the bridge can switch between this
 * runner and QEMU without changes.
 *
 *   mw_hostsim [--scenario NAME] [--seed N] [--probes MIN_S-MAX_S] [--record NAME]
 *              [--duration S] [--synthetic-alert] [--fast] [--telemetry-out FILE]
 *   mw_hostsim --replay FILE --out FILE [--telemetry-out FILE]
 *   either form: [--key-seed N]
 *
 * Evidence records are signed with Ed25519 (lib/mw_sha512, Monocypher 4.0.3).
 * The key comes from /dev/urandom, except with --key-seed N or under --replay
 * (default: the recording's seed), where it is a deterministic TEST key, so a
 * replayed --telemetry-out is byte-identical too. The public key is printed on
 * stderr and written as 64 hex digits next to every recording and
 * --telemetry-out file (NAME.pub); the hello line has no field for it.
 *
 * The world holds still until the first wheel sample (or --synthetic-alert).
 * Recordings (recordings/NAME_YYYYmmdd_HHMMSS.jsonl) log every wheel and ctl
 * line with the step it was applied at, so --replay reproduces a session bit
 * for bit. Timing in "timing" lines is the Linux host loop, not QNX.
 * Owner: Track A.
 */
#define _GNU_SOURCE 1
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "mw_sim.h"
#include "mw_ndjson.h"
#include "mw_sha512.h"

#define MAX_CLIENTS   4
#define IN_CAP        16384u
#define OUT_CAP       (1u << 20)
#define HIST_N        2001u            /* 10 us buckets, 0..20 ms */
#define SAMPLE_MS     50u              /* recording samples at 20 Hz */
#define BUILD         "mw_hostsim phase2 wire v1"

typedef struct client {
    int    fd;
    int    discard;                    /* dropping an over-long line */
    size_t in_len, out_len;
    char   in[IN_CAP];
    char  *out;
} client_t;

typedef struct port {
    int      lfd;
    int      is_telem;
    int      port;                          /* for log lines (7001/7002 or --port-input/--port-telem) */
    int      pad_;
    client_t c[MAX_CLIENTS];
} port_t;

static struct {
    mw_sim_t      sim;
    mw_evchain_t  chain;
    port_t        input, telem;
    FILE         *rec, *tel_out, *replay_in;
    char          rec_path[512];
    char          uname_s[256];
    uint64_t      seed;
    uint64_t      steps;               /* sim steps since start (monotonic across scenario resets) */
    uint32_t      scenario;
    uint32_t      probe_min_ms, probe_max_ms;
    uint32_t      duration_ms;
    uint32_t      started;
    uint32_t      synthetic_alert;
    uint32_t      fast;
    uint32_t      events_pub;          /* events since the last state publish */
    uint32_t      probe_active;
    uint32_t      last_src;            /* MW_DRV_F_SRC_* of the last wheel line */
    uint64_t      ticks_total, ticks_late, gap_worst_ns;
    uint64_t      hist[HIST_N];
    char          rec_name[40];
    mw_evkey_t    key;                 /* evidence signing key (wiped at exit) */
    uint64_t      key_seed;
    uint32_t      key_det;             /* 1 = deterministic test key from key_seed */
    uint32_t      key_seed_set;
} G;

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void die(const char *what)
{
    perror(what);
    exit(2);
}

/* ---- Evidence key ---- */

/* 32 bytes from /dev/urandom; short reads and EINTR retried. 0 ok, -1 fail. */
static int urandom32(uint8_t out[32])
{
    size_t got = 0u;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    while (got < 32u) {
        const ssize_t r = read(fd, out + got, 32u - got);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            close(fd);
            return -1;
        }
        got += (size_t)r;
    }
    close(fd);
    return 0;
}

static void key_setup(void)
{
    uint8_t seed[64];
    char hex[2u * MW_ED25519_PK_LEN + 1u];
    if (G.key_det) {
        /* TEST key: SHA-512("MINDWIRE mw_hostsim TEST evidence key v1" || le64(key_seed)), first 32 bytes */
        static const char tag[] = "MINDWIRE mw_hostsim TEST evidence key v1";
        uint8_t le[8];
        mw_sha512_t c;
        for (int i = 0; i < 8; i++) {
            le[i] = (uint8_t)(G.key_seed >> (8 * i));
        }
        mw_sha512_init(&c);
        mw_sha512_update(&c, tag, sizeof tag - 1u);
        mw_sha512_update(&c, le, sizeof le);
        mw_sha512_final(&c, seed);
    } else if (urandom32(seed) != 0) {
        die("/dev/urandom (evidence key)");     /* fail closed: no unsigned or weakly keyed evidence */
    }
    mw_evkey_from_seed(&G.key, seed);           /* wipes the first 32 bytes */
    crypto_wipe(seed, sizeof seed);
    mw_hex(G.key.pk, MW_ED25519_PK_LEN, hex);
    fprintf(stderr, "mw_hostsim: evidence key %s (%s", hex, G.key_det ? "deterministic TEST key, key seed " : "/dev/urandom");
    if (G.key_det) {
        fprintf(stderr, "%llu", (unsigned long long)G.key_seed);
    }
    fprintf(stderr, ")\n");
}

/* NAME.pub next to a recording or telemetry file: the public key, 64 hex digits */
static void write_pub(const char *path)
{
    char pub[600], hex[2u * MW_ED25519_PK_LEN + 1u];
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    const int stem = (dot != NULL && (slash == NULL || dot > slash) && strcmp(dot, ".jsonl") == 0)
                   ? (int)(dot - path) : (int)strlen(path);
    FILE *f;
    snprintf(pub, sizeof pub, "%.*s.pub", stem, path);
    f = fopen(pub, "w");
    if (f == NULL) {
        perror(pub);
        return;
    }
    mw_hex(G.key.pk, MW_ED25519_PK_LEN, hex);
    fprintf(f, "%s\n", hex);
    fclose(f);
    fprintf(stderr, "mw_hostsim: public key in %s\n", pub);
}

/* ---- Recording ---- */

static void rec_line(const char *fmt, ...)
{
    va_list ap;
    if (G.rec == NULL) {
        return;
    }
    va_start(ap, fmt);
    vfprintf(G.rec, fmt, ap);
    va_end(ap);
    fputc('\n', G.rec);
}

static void rec_open(const char *name)
{
    char ts[32];
    time_t now = time(NULL);
    struct tm tmv;
    if (G.rec != NULL) {
        return;
    }
    (void)mkdir("recordings", 0755);
    localtime_r(&now, &tmv);
    strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", &tmv);
    snprintf(G.rec_path, sizeof G.rec_path, "recordings/%s_%s.jsonl", name, ts);
    G.rec = fopen(G.rec_path, "w");
    if (G.rec == NULL) {
        perror(G.rec_path);
        return;
    }
    strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%S%z", &tmv);
    rec_line("{\"t\":\"rec\",\"v\":1,\"kind\":\"header\",\"build\":\"%s\",\"started\":\"%s\",\"seed\":%llu,"
             "\"scenario\":\"%s\",\"probes_ms\":[%u,%u],\"synthetic_alert\":%s,\"step\":%llu,"
             "\"sample_ms\":%u,\"sample_fields\":[\"phase\",\"authority\",\"cue\",\"score_pm\",\"core_score_pm\","
             "\"d_mm\",\"lane_off_mm\",\"speed_mm_s\",\"hw_mrad\",\"hw_rate_mrad_s\",\"lat_accel_mm_s2\","
             "\"heading_urad\",\"probe\",\"synth_mode\",\"input_ok\",\"lane\"]}",
             BUILD, ts, (unsigned long long)G.seed, mw_plant_scenario_name(G.sim.scenario),
             G.probe_min_ms, G.probe_max_ms, G.synthetic_alert ? "true" : "false",
             (unsigned long long)G.steps, SAMPLE_MS);
    fprintf(stderr, "mw_hostsim: recording to %s\n", G.rec_path);
    write_pub(G.rec_path);
}

static void rec_close(void)
{
    if (G.rec != NULL) {
        rec_line("{\"t\":\"rec\",\"kind\":\"end\",\"step\":%llu}", (unsigned long long)G.steps);
        fclose(G.rec);
        G.rec = NULL;
        fprintf(stderr, "mw_hostsim: saved %s\n", G.rec_path);
    }
}

/* ---- TCP ports (127.0.0.1 only, non-blocking, polled once per tick) ---- */

static int listen_on(int port)
{
    struct sockaddr_in a;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        die("socket");
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        fprintf(stderr, "mw_hostsim: cannot bind 127.0.0.1:%d (%s). Is QEMU's hostfwd or another runner using it?\n",
                port, strerror(errno));
        exit(2);
    }
    if (listen(fd, 4) != 0) {
        die("listen");
    }
    return fd;
}

static void client_close(client_t *c)
{
    if (c->fd >= 0) {
        close(c->fd);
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
        fprintf(stderr, "mw_hostsim: telemetry client too slow, dropped\n");
        client_close(c);
        return;
    }
    memcpy(c->out + c->out_len, s, n);
    c->out_len += n;
}

static void client_flush(client_t *c)
{
    while (c->fd >= 0 && c->out_len > 0u) {
        ssize_t w = send(c->fd, c->out, c->out_len, MSG_NOSIGNAL | MSG_DONTWAIT);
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

/* Every telemetry line goes to all 7002 clients and to --telemetry-out. */
static void emit(const char *line, size_t n)
{
    if (n == 0u) {
        return;
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_send(&G.telem.c[i], line, n);
    }
    if (G.tel_out != NULL) {
        fwrite(line, 1u, n, G.tel_out);
    }
}

static void port_init(port_t *p, int port, int is_telem)
{
    p->lfd = listen_on(port);
    p->is_telem = is_telem;
    p->port = port;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        p->c[i].fd = -1;
        p->c[i].out = malloc(OUT_CAP);
        if (p->c[i].out == NULL) {
            die("malloc");
        }
    }
}

/* ---- Applying input (live or replayed) ---- */

static const char *src_name(uint32_t f)
{
    return (f == MW_DRV_F_SRC_PHONE) ? "phone" : (f == MW_DRV_F_SRC_MOUSE) ? "mouse"
         : (f == MW_DRV_F_SRC_REPLAY) ? "replay" : "none";
}

static void apply_wheel(const mw_nj_wheel_t *w)
{
    mw_sim_wheel(&G.sim, w->wheel_mrad, w->src_flag, w->eyes_open, w->face, w->seq);
    G.last_src = w->src_flag;
    G.started = 1u;
    /* the schema line itself plus "rec_step": replay strips rec_step and reuses mw_nj_parse */
    rec_line("{\"t\":\"wheel\",\"v\":1,\"seq\":%u,\"t_host_ms\":%u,\"wheel_mrad\":%d,\"src\":\"%s\"%s%s%s%s,\"rec_step\":%llu}",
             w->seq, w->t_host_ms, w->wheel_mrad, src_name(w->src_flag),
             (w->eyes_open < 0) ? "" : ",\"eyes_open\":", (w->eyes_open < 0) ? "" : (w->eyes_open ? "true" : "false"),
             (w->face < 0) ? "" : ",\"face\":", (w->face < 0) ? "" : (w->face ? "true" : "false"),
             (unsigned long long)G.steps);
}

static void apply_ctl(const mw_nj_ctl_t *c, int live)
{
    int rc;
    if (strcmp(c->cmd, "record") == 0) {
        if (live && strncmp(c->arg, "start:", 6u) == 0) {
            rec_open(c->arg + 6);
        } else if (live) {
            rec_close();
        }
        return;
    }
    rc = mw_sim_ctl(&G.sim, c->cmd, c->arg);
    if (rc == MW_SIM_CTL_RUNNER) {
        fprintf(stderr, "mw_hostsim: ctl %s %s: use --replay on the host runner\n", c->cmd, c->arg);
        return;
    }
    if (rc == MW_SIM_CTL_BAD) {
        fprintf(stderr, "mw_hostsim: ctl %s %s rejected\n", c->cmd, c->arg);
        return;
    }
    if (rc == MW_SIM_CTL_NOOP) {
        fprintf(stderr, "mw_hostsim: ctl %s %s is QNX-only (no effect on the host)\n", c->cmd, c->arg);
    }
    if (strcmp(c->cmd, "scenario") == 0) {
        G.scenario = G.sim.scenario;
        /* A new world HOLDS at tick 0 until the first wheel sample, exactly as at
         * start-up: no DRIVER_STALE/Q1 from a world that ran before input arrived. */
        G.started = 0u;
        if (G.synthetic_alert) {
            mw_drv_mode(&G.sim.drv, MW_SYN_ALERT, G.seed);
            G.started = 1u;
        }
    }
    if (strcmp(c->cmd, "driver") == 0 && strcmp(c->arg, "live") != 0) {
        G.started = 1u;                          /* a scripted pattern drives without host input */
    }
    rec_line("{\"t\":\"ctl\",\"v\":1,\"cmd\":\"%s\",\"arg\":\"%s\",\"rec_step\":%llu}",
             c->cmd, c->arg, (unsigned long long)G.steps);
}

static void handle_line(const port_t *p, const char *line, size_t len)
{
    mw_nj_wheel_t w;
    mw_nj_ctl_t c;
    int k = mw_nj_parse(line, len, &w, &c);
    if (k == MW_NJ_WHEEL && !p->is_telem) {
        apply_wheel(&w);
    } else if (k == MW_NJ_CTL && p->is_telem) {
        apply_ctl(&c, 1);
    } else if (len > 0u) {
        fprintf(stderr, "mw_hostsim: :%d dropped a line (%s): %.120s\n", p->port,
                (k == MW_NJ_ERR_SYNTAX) ? "syntax" : (k == MW_NJ_ERR_TYPE || k > 0) ? "wrong port" : "schema", line);
    }
}

static void port_poll(port_t *p)
{
    for (;;) {                                   /* accept */
        int fd = accept4(p->lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        int slot = -1, one = 1;
        char hello[512];
        if (fd < 0) {
            break;
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            slot = (slot < 0 && p->c[i].fd < 0) ? i : slot;
        }
        if (slot < 0) {
            close(fd);
            continue;
        }
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        p->c[slot].fd = fd;
        fprintf(stderr, "mw_hostsim: client on %d\n", p->port);
        if (p->is_telem) {
            size_t n = mw_nj_hello(hello, sizeof hello, G.uname_s, BUILD);
            client_send(&p->c[slot], hello, n);
        }
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {      /* read complete lines */
        client_t *c = &p->c[i];
        while (c->fd >= 0) {
            ssize_t r = recv(c->fd, c->in + c->in_len, IN_CAP - c->in_len, MSG_DONTWAIT);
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
                    if (!c->discard) {
                        handle_line(p, c->in + start, k - start);
                    }
                    c->discard = 0;
                    start = k + 1u;
                }
            }
            memmove(c->in, c->in + start, c->in_len - start);
            c->in_len -= start;
            if (c->in_len > MW_NJ_LINE_MAX) {     /* over-long line: drop it up to its newline */
                c->discard = 1;
                c->in_len = 0u;
            }
        }
    }
}

/* ---- Publishing ---- */

static int32_t lane_and_offset(const mw_plant_state_t *ps, int32_t *off)
{
    const int32_t w = ps->road.lane_width_mm, d = ps->ego.d_mm;
    int32_t lane = (d < -w / 2) ? -1 : (d + w / 2) / w;
    lane = (lane > ps->road.n_lanes - 1) ? ps->road.n_lanes - 1 : lane;
    *off = d - ((lane < 0) ? -(w + ps->road.shoulder_width_mm) / 2 : lane * w);
    return lane;
}

static void publish_events(void)
{
    const uint32_t ev = G.sim.events;
    char line[MW_NJ_LINE_MAX];
    for (uint32_t b = 0u; b < 21u; b++) {
        int32_t v[8];
        mw_evidence_t e;
        if ((ev & (1u << b)) == 0u) {
            continue;
        }
        mw_arb_event_values(&G.sim.arb, b, v);
        mw_evchain_append(&G.chain, &e, G.sim.plant.t_ns, G.sim.tick - 1u, b, v);
        emit(line, mw_nj_evidence(line, sizeof line, &e));
        emit(line, mw_nj_event(line, sizeof line, G.sim.tick - 1u, b, v, (int64_t)e.index));
        rec_line("{\"t\":\"rec\",\"step\":%llu,\"ev\":\"%s\",\"values\":[%d,%d,%d,%d,%d,%d,%d,%d]}",
                 (unsigned long long)G.steps, mw_nj_event_name(b), v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    if (G.sim.probe_started) {
        rec_line("{\"t\":\"rec\",\"step\":%llu,\"probe\":1}", (unsigned long long)G.steps);
    }
    G.events_pub |= ev;
}

static void publish_state(void)
{
    mw_plant_state_t ps;
    mw_status_t st;
    char line[MW_NJ_LINE_MAX];
    const mw_sim_t *s = &G.sim;
    const uint32_t age = s->drv.have_sample ? (s->tick - s->drv.sample_tick) : 1000000u;
    mw_plant_publish(&s->plant, &ps);
    memset(&st, 0, sizeof st);
    st.t_ns = ps.t_ns;
    st.tick = ps.tick;
    st.phase = s->arb.out.phase;
    st.authority = s->arb.out.authority;
    st.cue = s->arb.out.cue;
    st.hmi = s->arb.out.hmi;
    st.events = G.events_pub;
    st.mind_score_pm = s->drv.score_pm;              /* the detector's own score; probes are logged separately */
    st.ai_trust_pm = s->arb.out.ai_trust_pm;
    st.lc_countdown_ms = s->arb.out.lc_countdown_ms;
    st.q_elapsed_ms = s->arb.out.q_elapsed_ms;
    st.cmd_road_wheel_urad = s->arb.out.road_wheel_urad;
    st.cmd_accel_mm_s2 = s->arb.out.accel_mm_s2;
    st.rear_decel_req_mm_s2 = s->arb.out.rear_decel_req_mm_s2;
    st.lc_lat_accel_mm_s2 = s->arb.out.lc_lat_accel_mm_s2;
    memcpy(st.counters, s->arb.st.counters, sizeof st.counters);
    st.ticks_total = G.ticks_total;
    st.ticks_late = G.ticks_late;
    st.tick_gap_worst_ns = G.gap_worst_ns;
    emit(line, mw_nj_state(line, sizeof line, &ps, &st, s->plant.twin_checks, mw_plant_scenario_name(s->scenario),
                           s->drv.have_sample ? src_name(G.last_src) : "none", (age > 1000000u) ? 1000000u : age,
                           s->drv.synth.mode != MW_SYN_LIVE));
    G.events_pub = 0u;
}

static void record_sample(void)
{
    const mw_sim_t *s = &G.sim;
    int32_t off, lane = lane_and_offset(&s->ps, &off);
    rec_line("{\"t\":\"rec\",\"step\":%llu,\"s\":[%u,%u,%u,%d,%d,%d,%d,%d,%d,%d,%d,%d,%u,%u,%u,%d]}",
             (unsigned long long)G.steps, s->arb.out.phase, s->arb.out.authority, s->arb.out.cue,
             s->drv.score_pm, s->dprop.mind_score_pm, s->ps.ego.d_mm, off, s->ps.ego.speed_mm_s,
             s->drv.hw_out, s->drv.rate, s->ps.ego.lat_accel_mm_s2, s->ps.ego.heading_urad,
             s->drv.probe_on, s->drv.synth.mode, (s->dprop.flags & MW_DRV_F_INPUT_VALID) ? 1u : 0u, lane);
}

static uint64_t p99_ns(void)
{
    uint64_t target = (G.ticks_total * 99u + 99u) / 100u, seen = 0u;
    for (uint32_t i = 0u; i < HIST_N; i++) {
        seen += G.hist[i];
        if (seen >= target) {
            return (uint64_t)(i + 1u) * 10000u;
        }
    }
    return (uint64_t)HIST_N * 10000u;
}

static void timing_gap(int64_t gap_ns)
{
    const uint64_t g = (gap_ns < 0) ? 0u : (uint64_t)gap_ns;
    const uint64_t b = g / 10000u;
    G.ticks_total++;
    G.ticks_late += (g > 2000000u) ? 1u : 0u;
    G.gap_worst_ns = (g > G.gap_worst_ns) ? g : G.gap_worst_ns;
    G.hist[(b < HIST_N - 1u) ? b : HIST_N - 1u]++;
}

/* ---- One simulation step ---- */

static void do_step(void)
{
    mw_sim_step(&G.sim);
    publish_events();
    if (G.steps % SAMPLE_MS == 0u) {
        record_sample();
    }
    if ((G.steps * 60u) / 1000u != ((G.steps + 1u) * 60u) / 1000u) {
        publish_state();                          /* 60 Hz */
    }
    G.steps++;
}

static void sim_setup(void)
{
    mw_sim_init(&G.sim, G.scenario, G.seed);
    mw_drv_probes(&G.sim.drv, 0u, G.probe_min_ms, G.probe_max_ms);
    if (G.synthetic_alert) {
        mw_drv_mode(&G.sim.drv, MW_SYN_ALERT, G.seed);
        G.started = 1u;
    }
    mw_evchain_init(&G.chain);
    if (G.key_det && !G.key_seed_set) {
        G.key_seed = G.seed;                     /* --replay: the recording's seed */
    }
    key_setup();
    mw_evchain_set_key(&G.chain, &G.key);
}

/* ---- Live loop ---- */

static int64_t mono_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void run_live(int in_port, int tel_port)
{
    struct timespec next;
    int64_t prev = 0, now;
    uint64_t loop = 0u;
    char line[256];
    port_init(&G.input, in_port, 0);
    port_init(&G.telem, tel_port, 1);
    fprintf(stderr, "mw_hostsim: %s, wheel in 127.0.0.1:%d, telemetry+ctl 127.0.0.1:%d, seed %llu%s\n",
            mw_plant_scenario_name(G.scenario), in_port, tel_port, (unsigned long long)G.seed,
            G.started ? "" : "; waiting for the first wheel sample");
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!g_stop) {
        next.tv_nsec += 1000000;
        if (next.tv_nsec >= 1000000000) {
            next.tv_nsec -= 1000000000;
            next.tv_sec++;
        }
        if (!G.fast) {
            while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR && !g_stop) {
            }
        }
        now = mono_ns();
        if (loop > 0u) {
            timing_gap(now - prev);
        }
        prev = now;
        if (!G.fast && now - ((int64_t)next.tv_sec * 1000000000 + next.tv_nsec) > 100000000) {
            clock_gettime(CLOCK_MONOTONIC, &next);  /* stalled > 100 ms (suspended?): resync */
        }
        port_poll(&G.input);
        port_poll(&G.telem);
        if (G.started) {
            do_step();
        } else if (loop % 17u == 0u) {
            publish_state();                      /* the held world, so the UI can draw it */
        }
        if (loop % 1000u == 999u) {
            emit(line, mw_nj_timing(line, sizeof line, G.ticks_total, G.ticks_late, G.gap_worst_ns, p99_ns()));
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            client_flush(&G.telem.c[i]);
            client_flush(&G.input.c[i]);
        }
        loop++;
        if (G.duration_ms != 0u && G.steps >= G.duration_ms) {
            break;
        }
    }
}

/* ---- Replay ---- */

typedef struct rline {
    uint64_t step;
    char    *text;
} rline_t;

static uint64_t num_after(const char *s, const char *key, uint64_t dflt)
{
    const char *p = strstr(s, key);
    return (p != NULL) ? strtoull(p + strlen(key), NULL, 10) : dflt;
}

/* Lines from a mw_hostsim recording carry "rec_step". Lines from any other
 * NDJSON log (a bridge recording) are scheduled by t_host_ms instead. */
static size_t load_replay(FILE *f, rline_t **out, uint64_t *end_step)
{
    size_t n = 0u, cap = 0u;
    char *buf = NULL;
    size_t bcap = 0u;
    ssize_t len;
    rline_t *v = NULL;
    int64_t t0 = -1;
    *end_step = 0u;
    while ((len = getline(&buf, &bcap, f)) > 0) {
        char *p;
        uint64_t step;
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
            buf[--len] = '\0';
        }
        if (strstr(buf, "\"kind\":\"header\"") != NULL) {
            G.seed = num_after(buf, "\"seed\":", G.seed);
            G.probe_min_ms = (uint32_t)num_after(buf, "\"probes_ms\":[", 0u);
            p = strstr(buf, "\"probes_ms\":[");
            p = (p != NULL) ? strchr(p, ',') : NULL;
            G.probe_max_ms = (p != NULL) ? (uint32_t)strtoul(p + 1, NULL, 10) : 0u;
            G.synthetic_alert = (strstr(buf, "\"synthetic_alert\":true") != NULL) ? 1u : 0u;
            p = strstr(buf, "\"scenario\":\"");
            if (p != NULL) {
                char name[40] = { 0 };
                sscanf(p + 12, "%39[a-z_]", name);
                G.scenario = (mw_plant_scenario_id(name) != 0u) ? mw_plant_scenario_id(name) : G.scenario;
            }
            continue;
        }
        if (strstr(buf, "\"kind\":\"end\"") != NULL) {
            *end_step = num_after(buf, "\"step\":", 0u);
            continue;
        }
        if (strncmp(buf, "{\"t\":\"wheel\"", 12u) != 0 && strncmp(buf, "{\"t\":\"ctl\"", 10u) != 0) {
            continue;
        }
        p = strstr(buf, ",\"rec_step\":");
        if (p != NULL) {
            step = strtoull(p + 12, NULL, 10);
            strcpy(p, "}");
        } else {
            int64_t th = (int64_t)num_after(buf, "\"t_host_ms\":", 0u);
            t0 = (t0 < 0) ? th : t0;
            step = (th > t0) ? (uint64_t)(th - t0) : ((n > 0u) ? v[n - 1u].step : 0u);
        }
        if (n == cap) {
            cap = cap ? cap * 2u : 4096u;
            v = realloc(v, cap * sizeof *v);
            if (v == NULL) {
                die("realloc");
            }
        }
        v[n].step = step;
        v[n].text = strdup(buf);
        n++;
    }
    free(buf);
    *out = v;
    return n;
}

static int run_replay(const char *in_path, const char *out_path)
{
    rline_t *lines = NULL;
    uint64_t end_step;
    size_t n, i = 0u;
    FILE *f = fopen(in_path, "r");
    if (f == NULL) {
        perror(in_path);
        return 2;
    }
    n = load_replay(f, &lines, &end_step);
    fclose(f);
    if (end_step == 0u) {
        end_step = (n > 0u) ? lines[n - 1u].step + 1000u : 0u;
    }
    sim_setup();
    G.rec = fopen(out_path, "w");
    if (G.rec == NULL) {
        perror(out_path);
        return 2;
    }
    snprintf(G.rec_path, sizeof G.rec_path, "%s", out_path);
    write_pub(out_path);
    rec_line("{\"t\":\"rec\",\"v\":1,\"kind\":\"header\",\"build\":\"%s\",\"replay_of\":\"%s\",\"seed\":%llu,"
             "\"scenario\":\"%s\",\"probes_ms\":[%u,%u],\"synthetic_alert\":%s,\"step\":0,\"sample_ms\":%u}",
             BUILD, in_path, (unsigned long long)G.seed, mw_plant_scenario_name(G.scenario), G.probe_min_ms,
             G.probe_max_ms, G.synthetic_alert ? "true" : "false", SAMPLE_MS);
    while (G.steps < end_step || (!G.started && i < n)) {
        while (i < n && lines[i].step <= G.steps) {
            mw_nj_wheel_t w;
            mw_nj_ctl_t c;
            int k = mw_nj_parse(lines[i].text, strlen(lines[i].text), &w, &c);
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
            G.steps = lines[i].step;              /* idle until the next recorded line */
            continue;
        }
        do_step();
    }
    rec_line("{\"t\":\"rec\",\"kind\":\"end\",\"step\":%llu}", (unsigned long long)G.steps);
    fclose(G.rec);
    G.rec = NULL;
    fprintf(stderr, "mw_hostsim: replayed %zu input lines over %llu steps into %s\n", n,
            (unsigned long long)G.steps, out_path);
    return 0;
}

/* ---- main ---- */

static void usage(void)
{
    fprintf(stderr,
            "usage: mw_hostsim [--scenario straight|curve|highway_truck|volunteer_protocol] [--seed N]\n"
            "                  [--probes MIN_S-MAX_S] [--record NAME] [--duration S] [--synthetic-alert]\n"
            "                  [--fast] [--telemetry-out FILE] [--port-input N] [--port-telem N]\n"
            "       mw_hostsim --replay RECORDING --out FILE [--telemetry-out FILE]\n"
            "  --key-seed N        deterministic TEST evidence key (default: /dev/urandom; under --replay:\n"
            "                      the recording's seed). Public key: stderr and NAME.pub\n"
            "  --probes 20-40      probe questions every 20..40 s (go/no-go; on by default in volunteer_protocol)\n"
            "  --synthetic-alert   test-only scripted alert driver, no host input needed (labelled synthetic)\n"
            "  --fast              do not pace to real time (tests)\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *record = NULL, *replay = NULL, *out = NULL, *tel = NULL;
    int in_port = 7001, tel_port = 7002, probes_set = 0;
    struct utsname u;
    struct sigaction sa;
    G.scenario = MW_SCN_STRAIGHT;
    G.seed = (uint64_t)time(NULL);
    for (int i = 0; i < MAX_CLIENTS; i++) {     /* no clients until a port is opened */
        G.input.c[i].fd = -1;
        G.telem.c[i].fd = -1;
    }
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *nx = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (strcmp(a, "--scenario") == 0 && nx) {
            G.scenario = mw_plant_scenario_id(nx);
            if (G.scenario == 0u) {
                usage();
            }
            i++;
        } else if (strcmp(a, "--seed") == 0 && nx) {
            G.seed = strtoull(nx, NULL, 0);
            i++;
        } else if (strcmp(a, "--probes") == 0 && nx) {
            unsigned lo = 0u, hi = 0u;
            if (sscanf(nx, "%u-%u", &lo, &hi) != 2 || lo == 0u || hi < lo) {
                usage();
            }
            G.probe_min_ms = lo * 1000u;
            G.probe_max_ms = hi * 1000u;
            probes_set = 1;
            i++;
        } else if (strcmp(a, "--record") == 0 && nx) {
            record = nx;
            i++;
        } else if (strcmp(a, "--duration") == 0 && nx) {
            G.duration_ms = (uint32_t)strtoul(nx, NULL, 0) * 1000u;
            i++;
        } else if (strcmp(a, "--synthetic-alert") == 0) {
            G.synthetic_alert = 1u;
        } else if (strcmp(a, "--fast") == 0) {
            G.fast = 1u;
        } else if (strcmp(a, "--replay") == 0 && nx) {
            replay = nx;
            i++;
        } else if (strcmp(a, "--out") == 0 && nx) {
            out = nx;
            i++;
        } else if (strcmp(a, "--telemetry-out") == 0 && nx) {
            tel = nx;
            i++;
        } else if (strcmp(a, "--port-input") == 0 && nx) {
            in_port = atoi(nx);
            i++;
        } else if (strcmp(a, "--port-telem") == 0 && nx) {
            tel_port = atoi(nx);
            i++;
        } else if (strcmp(a, "--key-seed") == 0 && nx) {
            G.key_seed = strtoull(nx, NULL, 0);
            G.key_seed_set = 1u;
            G.key_det = 1u;
            i++;
        } else {
            usage();
        }
    }
    if (!probes_set && G.scenario == MW_SCN_VOLUNTEER) {
        G.probe_min_ms = 20000u;
        G.probe_max_ms = 40000u;
    }
    if (uname(&u) == 0) {
        /* schema: uname maxLength 256; each part is capped so the line always fits */
        snprintf(G.uname_s, sizeof G.uname_s, "%.40s %.40s %.60s %.20s (MINDWIRE host sim, not QNX)",
                 u.sysname, u.nodename, u.release, u.machine);
    }
    if (tel != NULL && (G.tel_out = fopen(tel, "w")) == NULL) {
        die(tel);
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    if (replay != NULL) {
        int rc;
        if (out == NULL) {
            usage();
        }
        G.key_det = 1u;                          /* replays are reproducible, signatures included */
        rc = run_replay(replay, out);
        if (G.tel_out != NULL) {
            fclose(G.tel_out);
            write_pub(tel);
        }
        mw_evkey_wipe(&G.key);
        return rc;
    }
    sim_setup();
    if (record != NULL) {
        rec_open(record);
    }
    if (G.tel_out != NULL) {
        write_pub(tel);
    }
    run_live(in_port, tel_port);
    rec_close();
    mw_evkey_wipe(&G.key);
    if (G.tel_out != NULL) {
        fclose(G.tel_out);
    }
    fprintf(stderr, "mw_hostsim: %llu steps; host loop worst gap %.3f ms, p99 %.3f ms, late %llu\n",
            (unsigned long long)G.steps, G.gap_worst_ns / 1e6, p99_ns() / 1e6, (unsigned long long)G.ticks_late);
    return 0;
}
