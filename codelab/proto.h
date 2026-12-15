/* SPDX-License-Identifier: MIT
 * Standalone QNX 8.0 codelab protocol: crash-isolated resource manager,
 * PID-bound read-only SHM_ANON handles with revoke, and procmgr_ability jail.
 */
#ifndef CODELAB_PROTO_H
#define CODELAB_PROTO_H

#include <devctl.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Resource-manager paths (disjoint from /dev/mindwire). */
#define CL_PATH_ACTUATOR  "/dev/codelab/actuator"
#define CL_PATH_FEED      "/dev/codelab/feed"

/* Separate UIDs per role (disjoint from MINDWIRE's 1000..1004). */
#define CL_UID_JAILED     2000
#define CL_UID_TRUSTED    2001
#define CL_UID_SERVICE    2002
#define CL_GID_LAB        2000

/* Priority ceiling enforced on the jailed process via PROCMGR_AID_PRIORITY. */
#define CL_PRIO_CAP       16

/* Actuator command payload (trusted client -> cl_server). */
typedef struct cl_cmd {
    int32_t  value;
    uint32_t seq;
} cl_cmd_t;

/* Shared-memory grant returned by cl_server over CL_DCMD_GRANT_SHM. */
typedef struct cl_shm_grant {
    uint64_t handle;
    uint32_t creator_pid;
    uint32_t size;
} cl_shm_grant_t;

/* Live state published in SHM_ANON by cl_server (single writer, lock-free readers). */
typedef struct cl_state_payload {
    uint32_t tick;
    int32_t  last_cmd;
    uint32_t last_cmd_uid;
    uint32_t _pad0;
} cl_state_payload_t;

typedef struct cl_shm_state {
    _Atomic uint32_t   seq;      /* odd while cl_server is writing */
    uint32_t           _pad0;
    cl_state_payload_t data;
} cl_shm_state_t;

#define CL_DCMD_ACTUATE    __DIOT(_DCMD_MISC, 0x20, cl_cmd_t)
#define CL_DCMD_GRANT_SHM  __DIOF(_DCMD_MISC, 0x21, cl_shm_grant_t)

static inline void cl_seq_write(cl_shm_state_t *shm, const cl_state_payload_t *in)
{
    uint32_t s = atomic_load_explicit(&shm->seq, memory_order_relaxed);
    atomic_store_explicit(&shm->seq, s + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    shm->data = *in;
    atomic_store_explicit(&shm->seq, s + 2u, memory_order_release);
}

static inline int cl_seq_read(const cl_shm_state_t *shm, cl_state_payload_t *out)
{
    const _Atomic uint32_t *seq = &shm->seq;
    for (unsigned i = 0u; i < 64u; i++) {
        uint32_t s1 = atomic_load_explicit(seq, memory_order_acquire);
        if ((s1 & 1u) != 0u) {
            continue;
        }
        *out = shm->data;
        atomic_thread_fence(memory_order_acquire);
        uint32_t s2 = atomic_load_explicit(seq, memory_order_relaxed);
        if (s1 == s2) {
            return 1;
        }
    }
    return 0;
}

#endif /* CODELAB_PROTO_H */
