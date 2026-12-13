/* SPDX-License-Identifier: MIT
 * MINDWIRE: shared-memory segments and the seqlock that protects them.
 * C11 atomics; used by the QNX daemons and host tests, never by core/.
 *
 * One writer per segment (plantd for the world state, arbiterd for status).
 * Readers never block the writer and never spin forever: if the writer dies
 * mid-update, mw_seq_read() gives up after MW_SEQLOCK_READ_TRIES and the
 * caller treats the data as stale.
 * Owner: Track A.
 */
#ifndef MW_SHM_H
#define MW_SHM_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "mw_wire.h"

#define MW_SEQLOCK_READ_TRIES  64u

typedef struct mw_shm_plant {
    _Atomic uint32_t seq;      /* odd while plantd is writing */
    uint32_t         _pad0;
    mw_plant_state_t s;
} mw_shm_plant_t;

typedef struct mw_shm_status {
    _Atomic uint32_t seq;      /* odd while arbiterd is writing */
    uint32_t         _pad0;
    mw_status_t      s;
} mw_shm_status_t;

_Static_assert(sizeof(mw_shm_plant_t) == 432u, "mw_shm_plant_t size");
_Static_assert(sizeof(mw_shm_status_t) == 152u, "mw_shm_status_t size");

/* Writer: begin, plain stores to the payload, end. */
static inline void mw_seq_write_begin(_Atomic uint32_t *seq)
{
    uint32_t s = atomic_load_explicit(seq, memory_order_relaxed);
    atomic_store_explicit(seq, s + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
}

static inline void mw_seq_write_end(_Atomic uint32_t *seq)
{
    uint32_t s = atomic_load_explicit(seq, memory_order_relaxed);
    atomic_store_explicit(seq, s + 1u, memory_order_release);
}

/* Reader: copies n bytes from src to dst. Returns 1 for a consistent copy,
 * 0 if no consistent copy was possible within MW_SEQLOCK_READ_TRIES. */
static inline int mw_seq_read(_Atomic uint32_t *seq, void *dst, const void *src, size_t n)
{
    for (uint32_t i = 0u; i < MW_SEQLOCK_READ_TRIES; i++) {
        uint32_t s1 = atomic_load_explicit(seq, memory_order_acquire);
        if ((s1 & 1u) != 0u) {
            continue;
        }
        memcpy(dst, src, n);
        atomic_thread_fence(memory_order_acquire);
        uint32_t s2 = atomic_load_explicit(seq, memory_order_relaxed);
        if (s1 == s2) {
            return 1;
        }
    }
    return 0;
}

#endif /* MW_SHM_H */
