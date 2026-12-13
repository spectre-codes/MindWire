/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 3: helpers shared by the QNX 8.0 daemons under qnx/.
 *
 * Include this header FIRST in every daemon: it sets IOFUNC_OCB_T to the
 * extended OCB before <sys/iofunc.h>, and includes <sys/iofunc.h> before
 * <sys/dispatch.h> (QNX 8.0 rule).
 *
 *  - identity: thread priority and runmask, privilege drop
 *  - timing:   signed ClockCycles() gap statistics (worst, p99, late)
 *  - timer:    periodic pulse (timer_create + SIGEV_PULSE + TIMER_PRECISE)
 *  - resmgr:   one channel per path, extended OCB with the client's pid/uid,
 *              explicit dispatch threads with fixed priority and runmask
 *  - plant:    world-state grant: open /dev/mindwire/plant, MW_DCMD_PLANT_SHM,
 *              mmap_handle_pid(); seqlock read
 * Owner: Track A.
 */
#ifndef MW_QNXD_H
#define MW_QNXD_H

struct mw_qx_ocb;
#define IOFUNC_OCB_T struct mw_qx_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include <pthread.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <time.h>

#include "mw_qnx.h"
#include "mw_shm.h"
#include "mw_qxwire.h"

/* ---- Private devctls (qnx/ only; see mw_qxwire.h) ---- */
#define MW_QDCMD_STEER_TELEM     __DIOF(_DCMD_MISC, 0x44, mw_qx_telem_t)
#define MW_QDCMD_PLANT_SCENARIO  __DIOT(_DCMD_MISC, 0x61, mw_qx_plant_ctl_t)
#define MW_QDCMD_PLANT_RUN       __DION(_DCMD_MISC, 0x62)
#define MW_QDCMD_EVID_PUBKEY     __DIOF(_DCMD_MISC, 0x45, mw_qx_pubkey_t)   /* Phase 4, arbiterd */
#define MW_QDCMD_CTL_PROCS       __DIOF(_DCMD_MISC, 0x71, mw_qx_procs_t)    /* Phase 4, supervisord */

/* ---- Runtime layout on the target ---- */
#define MW_QX_DIR                "/tmp/mindwire"
#define MW_QX_BINDIR             MW_QX_DIR "/bin"
#define MW_QX_LOGDIR             MW_QX_DIR "/log"

#define MW_QX_PULSE_TICK         (_PULSE_CODE_MINAVAIL + 1)
#define MW_QX_MSG_MAX            2048u

/* ---- Extended OCB: who opened the path ---- */
struct mw_qx_ocb {
    iofunc_ocb_t hdr;                /* must be first */
    pid_t        pid;
    uid_t        uid;
    uint32_t     role;               /* daemon-specific */
    uint32_t     granted;            /* plantd: a shm handle was minted for pid */
    uint64_t     cursor;             /* arbiterd evidence: next record index */
};
typedef struct mw_qx_ocb mw_qx_ocb_t;

/* ---- Process ---- */
void     mw_qx_init(const char *name);           /* log prefix, line-buffered stderr */
void     mw_qx_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint64_t mw_qx_now_ns(void);                     /* CLOCK_MONOTONIC */
const char *mw_qx_secpol_desc(void);             /* "no secpol policy" or its id and our type */
int      mw_qx_self_sched(int policy, int prio); /* calling thread; 0 or -1 */
int      mw_qx_self_runmask(unsigned mask);
/* setgroups(0), setgid(MW_GID_MINDWIRE), setuid(uid). keep_priority keeps
 * PROCMGR_AID_PRIORITY in the non-root domain (for threads and timer pulses
 * above 63). Returns 0, or -1 with the reason logged. */
int      mw_qx_drop(uid_t uid, int keep_priority);
int      mw_qx_open_retry(const char *path, int oflag, int timeout_ms);

/* ---- Timing: signed ClockCycles() deltas between consecutive wakes ---- */
#define MW_QX_HIST_N             2001u   /* 10 us buckets, 0..20 ms */
typedef struct mw_qx_gap {
    uint64_t cps;
    uint64_t prev;
    uint64_t n;                      /* gaps measured */
    uint64_t late;                   /* gaps > 2 ms */
    uint64_t worst_ns;
    uint64_t negative;
    uint32_t hist[MW_QX_HIST_N];
} mw_qx_gap_t;

void     mw_qx_gap_init(mw_qx_gap_t *g);
void     mw_qx_gap_tick(mw_qx_gap_t *g);
uint64_t mw_qx_gap_pct_ns(const mw_qx_gap_t *g, uint32_t permille);

/* ---- Periodic pulse timer on a private channel ---- */
typedef struct mw_qx_timer {
    int     chid;
    int     coid;
    timer_t tid;
} mw_qx_timer_t;

/* chflags: extra channel flags, e.g. _NTO_CHF_FIXED_PRIORITY so the pulse
 * does not change the receiving thread's priority (rescue_aid, sporadic). */
int mw_qx_timer_start(mw_qx_timer_t *t, uint64_t period_ns, int prio, unsigned chflags);
int mw_qx_timer_wait(mw_qx_timer_t *t);

/* ---- Resource manager: one path per channel ---- */
typedef struct mw_qx_rm {
    dispatch_t             *dpp;
    resmgr_connect_funcs_t  cf;
    resmgr_io_funcs_t       iof;
    iofunc_attr_t           attr;
    iofunc_mount_t          mount;
    iofunc_funcs_t          ocb_funcs;
    int                     chid;
    int                     id;
    unsigned                runmask;
    int                     prio;
    const char             *path;
} mw_qx_rm_t;

/* Channel (chflags | _NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK), dispatch, default
 * funcs with the extended OCB. Fill rm->cf / rm->iof after this. */
int mw_qx_rm_init(mw_qx_rm_t *rm, unsigned chflags);
int mw_qx_rm_attach(mw_qx_rm_t *rm, const char *path, mode_t mode, uid_t uid, gid_t gid);
/* n dispatch threads, SCHED_FIFO prio, pinned to runmask. Call as root. */
int mw_qx_rm_threads(mw_qx_rm_t *rm, int n, int prio, unsigned runmask);
/* Reply to a devctl with data (o.nbytes = n). */
int mw_qx_devctl_reply(resmgr_context_t *ctp, io_devctl_t *msg, const void *data, size_t n);
/* Read exactly n bytes of devctl input; 0 or an errno. */
int mw_qx_devctl_in(resmgr_context_t *ctp, io_devctl_t *msg, void *data, size_t n);

/* ---- Plant world state, client side ---- */
typedef struct mw_qx_plant {
    int                   fd;        /* keep open: closing it revokes the mapping */
    uint32_t              size;
    const mw_shm_plant_t *shm;
    uint32_t              fails;
    uint32_t              _pad0;
    shm_handle_t          handle;
    pid_t                 creator;
} mw_qx_plant_t;

int mw_qx_plant_open(mw_qx_plant_t *p, int timeout_ms);
int mw_qx_plant_read(mw_qx_plant_t *p, mw_plant_state_t *ps);  /* 1 = consistent copy */

#endif /* MW_QNXD_H */
