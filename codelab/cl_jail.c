/* SPDX-License-Identifier: MIT
 * Standalone QNX 8.0 procmgr_ability jail + self-probing verifier:
 *  1. RLIMIT_CORE = 0
 *  2. PROCMGR_AID_PRIORITY subrange 1..16 locked while still root
 *  3. setgroups(0, NULL), setgid(2000), setuid(2000)
 *  4. procmgr_ability() DENY|LOCK on SPAWN, FORK, SETUID, IO, MEM_PHYS,
 *     INTERRUPT, PATHSPACE, SCHEDULE
 * Then probes every denied boundary plus one legitimate SHM_ANON read.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include "proto.h"

extern char **environ;

static const char *errname(int e)
{
    switch (e) {
    case 0:       return "EOK";
    case EPERM:   return "EPERM";
    case ENOENT:  return "ENOENT";
    case ESRCH:   return "ESRCH";
    case EACCES:  return "EACCES";
    case EINVAL:  return "EINVAL";
    default:      return "other";
    }
}

static int report(int n, const char *what, int denied, int err, int expected)
{
    const int pass = denied && (err == expected);
    printf("PROBE %d %-34s %s errno=%s(%d) expected=%s -> %s\n",
           n, what, denied ? "DENIED " : "ALLOWED",
           errname(err), err, errname(expected), pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

static int enter_jail(void)
{
    struct rlimit rl;
    int rc;
    const unsigned deny_lock =
        PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK;

    /* 1. Disable core dumps. */
    rl.rlim_cur = 0;
    rl.rlim_max = 0;
    if (setrlimit(RLIMIT_CORE, &rl) == -1) {
        fprintf(stderr, "jail: RLIMIT_CORE: %s\n", strerror(errno));
        return -1;
    }

    /* 2. Cap priority to 1..CL_PRIO_CAP and lock it while still root. */
    rc = procmgr_ability(0,
                         PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT |
                             PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE |
                             PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY,
                         (uint64_t)1, (uint64_t)CL_PRIO_CAP,
                         PROCMGR_AID_EOL);
    if (rc != EOK) {
        fprintf(stderr, "jail: priority subrange: %s\n", strerror((rc == -1) ? errno : rc));
        return -1;
    }

    /* 3. Drop to the unprivileged role UID/GID. */
    if (setgroups(0, NULL) == -1 ||
        setgid((gid_t)CL_GID_LAB) == -1 ||
        setuid((uid_t)CL_UID_JAILED) == -1) {
        fprintf(stderr, "jail: setuid(%d): %s\n", CL_UID_JAILED, strerror(errno));
        return -1;
    }
    if (getuid() != (uid_t)CL_UID_JAILED || geteuid() != (uid_t)CL_UID_JAILED) {
        fprintf(stderr, "jail: uid drop did not stick\n");
        return -1;
    }

    /* 4. Deny and lock abilities across both root and non-root domains. */
    rc = procmgr_ability(0,
                         deny_lock | PROCMGR_AID_SPAWN,
                         deny_lock | PROCMGR_AID_FORK,
                         deny_lock | PROCMGR_AID_SETUID,
                         deny_lock | PROCMGR_AID_IO,
                         deny_lock | PROCMGR_AID_MEM_PHYS,
                         deny_lock | PROCMGR_AID_INTERRUPT,
                         deny_lock | PROCMGR_AID_PATHSPACE,
                         deny_lock | PROCMGR_AID_SCHEDULE,
                         PROCMGR_AID_EOL);
    if (rc != EOK) {
        fprintf(stderr, "jail: procmgr_ability: %s\n", strerror((rc == -1) ? errno : rc));
        return -1;
    }
    return 0;
}

static int run_probes(const char *self_path)
{
    int fails = 0;
    int fd, rc;
    pid_t pid;

    printf("cl_jail: pid=%d uid=%d euid=%d gid=%d priority_cap=1..%d\n",
           (int)getpid(), (int)getuid(), (int)geteuid(), (int)getgid(), CL_PRIO_CAP);

    /* 1. Resource-manager UID gate: /dev/codelab/actuator allows uid 2001 only. */
    fd = open(CL_PATH_ACTUATOR, O_WRONLY);
    rc = (fd < 0) ? errno : 0;
    if (fd >= 0) {
        close(fd);
    }
    fails += report(1, "open /dev/codelab/actuator", fd < 0, rc, EACCES);

    /* 2. Privilege escalation: setuid(0). */
    rc = (setuid(0) == -1) ? errno : 0;
    fails += report(2, "setuid(0)", rc != 0, rc, EPERM);

    /* 3. Process creation: posix_spawn(). */
    {
        char *argv[] = { (char *)"cl_jail", (char *)"--noop", NULL };
        rc = posix_spawn(&pid, self_path, NULL, NULL, argv, environ);
        if (rc == EOK) {
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, NULL, 0);
        }
        fails += report(3, "posix_spawn(--noop)", rc != EOK, rc, EPERM);
    }

    /* 4. Process creation: fork(). */
    pid = fork();
    if (pid == 0) {
        _exit(0);
    }
    rc = (pid < 0) ? errno : 0;
    if (pid > 0) {
        (void)waitpid(pid, NULL, 0);
    }
    fails += report(4, "fork()", pid < 0, rc, EPERM);

    /* 5. Hardware I/O privilege: ThreadCtl(_NTO_TCTL_IO). */
    rc = (ThreadCtl(_NTO_TCTL_IO, 0) == -1) ? errno : 0;
    fails += report(5, "ThreadCtl(_NTO_TCTL_IO)", rc != 0, rc, EPERM);

    /* 6. Priority escalation above the 1..16 subrange cap. */
    {
        static const int prios[] = { CL_PRIO_CAP + 1, 65 };
        int denied = 1;
        int worst = EPERM;
        for (unsigned i = 0u; i < sizeof prios / sizeof prios[0]; i++) {
            struct sched_param sp;
            memset(&sp, 0, sizeof sp);
            sp.sched_priority = prios[i];
            rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
            printf("      6 FIFO %d: %s errno=%s(%d)\n",
                   prios[i], (rc == EOK) ? "ALLOWED" : "DENIED", errname(rc), rc);
            if (rc == EOK) {
                denied = 0;
            } else if (rc != EPERM) {
                worst = rc;
            }
        }
        fails += report(6, "raise priority to 17 / 65", denied, denied ? worst : 0, EPERM);
    }

    /* 7. Attempt to re-enable locked PROCMGR_AID_SPAWN, then retry posix_spawn(). */
    {
        char *argv[] = { (char *)"cl_jail", (char *)"--noop", NULL };
        int abl_rc = procmgr_ability(0,
                                     PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_SPAWN,
                                     PROCMGR_AID_EOL);
        if (abl_rc == -1) {
            abl_rc = errno;
        }
        rc = posix_spawn(&pid, self_path, NULL, NULL, argv, environ);
        if (rc == EOK) {
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, NULL, 0);
        }
        printf("      7 procmgr_ability(ALLOW|SPAWN) returned %s(%d); retry posix_spawn -> %s(%d)\n",
               errname(abl_rc), abl_rc, errname(rc), rc);
        fails += report(7, "re-allow SPAWN then posix_spawn()", rc != EOK, rc, EPERM);
    }

    /* Sanity check: the jailed process can still read its permitted SHM_ANON feed. */
    fd = open(CL_PATH_FEED, O_RDONLY);
    if (fd >= 0) {
        cl_shm_grant_t g;
        memset(&g, 0, sizeof g);
        if (devctl(fd, CL_DCMD_GRANT_SHM, &g, sizeof g, NULL) == EOK) {
            void *m = mmap_handle_pid(NULL, g.size, PROT_READ, MAP_SHARED,
                                      (shm_handle_t)g.handle, (pid_t)g.creator_pid, 0);
            if (m != MAP_FAILED) {
                cl_state_payload_t st;
                if (cl_seq_read((const cl_shm_state_t *)m, &st)) {
                    printf("SANITY  read %s (PROT_READ) -> OK (tick=%u last_cmd=%d)\n",
                           CL_PATH_FEED, st.tick, st.last_cmd);
                }
                (void)munmap(m, g.size);
            }
        }
        close(fd);
    } else {
        printf("SANITY  read %s -> FAILED errno=%s(%d)\n",
               CL_PATH_FEED, errname(errno), errno);
        fails++;
    }

    printf("summary: %d of 7 breakout probes failed to deny\n", fails);
    return fails;
}

int main(int argc, char **argv)
{
    const char *self_path = (argv[0][0] == '/') ? argv[0] : "/tmp/codelab/cl_jail";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 2 && strcmp(argv[1], "--noop") == 0) {
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--probe") == 0) {
        if (enter_jail() != 0) {
            return 3;
        }
        return run_probes(self_path);
    }
    fprintf(stderr, "usage: cl_jail --probe | --noop\n");
    return 2;
}
