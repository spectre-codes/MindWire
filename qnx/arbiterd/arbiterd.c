/* SPDX-License-Identifier: MIT
 * MINDWIRE arbiterd (QNX 8.0): the steering-authority service. The driver,
 * the rescue AI and (inside the core) the fallback are clients with one
 * contract; the proven core (core/mw_core.c via lib/mw_arbiter) decides
 * every 1 ms whose command reaches the rack.
 *
 *   arbiterd [--seed N]
 *
 *  control   main thread, SCHED_FIFO 65, CPU 0, 1 kHz timer pulse
 *            (TIMER_PRECISE). Reads the world state (seqlock), the newest
 *            proposals (lock-free slots), runs mw_arb_step(), sends
 *            MW_DCMD_RACK_ACTUATE to plantd, publishes status (seqlock) and
 *            queues events (SPSC ring). Never blocks on a client; shares no
 *            lock with any other thread. Worst consecutive gap from signed
 *            ClockCycles() goes into mw_status_t.
 *  IPC pool  3 threads, channel _NTO_CHF_FIXED_PRIORITY, priority 20 (above
 *            every client, below io-sock 21), CPU 1: /dev/mindwire/steer.
 *            Driver proposals only from uid 1001, rescue proposals only from
 *            uid 1000, checked per devctl; every proposal is validated
 *            (mw_validate_*) before it reaches a slot. io_close_ocb() of the
 *            rescue connection = rescue_aid gone (FALLBACK in the next tick).
 *  evidence  priority 12, CPU 1: hashes queued events into the SHA-512
 *            chain and signs each record hash with Ed25519 (lib/mw_sha512,
 *            Monocypher 4.0.3), then serves them read-only on
 *            /dev/mindwire/evidence (uid 1004, root). All crypto runs here:
 *            the control thread only queues (no crypto, no disk on CPU 0).
 *  key       32-byte seed from /dev/urandom once at startup, as root
 *            (EINTR/short-read safe; no seed = no start). The seed is wiped by
 *            the key derivation, the secret key at a clean exit (SIGTERM).
 *            Public key: /tmp/mindwire/evidence.pub (64 hex digits) and the
 *            read-only MW_QDCMD_EVID_PUBKEY devctl on /dev/mindwire/evidence.
 *            A respawned arbiterd starts a new chain (index 0) with a new key.
 * The world state's plant tick is the system clock: the core steps once per
 * new plant tick, so a held world (scenario reset) holds the decision too,
 * and a reset world (tick going back) resets the core, like mw_hostsim.
 * Runs as uid 1002 after setup. Owner: Track A.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>

#include "mw_arbiter.h"
#include "mw_core.h"
#include "mw_plant.h"          /* mw_plant_scenario_name() for the log */
#include "mw_sha512.h"
#include "mw_slot.h"

#define ROLE_NONE        0u
#define ROLE_DRIVER      1u
#define ROLE_RESCUE      2u
#define ROLE_READER      3u
#define POOL_THREADS     3
#define EV_READ_MAX      16u          /* records per read() */
#define RACK_RETRY_TICKS 100u

typedef struct telem_seq {
    _Atomic uint32_t seq;
    uint32_t         _pad0;
    mw_qx_telem_t    t;
} telem_seq_t;

static struct {
    /* control thread only */
    mw_arb_t         arb;
    mw_qx_plant_t    plant;
    mw_plant_state_t ps;
    mw_qx_timer_t    timer;
    mw_qx_gap_t      gap;
    uint64_t         rng;
    uint64_t         seed;
    int              rack_fd;
    uint32_t         rack_errors;
    uint32_t         rx_ahead;         /* proposals stamped ahead of this thread's tick (counted as fresh) */
    uint32_t         rx_ahead_max;     /* the most ticks ahead seen */
    uint32_t         ipc_rejects_seen;
    uint64_t         p99_ns;
    /* shared between threads, lock-free */
    mw_slot_t        drv;              /* pool -> control */
    mw_slot_t        rsc;
    telem_seq_t      telem;            /* control -> pool */
    mw_evq_t         evq;              /* control -> evidence */
    mw_evstore_t     evs;              /* evidence -> pool */
    _Atomic uint32_t plant_tick;       /* control -> pool: receive stamps until the grant is mapped */
    _Atomic uintptr_t plant_shm;       /* the read-only world mapping, once mapped (0 before) */
    _Atomic uint32_t n_lanes;          /* 0 until the first world state */
    _Atomic int32_t  drv_conns;
    _Atomic int32_t  rsc_conns;
    _Atomic uint32_t drv_pid;
    _Atomic uint32_t rsc_pid;
    _Atomic uint32_t ipc_rejects;
    /* paths */
    mw_qx_rm_t       steer;
    mw_qx_rm_t       evid;
    /* evidence key: written once before the threads start, then read-only */
    mw_evkey_t       key;
    _Atomic uint64_t ev_signed;        /* evidence -> pool (pubkey devctl) */
    _Atomic int32_t  ev_quit;          /* main -> evidence: stop using the key */
    _Atomic int32_t  ev_done;          /* evidence -> main: it has stopped */
} G;

static volatile sig_atomic_t g_stop = 0;

static void on_term(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* ---- /dev/mindwire/steer (IPC pool) ---- */

static int steer_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    uid_t u;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    u = ci.cred.euid;
    if (u != 0 && u != (uid_t)MW_UID_AI && u != (uid_t)MW_UID_DRIVER && u != (uid_t)MW_UID_TELEM) {
        mw_qx_log("steer: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)u);
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

/* First accepted proposal binds the connection to its role ("alive"). */
static void bind_role(mw_qx_ocb_t *ocb, uint32_t role)
{
    if (ocb->role != ROLE_NONE) {
        return;
    }
    ocb->role = role;
    if (role == ROLE_DRIVER) {
        atomic_fetch_add(&G.drv_conns, 1);
        atomic_store(&G.drv_pid, (uint32_t)ocb->pid);
        mw_qx_log("driver connected: pid %d", (int)ocb->pid);
    } else if (role == ROLE_RESCUE) {
        atomic_fetch_add(&G.rsc_conns, 1);
        atomic_store(&G.rsc_pid, (uint32_t)ocb->pid);
        mw_qx_log("rescue_aid connected: pid %d", (int)ocb->pid);
    }
}

/* Receive stamp: the plant tick now, read by this pool thread from the world
 * itself. The control thread's copy can lag a world reset by up to 1 ms, and
 * a driver proposal sent at the held tick of a new world must not be stamped
 * with the old world's tick (it would count as missing, and the core would
 * start the first question on the world's first tick). */
static uint32_t rx_tick(void)
{
    const mw_shm_plant_t *shm = (const mw_shm_plant_t *)atomic_load_explicit(&G.plant_shm, memory_order_acquire);
    mw_plant_state_t s;
    if (shm != NULL && mw_seq_read((_Atomic uint32_t *)&shm->seq, &s, &shm->s, sizeof s) != 0) {
        return s.tick;
    }
    return atomic_load_explicit(&G.plant_tick, memory_order_relaxed);
}

static int read_telem(mw_qx_telem_t *t)
{
    return mw_seq_read(&G.telem.seq, t, &G.telem.t, sizeof *t);
}

static int steer_devctl(resmgr_context_t *ctp, io_devctl_t *msg, mw_qx_ocb_t *ocb)
{
    const uint32_t dcmd = (uint32_t)msg->i.dcmd;
    int rc = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (rc != _RESMGR_DEFAULT) {
        return rc;
    }
    if (dcmd == (uint32_t)MW_DCMD_STEER_DRIVER) {
        mw_driver_prop_t p;
        if (ocb->uid != (uid_t)MW_UID_DRIVER) {
            return EPERM;
        }
        rc = mw_qx_devctl_in(ctp, msg, &p, sizeof p);
        if (rc != EOK) {
            return rc;
        }
        if (mw_validate_driver_prop(&p) != MW_OK) {
            atomic_fetch_add(&G.ipc_rejects, 1u);
            return EINVAL;
        }
        bind_role(ocb, ROLE_DRIVER);
        mw_slot_put(&G.drv, &p, (uint32_t)sizeof p, rx_tick(), (uint32_t)ocb->pid);
        return mw_qx_devctl_reply(ctp, msg, NULL, 0u);
    }
    if (dcmd == (uint32_t)MW_DCMD_STEER_RESCUE) {
        mw_rescue_prop_t p;
        const uint32_t nl = atomic_load_explicit(&G.n_lanes, memory_order_acquire);
        if (ocb->uid != (uid_t)MW_UID_AI) {
            return EPERM;
        }
        if (nl == 0u) {
            return EAGAIN;                     /* no world state yet */
        }
        rc = mw_qx_devctl_in(ctp, msg, &p, sizeof p);
        if (rc != EOK) {
            return rc;
        }
        if (mw_validate_rescue_prop(&p, (int32_t)nl) != MW_OK) {
            atomic_fetch_add(&G.ipc_rejects, 1u);
            bind_role(ocb, ROLE_RESCUE);       /* a garbage proposal still proves the process is there */
            return EINVAL;
        }
        bind_role(ocb, ROLE_RESCUE);
        mw_slot_put(&G.rsc, &p, (uint32_t)sizeof p, rx_tick(), (uint32_t)ocb->pid);
        return mw_qx_devctl_reply(ctp, msg, NULL, 0u);
    }
    if (dcmd == (uint32_t)MW_DCMD_STEER_STATUS) {
        mw_qx_telem_t t;
        if (read_telem(&t) == 0) {
            return EAGAIN;
        }
        if (ocb->uid == (uid_t)MW_UID_AI) {
            /* the rescue AI sees the phase and the lane-change countdown, never
             * its trust, the counters or anything about its rejected commands */
            mw_status_t s;
            memset(&s, 0, sizeof s);
            s.t_ns = t.st.t_ns;
            s.tick = t.st.tick;
            s.phase = t.st.phase;
            s.authority = t.st.authority;
            s.lc_countdown_ms = t.st.lc_countdown_ms;
            return mw_qx_devctl_reply(ctp, msg, &s, sizeof s);
        }
        return mw_qx_devctl_reply(ctp, msg, &t.st, sizeof t.st);
    }
    if (dcmd == (uint32_t)MW_QDCMD_STEER_TELEM) {
        mw_qx_telem_t t;
        if (ocb->uid != 0 && ocb->uid != (uid_t)MW_UID_TELEM) {
            return EPERM;
        }
        if (read_telem(&t) == 0) {
            return EAGAIN;
        }
        return mw_qx_devctl_reply(ctp, msg, &t, sizeof t);
    }
    return ENOTTY;
}

static int steer_close(resmgr_context_t *ctp, void *reserved, mw_qx_ocb_t *ocb)
{
    if (ocb->role == ROLE_DRIVER) {
        atomic_fetch_sub(&G.drv_conns, 1);
        mw_qx_log("driver disconnected: pid %d", (int)ocb->pid);
    } else if (ocb->role == ROLE_RESCUE) {
        atomic_fetch_sub(&G.rsc_conns, 1);       /* the control thread sees it within 1 ms */
        mw_qx_log("rescue_aid gone: pid %d (io_close_ocb)", (int)ocb->pid);
    }
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr);
}

/* ---- /dev/mindwire/evidence (read-only) ---- */

static int evid_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    if (ci.cred.euid != 0 && ci.cred.euid != (uid_t)MW_UID_TELEM) {
        mw_qx_log("evidence: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)ci.cred.euid);
        return EACCES;
    }
    if ((msg->connect.ioflag & _IO_FLAG_WR) != 0) {
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

static int evid_read(resmgr_context_t *ctp, io_read_t *msg, mw_qx_ocb_t *ocb)
{
    mw_evidence_t buf[EV_READ_MAX];
    uint32_t k = 0u, want;
    int nonblock = 0;
    int rc = iofunc_read_verify(ctp, msg, &ocb->hdr, &nonblock);
    if (rc != EOK) {
        return rc;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (ocb->role == ROLE_NONE) {               /* a new reader starts with what comes next */
        ocb->role = ROLE_READER;
        ocb->cursor = mw_evstore_count(&G.evs);
    }
    want = (uint32_t)(_IO_READ_GET_NBYTES(msg) / sizeof(mw_evidence_t));
    want = (want > EV_READ_MAX) ? EV_READ_MAX : want;
    while (k < want) {
        const int r = mw_evstore_get(&G.evs, ocb->cursor, &buf[k]);
        if (r == MW_EVS_GET_NONE) {
            break;
        }
        if (r == MW_EVS_GET_LOST) {
            const uint64_t n = mw_evstore_count(&G.evs);
            mw_qx_log("evidence reader pid %d fell behind; skipping to the newest records", (int)ocb->pid);
            ocb->cursor = (n > MW_EVS_N / 2u) ? n - MW_EVS_N / 2u : 0u;
            continue;
        }
        ocb->cursor++;
        k++;
    }
    /* reply from this stack buffer now: _RESMGR_PTR would reply after it is gone */
    (void)MsgReply(ctp->rcvid, (long)(k * sizeof(mw_evidence_t)), buf, k * sizeof(mw_evidence_t));
    return _RESMGR_NOREPLY;
}

static int evid_devctl(resmgr_context_t *ctp, io_devctl_t *msg, mw_qx_ocb_t *ocb)
{
    mw_qx_pubkey_t k;
    int rc = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (rc != _RESMGR_DEFAULT) {
        return rc;
    }
    if ((uint32_t)msg->i.dcmd != (uint32_t)MW_QDCMD_EVID_PUBKEY) {
        return ENOTTY;
    }
    memset(&k, 0, sizeof k);
    memcpy(k.pk, G.key.pk, sizeof k.pk);             /* the public half only */
    k.alg = MW_QX_EVSIG_ED25519_HASH;
    k.records = atomic_load_explicit(&G.ev_signed, memory_order_relaxed);
    return mw_qx_devctl_reply(ctp, msg, &k, sizeof k);
}

/* ---- Evidence key (root, before any thread starts) ---- */

static int key_init(void)
{
    uint8_t seed[MW_ED25519_SEED_LEN];
    char hex[2u * MW_ED25519_PK_LEN + 2u];
    size_t got = 0u;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        mw_qx_log("evidence key: open /dev/urandom: %s; not starting (fail closed)", strerror(errno));
        return -1;
    }
    while (got < sizeof seed) {
        const ssize_t r = read(fd, seed + got, sizeof seed - got);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            mw_qx_log("evidence key: read /dev/urandom: %s; not starting (fail closed)",
                      (r < 0) ? strerror(errno) : "end of file");
            close(fd);
            crypto_wipe(seed, sizeof seed);
            return -1;
        }
        got += (size_t)r;
    }
    close(fd);
    mw_evkey_from_seed(&G.key, seed);                /* wipes the seed */
    mw_hex(G.key.pk, MW_ED25519_PK_LEN, hex);
    mw_qx_log("evidence key: Ed25519 public key %s", hex);
    /* the sidecar for mw-verify; the devctl serves the same key */
    hex[2u * MW_ED25519_PK_LEN] = '\n';
    fd = open(MW_QX_DIR "/evidence.pub", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0 || write(fd, hex, 2u * MW_ED25519_PK_LEN + 1u) != (ssize_t)(2u * MW_ED25519_PK_LEN + 1u)) {
        mw_qx_log("evidence key: %s/evidence.pub not written (%s); the devctl still serves it", MW_QX_DIR,
                  strerror(errno));
    }
    if (fd >= 0) {
        close(fd);
    }
    return 0;
}

/* ---- Evidence thread ---- */

/* Fix pass, item E: the chain head goes to slog2 every second and once at shutdown (buffer set
 * "mw_evidence", read with `slog2info -b mw_evidence`): "evhead tick|shutdown index=N hash=<first 16 hex
 * of record N's hash> records=N+1 pubkey_fp=<first 16 hex of SHA-512(public key)>". This record of how far
 * the chain got stays on the target, apart from the 7002 capture, and it is written while arbiterd runs:
 * a capture whose last record is older than a logged head was cut off at the tail, even when arbiterd
 * never reached its shutdown line. Same trust domain as arbiterd's own log (see PHASE5_NOTES). If
 * slog2 refuses the registration, arbiterd runs as before and says so once. */
#define EVLOG_PERIOD_NS 1000000000ull

static slog2_buffer_t g_evlog;
static char g_evlog_fp[17];

static void evlog_open(void)
{
    slog2_buffer_set_config_t cfg;
    uint8_t d[64];
    char hex[2u * sizeof d + 1u];
    mw_sha512(G.key.pk, MW_ED25519_PK_LEN, d);
    mw_hex(d, 8u, hex);
    memcpy(g_evlog_fp, hex, 17u);
    memset(&cfg, 0, sizeof cfg);
    cfg.buffer_set_name = "mw_evidence";
    cfg.num_buffers = 1;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "head";
    cfg.buffer_config[0].num_pages = 4;
    if (slog2_register(&cfg, &g_evlog, 0) != 0) {
        g_evlog = NULL;
        mw_qx_log("slog2: chain-head log not available (%s); evidence is signed as before", strerror(errno));
        return;
    }
    mw_qx_log("slog2: chain head every 1 s and at shutdown (slog2info -b mw_evidence), pubkey_fp %s", g_evlog_fp);
}

static void evlog_head(const mw_evchain_t *ch, const char *when)
{
    char h[2u * 8u + 1u];
    if (g_evlog == NULL) {
        return;
    }
    if (ch->next_index == 0u) {
        (void)slog2f(g_evlog, 0, SLOG2_INFO, "evhead %s records=0 pubkey_fp=%s", when, g_evlog_fp);
        return;
    }
    mw_hex(ch->last_hash, 8u, h);
    (void)slog2f(g_evlog, 0, SLOG2_INFO, "evhead %s index=%llu hash=%s records=%llu pubkey_fp=%s", when,
                 (unsigned long long)(ch->next_index - 1u), h, (unsigned long long)ch->next_index, g_evlog_fp);
}

static void *evidence_main(void *arg)
{
    mw_evchain_t ch;
    struct timespec ts = { 0, 2000000 };
    uint64_t next_log = mw_qx_now_ns() + EVLOG_PERIOD_NS;
    (void)arg;
    (void)mw_qx_self_runmask(MW_CPU_SERVICE);
    mw_evchain_init(&ch);
    mw_evchain_set_key(&ch, &G.key);                 /* every record is signed here, at priority 12 */
    while (atomic_load_explicit(&G.ev_quit, memory_order_acquire) == 0) {
        mw_evq_item_t it;
        uint64_t now;
        while (atomic_load_explicit(&G.ev_quit, memory_order_acquire) == 0 && mw_evq_pop(&G.evq, &it) != 0) {
            mw_evidence_t e;
            mw_evchain_append(&ch, &e, it.t_ns, it.tick, it.bit, it.v);
            mw_evstore_put(&G.evs, &e);
            atomic_fetch_add_explicit(&G.ev_signed, 1u, memory_order_relaxed);
        }
        now = mw_qx_now_ns();
        if (now >= next_log) {
            evlog_head(&ch, "tick");
            next_log = now + EVLOG_PERIOD_NS;
        }
        (void)nanosleep(&ts, NULL);
    }
    evlog_head(&ch, "shutdown");
    atomic_store_explicit(&G.ev_done, 1, memory_order_release);
    return NULL;
}

static int start_evidence_thread(void)
{
    pthread_attr_t pa;
    struct sched_param sp;
    pthread_t tid;
    int rc;
    evlog_open();                                    /* the key exists here; before the uid drop */
    pthread_attr_init(&pa);
    pthread_attr_setdetachstate(&pa, PTHREAD_CREATE_DETACHED);
    pthread_attr_setinheritsched(&pa, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&pa, SCHED_FIFO);
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = MW_PRIO_EVIDENCE;
    pthread_attr_setschedparam(&pa, &sp);
    rc = pthread_create(&tid, &pa, evidence_main, NULL);
    pthread_attr_destroy(&pa);
    if (rc != EOK) {
        mw_qx_log("pthread_create(evidence): %s", strerror(rc));
        return -1;
    }
    return 0;
}

/* ---- Control thread ---- */

static uint32_t xrand(void)
{
    G.rng ^= G.rng >> 12;
    G.rng ^= G.rng << 25;
    G.rng ^= G.rng >> 27;
    return (uint32_t)((G.rng * 0x2545F4914F6CDD1DULL) >> 32);
}

static uint32_t clamp_age(int64_t a)
{
    return (a < 0) ? 0u : ((a > 1000000) ? 1000000u : (uint32_t)a);
}

/* The pool stamps a proposal with the world's tick (rx_tick). When this thread
 * runs late (a gap of a few ms, then catch-up), that stamp is ahead of the tick
 * it is stepping: the proposal is fresh, not from another world. Measured on
 * QEMU right after boot: a fresh driver proposal discarded this way gave a
 * spurious DRIVER_STALE question while the driver was steering. Up to
 * RX_AHEAD_MAX ticks ahead counts as age 0; further ahead is another world
 * (a reset this thread has already seen, with the old world's stamp). */
#define RX_AHEAD_MAX 50

typedef struct cache {
    mw_slot_payload_t pl;
    uint32_t          have;
    uint32_t          _pad0;
} cache_t;

/* Newest proposal and its age in plant ms; NULL if none, or from an older world. */
/* The newest proposal from the process now bound to the role, with its age
 * in plant ticks. A proposal from an older world (stamped after a reset the
 * caller has not seen, or before one it has) or from a process that has
 * since died and been replaced is never used. */
static const void *proposal(mw_slot_t *s, cache_t *c, uint32_t tick, uint32_t bound_pid, uint32_t *age)
{
    int64_t a;
    if (mw_slot_get(s, &c->pl) != 0) {
        c->have = 1u;
    }
    if (c->have == 0u || c->pl.pid != bound_pid) {
        *age = MW_AGE_NONE;
        return NULL;
    }
    a = (int64_t)(int32_t)(tick - c->pl.rx_tick);
    if (a < -(int64_t)RX_AHEAD_MAX) {
        *age = MW_AGE_NONE;
        return NULL;
    }
    if (a < 0) {
        G.rx_ahead++;
        if ((uint32_t)(-a) > G.rx_ahead_max) {
            G.rx_ahead_max = (uint32_t)(-a);
        }
        a = 0;
    }
    *age = clamp_age(a);
    return c->pl.data;
}

static void rack_send(const mw_actuate_t *act, uint32_t tick)
{
    int rc;
    if (G.rack_fd < 0) {
        if (tick % RACK_RETRY_TICKS == 0u) {
            G.rack_fd = open(MW_PATH_RACK, O_WRONLY);
        }
        if (G.rack_fd < 0) {
            G.rack_errors++;
            return;
        }
    }
    rc = devctl(G.rack_fd, MW_DCMD_RACK_ACTUATE, (void *)(uintptr_t)act, sizeof *act, NULL);
    if (rc != EOK) {
        if (G.rack_errors++ % 1000u == 0u) {
            mw_qx_log("rack devctl: %s", strerror(rc));
        }
        if (rc == EBADF || rc == ESRCH || rc == ENOTCONN) {
            close(G.rack_fd);
            G.rack_fd = -1;
        }
    }
}

static void publish(uint32_t events, const mw_driver_prop_t *dp, uint32_t age_d, uint32_t age_r,
                    uint32_t src_last)
{
    mw_qx_telem_t *t = &G.telem.t;
    const mw_core_out_t *o = &G.arb.out;
    mw_seq_write_begin(&G.telem.seq);
    memset(t, 0, sizeof *t);
    t->st.t_ns = G.ps.t_ns;
    t->st.tick = G.ps.tick;
    t->st.phase = o->phase;
    t->st.authority = (o->authority != MW_AUTH_NONE) ? o->authority : MW_AUTH_DRIVER;
    t->st.cue = o->cue;
    t->st.hmi = o->hmi;
    t->st.events = events;
    t->st.mind_score_pm = (dp != NULL) ? dp->mind_score_pm : 1000;
    t->st.ai_trust_pm = o->ai_trust_pm;
    t->st.lc_countdown_ms = o->lc_countdown_ms;
    t->st.q_elapsed_ms = o->q_elapsed_ms;
    t->st.cmd_road_wheel_urad = o->road_wheel_urad;
    t->st.cmd_accel_mm_s2 = o->accel_mm_s2;
    t->st.rear_decel_req_mm_s2 = o->rear_decel_req_mm_s2;
    t->st.lc_lat_accel_mm_s2 = o->lc_lat_accel_mm_s2;
    memcpy(t->st.counters, G.arb.st.counters, sizeof t->st.counters);
    t->st.driver_age_ms = age_d;
    t->st.rescue_age_ms = age_r;
    t->st.rescue_pid = (atomic_load_explicit(&G.rsc_conns, memory_order_relaxed) > 0)
                           ? atomic_load_explicit(&G.rsc_pid, memory_order_relaxed) : 0u;
    t->st.driver_pid = (atomic_load_explicit(&G.drv_conns, memory_order_relaxed) > 0)
                           ? atomic_load_explicit(&G.drv_pid, memory_order_relaxed) : 0u;
    t->st.tick_gap_worst_ns = G.gap.worst_ns;
    t->st.tick_gap_p99_ns = G.p99_ns;
    t->st.ticks_total = G.gap.n;
    t->st.ticks_late = G.gap.late;
    t->drv_flags = (dp != NULL) ? dp->flags : 0u;
    t->drv_src_last = src_last;
    t->drv_sample_age_ms = (dp != NULL) ? dp->sample_age_ms : 0u;
    t->ev_published = (uint32_t)mw_evstore_count(&G.evs);
    t->ev_dropped = atomic_load_explicit(&G.evq.dropped, memory_order_relaxed);
    t->plant_read_fail = G.plant.fails;
    t->rack_errors = G.rack_errors;
    mw_seq_write_end(&G.telem.seq);
}

static void control_loop(void)
{
    cache_t cd, cr;
    mw_actuate_t act;
    uint32_t have_ps = 0u, stepped = 0u, last_tick = 0u, last_scn = 0u, src_last = 0u, hold_tick = 0u;
    uint64_t loops = 0u;
    memset(&cd, 0, sizeof cd);
    memset(&cr, 0, sizeof cr);
    for (;;) {
        mw_plant_state_t ps;
        uint32_t events = 0u, age_d = MW_AGE_NONE, age_r = MW_AGE_NONE;
        const mw_driver_prop_t *dp = NULL;
        if (mw_qx_timer_wait(&G.timer) != 0) {
            if (g_stop != 0) {
                return;
            }
            mw_qx_log("timer: %s", strerror(errno));
            exit(1);
        }
        if (g_stop != 0) {
            return;                                  /* SIGTERM: main wipes the key */
        }
        mw_qx_gap_tick(&G.gap);
        if (++loops % 100u == 0u) {
            G.p99_ns = mw_qx_gap_pct_ns(&G.gap, 990u);
        }
        if (mw_qx_plant_read(&G.plant, &ps) != 0) {
            G.ps = ps;
            if (have_ps == 0u) {
                have_ps = 1u;
                hold_tick = ps.tick;            /* the core waits for the world to move */
                atomic_store_explicit(&G.n_lanes, (uint32_t)((ps.road.n_lanes > 0) ? ps.road.n_lanes : 1),
                                      memory_order_release);
            }
        } else if (have_ps == 0u) {
            continue;
        }
        if (G.ps.tick < last_tick || G.ps.scenario != last_scn) {
            mw_arb_init(&G.arb, (uint32_t)(G.seed ^ G.ps.tick));      /* the world was reset */
            stepped = 0u;
            hold_tick = G.ps.tick;
            mw_qx_log("world reset (%s): core re-initialised", mw_plant_scenario_name(G.ps.scenario));
        }
        last_tick = G.ps.tick;
        last_scn = G.ps.scenario;
        atomic_store_explicit(&G.plant_tick, G.ps.tick, memory_order_relaxed);

        dp = proposal(&G.drv, &cd, G.ps.tick, atomic_load_explicit(&G.drv_pid, memory_order_acquire), &age_d);
        if (dp != NULL && (dp->flags & (MW_DRV_F_SRC_PHONE | MW_DRV_F_SRC_MOUSE | MW_DRV_F_SRC_REPLAY)) != 0u) {
            src_last = dp->flags & (MW_DRV_F_SRC_PHONE | MW_DRV_F_SRC_MOUSE | MW_DRV_F_SRC_REPLAY);
        }
        if ((stepped == 0u) ? (G.ps.tick != hold_tick) : (G.ps.tick != G.arb.in.tick)) {
            /* one decision per new plant tick; none while the world holds */
            const uint32_t alive_d = (atomic_load_explicit(&G.drv_conns, memory_order_acquire) > 0) ? 1u : 0u;
            const uint32_t alive_r = (atomic_load_explicit(&G.rsc_conns, memory_order_acquire) > 0) ? 1u : 0u;
            const mw_rescue_prop_t *rp =
                proposal(&G.rsc, &cr, G.ps.tick, atomic_load_explicit(&G.rsc_pid, memory_order_acquire), &age_r);
            const uint32_t rej = atomic_load_explicit(&G.ipc_rejects, memory_order_relaxed);
            uint32_t ev_ipc = 0u;
            if (rej != G.ipc_rejects_seen) {
                G.arb.st.counters[MW_CNT_PROP_REJECTS] += rej - G.ipc_rejects_seen;
                G.ipc_rejects_seen = rej;
                ev_ipc = MW_EV_PROP_REJECTED;
            }
            mw_arb_step(&G.arb, G.ps.tick, xrand(), &G.ps, dp, age_d, alive_d,
                        (alive_r != 0u) ? rp : NULL, age_r, alive_r, G.ps.t_ns, &act);
            events = G.arb.events | ev_ipc;
            for (uint32_t b = 0u; b < 21u; b++) {
                if ((events & (1u << b)) != 0u) {
                    mw_evq_item_t it;
                    it.t_ns = G.ps.t_ns;
                    it.tick = G.ps.tick;
                    it.bit = b;
                    mw_arb_event_values(&G.arb, b, it.v);
                    (void)mw_evq_push(&G.evq, &it);
                }
            }
            rack_send(&act, G.ps.tick);
            stepped = 1u;
        }
        publish(events, dp, age_d, age_r, src_last);
        if (loops % 10000u == 0u) {
            mw_qx_log("1 kHz loop: %llu gaps, worst %.3f ms, p99 %.3f ms, >2 ms %llu, negative %llu; "
                      "plant read fails %u, rack errors %u, events dropped %u; stamped ahead %u (max %u ticks)",
                      (unsigned long long)G.gap.n, (double)G.gap.worst_ns / 1e6, (double)G.p99_ns / 1e6,
                      (unsigned long long)G.gap.late, (unsigned long long)G.gap.negative, G.plant.fails,
                      G.rack_errors, atomic_load(&G.evq.dropped), G.rx_ahead, G.rx_ahead_max);
        }
    }
}

int main(int argc, char **argv)
{
    mw_qx_init("arbiterd");
    G.seed = mw_qx_now_ns();
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            G.seed = strtoull(argv[++i], NULL, 0);
        } else {
            fprintf(stderr, "usage: arbiterd [--seed N]\n");
            return 2;
        }
    }
    G.rng = (G.seed ^ ClockCycles()) | 1u;
    G.rack_fd = -1;
    mw_arb_init(&G.arb, (uint32_t)G.seed);
    mw_slot_init(&G.drv);
    mw_slot_init(&G.rsc);
    mw_evq_init(&G.evq);
    mw_evstore_init(&G.evs);
    atomic_init(&G.telem.seq, 0u);
    atomic_init(&G.plant_tick, 0u);
    atomic_init(&G.plant_shm, (uintptr_t)0);
    atomic_init(&G.n_lanes, 0u);
    atomic_init(&G.drv_conns, 0);
    atomic_init(&G.rsc_conns, 0);
    atomic_init(&G.drv_pid, 0u);
    atomic_init(&G.rsc_pid, 0u);
    atomic_init(&G.ipc_rejects, 0u);
    atomic_init(&G.ev_signed, 0u);
    atomic_init(&G.ev_quit, 0);
    atomic_init(&G.ev_done, 0);

    /* root setup: evidence key, control thread priority/CPU, paths, pool, evidence, timer */
    if (key_init() != 0) {
        return 1;
    }
    {
        /* SIGTERM/SIGINT end the control loop (clean exit, key wiped). Blocked in every
         * thread started below; only this (the control) thread takes them. */
        struct sigaction sa;
        sigset_t term;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_term;
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigemptyset(&term);
        sigaddset(&term, SIGTERM);
        sigaddset(&term, SIGINT);
        pthread_sigmask(SIG_BLOCK, &term, NULL);
    }
    if (mw_qx_self_runmask(MW_CPU_CTRL) != 0 || mw_qx_self_sched(SCHED_FIFO, MW_PRIO_ARBITER_CTRL) != 0) {
        return 1;
    }
    if (mw_qx_rm_init(&G.steer, _NTO_CHF_FIXED_PRIORITY) != 0) {
        return 1;
    }
    G.steer.cf.open = steer_open;
    G.steer.iof.devctl = steer_devctl;
    G.steer.iof.close_ocb = steer_close;
    if (mw_qx_rm_attach(&G.steer, MW_PATH_STEER, 0666, (uid_t)MW_UID_ARBITER, (gid_t)MW_GID_MINDWIRE) != 0) {
        return 1;
    }
    if (mw_qx_rm_init(&G.evid, _NTO_CHF_FIXED_PRIORITY) != 0) {
        return 1;
    }
    G.evid.cf.open = evid_open;
    G.evid.iof.read = evid_read;
    G.evid.iof.devctl = evid_devctl;
    if (mw_qx_rm_attach(&G.evid, MW_PATH_EVIDENCE, 0440, (uid_t)MW_UID_ARBITER, (gid_t)MW_GID_MINDWIRE) != 0) {
        return 1;
    }
    if (mw_qx_rm_threads(&G.steer, POOL_THREADS, MW_PRIO_IPC_POOL, MW_CPU_SERVICE) != 0 ||
        mw_qx_rm_threads(&G.evid, 1, MW_PRIO_IPC_POOL, MW_CPU_SERVICE) != 0 ||
        start_evidence_thread() != 0 ||
        mw_qx_timer_start(&G.timer, MW_TICK_NS, MW_PRIO_ARBITER_CTRL, 0u) != 0 ||
        mw_qx_drop((uid_t)MW_UID_ARBITER, 1) != 0) {
        mw_qx_log("setup failed");
        return 1;
    }
    /* as uid 1002: the world-state grant and the rack (plantd checks both uids) */
    if (mw_qx_plant_open(&G.plant, 5000) != 0) {
        return 1;
    }
    atomic_store_explicit(&G.plant_shm, (uintptr_t)G.plant.shm, memory_order_release);
    G.rack_fd = mw_qx_open_retry(MW_PATH_RACK, O_WRONLY, 5000);
    if (G.rack_fd < 0) {
        mw_qx_log("open(%s): %s", MW_PATH_RACK, strerror(errno));
        return 1;
    }
    mw_qx_gap_init(&G.gap);
    mw_qx_log("steer + evidence attached; pool %d x prio %d (fixed) cpu 1; control prio %d cpu 0; uid %d",
              POOL_THREADS, MW_PRIO_IPC_POOL, MW_PRIO_ARBITER_CTRL, (int)getuid());
    {
        sigset_t term;
        sigemptyset(&term);
        sigaddset(&term, SIGTERM);
        sigaddset(&term, SIGINT);
        pthread_sigmask(SIG_UNBLOCK, &term, NULL);
    }
    control_loop();
    /* clean exit: the evidence thread stops signing, then the secret key is wiped */
    atomic_store_explicit(&G.ev_quit, 1, memory_order_release);
    for (int i = 0; i < 100 && atomic_load_explicit(&G.ev_done, memory_order_acquire) == 0; i++) {
        const struct timespec ts = { 0, 2000000 };
        (void)nanosleep(&ts, NULL);
    }
    mw_evkey_wipe(&G.key);
    mw_qx_log("stopping: %llu evidence records signed; secret key wiped",
              (unsigned long long)atomic_load_explicit(&G.ev_signed, memory_order_relaxed));
    return 0;
}
