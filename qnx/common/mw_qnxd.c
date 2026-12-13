/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 3: shared QNX daemon helpers. See qnx/common/mw_qnxd.h.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/siginfo.h>
#include <sys/syspage.h>
#include <secpol/secpol.h>             /* after sys/dispatch.h (via mw_qnxd.h) */

static const char *g_name = "mindwire";

void mw_qx_init(const char *name)
{
    g_name = (name != NULL) ? name : g_name;
    setvbuf(stderr, NULL, _IOLBF, 0);
    setvbuf(stdout, NULL, _IOLBF, 0);
}

uint64_t mw_qx_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

void mw_qx_log(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    const uint64_t ms = mw_qx_now_ns() / 1000000u;
    int n = snprintf(line, sizeof line, "[%llu.%03llu] %s[%d]: ", (unsigned long long)(ms / 1000u),
                     (unsigned long long)(ms % 1000u), g_name, (int)getpid());
    if (n < 0 || (size_t)n >= sizeof line) {
        n = 0;
    }
    va_start(ap, fmt);
    (void)vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
}

int mw_qx_self_sched(int policy, int prio)
{
    struct sched_param sp;
    int rc;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    rc = pthread_setschedparam(pthread_self(), policy, &sp);
    if (rc != EOK) {
        mw_qx_log("pthread_setschedparam(%d, %d): %s", policy, prio, strerror(rc));
        return -1;
    }
    return 0;
}

int mw_qx_self_runmask(unsigned mask)
{
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)mask) == -1) {
        mw_qx_log("ThreadCtl(_NTO_TCTL_RUNMASK, 0x%x): %s", mask, strerror(errno));
        return -1;
    }
    return 0;
}

int mw_qx_drop(uid_t uid, int keep_priority)
{
    if (keep_priority) {
        /* threads and timer pulses above 63 stay legal after the uid drop */
        int rc = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_PRIORITY,
                                 PROCMGR_AID_EOL);
        if (rc != EOK) {
            mw_qx_log("procmgr_ability(keep PRIORITY): %s", strerror((rc == -1) ? errno : rc));
            return -1;
        }
    }
    if (setgroups(0, NULL) == -1) {
        mw_qx_log("setgroups: %s", strerror(errno));
        return -1;
    }
    if (setgid((gid_t)MW_GID_MINDWIRE) == -1) {
        mw_qx_log("setgid(%d): %s", MW_GID_MINDWIRE, strerror(errno));
        return -1;
    }
    if (setuid(uid) == -1) {
        mw_qx_log("setuid(%d): %s", (int)uid, strerror(errno));
        return -1;
    }
    if (getuid() != uid || geteuid() != uid) {
        mw_qx_log("uid drop did not stick");
        return -1;
    }
    return 0;
}

int mw_qx_open_retry(const char *path, int oflag, int timeout_ms)
{
    const uint64_t until = mw_qx_now_ns() + (uint64_t)((timeout_ms > 0) ? timeout_ms : 0) * 1000000u;
    for (;;) {
        int fd = open(path, oflag);
        if (fd >= 0) {
            return fd;
        }
        if ((errno != ENOENT && errno != ENOTCONN) || mw_qx_now_ns() >= until) {
            return -1;
        }
        (void)usleep(20000);
    }
}

/* ---- Timing ---- */

void mw_qx_gap_init(mw_qx_gap_t *g)
{
    memset(g, 0, sizeof *g);
    g->cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
}

void mw_qx_gap_tick(mw_qx_gap_t *g)
{
    const uint64_t now = ClockCycles();
    if (g->prev != 0u && g->cps != 0u) {
        int64_t dc = (int64_t)(now - g->prev);          /* signed: never trust an unsigned wrap */
        uint64_t ns, b;
        if (dc < 0) {
            g->negative++;
            dc = 0;
        }
        ns = ((uint64_t)dc * 1000000000u) / g->cps;
        g->n++;
        g->late += (ns > 2000000u) ? 1u : 0u;
        g->worst_ns = (ns > g->worst_ns) ? ns : g->worst_ns;
        b = ns / 10000u;
        g->hist[(b < MW_QX_HIST_N - 1u) ? b : MW_QX_HIST_N - 1u]++;
    }
    g->prev = now;
}

uint64_t mw_qx_gap_pct_ns(const mw_qx_gap_t *g, uint32_t permille)
{
    const uint64_t target = (g->n * permille + 999u) / 1000u;
    uint64_t seen = 0u;
    if (g->n == 0u) {
        return 0u;
    }
    for (uint32_t i = 0u; i < MW_QX_HIST_N; i++) {
        seen += g->hist[i];
        if (seen >= target) {
            return (uint64_t)(i + 1u) * 10000u;
        }
    }
    return (uint64_t)MW_QX_HIST_N * 10000u;
}

/* ---- Timer ---- */

int mw_qx_timer_start(mw_qx_timer_t *t, uint64_t period_ns, int prio, unsigned chflags)
{
    struct sigevent ev;
    struct itimerspec its;
    t->chid = ChannelCreate(_NTO_CHF_PRIVATE | chflags);
    if (t->chid == -1) {
        mw_qx_log("ChannelCreate(timer): %s", strerror(errno));
        return -1;
    }
    t->coid = ConnectAttach(0, 0, t->chid, _NTO_SIDE_CHANNEL, 0);
    if (t->coid == -1) {
        mw_qx_log("ConnectAttach(timer): %s", strerror(errno));
        return -1;
    }
    SIGEV_PULSE_INIT(&ev, t->coid, prio, MW_QX_PULSE_TICK, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &t->tid) == -1) {
        mw_qx_log("timer_create: %s", strerror(errno));
        return -1;
    }
    /* designated initialisers: QNX orders it_value before it_interval */
    memset(&its, 0, sizeof its);
    its.it_value.tv_sec = (time_t)(period_ns / 1000000000u);
    its.it_value.tv_nsec = (long)(period_ns % 1000000000u);
    its.it_interval = its.it_value;
    if (timer_settime(t->tid, (int)TIMER_PRECISE, &its, NULL) == -1) {
        mw_qx_log("timer_settime: %s", strerror(errno));
        return -1;
    }
    return 0;
}

int mw_qx_timer_wait(mw_qx_timer_t *t)
{
    for (;;) {
        struct _pulse p;
        if (MsgReceivePulse(t->chid, &p, sizeof p, NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (p.code == MW_QX_PULSE_TICK) {
            return 0;
        }
    }
}

/* ---- Resource manager ---- */

static mw_qx_ocb_t *ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    struct _client_info ci;
    mw_qx_ocb_t *o = calloc(1u, sizeof *o);
    (void)attr;
    if (o == NULL) {
        return NULL;
    }
    o->pid = ctp->info.pid;
    o->uid = (uid_t)-1;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) != -1) {
        o->uid = ci.cred.euid;
    }
    return o;
}

static void ocb_free(mw_qx_ocb_t *o)
{
    free(o);
}

int mw_qx_rm_init(mw_qx_rm_t *rm, unsigned chflags)
{
    memset(rm, 0, sizeof *rm);
    rm->chid = ChannelCreate(chflags | _NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK);
    if (rm->chid == -1) {
        mw_qx_log("ChannelCreate(resmgr): %s", strerror(errno));
        return -1;
    }
    rm->dpp = dispatch_create_channel(rm->chid, 0);
    if (rm->dpp == NULL) {
        mw_qx_log("dispatch_create_channel: %s", strerror(errno));
        return -1;
    }
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &rm->cf, _RESMGR_IO_NFUNCS, &rm->iof);
    rm->ocb_funcs.nfuncs = _IOFUNC_NFUNCS;
    rm->ocb_funcs.ocb_calloc = ocb_calloc;
    rm->ocb_funcs.ocb_free = ocb_free;
    rm->mount.funcs = &rm->ocb_funcs;
    rm->id = -1;
    return 0;
}

const char *mw_qx_secpol_desc(void)
{
    static char buf[96];
    uint32_t id = 0u;
    if (secpol_get_policy_id(&id) != 0 || id == 0u) {
        snprintf(buf, sizeof buf, "no secpol policy");
    } else {
        const uint32_t t = secpol_type_id();
        secpol_file_t *h = secpol_open(NULL, 0u);      /* the policy file, for the type's name */
        const char *name = (h != NULL) ? secpol_get_type_name(h, t) : NULL;
        snprintf(buf, sizeof buf, "secpol policy 0x%08x, type %s (%u)", (unsigned)id, (name != NULL) ? name : "?",
                 (unsigned)t);
        if (h != NULL) {
            secpol_close(h);
        }
    }
    return buf;
}

/* secpol_resmgr_attach(): resmgr_attach() plus the policy's mount_point rule for
 * this path (owner, mode) and the policy's channel type for it. With no policy
 * it is plain resmgr_attach() and the uid/gid/mode given here stand. */
int mw_qx_rm_attach(mw_qx_rm_t *rm, const char *path, mode_t mode, uid_t uid, gid_t gid)
{
    resmgr_attr_t ra;
    bool perms_set = false;
    iofunc_attr_init(&rm->attr, S_IFCHR | mode, NULL, NULL);
    rm->attr.uid = uid;
    rm->attr.gid = gid;
    rm->attr.mount = &rm->mount;
    memset(&ra, 0, sizeof ra);
    ra.nparts_max = 1;
    ra.msg_max_size = MW_QX_MSG_MAX;
    rm->path = path;
    rm->id = secpol_resmgr_attach(NULL, rm->dpp, &ra, path, _FTYPE_ANY, 0, &rm->cf, &rm->iof, &rm->attr,
                                  &perms_set);
    if (rm->id == -1) {
        mw_qx_log("secpol_resmgr_attach(%s): %s", path, strerror(errno));
        return -1;
    }
    if (perms_set) {
        mw_qx_log("%s: owner %d:%d mode %03o from the secpol policy", path, (int)rm->attr.uid, (int)rm->attr.gid,
                  (unsigned)(rm->attr.mode & 0777u));
    }
    return 0;
}

static void *rm_loop(void *arg)
{
    mw_qx_rm_t *rm = arg;
    dispatch_context_t *ctp;
    (void)mw_qx_self_runmask(rm->runmask);
    ctp = dispatch_context_alloc(rm->dpp);
    if (ctp == NULL) {
        mw_qx_log("dispatch_context_alloc(%s): %s", rm->path, strerror(errno));
        return NULL;
    }
    for (;;) {
        if (dispatch_block(ctp) == NULL) {
            if (errno != EINTR) {
                mw_qx_log("dispatch_block(%s): %s", rm->path, strerror(errno));
                (void)usleep(1000);
            }
            continue;
        }
        (void)dispatch_handler(ctp);
    }
    return NULL;
}

int mw_qx_rm_threads(mw_qx_rm_t *rm, int n, int prio, unsigned runmask)
{
    pthread_attr_t pa;
    struct sched_param sp;
    rm->runmask = runmask;
    rm->prio = prio;
    pthread_attr_init(&pa);
    pthread_attr_setdetachstate(&pa, PTHREAD_CREATE_DETACHED);
    pthread_attr_setinheritsched(&pa, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&pa, SCHED_FIFO);
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    pthread_attr_setschedparam(&pa, &sp);
    for (int i = 0; i < n; i++) {
        pthread_t tid;
        int rc = pthread_create(&tid, &pa, rm_loop, rm);
        if (rc != EOK) {
            mw_qx_log("pthread_create(%s pool): %s", rm->path, strerror(rc));
            pthread_attr_destroy(&pa);
            return -1;
        }
    }
    pthread_attr_destroy(&pa);
    return 0;
}

int mw_qx_devctl_reply(resmgr_context_t *ctp, io_devctl_t *msg, const void *data, size_t n)
{
    memset(&msg->o, 0, sizeof msg->o);
    msg->o.ret_val = 0;
    msg->o.nbytes = (uint32_t)n;
    if (n > 0u) {
        memcpy(_DEVCTL_DATA(msg->o), data, n);
    }
    SETIOV(ctp->iov, &msg->o, sizeof msg->o + n);
    return _RESMGR_NPARTS(1);
}

int mw_qx_devctl_in(resmgr_context_t *ctp, io_devctl_t *msg, void *data, size_t n)
{
    ssize_t r;
    if (msg->i.nbytes < n) {
        return EINVAL;
    }
    r = resmgr_msgread(ctp, data, n, sizeof msg->i);
    if (r < 0) {
        return errno;
    }
    return ((size_t)r == n) ? EOK : EBADMSG;
}

/* ---- Plant world state, client side ---- */

int mw_qx_plant_open(mw_qx_plant_t *p, int timeout_ms)
{
    mw_shm_grant_t g;
    void *m;
    int rc;
    memset(p, 0, sizeof *p);
    p->fd = mw_qx_open_retry(MW_PATH_PLANT, O_RDONLY, timeout_ms);
    if (p->fd < 0) {
        mw_qx_log("open(%s): %s", MW_PATH_PLANT, strerror(errno));
        return -1;
    }
    memset(&g, 0, sizeof g);
    g.kind = MW_SHM_KIND_PLANT;
    rc = devctl(p->fd, MW_DCMD_PLANT_SHM, &g, sizeof g, NULL);
    if (rc != EOK) {
        mw_qx_log("devctl(PLANT_SHM): %s", strerror(rc));
        return -1;
    }
    if (g.size < sizeof(mw_shm_plant_t)) {
        mw_qx_log("grant too small (%u)", g.size);
        return -1;
    }
    p->handle = (shm_handle_t)g.handle;
    p->creator = (pid_t)g.creator_pid;
    /* NOFD handle: mmap_handle_pid() checks the creator; never shm_open_handle*() */
    m = mmap_handle_pid(NULL, g.size, PROT_READ, MAP_SHARED, p->handle, p->creator, 0);
    if (m == MAP_FAILED) {
        mw_qx_log("mmap_handle_pid: %s", strerror(errno));
        return -1;
    }
    p->shm = m;
    p->size = g.size;
    return 0;
}

int mw_qx_plant_read(mw_qx_plant_t *p, mw_plant_state_t *ps)
{
    mw_shm_plant_t *m = (mw_shm_plant_t *)(uintptr_t)p->shm;
    if (m == NULL) {
        return 0;
    }
    if (mw_seq_read(&m->seq, ps, &m->s, sizeof *ps) == 0) {
        p->fails++;
        return 0;
    }
    return 1;
}
