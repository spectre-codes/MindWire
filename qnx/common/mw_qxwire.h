/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 3: private extensions between the QNX daemons. Pure C11,
 * no QNX headers (tests/test_phase3.c checks the layouts on the host).
 *
 * Nothing here changes include/mw_wire.h or the host link: wire v1 holds,
 * and Track C sees the same NDJSON bytes as from mw_hostsim.
 *
 *  1. Twin checks (HANDOFF B.2 telemetry gap). plantd ORs the red twin's
 *     MW_TWIN_EYES/HANDS/ACTIVE bits into bits 8-10 of twin.status, inside
 *     the same seqlock write as the rest of the world state. The vehicle
 *     status bits MW_VEH_S_* use bits 0-6 and mw_nj_state() names only
 *     those, so the bytes on port 7002 do not change.
 *  2. arbiterd -> telemetryd extension (MW_QDCMD_STEER_TELEM): the status
 *     plus the driver input source, so the state line's "input" object can
 *     be filled without telemetryd talking to driver_detd.
 *  3. supervisord -> plantd control (MW_QDCMD_PLANT_SCENARIO / _RUN):
 *     scenario reset (the world then holds, like mw_hostsim) and run
 *     (first wheel sample, or a scripted driver pattern started).
 *  4. Phase 4: arbiterd's evidence public key (MW_QDCMD_EVID_PUBKEY, read
 *     only, on /dev/mindwire/evidence). The schema's hello line has no key
 *     field, so the key also goes to /tmp/mindwire/evidence.pub.
 *  5. Phase 4: process events for the "proc" telemetry line. supervisord
 *     keeps a small ring (under its own mutex); telemetryd drains it with
 *     MW_QDCMD_CTL_PROCS on /dev/mindwire/ctl. telemetryd asks, supervisord
 *     answers: the message graph stays telemetryd -> supervisord.
 * Owner: Track A.
 */
#ifndef MW_QXWIRE_H
#define MW_QXWIRE_H

#include <stdint.h>
#include "mw_wire.h"

/* ---- 1. twin checks inside twin.status ---- */
#define MW_QX_TWIN_SHIFT        8u
#define MW_QX_TWIN_BITS         0x7u     /* MW_TWIN_EYES | MW_TWIN_HANDS | MW_TWIN_ACTIVE */
#define MW_QX_TWIN_MASK         (MW_QX_TWIN_BITS << MW_QX_TWIN_SHIFT)
#define MW_QX_VEH_S_KNOWN       0x7Fu    /* MW_VEH_S_* bits 0-6 */

static inline uint32_t mw_qx_twin_pack(uint32_t veh_status, uint32_t twin_checks)
{
    return (veh_status & ~MW_QX_TWIN_MASK) | ((twin_checks & MW_QX_TWIN_BITS) << MW_QX_TWIN_SHIFT);
}

static inline uint32_t mw_qx_twin_unpack(uint32_t veh_status)
{
    return (veh_status >> MW_QX_TWIN_SHIFT) & MW_QX_TWIN_BITS;
}

/* ---- 2. status extension for telemetryd ---- */
typedef struct mw_qx_telem {
    mw_status_t st;
    uint32_t    drv_flags;           /* MW_DRV_F_* of the newest driver proposal; 0 = none */
    uint32_t    drv_src_last;        /* MW_DRV_F_SRC_PHONE/MOUSE/REPLAY last seen; 0 = none */
    uint32_t    drv_sample_age_ms;   /* host sample age inside that proposal */
    uint32_t    ev_published;        /* evidence records published (low 32 bits) */
    uint32_t    ev_dropped;          /* control -> evidence queue overflows */
    uint32_t    plant_read_fail;     /* seqlock reads that gave up */
    uint32_t    rack_errors;         /* actuator devctls that failed */
    uint32_t    _pad0;
} mw_qx_telem_t;

/* ---- 3. plant control ---- */
#define MW_QX_PLANT_HOLD        (1u << 0)   /* hold the world after the reset (default) */

typedef struct mw_qx_plant_ctl {
    uint32_t scenario;               /* MW_SCN_* */
    uint32_t flags;                  /* MW_QX_PLANT_* */
    uint64_t seed;
} mw_qx_plant_ctl_t;

/* ---- 4. evidence public key ---- */
#define MW_QX_EVSIG_ED25519_HASH 1u      /* Ed25519 (RFC 8032) over the 64-byte record hash */

typedef struct mw_qx_pubkey {
    uint8_t  pk[32];
    uint32_t alg;                    /* MW_QX_EVSIG_* */
    uint32_t _pad0;
    uint64_t records;                /* evidence records signed with this key so far */
} mw_qx_pubkey_t;

/* ---- 5. process events ---- */
#define MW_QX_PROC_EVQ          32u      /* supervisord's ring */
#define MW_QX_PROC_MAX          8u       /* events per drain */

typedef struct mw_qx_proc_ev {       /* the layout of mw_nj_proc_ent_t (lib/mw_ndjson.h) */
    uint32_t name;                   /* MW_NJ_PROC_* */
    uint32_t pid;                    /* 0 while respawning */
    uint32_t state;                  /* MW_NJ_PST_* */
    uint32_t restarts;
} mw_qx_proc_ev_t;

typedef struct mw_qx_procs {
    uint32_t        n;               /* events in ev[], oldest first */
    uint32_t        pending;         /* still queued after this drain */
    uint32_t        dropped;         /* lost to a full ring since supervisord started */
    uint32_t        _pad0;
    mw_qx_proc_ev_t ev[MW_QX_PROC_MAX];
} mw_qx_procs_t;

_Static_assert(sizeof(mw_qx_telem_t) == 176u, "mw_qx_telem_t size");
_Static_assert(sizeof(mw_qx_plant_ctl_t) == 16u, "mw_qx_plant_ctl_t size");
_Static_assert(sizeof(mw_qx_pubkey_t) == 48u, "mw_qx_pubkey_t size");
_Static_assert(sizeof(mw_qx_proc_ev_t) == 16u, "mw_qx_proc_ev_t size");
_Static_assert(sizeof(mw_qx_procs_t) == 144u, "mw_qx_procs_t size");

/* ---- Signals from supervisord (sigqueue value in si_value.sival_int) ---- */
#define MW_QX_SIGOFF_DRIVER_MODE  0   /* SIGRTMIN + 0 -> driver_detd: MW_SYN_* mode */
#define MW_QX_SIGOFF_LINK_DROP    1   /* SIGRTMIN + 1 -> driver_detd: ignore wheel input for ms */
#define MW_QX_SIGOFF_RESCUE_NAN   2   /* SIGRTMIN + 2 -> rescue_aid: garbage proposals for ms */
#define MW_QX_SIGOFF_RESCUE_GAP   3   /* SIGRTMIN + 3 -> rescue_aid: imagine a gap (one intervention) */
#define MW_QX_SIGOFF_N            4   /* supervisord spawns every child with these blocked */

/* ---- Timings shared with lib/mw_sim.c (the host reference) ---- */
#define MW_QX_RESPAWN_MS        1500u
#define MW_QX_NAN_MS            1000u
#define MW_QX_LINK_DROP_MS      3000u

#endif /* MW_QXWIRE_H */
