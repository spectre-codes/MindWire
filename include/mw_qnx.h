/* SPDX-License-Identifier: MIT
 * MINDWIRE: QNX-only constants (paths, devctl codes, identities, priorities,
 * CPU masks). Never included by core/ or by host-only code.
 * Owner: Track A.
 */
#ifndef MW_QNX_H
#define MW_QNX_H

#include <devctl.h>
#include "mw_wire.h"

/* ---- Resource-manager paths ---- */
#define MW_PATH_STEER          "/dev/mindwire/steer"     /* arbiterd: proposals in, status out   */
#define MW_PATH_EVIDENCE       "/dev/mindwire/evidence"  /* arbiterd: signed takeover records    */
#define MW_PATH_RACK           "/dev/mindwire/rack"      /* plantd: actuator, arbiterd only      */
#define MW_PATH_PLANT          "/dev/mindwire/plant"     /* plantd: shared-memory grants, status */
#define MW_PATH_CTL            "/dev/mindwire/ctl"       /* supervisord: scenarios and faults    */

/* ---- devctl commands (the command byte must be <= 0xFF) ---- */
#define MW_DCMD_STEER_DRIVER   __DIOT(_DCMD_MISC, 0x41, mw_driver_prop_t)
#define MW_DCMD_STEER_RESCUE   __DIOT(_DCMD_MISC, 0x42, mw_rescue_prop_t)
#define MW_DCMD_STEER_STATUS   __DIOF(_DCMD_MISC, 0x43, mw_status_t)
#define MW_DCMD_RACK_ACTUATE   __DIOT(_DCMD_MISC, 0x50, mw_actuate_t)
#define MW_DCMD_PLANT_SHM      __DIOTF(_DCMD_MISC, 0x60, mw_shm_grant_t)

/* ---- Identities (each daemon drops to its own uid after setup) ---- */
#define MW_UID_AI              1000   /* rescue_aid: jailed */
#define MW_UID_DRIVER          1001   /* driver_detd */
#define MW_UID_ARBITER         1002   /* arbiterd: the only writer of the rack */
#define MW_UID_PLANT           1003   /* plantd */
#define MW_UID_TELEM           1004   /* telemetryd */
#define MW_GID_MINDWIRE        1000

/* ---- Priorities ----
 * Rule: the arbiter's IPC pool runs at a fixed priority above every client
 * and below io-sock, so no client is inverted and the network never starves.
 * MW_PRIO_IOSOCK_EXPECTED is checked against pidin at Gate 0. */
#define MW_PRIO_ARBITER_CTRL     65   /* 1 kHz decision loop, CPU 0 */
#define MW_PRIO_PLANT            64   /* 1 kHz physics loop, CPU 0  */
#define MW_PRIO_IOSOCK_EXPECTED  21
#define MW_PRIO_IPC_POOL         20   /* _NTO_CHF_FIXED_PRIORITY    */
#define MW_PRIO_DRIVER           19
#define MW_PRIO_SUPERVISOR       18
#define MW_PRIO_RESCUE_HIGH      16   /* SCHED_SPORADIC normal priority */
#define MW_PRIO_TELEM            15
#define MW_PRIO_EVIDENCE         12   /* hashing and signing thread in arbiterd */
#define MW_PRIO_RESCUE_LOW       10   /* SCHED_SPORADIC low priority */
#define MW_PRIO_HOG_MIN          10   /* fault-injection CPU hogs */
#define MW_PRIO_HOG_MAX          14

/* ---- CPU masks (QEMU -smp 4) ---- */
#define MW_CPU_CTRL            0x1u   /* arbiter control thread, plant physics */
#define MW_CPU_SERVICE         0x2u   /* IPC pool, telemetry, evidence, supervisor */
#define MW_CPU_DRIVER          0x4u   /* driver_detd */
#define MW_CPU_AI              0x8u   /* rescue_aid, never CPU 0 */

/* ---- Rescue AI sporadic-server budget ---- */
#define MW_RESCUE_SS_BUDGET_NS   4000000u    /* 4 ms ...  */
#define MW_RESCUE_SS_PERIOD_NS   20000000u   /* ... per 20 ms */

/* ---- Host links (QEMU user networking with hostfwd) ---- */
#define MW_PORT_INPUT          7001   /* host -> driver_detd: wheel samples (NDJSON) */
#define MW_PORT_TELEM          7002   /* telemetryd <-> host: telemetry out, control in */

#endif /* MW_QNX_H */
