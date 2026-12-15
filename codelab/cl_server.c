/* SPDX-License-Identifier: MIT
 * Standalone QNX 8.0 codelab server:
 *  - /dev/codelab/actuator: per-client euid check (uid 2001 only, mode 0600)
 *  - /dev/codelab/feed:     mints PID-bound O_RDONLY SHM_ANON handles
 *                           (SHM_CREATE_HANDLE_OPT_NOFD) and revokes them in
 *                           io_close_ocb() on close or client crash (SIGKILL).
 * Drops from root to uid 2002 after setup.
 */
struct cl_ocb;
#define IOFUNC_OCB_T struct cl_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/neutrino.h>

#include "proto.h"

struct cl_ocb {
    iofunc_ocb_t hdr;     /* must be first */
    pid_t        pid;
    uid_t        uid;
    uint32_t     granted;
};

static struct {
    int                   chid;
    dispatch_t           *dpp;
    resmgr_connect_funcs_t act_cf;
    resmgr_io_funcs_t      act_iof;
    iofunc_attr_t          act_attr;
    resmgr_connect_funcs_t feed_cf;
    resmgr_io_funcs_t      feed_iof;
    iofunc_attr_t          feed_attr;
    iofunc_mount_t         mount;
    iofunc_funcs_t         ocb_funcs;
    int                    shm_fd;
    uint32_t               shm_size;
    cl_shm_state_t        *shm;
    _Atomic int32_t        last_cmd;
    _Atomic uint32_t       last_cmd_uid;
    _Atomic uint32_t       grants;
    _Atomic uint32_t       revokes;
    _Atomic int            stop;
} G;

static void srv_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void srv_log(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "cl_server[%d]: ", (int)getpid());
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static int devctl_reply(resmgr_context_t *ctp, io_devctl_t *msg, const void *data, size_t n)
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

/* Extended OCB records the opening client's PID and effective UID. */
static struct cl_ocb *ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    struct _client_info ci;
    struct cl_ocb *o = calloc(1u, sizeof *o);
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

static void ocb_free(struct cl_ocb *o)
{
    free(o);
}

/* ---- /dev/codelab/actuator: uid 2001 only ---- */

static int actuator_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    if (ci.cred.euid != (uid_t)CL_UID_TRUSTED) {
        srv_log("actuator: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)ci.cred.euid);
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

static int actuator_devctl(resmgr_context_t *ctp, io_devctl_t *msg, struct cl_ocb *ocb)
{
    cl_cmd_t cmd;
    ssize_t r;
    int rc = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (rc != _RESMGR_DEFAULT) {
        return rc;
    }
    if ((uint32_t)msg->i.dcmd != (uint32_t)CL_DCMD_ACTUATE) {
        return ENOTTY;
    }
    if (ocb->uid != (uid_t)CL_UID_TRUSTED || (ocb->hdr.ioflag & _IO_FLAG_WR) == 0) {
        srv_log("actuator: devctl by pid %d uid %d refused (EPERM)", (int)ocb->pid, (int)ocb->uid);
        return EPERM;
    }
    if (msg->i.nbytes < sizeof cmd) {
        return EINVAL;
    }
    r = resmgr_msgread(ctp, &cmd, sizeof cmd, sizeof msg->i);
    if (r != (ssize_t)sizeof cmd) {
        return (r < 0) ? errno : EBADMSG;
    }
    atomic_store_explicit(&G.last_cmd, cmd.value, memory_order_relaxed);
    atomic_store_explicit(&G.last_cmd_uid, (uint32_t)ocb->uid, memory_order_relaxed);
    srv_log("actuator: accepted value=%d seq=%u from pid %d uid %d",
            cmd.value, cmd.seq, (int)ocb->pid, (int)ocb->uid);
    return devctl_reply(ctp, msg, NULL, 0u);
}

/* ---- /dev/codelab/feed: PID-bound read-only SHM_ANON handles ---- */

static int feed_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    uid_t u;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    u = ci.cred.euid;
    if (u != 0 && u != (uid_t)CL_UID_JAILED && u != (uid_t)CL_UID_TRUSTED) {
        srv_log("feed: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)u);
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

static int feed_devctl(resmgr_context_t *ctp, io_devctl_t *msg, struct cl_ocb *ocb)
{
    cl_shm_grant_t g;
    shm_handle_t h;
    int rc = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (rc != _RESMGR_DEFAULT) {
        return rc;
    }
    if ((uint32_t)msg->i.dcmd != (uint32_t)CL_DCMD_GRANT_SHM) {
        return ENOTTY;
    }
    if (ocb->granted != 0u) {
        return EBUSY;
    }
    if (shm_create_handle(G.shm_fd, ocb->pid, O_RDONLY, &h, SHM_CREATE_HANDLE_OPT_NOFD) == -1) {
        rc = errno;
        srv_log("feed: shm_create_handle(pid %d): %s", (int)ocb->pid, strerror(rc));
        return rc;
    }
    ocb->granted = 1u;
    atomic_fetch_add(&G.grants, 1u);
    memset(&g, 0, sizeof g);
    g.handle = (uint64_t)h;
    g.creator_pid = (uint32_t)getpid();
    g.size = G.shm_size;
    srv_log("feed: granted handle=0x%llx (O_RDONLY, NOFD) to pid %d uid %d",
            (unsigned long long)g.handle, (int)ocb->pid, (int)ocb->uid);
    return devctl_reply(ctp, msg, &g, sizeof g);
}

static int feed_close(resmgr_context_t *ctp, void *reserved, struct cl_ocb *ocb)
{
    if (ocb->granted != 0u) {
        if (shm_revoke(G.shm_fd, ocb->pid) == -1) {
            srv_log("feed: io_close_ocb pid %d -> shm_revoke errno=%d (%s)",
                    (int)ocb->pid, errno, strerror(errno));
        } else {
            srv_log("feed: io_close_ocb pid %d -> shm_revoke ok", (int)ocb->pid);
        }
        atomic_fetch_add(&G.revokes, 1u);
    }
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr);
}

/* ---- SHM_ANON setup and publisher thread ---- */

static int shm_setup(void)
{
    const long pg = sysconf(_SC_PAGESIZE);
    const uint32_t page = (pg > 0) ? (uint32_t)pg : 4096u;
    G.shm_size = (uint32_t)((sizeof(cl_shm_state_t) + page - 1u) / page * page);
    G.shm_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (G.shm_fd == -1) {
        srv_log("shm_open(SHM_ANON): %s", strerror(errno));
        return -1;
    }
    if (shm_ctl(G.shm_fd, SHMCTL_ANON | SHMCTL_REVOCABLE | SHMCTL_SEAL, 0, G.shm_size) == -1) {
        if (shm_ctl(G.shm_fd, SHMCTL_ANON, 0, G.shm_size) == -1 ||
            shm_ctl(G.shm_fd, SHMCTL_REVOCABLE | SHMCTL_SEAL, 0, G.shm_size) == -1) {
            srv_log("shm_ctl(REVOCABLE|SEAL): %s", strerror(errno));
            return -1;
        }
    }
    G.shm = mmap(NULL, G.shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, G.shm_fd, 0);
    if (G.shm == MAP_FAILED) {
        srv_log("mmap(SHM_ANON): %s", strerror(errno));
        return -1;
    }
    memset(G.shm, 0, G.shm_size);
    atomic_init(&G.shm->seq, 0u);
    return 0;
}

static void *publisher_thread(void *arg)
{
    uint32_t tick = 0u;
    (void)arg;
    while (atomic_load_explicit(&G.stop, memory_order_relaxed) == 0) {
        cl_state_payload_t p;
        p.tick = ++tick;
        p.last_cmd = atomic_load_explicit(&G.last_cmd, memory_order_relaxed);
        p.last_cmd_uid = atomic_load_explicit(&G.last_cmd_uid, memory_order_relaxed);
        p._pad0 = 0u;
        cl_seq_write(G.shm, &p);
        (void)usleep(50000);
    }
    return NULL;
}

static int paths_setup(void)
{
    resmgr_attr_t ra;
    G.chid = ChannelCreate(_NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK);
    if (G.chid == -1) {
        srv_log("ChannelCreate: %s", strerror(errno));
        return -1;
    }
    G.dpp = dispatch_create_channel(G.chid, 0);
    if (G.dpp == NULL) {
        srv_log("dispatch_create_channel: %s", strerror(errno));
        return -1;
    }
    G.ocb_funcs.nfuncs = _IOFUNC_NFUNCS;
    G.ocb_funcs.ocb_calloc = ocb_calloc;
    G.ocb_funcs.ocb_free = ocb_free;
    G.mount.funcs = &G.ocb_funcs;

    memset(&ra, 0, sizeof ra);
    ra.nparts_max = 1;
    ra.msg_max_size = 512;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &G.act_cf, _RESMGR_IO_NFUNCS, &G.act_iof);
    G.act_cf.open = actuator_open;
    G.act_iof.devctl = actuator_devctl;
    iofunc_attr_init(&G.act_attr, S_IFCHR | 0600, NULL, NULL);
    G.act_attr.uid = (uid_t)CL_UID_TRUSTED;
    G.act_attr.gid = (gid_t)CL_GID_LAB;
    G.act_attr.mount = &G.mount;
    if (resmgr_attach(G.dpp, &ra, CL_PATH_ACTUATOR, _FTYPE_ANY, 0,
                      &G.act_cf, &G.act_iof, &G.act_attr) == -1) {
        srv_log("resmgr_attach(%s): %s", CL_PATH_ACTUATOR, strerror(errno));
        return -1;
    }

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &G.feed_cf, _RESMGR_IO_NFUNCS, &G.feed_iof);
    G.feed_cf.open = feed_open;
    G.feed_iof.devctl = feed_devctl;
    G.feed_iof.close_ocb = feed_close;
    iofunc_attr_init(&G.feed_attr, S_IFCHR | 0444, NULL, NULL);
    G.feed_attr.uid = (uid_t)CL_UID_SERVICE;
    G.feed_attr.gid = (gid_t)CL_GID_LAB;
    G.feed_attr.mount = &G.mount;
    if (resmgr_attach(G.dpp, &ra, CL_PATH_FEED, _FTYPE_ANY, 0,
                      &G.feed_cf, &G.feed_iof, &G.feed_attr) == -1) {
        srv_log("resmgr_attach(%s): %s", CL_PATH_FEED, strerror(errno));
        return -1;
    }
    return 0;
}

static int drop_privileges(void)
{
    if (setgroups(0, NULL) == -1 || setgid((gid_t)CL_GID_LAB) == -1 ||
        setuid((uid_t)CL_UID_SERVICE) == -1) {
        srv_log("drop_privileges: %s", strerror(errno));
        return -1;
    }
    if (getuid() != (uid_t)CL_UID_SERVICE || geteuid() != (uid_t)CL_UID_SERVICE) {
        srv_log("drop_privileges: uid did not stick");
        return -1;
    }
    return 0;
}

int main(void)
{
    pthread_t pub_tid;
    dispatch_context_t *ctp;

    setvbuf(stderr, NULL, _IOLBF, 0);
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (shm_setup() != 0 || paths_setup() != 0 || drop_privileges() != 0) {
        return 1;
    }
    if (pthread_create(&pub_tid, NULL, publisher_thread, NULL) != EOK) {
        srv_log("pthread_create(publisher): failed");
        return 1;
    }
    ctp = dispatch_context_alloc(G.dpp);
    if (ctp == NULL) {
        srv_log("dispatch_context_alloc: %s", strerror(errno));
        return 1;
    }
    srv_log("ready: uid=%d shm=%u bytes paths=%s,%s",
            (int)getuid(), G.shm_size, CL_PATH_ACTUATOR, CL_PATH_FEED);
    for (;;) {
        if (dispatch_block(ctp) == NULL) {
            if (errno == EINTR) {
                continue;
            }
            srv_log("dispatch_block: %s", strerror(errno));
            break;
        }
        (void)dispatch_handler(ctp);
    }
    atomic_store_explicit(&G.stop, 1, memory_order_relaxed);
    return 0;
}
