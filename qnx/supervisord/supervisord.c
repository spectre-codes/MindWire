/* SPDX-License-Identifier: MIT
 * MINDWIRE supervisord (QNX 8.0): starts the system, watches it with
 * waitpid(), respawns what dies (rescue_aid gets a fresh process, so a fresh
 * plant grant: the old PID's mapping was revoked by plantd's io_close_ocb()),
 * and runs scenarios and faults from /dev/mindwire/ctl.
 *
 *   supervisord [--scenario NAME] [--seed N] [--bindir DIR]
 *
 * /dev/mindwire/ctl  opens from root and uid 1004 (telemetryd) only (mode 0660,
 *                    0:1000; the uid check refuses everyone else, e.g. probe 6);
 *                    one schema "ctl" line per write (lib/mw_ndjson re-parses it).
 *                    MW_QDCMD_CTL_PROCS (read side, never blocks): drains the
 *                    process-event ring (start, stop, continue, death, respawn)
 *                    that telemetryd turns into "proc" lines. telemetryd asks,
 *                    supervisord answers: nothing is ever sent to telemetryd.
 *                    The semantics follow mw_sim_ctl() (lib/mw_sim.c), the host
 *                    reference:
 *   scenario NAME      plantd resets the world and holds it (MW_QDCMD_PLANT_SCENARIO)
 *   driver MODE        driver_detd: sigqueue(SIGRTMIN+0, MW_SYN_*)
 *   chaos rescue_kill  SIGKILL rescue_aid; respawned after 1.5 s
 *         rescue_stop / rescue_cont   SIGSTOP / SIGCONT
 *         rescue_nan   sigqueue(SIGRTMIN+2, 1000 ms)
 *         rescue_hallucinate_gap      sigqueue(SIGRTMIN+3)
 *         driver_kill  SIGKILL driver_detd; respawned after 1.5 s
 *         link_drop    sigqueue(driver_detd, SIGRTMIN+1, 3000 ms)
 *         cpu_hog_on / cpu_hog_off    spawn / stop hogd (priority 14 on every CPU)
 *         breakout_probe              spawn "rescue_aid --probe" with a handle that
 *                                     plantd minted for supervisord's own PID
 *   record ...         host-side (the bridge records); accepted, no effect here
 * supervisord sends messages only to plantd (scenario/run/grant): the message
 * graph stays acyclic. Stays root. Priority 18, CPU 1. Owner: Track A.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <secpol/secpol.h>

#include "mw_ndjson.h"
#include "mw_plant.h"
#include "mw_synth.h"

#define P_PLANT     0
#define P_ARBITER   1
#define P_DRIVER    2
#define P_RESCUE    3
#define P_TELEM     4
#define P_HOG       5
#define P_PROBE     6
#define P_N         7
#define MONITOR_NS  20000000u
#define CTL_MAX     512u

extern char **environ;

typedef struct proc {
    const char *name;
    int         nj;                  /* MW_NJ_PROC_* name in the proc line; -1 = not reported */
    pid_t       pid;                 /* 0 = not running */
    int         want;                /* respawn when it dies */
    int         stopped;
    uint32_t    restarts;
    uint64_t    respawn_at_ns;       /* 0 = none pending */
    uint64_t    died_ns;
    char        args[160];           /* extra arguments, space-separated */
} proc_t;

static struct {
    pthread_mutex_t lock;            /* proc table: ctl thread and monitor only */
    proc_t          p[P_N];
    char            bindir[96];
    uint32_t        scenario;
    uint64_t        seed;
    int             plant_fd;
    int             probe_fd;        /* holds supervisord's own unused grant during a probe run */
    uint32_t        probe_runs;
    uint32_t        drv_mode;        /* MW_SYN_* last ordered; re-sent after a driver_detd respawn */
    mw_qx_rm_t      ctl;
    /* process events for telemetryd, guarded by lock */
    mw_qx_proc_ev_t pev[MW_QX_PROC_EVQ];
    uint32_t        pev_head, pev_tail, pev_dropped;
    volatile sig_atomic_t stop;
} G;

static void on_term(int sig)
{
    (void)sig;
    G.stop = 1;
}

/* ---- Process events (caller holds G.lock) ---- */

static void pev_push(const proc_t *p, uint32_t state, pid_t pid)
{
    mw_qx_proc_ev_t *e;
    if (p->nj < 0) {
        return;                                       /* the probe run is not a schema process */
    }
    if (G.pev_head - G.pev_tail >= MW_QX_PROC_EVQ) {
        G.pev_tail++;                                 /* full: the oldest event goes */
        G.pev_dropped++;
    }
    e = &G.pev[G.pev_head % MW_QX_PROC_EVQ];
    e->name = (uint32_t)p->nj;
    e->pid = (uint32_t)pid;
    e->state = state;
    e->restarts = p->restarts;
    G.pev_head++;
}

/* ---- Processes ---- */

#define SPAWN_PRIO 10                    /* a child's priority until it sets its own */

/* secpol type of each child (qnx/secpol/mindwire_policy.txt) */
static const char *child_type(const char *name)
{
    static const struct { const char *name, *type; } map[] = {
        { "plantd", "plantd_t" },        { "arbiterd", "arbiterd_t" }, { "driver_detd", "driver_t" },
        { "rescue_aid", "rescue_t" },    { "probe", "rescue_t" },      { "telemetryd", "telemetry_t" },
        { "hogd", "hogd_t" },
    };
    for (unsigned i = 0u; i < sizeof map / sizeof map[0]; i++) {
        if (strcmp(name, map[i].name) == 0) {
            return map[i].type;
        }
    }
    return "rescue_t";                   /* anything unknown gets the least privilege */
}

static pid_t spawn_proc(proc_t *p, const char *logname)
{
    char path[160], log[160], argbuf[160];
    char *argv[16];
    int argc = 0, rc;
    pid_t pid = 0;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t sa;
    sigset_t none;                   /* the child's initial mask */
    snprintf(path, sizeof path, "%s/%s", G.bindir, (strcmp(p->name, "probe") == 0) ? "rescue_aid" : p->name);
    snprintf(log, sizeof log, "%s/%s.log", MW_QX_LOGDIR, logname);
    snprintf(argbuf, sizeof argbuf, "%s", p->args);
    argv[argc++] = path;
    for (char *tok = strtok(argbuf, " "); tok != NULL && argc < 15; tok = strtok(NULL, " ")) {
        argv[argc++] = tok;
    }
    argv[argc] = NULL;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log, O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_init(&sa);
    /* children start with the fault signals blocked: one queued before the
     * child reaches sigtimedwait() stays pending instead of killing it */
    sigemptyset(&none);
    for (int k = 0; k < MW_QX_SIGOFF_N; k++) {
        sigaddset(&none, SIGRTMIN + k);
    }
    posix_spawnattr_setsigmask(&sa, &none);
    /* children start at a neutral priority and set their own: inheriting 18 would
     * put rescue_aid above the 1..16 that the secpol policy locks for rescue_t,
     * and the spawn itself is refused (measured: "rescue_t lacks ability PRIORITY(18)") */
    {
        struct sched_param sp;
        memset(&sp, 0, sizeof sp);
        sp.sched_priority = SPAWN_PRIO;
        posix_spawnattr_setschedparam(&sa, &sp);
    }
    posix_spawnattr_setflags(&sa, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSCHEDPARAM);
    /* Step 7: each child runs in its own secpol type (qnx/secpol/mindwire_policy.txt).
     * No policy in force: a no-op. A policy without the type: not started at all
     * (fail closed; the core's fallback covers a missing rescue_aid). */
    if (secpol_posix_spawnattr_settypeid(NULL, &sa, child_type(p->name), SECPOL_TYPE_NAME) != 0) {
        mw_qx_log("spawn %s: secpol type %s: %s; not started", p->name, child_type(p->name), strerror(errno));
        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&sa);
        return 0;
    }
    rc = posix_spawn(&pid, path, &fa, &sa, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&sa);
    if (rc != EOK) {
        mw_qx_log("spawn %s: %s", path, strerror(rc));
        return 0;
    }
    p->pid = pid;
    p->stopped = 0;
    pev_push(p, MW_NJ_PST_RUNNING, pid);
    mw_qx_log("started %s pid %d%s%s (log %s)", p->name, (int)pid, (p->args[0] != '\0') ? " " : "", p->args, log);
    return pid;
}

static void wait_path(const char *path, int timeout_ms)
{
    struct stat st;
    for (int t = 0; t < timeout_ms; t += 20) {
        if (stat(path, &st) == 0) {
            return;
        }
        (void)usleep(20000);
    }
    mw_qx_log("%s did not appear within %d ms", path, timeout_ms);
}

static void reaped(pid_t pid, int status, uint64_t now)
{
    for (int i = 0; i < P_N; i++) {
        proc_t *p = &G.p[i];
        if (p->pid != pid) {
            continue;
        }
        if (WIFSIGNALED(status)) {
            mw_qx_log("%s pid %d killed by signal %d", p->name, (int)pid, WTERMSIG(status));
        } else {
            mw_qx_log("%s pid %d exited %d", p->name, (int)pid, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        }
        p->pid = 0;
        p->stopped = 0;
        p->died_ns = now;
        pev_push(p, MW_NJ_PST_DEAD, pid);
        if (i == P_PROBE) {
            if (G.probe_fd >= 0) {
                close(G.probe_fd);               /* plantd revokes the unused handle */
                G.probe_fd = -1;
            }
            mw_qx_log("breakout probe run %u finished: %d of 7 not denied as expected (see %s/probe.log)",
                      G.probe_runs, WIFEXITED(status) ? WEXITSTATUS(status) : -1, MW_QX_LOGDIR);
        }
        if (p->want != 0 && G.stop == 0) {
            const uint64_t delay = (i == P_RESCUE || i == P_DRIVER) ? (uint64_t)MW_QX_RESPAWN_MS : 1000u;
            p->respawn_at_ns = now + delay * 1000000u;
            pev_push(p, MW_NJ_PST_RESPAWNING, 0);
        }
        return;
    }
}

static void monitor(void)
{
    const struct timespec ts = { 0, (long)MONITOR_NS };
    while (G.stop == 0) {
        int status;
        pid_t pid;
        uint64_t now = mw_qx_now_ns();
        pthread_mutex_lock(&G.lock);
        while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
            reaped(pid, status, now);
        }
        for (int i = 0; i < P_N; i++) {
            proc_t *p = &G.p[i];
            if (p->pid == 0 && p->want != 0 && p->respawn_at_ns != 0u && now >= p->respawn_at_ns) {
                p->respawn_at_ns = 0u;
                p->restarts++;
                if (spawn_proc(p, p->name) != 0) {
                    mw_qx_log("respawned %s (restart %u, %.1f ms after it died)", p->name, p->restarts,
                              (double)(mw_qx_now_ns() - p->died_ns) / 1e6);
                    if (i == P_DRIVER && G.drv_mode != MW_SYN_LIVE) {
                        union sigval v;
                        v.sival_int = (int)G.drv_mode;      /* pending until it polls (blocked at spawn) */
                        (void)sigqueue(p->pid, SIGRTMIN + MW_QX_SIGOFF_DRIVER_MODE, v);
                    }
                } else {
                    p->respawn_at_ns = now + 1000000000u;
                }
            }
        }
        pthread_mutex_unlock(&G.lock);
        (void)nanosleep(&ts, NULL);
    }
}

static void shutdown_all(void)
{
    mw_qx_log("stopping");
    pthread_mutex_lock(&G.lock);
    for (int i = P_N - 1; i >= 0; i--) {
        G.p[i].want = 0;
        if (G.p[i].pid != 0) {
            (void)kill(G.p[i].pid, SIGCONT);
            (void)kill(G.p[i].pid, SIGTERM);
        }
    }
    pthread_mutex_unlock(&G.lock);
    for (int k = 0; k < 50; k++) {
        if (waitpid(-1, NULL, WNOHANG) <= 0) {
            (void)usleep(20000);
        }
    }
}

/* ---- Commands ---- */

static int sig_to(int idx, int signo, int value)
{
    union sigval v;
    const pid_t pid = G.p[idx].pid;
    if (pid == 0) {
        mw_qx_log("%s is not running", G.p[idx].name);
        return ESRCH;
    }
    v.sival_int = value;
    if (sigqueue(pid, signo, v) == -1) {
        return errno;
    }
    return EOK;
}

static int kill_to(int idx, int signo)
{
    const pid_t pid = G.p[idx].pid;
    if (pid == 0) {
        return ESRCH;
    }
    return (kill(pid, signo) == -1) ? errno : EOK;
}

static int run_probe(void)
{
    mw_shm_grant_t g;
    int rc;
    if (G.p[P_PROBE].pid != 0) {
        return EBUSY;
    }
    /* a real handle, minted by plantd for supervisord's PID and never used:
     * the jailed probe must not be able to map it */
    G.probe_fd = open(MW_PATH_PLANT, O_RDONLY);
    if (G.probe_fd < 0) {
        return errno;
    }
    memset(&g, 0, sizeof g);
    g.kind = MW_SHM_KIND_PLANT;
    rc = devctl(G.probe_fd, MW_DCMD_PLANT_SHM, &g, sizeof g, NULL);
    if (rc != EOK) {
        close(G.probe_fd);
        G.probe_fd = -1;
        return rc;
    }
    snprintf(G.p[P_PROBE].args, sizeof G.p[P_PROBE].args, "--probe --probe-handle 0x%llx --probe-creator %u",
             (unsigned long long)g.handle, g.creator_pid);
    G.probe_runs++;
    return (spawn_proc(&G.p[P_PROBE], "probe") != 0) ? EOK : EAGAIN;
}

static int cmd_scenario(const char *arg)
{
    mw_qx_plant_ctl_t c;
    const uint32_t id = mw_plant_scenario_id(arg);
    int rc;
    if (id == 0u) {
        return EINVAL;
    }
    memset(&c, 0, sizeof c);
    c.scenario = id;
    c.flags = MW_QX_PLANT_HOLD;
    c.seed = G.seed;
    rc = devctl(G.plant_fd, MW_QDCMD_PLANT_SCENARIO, &c, sizeof c, NULL);
    if (rc == EOK) {
        G.scenario = id;
        G.drv_mode = MW_SYN_LIVE;                  /* a new world starts with live input (mw_sim_ctl) */
        (void)sig_to(P_DRIVER, SIGRTMIN + MW_QX_SIGOFF_DRIVER_MODE, (int)MW_SYN_LIVE);
        if (G.p[P_RESCUE].stopped != 0) {          /* a new world starts with a running AI (as mw_sim_init) */
            (void)kill_to(P_RESCUE, SIGCONT);
            G.p[P_RESCUE].stopped = 0;
            pev_push(&G.p[P_RESCUE], MW_NJ_PST_RUNNING, G.p[P_RESCUE].pid);
        }
    }
    return rc;
}

static int handle_ctl(const mw_nj_ctl_t *c)
{
    const char *a = c->arg;
    if (strcmp(c->cmd, "scenario") == 0) {
        return cmd_scenario(a);
    }
    if (strcmp(c->cmd, "driver") == 0) {
        uint32_t mode;
        if (strncmp(a, "replay:", 7u) == 0) {
            return ENOTSUP;                         /* replays run on the host (mw_hostsim --replay) */
        }
        mode = mw_synth_mode_id(a);
        if (mode == MW_SYN_LIVE && strcmp(a, "live") != 0) {
            return EINVAL;
        }
        /* driver_detd steps the pattern at the held tick, then asks plantd to run */
        G.drv_mode = mode;
        return sig_to(P_DRIVER, SIGRTMIN + MW_QX_SIGOFF_DRIVER_MODE, (int)mode);
    }
    if (strcmp(c->cmd, "record") == 0) {
        mw_qx_log("record %s: recording is host-side (the bridge); nothing to do on the target", a);
        return EOK;
    }
    if (strcmp(c->cmd, "chaos") != 0) {
        return EINVAL;
    }
    if (strcmp(a, "rescue_kill") == 0) {
        return kill_to(P_RESCUE, SIGKILL);          /* monitor() respawns it */
    }
    if (strcmp(a, "rescue_stop") == 0) {
        const int rc = kill_to(P_RESCUE, SIGSTOP);
        if (rc == EOK) {
            G.p[P_RESCUE].stopped = 1;
            pev_push(&G.p[P_RESCUE], MW_NJ_PST_STOPPED, G.p[P_RESCUE].pid);
        }
        return rc;
    }
    if (strcmp(a, "rescue_cont") == 0) {
        const int rc = kill_to(P_RESCUE, SIGCONT);
        if (rc == EOK && G.p[P_RESCUE].stopped != 0) {
            pev_push(&G.p[P_RESCUE], MW_NJ_PST_RUNNING, G.p[P_RESCUE].pid);
        }
        G.p[P_RESCUE].stopped = 0;
        return rc;
    }
    if (strcmp(a, "rescue_nan") == 0) {
        return sig_to(P_RESCUE, SIGRTMIN + MW_QX_SIGOFF_RESCUE_NAN, (int)MW_QX_NAN_MS);
    }
    if (strcmp(a, "rescue_hallucinate_gap") == 0) {
        return sig_to(P_RESCUE, SIGRTMIN + MW_QX_SIGOFF_RESCUE_GAP, 1);
    }
    if (strcmp(a, "driver_kill") == 0) {
        return kill_to(P_DRIVER, SIGKILL);
    }
    if (strcmp(a, "link_drop") == 0) {
        return sig_to(P_DRIVER, SIGRTMIN + MW_QX_SIGOFF_LINK_DROP, (int)MW_QX_LINK_DROP_MS);
    }
    if (strcmp(a, "cpu_hog_on") == 0) {
        if (G.p[P_HOG].pid != 0) {
            return EOK;
        }
        return (spawn_proc(&G.p[P_HOG], "hogd") != 0) ? EOK : EAGAIN;
    }
    if (strcmp(a, "cpu_hog_off") == 0) {
        return (G.p[P_HOG].pid == 0) ? EOK : kill_to(P_HOG, SIGTERM);
    }
    if (strcmp(a, "breakout_probe") == 0) {
        return run_probe();
    }
    return EINVAL;
}

/* ---- /dev/mindwire/ctl ---- */

static int ctl_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    if (ci.cred.euid != 0 && ci.cred.euid != (uid_t)MW_UID_TELEM) {
        mw_qx_log("ctl: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)ci.cred.euid);
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

static int ctl_write(resmgr_context_t *ctp, io_write_t *msg, mw_qx_ocb_t *ocb)
{
    char line[CTL_MAX + 1u];
    mw_nj_wheel_t w;
    mw_nj_ctl_t c;
    size_t n;
    ssize_t r;
    int nonblock = 0, rc = iofunc_write_verify(ctp, msg, &ocb->hdr, &nonblock);
    if (rc != EOK) {
        return rc;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (ocb->uid != 0 && ocb->uid != (uid_t)MW_UID_TELEM) {
        return EPERM;
    }
    n = (size_t)_IO_WRITE_GET_NBYTES(msg);
    if (n == 0u || n > CTL_MAX) {
        return EINVAL;
    }
    r = resmgr_msgread(ctp, line, n, sizeof msg->i);
    if (r < 0 || (size_t)r != n) {
        return EBADMSG;
    }
    while (n > 0u && (line[n - 1u] == '\n' || line[n - 1u] == '\r')) {
        n--;
    }
    line[n] = '\0';
    if (mw_nj_parse(line, n, &w, &c) != MW_NJ_CTL) {
        mw_qx_log("ctl: dropped a line: %.120s", line);
        return EINVAL;
    }
    pthread_mutex_lock(&G.lock);
    rc = handle_ctl(&c);
    pthread_mutex_unlock(&G.lock);
    mw_qx_log("ctl %s %s from pid %d: %s", c.cmd, c.arg, (int)ocb->pid, (rc == EOK) ? "ok" : strerror(rc));
    if (rc != EOK) {
        return rc;
    }
    _IO_SET_WRITE_NBYTES(ctp, (long)_IO_WRITE_GET_NBYTES(msg));
    return EOK;
}

/* Drains up to MW_QX_PROC_MAX process events for telemetryd. Never waits for
 * an event, and never waits for the table: a busy lock is EAGAIN (next poll). */
static int ctl_devctl(resmgr_context_t *ctp, io_devctl_t *msg, mw_qx_ocb_t *ocb)
{
    mw_qx_procs_t r;
    int rc = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (rc != _RESMGR_DEFAULT) {
        return rc;
    }
    if ((uint32_t)msg->i.dcmd != (uint32_t)MW_QDCMD_CTL_PROCS) {
        return ENOTTY;
    }
    if (ocb->uid != 0 && ocb->uid != (uid_t)MW_UID_TELEM) {
        return EPERM;
    }
    if ((ocb->hdr.ioflag & _IO_FLAG_RD) == 0) {
        return EBADF;                                 /* a read: needs an O_RDWR open */
    }
    if (pthread_mutex_trylock(&G.lock) != EOK) {
        return EAGAIN;
    }
    memset(&r, 0, sizeof r);
    while (r.n < MW_QX_PROC_MAX && G.pev_tail != G.pev_head) {
        r.ev[r.n++] = G.pev[G.pev_tail % MW_QX_PROC_EVQ];
        G.pev_tail++;
    }
    r.pending = G.pev_head - G.pev_tail;
    r.dropped = G.pev_dropped;
    pthread_mutex_unlock(&G.lock);
    return mw_qx_devctl_reply(ctp, msg, &r, sizeof r);
}

/* ---- main ---- */

static void proc_init(int i, const char *name, int nj, int want, const char *args)
{
    G.p[i].name = name;
    G.p[i].nj = nj;
    G.p[i].want = want;
    snprintf(G.p[i].args, sizeof G.p[i].args, "%s", args);
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    char plant_args[96];
    mw_qx_init("supervisord");
    G.scenario = MW_SCN_HIGHWAY_TRUCK;
    G.seed = mw_qx_now_ns() % 1000000007u;
    G.plant_fd = -1;
    G.probe_fd = -1;
    snprintf(G.bindir, sizeof G.bindir, "%s", MW_QX_BINDIR);
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scenario") == 0 && i + 1 < argc) {
            G.scenario = mw_plant_scenario_id(argv[++i]);
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            G.seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--bindir") == 0 && i + 1 < argc) {
            snprintf(G.bindir, sizeof G.bindir, "%s", argv[++i]);
        } else {
            G.scenario = 0u;
            break;
        }
    }
    if (G.scenario == 0u) {
        fprintf(stderr, "usage: supervisord [--scenario straight|curve|highway_truck|volunteer_protocol] "
                        "[--seed N] [--bindir DIR]\n");
        return 2;
    }
    if (getuid() != 0) {
        mw_qx_log("must start as root (it spawns the daemons, which set priorities and drop to their uids)");
        return 1;
    }
    pthread_mutex_init(&G.lock, NULL);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    (void)mkdir(MW_QX_DIR, 0755);
    (void)mkdir(MW_QX_LOGDIR, 0755);
    if (mw_qx_self_runmask(MW_CPU_SERVICE) != 0 || mw_qx_self_sched(SCHED_FIFO, MW_PRIO_SUPERVISOR) != 0) {
        return 1;
    }
    snprintf(plant_args, sizeof plant_args, "--scenario %s --seed %llu", mw_plant_scenario_name(G.scenario),
             (unsigned long long)G.seed);
    proc_init(P_PLANT, "plantd", (int)MW_NJ_PROC_PLANTD, 1, plant_args);
    proc_init(P_ARBITER, "arbiterd", (int)MW_NJ_PROC_ARBITERD, 1, "");
    proc_init(P_DRIVER, "driver_detd", (int)MW_NJ_PROC_DRIVER_DETD, 1, "");
    proc_init(P_RESCUE, "rescue_aid", (int)MW_NJ_PROC_RESCUE_AID, 1, "");
    proc_init(P_TELEM, "telemetryd", (int)MW_NJ_PROC_TELEMETRYD, 1, "");
    proc_init(P_HOG, "hogd", (int)MW_NJ_PROC_HOGD, 0, "--prio 14 --seconds 60");
    proc_init(P_PROBE, "probe", -1, 0, "");
    {
        /* supervisord itself is the first entry of the proc line */
        proc_t self;
        memset(&self, 0, sizeof self);
        self.nj = (int)MW_NJ_PROC_SUPERVISORD;
        pev_push(&self, MW_NJ_PST_RUNNING, getpid());
    }

    /* our own path first, so telemetryd can open it as soon as it starts */
    if (mw_qx_rm_init(&G.ctl, _NTO_CHF_FIXED_PRIORITY) != 0) {
        return 1;
    }
    G.ctl.cf.open = ctl_open;
    G.ctl.iof.write = ctl_write;
    G.ctl.iof.devctl = ctl_devctl;
    /* 0660: telemetryd (uid 1004, gid 1000) opens O_RDWR to drain process events;
     * ctl_open still refuses every uid but root and 1004 */
    if (mw_qx_rm_attach(&G.ctl, MW_PATH_CTL, 0660, 0, (gid_t)MW_GID_MINDWIRE) != 0 ||
        mw_qx_rm_threads(&G.ctl, 1, MW_PRIO_SUPERVISOR, MW_CPU_SERVICE) != 0) {
        return 1;
    }
    pthread_mutex_lock(&G.lock);
    (void)spawn_proc(&G.p[P_PLANT], "plantd");
    pthread_mutex_unlock(&G.lock);
    wait_path(MW_PATH_PLANT, 5000);
    G.plant_fd = mw_qx_open_retry(MW_PATH_PLANT, O_RDONLY, 5000);
    if (G.plant_fd < 0) {
        mw_qx_log("open(%s): %s", MW_PATH_PLANT, strerror(errno));
    }
    pthread_mutex_lock(&G.lock);
    (void)spawn_proc(&G.p[P_ARBITER], "arbiterd");
    pthread_mutex_unlock(&G.lock);
    wait_path(MW_PATH_STEER, 5000);
    pthread_mutex_lock(&G.lock);
    (void)spawn_proc(&G.p[P_DRIVER], "driver_detd");
    (void)spawn_proc(&G.p[P_RESCUE], "rescue_aid");
    (void)spawn_proc(&G.p[P_TELEM], "telemetryd");
    pthread_mutex_unlock(&G.lock);
    mw_qx_log("system up: %s seed %llu; ctl on %s; prio %d cpu 1; %s", mw_plant_scenario_name(G.scenario),
              (unsigned long long)G.seed, MW_PATH_CTL, MW_PRIO_SUPERVISOR, mw_qx_secpol_desc());
    monitor();
    shutdown_all();
    return 0;
}
