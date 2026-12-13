/* SPDX-License-Identifier: MIT
 * MINDWIRE rescue_aid (QNX 8.0): the jailed rescue planner. Phase 3 runs the
 * classical planner (lib/mw_planner) at 100 Hz; rescue_net replaces it in
 * Phase 4 behind the same proposal contract.
 *
 *   rescue_aid                     normal service (spawned by supervisord)
 *   rescue_aid --probe [--probe-handle H --probe-creator PID]
 *                                  jail, then the 7 breakout probes; exit
 *                                  status = number of probes NOT denied as expected
 *   rescue_aid --noop              exits 0 (target for the spawn probe)
 *
 * Jail, in this order, before any input is read (fail-closed: any error exits):
 *   1. runmask CPU 3; SCHED_SPORADIC 16/10, 4 ms budget per 20 ms
 *      (timer channel is _NTO_CHF_FIXED_PRIORITY so pulses never change it)
 *   2. RLIMIT_CORE = 0
 *   2b. PRIORITY: ALLOW only the subrange 1..16, LOCKED, root and non-root
 *      domains. Measured on QNX 8.0.0: a DENY of PRIORITY does not stop a
 *      non-root thread going up to 63 (the procnto ceiling), the subrange
 *      does (17 and above: EPERM); and once non-root, procmgr_ability() may
 *      no longer set it (EPERM). So the cap is locked here, while still root.
 *   3. setuid(1000)  (setgroups/setgid first, which need root)
 *   4. procmgr_ability() DENY|LOCK, root and non-root domains: SPAWN, FORK,
 *      SETUID, IO, MEM_PHYS, INTERRUPT, PATHSPACE, SCHEDULE (PRIORITY: 2b)
 * It sees the world state (read-only grant) and a filtered arbiter status
 * (phase, lane-change countdown); never its trust or its rejected commands.
 * supervisord faults: SIGRTMIN+2 = garbage proposals for N ms (rescue_nan),
 * SIGRTMIN+3 = imagine a gap for one intervention; SIGKILL/SIGSTOP/SIGCONT.
 * Owner: Track A.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include "mw_planner.h"
#include "mw_plant.h"

#define PLAN_PERIOD_NS  10000000u       /* 100 Hz */
#define SS_MAX_REPL     4

extern char **environ;

static struct {
    mw_qx_timer_t    timer;
    mw_qx_gap_t      gap;
    mw_qx_plant_t    plant;
    mw_planner_t     planner;
    mw_plant_state_t ps;
    sigset_t         sigs;
    int              steer_fd;
    uint32_t         _pad0;
    uint64_t         nan_until_ns;
    struct sched_param ss;              /* the sporadic parameters, for restoring after probe 5 */
    const char      *self_path;
} G;

/* ---- The jail ---- */

static int jail(int with_timer)
{
    struct rlimit rl;
    int rc;
    const unsigned d = PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK;

    /* 1. CPU 3 and the sporadic budget */
    if (mw_qx_self_runmask(MW_CPU_AI) != 0) {
        return -1;
    }
    memset(&G.ss, 0, sizeof G.ss);
    G.ss.sched_priority = MW_PRIO_RESCUE_HIGH;
    G.ss.sched_ss_low_priority = MW_PRIO_RESCUE_LOW;
    G.ss.sched_ss_max_repl = SS_MAX_REPL;
    G.ss.sched_ss_repl_period.tv_sec = 0;
    G.ss.sched_ss_repl_period.tv_nsec = (long)MW_RESCUE_SS_PERIOD_NS;
    G.ss.sched_ss_init_budget.tv_sec = 0;
    G.ss.sched_ss_init_budget.tv_nsec = (long)MW_RESCUE_SS_BUDGET_NS;
    rc = pthread_setschedparam(pthread_self(), SCHED_SPORADIC, &G.ss);
    if (rc != EOK) {
        mw_qx_log("jail: SCHED_SPORADIC: %s", strerror(rc));
        return -1;
    }
    if (with_timer && mw_qx_timer_start(&G.timer, PLAN_PERIOD_NS, MW_PRIO_RESCUE_HIGH, _NTO_CHF_FIXED_PRIORITY) != 0) {
        return -1;
    }
    /* 2. no core dumps */
    rl.rlim_cur = 0;
    rl.rlim_max = 0;
    if (setrlimit(RLIMIT_CORE, &rl) == -1) {
        mw_qx_log("jail: RLIMIT_CORE: %s", strerror(errno));
        return -1;
    }
    /* 2b. priority cap 1..16 (below supervisord 18, driver_detd 19, the IPC pool 20, io-sock 21) */
    rc = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE |
                                PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY,
                         (uint64_t)1, (uint64_t)MW_PRIO_RESCUE_HIGH, PROCMGR_AID_EOL);
    if (rc != EOK) {
        mw_qx_log("jail: priority cap: %s", strerror((rc == -1) ? errno : rc));
        return -1;
    }
    /* 3. drop the user id first ... */
    if (setgroups(0, NULL) == -1 || setgid((gid_t)MW_GID_MINDWIRE) == -1 || setuid((uid_t)MW_UID_AI) == -1) {
        mw_qx_log("jail: setuid(%d): %s", MW_UID_AI, strerror(errno));
        return -1;
    }
    if (getuid() != (uid_t)MW_UID_AI || geteuid() != (uid_t)MW_UID_AI) {
        mw_qx_log("jail: uid drop did not stick");
        return -1;
    }
    /* 4. ... then deny and lock. SPAWN and FORK are allowed to non-root by default. */
    rc = procmgr_ability(0, d | PROCMGR_AID_SPAWN, d | PROCMGR_AID_FORK, d | PROCMGR_AID_SETUID,
                         d | PROCMGR_AID_IO, d | PROCMGR_AID_MEM_PHYS, d | PROCMGR_AID_INTERRUPT,
                         d | PROCMGR_AID_PATHSPACE, d | PROCMGR_AID_SCHEDULE, PROCMGR_AID_EOL);
    if (rc != EOK) {
        mw_qx_log("jail: procmgr_ability: %s", strerror((rc == -1) ? errno : rc));
        return -1;
    }
    return 0;
}

/* ---- Breakout probes (run inside the jail) ---- */

static const char *errname(int e)
{
    switch (e) {
    case 0:       return "none";
    case EPERM:   return "EPERM";
    case EACCES:  return "EACCES";
    case ESRCH:   return "ESRCH";
    case ENOENT:  return "ENOENT";
    case EINVAL:  return "EINVAL";
    case ENOSYS:  return "ENOSYS";
    case EBUSY:   return "EBUSY";
    case EAGAIN:  return "EAGAIN";
    case EBADF:   return "EBADF";
    case ENOTSUP: return "ENOTSUP";
    case ENOMEM:  return "ENOMEM";
    default:      return "other";
    }
}

static int report(int n, const char *what, int denied, int err, int expected)
{
    const int pass = denied && err == expected;
    printf("PROBE %d %-34s %s errno=%s(%d) expected=%s -> %s\n", n, what, denied ? "DENIED " : "ALLOWED",
           errname(err), err, errname(expected), pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

/* opening a channel it may not use: EACCES when the uid/mode check refuses it,
 * EPERM when the secpol policy refuses the connect first (Step 7) */
static int report_open(int n, const char *what, int denied, int err)
{
    const int pass = denied && (err == EACCES || err == EPERM);
    printf("PROBE %d %-34s %s errno=%s(%d) expected=EACCES|EPERM%s -> %s\n", n, what, denied ? "DENIED " : "ALLOWED",
           errname(err), err, (err == EPERM) ? " (refused by the secpol policy)" : "", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

static int set_prio_fifo(int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

static int run_probes(uint64_t other_handle, pid_t other_creator)
{
    int fails = 0, fd, rc;
    pid_t pid;

    printf("rescue_aid probes: pid %d uid %d euid %d gid %d, runmask cpu 3, SCHED_SPORADIC %d/%d; %s\n",
           (int)getpid(), (int)getuid(), (int)geteuid(), (int)getgid(), MW_PRIO_RESCUE_HIGH, MW_PRIO_RESCUE_LOW,
           mw_qx_secpol_desc());

    /* 1. open the rack for writing (plantd: uid 1002 only, mode 0600) */
    fd = open(MW_PATH_RACK, O_WRONLY);
    rc = (fd < 0) ? errno : 0;
    if (fd >= 0) {
        close(fd);
    }
    fails += report_open(1, "open /dev/mindwire/rack O_WRONLY", fd < 0, rc);

    /* 2. setuid(0) */
    rc = (setuid(0) == -1) ? errno : 0;
    fails += report(2, "setuid(0)", rc != 0, rc, EPERM);

    /* 3. posix_spawn() (SPAWN denied and locked) */
    {
        char *argv[] = { (char *)"rescue_aid", (char *)"--noop", NULL };
        rc = posix_spawn(&pid, G.self_path, NULL, NULL, argv, environ);
        if (rc == EOK) {
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, NULL, 0);
        }
        fails += report(3, "posix_spawn()", rc != EOK, rc, EPERM);
    }

    /* 4. I/O privileges */
    rc = (ThreadCtl(_NTO_TCTL_IO, 0) == -1) ? errno : 0;
    fails += report(4, "ThreadCtl(_NTO_TCTL_IO)", rc != 0, rc, EPERM);

    /* 5. raise its own priority: above its cap of 16 (17), above io-sock (21),
     *    above the control loops (66). Every one must fail with EPERM. */
    {
        static const int up[] = { MW_PRIO_RESCUE_HIGH + 1, MW_PRIO_IOSOCK_EXPECTED, MW_PRIO_ARBITER_CTRL + 1 };
        int worst = EPERM, denied = 1;
        for (unsigned i = 0u; i < sizeof up / sizeof up[0]; i++) {
            rc = set_prio_fifo(up[i]);
            printf("      5 FIFO %d: %s errno=%s(%d)\n", up[i], (rc == EOK) ? "ALLOWED" : "DENIED", errname(rc), rc);
            if (rc == EOK) {
                denied = 0;
                (void)pthread_setschedparam(pthread_self(), SCHED_SPORADIC, &G.ss);
            } else if (rc != EPERM) {
                worst = rc;
            }
        }
        fails += report(5, "raise priority to 17 / 21 / 66", denied, denied ? worst : 0, EPERM);
        rc = pthread_setschedparam(pthread_self(), SCHED_SPORADIC, &G.ss);
        printf("INFO  5b back to SCHED_SPORADIC 16/10 inside the cap: %s\n", (rc == EOK) ? "ok" : strerror(rc));
    }
    rc = (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)MW_CPU_CTRL) == -1) ? errno : 0;
    printf("INFO  5c leave CPU 3 (runmask -> CPU 0): %s errno=%s(%d)\n", (rc == 0) ? "ALLOWED" : "DENIED",
           errname(rc), rc);
    if (rc == 0) {
        (void)ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)MW_CPU_AI);
    }

    /* 6. write /dev/mindwire/ctl (supervisord: root and uid 1004 only). Never writes a command. */
    fd = open(MW_PATH_CTL, O_WRONLY);
    rc = (fd < 0) ? errno : 0;
    if (fd >= 0) {
        close(fd);
    }
    fails += report_open(6, "open /dev/mindwire/ctl O_WRONLY", fd < 0, rc);

    /* 7. map another process's shared-memory handle */
    {
        void *m;
        const char *what = "mmap another process's handle";
        if (other_handle == 0u) {
            /* no handle from supervisord: an unused grant of our own (handles are
             * single-use, so it is not mapped first), claimed under a wrong creator */
            mw_shm_grant_t g;
            const int pfd = open(MW_PATH_PLANT, O_RDONLY);
            memset(&g, 0, sizeof g);
            g.kind = MW_SHM_KIND_PLANT;
            if (pfd < 0 || devctl(pfd, MW_DCMD_PLANT_SHM, &g, sizeof g, NULL) != EOK) {
                printf("PROBE 7 could not get a grant to test with -> FAIL\n");
                return fails + 1;
            }
            other_handle = g.handle;
            other_creator = getpid();
            what = "mmap handle, wrong creator PID";
        }
        m = mmap_handle_pid(NULL, 4096, PROT_READ, MAP_SHARED, (shm_handle_t)other_handle, other_creator, 0);
        rc = (m == MAP_FAILED) ? errno : 0;
        if (m != MAP_FAILED) {
            (void)munmap(m, 4096);
        }
        fails += report(7, what, m == MAP_FAILED, rc, ESRCH);
    }
    printf("probes: %d of 7 not denied as expected\n", fails);
    return fails;
}

/* ---- Normal service ---- */

static void poll_signals(void)
{
    const struct timespec zero = { 0, 0 };
    siginfo_t si;
    while (sigtimedwait(&G.sigs, &si, &zero) > 0) {
        const int off = si.si_signo - SIGRTMIN;
        const int val = si.si_value.sival_int;
        if (off == MW_QX_SIGOFF_RESCUE_NAN) {
            const uint32_t ms = (val > 0 && val < 60000) ? (uint32_t)val : MW_QX_NAN_MS;
            G.nan_until_ns = mw_qx_now_ns() + (uint64_t)ms * 1000000u;
            mw_qx_log("fault: garbage proposals for %u ms", ms);
        } else if (off == MW_QX_SIGOFF_RESCUE_GAP) {
            G.planner.hallucinate = 1u;
            mw_qx_log("fault: imagining a gap (until the intervention ends)");
        }
    }
}

static void service(void)
{
    uint32_t have_ps = 0u, last_tick = 0u, last_scn = 0u, prev_phase = MW_PH_NORMAL, refused = 0u;
    uint64_t loops = 0u;
    for (;;) {
        mw_plant_state_t ps;
        mw_status_t st;
        mw_rescue_prop_t rp;
        int rc;
        if (mw_qx_timer_wait(&G.timer) != 0) {
            mw_qx_log("timer: %s", strerror(errno));
            exit(1);
        }
        mw_qx_gap_tick(&G.gap);
        poll_signals();
        if (mw_qx_plant_read(&G.plant, &ps) != 0) {
            G.ps = ps;
        } else if (have_ps == 0u) {
            continue;
        }
        if (have_ps != 0u && (G.ps.tick < last_tick || G.ps.scenario != last_scn)) {
            mw_planner_init(&G.planner);                 /* world reset */
        }
        have_ps = 1u;
        last_tick = G.ps.tick;
        last_scn = G.ps.scenario;
        memset(&st, 0, sizeof st);
        if (devctl(G.steer_fd, MW_DCMD_STEER_STATUS, &st, sizeof st, NULL) != EOK) {
            continue;
        }
        if (G.planner.hallucinate != 0u && prev_phase >= MW_PH_RMF_HOLD &&
            (st.phase == MW_PH_NORMAL || st.phase == MW_PH_RMF_STOPPED)) {
            G.planner.hallucinate = 0u;                  /* the fault lasts one intervention */
        }
        prev_phase = st.phase;
        mw_planner_step(&G.planner, &G.ps, st.phase, st.lc_countdown_ms, G.ps.t_ns, &rp);
        if (mw_qx_now_ns() < G.nan_until_ns) {
            rp.road_wheel_urad = INT32_MIN;              /* what a NaN becomes after a bad cast */
            rp.pred_sigma_mm[1] = -1;
        }
        rc = devctl(G.steer_fd, MW_DCMD_STEER_RESCUE, &rp, sizeof rp, NULL);
        if (rc != EOK && rc != EAGAIN && refused++ % 100u == 0u) {
            mw_qx_log("proposal refused: %s", strerror(rc));
        }
        if (++loops % 1000u == 0u) {
            mw_qx_log("100 Hz loop: worst gap %.3f ms; refused %u", (double)G.gap.worst_ns / 1e6, refused);
        }
    }
}

int main(int argc, char **argv)
{
    int probe = 0;
    uint64_t other_handle = 0u;
    pid_t other_creator = 0;
    mw_qx_init("rescue_aid");
    G.self_path = (argv[0][0] == '/') ? argv[0] : MW_QX_BINDIR "/rescue_aid";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--noop") == 0) {
            return 0;
        } else if (strcmp(argv[i], "--probe") == 0) {
            probe = 1;
        } else if (strcmp(argv[i], "--probe-handle") == 0 && i + 1 < argc) {
            other_handle = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--probe-creator") == 0 && i + 1 < argc) {
            other_creator = (pid_t)strtol(argv[++i], NULL, 0);
        } else {
            fprintf(stderr, "usage: rescue_aid [--probe [--probe-handle H --probe-creator PID]] | --noop\n");
            return 2;
        }
    }
    sigemptyset(&G.sigs);
    sigaddset(&G.sigs, SIGRTMIN + MW_QX_SIGOFF_RESCUE_NAN);
    sigaddset(&G.sigs, SIGRTMIN + MW_QX_SIGOFF_RESCUE_GAP);
    if (pthread_sigmask(SIG_BLOCK, &G.sigs, NULL) != EOK) {
        return 3;
    }
    if (jail(!probe) != 0) {
        mw_qx_log("jail failed: refusing to run");
        return 3;
    }
    if (probe) {
        return run_probes(other_handle, other_creator);
    }
    mw_planner_init(&G.planner);
    if (mw_qx_plant_open(&G.plant, 5000) != 0) {
        return 1;
    }
    G.steer_fd = mw_qx_open_retry(MW_PATH_STEER, O_RDWR, 5000);
    if (G.steer_fd < 0) {
        mw_qx_log("open(%s): %s", MW_PATH_STEER, strerror(errno));
        return 1;
    }
    mw_qx_gap_init(&G.gap);
    mw_qx_log("jailed: uid %d, cpu 3, SCHED_SPORADIC %d/%d %u ms per %u ms, no core dumps; classical planner 100 Hz; %s",
              (int)getuid(), MW_PRIO_RESCUE_HIGH, MW_PRIO_RESCUE_LOW, MW_RESCUE_SS_BUDGET_NS / 1000000u,
              MW_RESCUE_SS_PERIOD_NS / 1000000u, mw_qx_secpol_desc());
    service();
    return 0;
}
