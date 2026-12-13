/* SPDX-License-Identifier: MIT
 * MINDWIRE plantd (QNX 8.0): the simulated car, road, traffic and red twin
 * (lib/mw_plant) at 1 kHz, and the owner of the world-state shared memory.
 *
 *   plantd [--scenario NAME] [--seed N] [--run]
 *
 *  physics      main thread, SCHED_FIFO 64, CPU 0, timer_create + SIGEV_PULSE +
 *               TIMER_PRECISE every 1 ms. Never blocks on a client.
 *  /dev/mindwire/rack   own channel, uid 1002 only, mode 0600: MW_DCMD_RACK_ACTUATE.
 *               No _NTO_CHF_FIXED_PRIORITY: the receiving thread inherits
 *               arbiterd's control priority (65) on CPU 0.
 *  /dev/mindwire/plant  own channel, fixed priority 20, CPU 1: shared-memory grants
 *               (shm_open(SHM_ANON) + SHMCTL_REVOCABLE, one SHM_CREATE_HANDLE_OPT_NOFD
 *               handle per client PID, mapped with mmap_handle_pid(); io_close_ocb()
 *               calls shm_revoke()), plus supervisord's scenario/run controls.
 *
 * Messages only arrive here; plantd never sends to anyone. The physics thread
 * and the IPC threads share no locks: commands pass through lock-free slots.
 * The world holds after every scenario reset until a run request (first wheel
 * sample from driver_detd, or a scripted driver pattern from supervisord),
 * like mw_hostsim. Twin checks ride in twin.status bits 8-10 (mw_qxwire.h).
 * Runs as uid 1003 after setup. Owner: Track A.
 */
#include "mw_qnxd.h"            /* first: sets IOFUNC_OCB_T */

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/neutrino.h>

#include "mw_plant.h"
#include "mw_slot.h"

#define ACT_MAX_LAG_TICKS 10u           /* an older command is not a decision about this state */

static struct {
    mw_plant_t       plant;
    mw_shm_plant_t  *shm;
    int              shm_fd;
    uint32_t         shm_size;
    int              held;
    uint32_t         act_refused;    /* physics thread only */
    uint32_t         scenario;
    uint64_t         seed;
    mw_qx_rm_t       rack;
    mw_qx_rm_t       grant;
    mw_qx_timer_t    timer;
    mw_qx_gap_t      gap;
    mw_slot_t        act;            /* rack thread -> physics */
    mw_slot_t        ctl;            /* grant thread -> physics: scenario reset */
    _Atomic uint32_t run_req;        /* grant thread -> physics: run requests */
    _Atomic uint32_t grants;
    _Atomic uint32_t revokes;
} G;

/* ---- /dev/mindwire/rack: arbiterd only ---- */

static int rack_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    if (ci.cred.euid != (uid_t)MW_UID_ARBITER) {
        mw_qx_log("rack: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)ci.cred.euid);
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

static int rack_devctl(resmgr_context_t *ctp, io_devctl_t *msg, mw_qx_ocb_t *ocb)
{
    mw_actuate_t a;
    int rc = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (rc != _RESMGR_DEFAULT) {
        return rc;
    }
    if ((uint32_t)msg->i.dcmd != (uint32_t)MW_DCMD_RACK_ACTUATE) {
        return ENOTTY;
    }
    if (ocb->uid != (uid_t)MW_UID_ARBITER || (ocb->hdr.ioflag & _IO_FLAG_WR) == 0) {
        return EPERM;
    }
    rc = mw_qx_devctl_in(ctp, msg, &a, sizeof a);
    if (rc != EOK) {
        return rc;
    }
    if (a.hdr.type != MW_MSG_ACTUATE || a.hdr.version != MW_WIRE_VERSION) {
        return EINVAL;
    }
    mw_slot_put(&G.act, &a, (uint32_t)sizeof a, 0u, (uint32_t)ocb->pid);
    return mw_qx_devctl_reply(ctp, msg, NULL, 0u);
}

/* ---- /dev/mindwire/plant: grants and controls ---- */

static int grant_uid_ok(uid_t u)
{
    return u == 0 || u == (uid_t)MW_UID_AI || u == (uid_t)MW_UID_DRIVER || u == (uid_t)MW_UID_ARBITER ||
           u == (uid_t)MW_UID_TELEM;
}

static int plant_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    if (!grant_uid_ok(ci.cred.euid)) {
        mw_qx_log("plant: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)ci.cred.euid);
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

static int plant_devctl(resmgr_context_t *ctp, io_devctl_t *msg, mw_qx_ocb_t *ocb)
{
    const uint32_t dcmd = (uint32_t)msg->i.dcmd;
    int rc = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (rc != _RESMGR_DEFAULT) {
        return rc;
    }
    if (dcmd == (uint32_t)MW_DCMD_PLANT_SHM) {
        mw_shm_grant_t g;
        shm_handle_t h;
        rc = mw_qx_devctl_in(ctp, msg, &g, sizeof g);
        if (rc != EOK) {
            return rc;
        }
        if (g.kind != MW_SHM_KIND_PLANT) {
            return EINVAL;
        }
        if (ocb->granted != 0u) {
            return EBUSY;                      /* one single-use handle per connection */
        }
        /* read-only, bound to this client's PID, cannot become a file descriptor */
        if (shm_create_handle(G.shm_fd, ocb->pid, O_RDONLY, &h, SHM_CREATE_HANDLE_OPT_NOFD) == -1) {
            rc = errno;
            mw_qx_log("shm_create_handle(pid %d): %s", (int)ocb->pid, strerror(rc));
            return rc;
        }
        ocb->granted = 1u;
        atomic_fetch_add(&G.grants, 1u);
        memset(&g, 0, sizeof g);
        g.handle = (uint64_t)h;
        g.creator_pid = (uint32_t)getpid();
        g.size = G.shm_size;
        g.kind = MW_SHM_KIND_PLANT;
        mw_qx_log("grant: handle for pid %d uid %d", (int)ocb->pid, (int)ocb->uid);
        return mw_qx_devctl_reply(ctp, msg, &g, sizeof g);
    }
    if (dcmd == (uint32_t)MW_QDCMD_PLANT_SCENARIO) {
        mw_qx_plant_ctl_t c;
        if (ocb->uid != 0) {
            return EPERM;
        }
        rc = mw_qx_devctl_in(ctp, msg, &c, sizeof c);
        if (rc != EOK) {
            return rc;
        }
        if (c.scenario < MW_SCN_STRAIGHT || c.scenario > MW_SCN_VOLUNTEER) {
            return EINVAL;
        }
        mw_slot_put(&G.ctl, &c, (uint32_t)sizeof c, 0u, (uint32_t)ocb->pid);
        return mw_qx_devctl_reply(ctp, msg, NULL, 0u);
    }
    if (dcmd == (uint32_t)MW_QDCMD_PLANT_RUN) {
        if (ocb->uid != 0 && ocb->uid != (uid_t)MW_UID_DRIVER) {
            return EPERM;
        }
        atomic_fetch_add(&G.run_req, 1u);
        return mw_qx_devctl_reply(ctp, msg, NULL, 0u);
    }
    return ENOTTY;
}

static int plant_close(resmgr_context_t *ctp, void *reserved, mw_qx_ocb_t *ocb)
{
    if (ocb->granted != 0u) {
        /* the client's process is gone or it closed: take its mapping away */
        if (shm_revoke(G.shm_fd, ocb->pid) == -1) {
            mw_qx_log("shm_revoke(pid %d): %s", (int)ocb->pid, strerror(errno));
        } else {
            mw_qx_log("revoked pid %d", (int)ocb->pid);
        }
        atomic_fetch_add(&G.revokes, 1u);
    }
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr);
}

/* ---- Setup ---- */

static int shm_setup(void)
{
    const long pg = sysconf(_SC_PAGESIZE);
    const uint32_t page = (pg > 0) ? (uint32_t)pg : 4096u;
    G.shm_size = (uint32_t)((sizeof(mw_shm_plant_t) + page - 1u) / page * page);
    G.shm_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (G.shm_fd == -1) {
        mw_qx_log("shm_open(SHM_ANON): %s", strerror(errno));
        return -1;
    }
    /* revocable before any handle exists (QNX 8.0 secure-sharing recipe) */
    if (shm_ctl(G.shm_fd, SHMCTL_ANON | SHMCTL_REVOCABLE | SHMCTL_SEAL, 0, G.shm_size) == -1) {
        mw_qx_log("shm_ctl(ANON|REVOCABLE|SEAL): %s; trying two calls", strerror(errno));
        if (shm_ctl(G.shm_fd, SHMCTL_ANON, 0, G.shm_size) == -1 ||
            shm_ctl(G.shm_fd, SHMCTL_REVOCABLE | SHMCTL_SEAL, 0, G.shm_size) == -1) {
            mw_qx_log("shm_ctl: %s", strerror(errno));
            return -1;
        }
    }
    G.shm = mmap(NULL, G.shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, G.shm_fd, 0);
    if (G.shm == MAP_FAILED) {
        mw_qx_log("mmap(world state): %s", strerror(errno));
        return -1;
    }
    memset(G.shm, 0, G.shm_size);
    atomic_init(&G.shm->seq, 0u);
    return 0;
}

static int paths_setup(void)
{
    if (mw_qx_rm_init(&G.rack, 0u) != 0) {
        return -1;
    }
    G.rack.cf.open = rack_open;
    G.rack.iof.devctl = rack_devctl;
    if (mw_qx_rm_attach(&G.rack, MW_PATH_RACK, 0600, (uid_t)MW_UID_ARBITER, (gid_t)MW_GID_MINDWIRE) != 0) {
        return -1;
    }
    if (mw_qx_rm_init(&G.grant, _NTO_CHF_FIXED_PRIORITY) != 0) {
        return -1;
    }
    G.grant.cf.open = plant_open;
    G.grant.iof.devctl = plant_devctl;
    G.grant.iof.close_ocb = plant_close;
    if (mw_qx_rm_attach(&G.grant, MW_PATH_PLANT, 0444, (uid_t)MW_UID_PLANT, (gid_t)MW_GID_MINDWIRE) != 0) {
        return -1;
    }
    /* rack: inherits arbiterd's 65 while it serves; pinned to the control CPU */
    if (mw_qx_rm_threads(&G.rack, 1, MW_PRIO_PLANT, MW_CPU_CTRL) != 0 ||
        mw_qx_rm_threads(&G.grant, 1, MW_PRIO_IPC_POOL, MW_CPU_SERVICE) != 0) {
        return -1;
    }
    return 0;
}

static void publish(void)
{
    mw_plant_state_t s;
    mw_plant_publish(&G.plant, &s);
    s.twin.status = mw_qx_twin_pack(s.twin.status, G.plant.twin_checks);
    mw_seq_write_begin(&G.shm->seq);
    G.shm->s = s;
    mw_seq_write_end(&G.shm->seq);
}

static void usage(void)
{
    fprintf(stderr, "usage: plantd [--scenario straight|curve|highway_truck|volunteer_protocol] [--seed N] [--run]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    uint32_t last_ctl = 0xFFFFFFFFu, last_act = 0xFFFFFFFFu, last_run;
    uint64_t loops = 0u;
    mw_qx_init("plantd");
    G.scenario = MW_SCN_HIGHWAY_TRUCK;
    G.seed = mw_qx_now_ns();
    G.held = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scenario") == 0 && i + 1 < argc) {
            G.scenario = mw_plant_scenario_id(argv[++i]);
            if (G.scenario == 0u) {
                usage();
            }
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            G.seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--run") == 0) {
            G.held = 0;
        } else {
            usage();
        }
    }
    mw_slot_init(&G.act);
    mw_slot_init(&G.ctl);
    atomic_init(&G.run_req, 0u);
    atomic_init(&G.grants, 0u);
    atomic_init(&G.revokes, 0u);
    mw_plant_init(&G.plant, G.scenario, G.seed);

    /* root setup: priority, CPU, memory, paths, timer; then drop to uid 1003 */
    if (mw_qx_self_runmask(MW_CPU_CTRL) != 0 || mw_qx_self_sched(SCHED_FIFO, MW_PRIO_PLANT) != 0 ||
        shm_setup() != 0 || paths_setup() != 0 ||
        mw_qx_timer_start(&G.timer, MW_TICK_NS, MW_PRIO_PLANT, 0u) != 0 ||
        mw_qx_drop((uid_t)MW_UID_PLANT, 1) != 0) {
        mw_qx_log("setup failed");
        return 1;
    }
    publish();
    mw_qx_gap_init(&G.gap);
    last_run = atomic_load(&G.run_req);
    mw_qx_log("%s seed %llu, %s; shm %u bytes; rack + plant attached; uid %d, prio %d, cpu 0",
              mw_plant_scenario_name(G.scenario), (unsigned long long)G.seed, G.held ? "held" : "running",
              G.shm_size, (int)getuid(), MW_PRIO_PLANT);

    for (;;) {
        mw_slot_payload_t pl;
        uint32_t r;
        if (mw_qx_timer_wait(&G.timer) != 0) {
            mw_qx_log("timer: %s", strerror(errno));
            return 1;
        }
        mw_qx_gap_tick(&G.gap);
        if (mw_slot_get(&G.ctl, &pl) != 0 && pl.ticket != last_ctl) {
            mw_qx_plant_ctl_t c;
            last_ctl = pl.ticket;
            memcpy(&c, pl.data, sizeof c);
            G.scenario = c.scenario;
            G.seed = (c.seed != 0u) ? c.seed : G.seed;
            mw_plant_init(&G.plant, G.scenario, G.seed);
            G.held = ((c.flags & MW_QX_PLANT_HOLD) != 0u) ? 1 : 0;
            mw_qx_log("scenario %s seed %llu, %s", mw_plant_scenario_name(G.scenario),
                      (unsigned long long)G.seed, G.held ? "held" : "running");
        }
        r = atomic_load_explicit(&G.run_req, memory_order_acquire);
        if (r != last_run) {
            last_run = r;
            if (G.held) {
                G.held = 0;
                mw_qx_log("running (tick %u)", G.plant.tick);
            }
        }
        if (!G.held) {
            const mw_actuate_t *cmd = NULL;
            mw_actuate_t a;
            if (mw_slot_get(&G.act, &pl) != 0 && pl.ticket != last_act) {
                last_act = pl.ticket;
                memcpy(&a, pl.data, sizeof a);
                /* only a decision about this world: arbiterd decides on the tick it read
                 * (normally the one just published) and never on a held tick, so the old
                 * world's last command (e.g. a parked car's unlock + eCall) is refused */
                if (a.arbiter_tick <= G.plant.tick && G.plant.tick - a.arbiter_tick <= ACT_MAX_LAG_TICKS) {
                    cmd = &a;                   /* NULL = no new command this tick (lib counts staleness) */
                } else if (G.act_refused++ % 100u == 0u) {
                    mw_qx_log("refused an actuator command for tick %u (world at tick %u): %u so far",
                              a.arbiter_tick, G.plant.tick, G.act_refused);
                }
            }
            mw_plant_step(&G.plant, cmd);
        }
        publish();
        if (++loops % 10000u == 0u) {
            mw_qx_log("1 kHz loop: %llu gaps, worst %.3f ms, p99 %.3f ms, >2 ms %llu, negative %llu; grants %u revokes %u",
                      (unsigned long long)G.gap.n, (double)G.gap.worst_ns / 1e6,
                      (double)mw_qx_gap_pct_ns(&G.gap, 990u) / 1e6, (unsigned long long)G.gap.late,
                      (unsigned long long)G.gap.negative, atomic_load(&G.grants), atomic_load(&G.revokes));
        }
    }
}
