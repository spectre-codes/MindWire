/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 3: lock-free hand-off structures shared by the QNX daemons.
 * Portable C11 atomics (no QNX headers), so tests/test_phase3.c can run them
 * on the host under contention.
 *
 *  mw_slot_t      latest-value slot. Written by arbiterd's IPC pool threads
 *                 (driver or rescue proposals), read by the 1 kHz control
 *                 thread. Readers never block and never take a lock.
 *                 Any number of writers: each claims its entry with a
 *                 CAS on the entry's sequence; a writer that finds its
 *                 entry still owned by a lapped (preempted) writer takes
 *                 the next ticket. Nobody waits.
 *  mw_evq_t       single-producer/single-consumer ring: control thread ->
 *                 evidence thread. Full ring = the event is counted as
 *                 dropped; the producer never waits.
 *  mw_evstore_t   one writer (evidence thread), many readers (pool threads
 *                 serving /dev/mindwire/evidence). A reader that falls more
 *                 than MW_EVS_N records behind gets "lost" instead of a
 *                 torn record.
 * Owner: Track A.
 */
#ifndef MW_SLOT_H
#define MW_SLOT_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "mw_shm.h"          /* mw_seq_write_begin/end, mw_seq_read */
#include "mw_wire.h"

/* ---- Latest-value slot ---- */
#define MW_SLOT_N       8u
#define MW_SLOT_BYTES   64u

typedef struct mw_slot_payload {
    uint32_t ticket;                 /* write order */
    uint32_t rx_tick;                /* plant tick when it was received */
    uint32_t pid;                    /* sender */
    uint32_t len;
    uint8_t  data[MW_SLOT_BYTES];
} mw_slot_payload_t;

typedef struct mw_slot_ent {
    _Atomic uint32_t  seq;
    uint32_t          _pad0;
    mw_slot_payload_t p;
} mw_slot_ent_t;

typedef struct mw_slot {
    _Atomic uint32_t wr;             /* next ticket */
    _Atomic uint32_t latest;         /* ticket + 1 of the newest complete entry; 0 = none */
    mw_slot_ent_t    e[MW_SLOT_N];
} mw_slot_t;

static inline void mw_slot_init(mw_slot_t *s)
{
    memset(s, 0, sizeof *s);
    atomic_init(&s->wr, 0u);
    atomic_init(&s->latest, 0u);
    for (uint32_t i = 0u; i < MW_SLOT_N; i++) {
        atomic_init(&s->e[i].seq, 0u);
    }
}

static inline void mw_slot_put(mw_slot_t *s, const void *data, uint32_t len, uint32_t rx_tick, uint32_t pid)
{
    const uint32_t n = (len > MW_SLOT_BYTES) ? MW_SLOT_BYTES : len;
    for (;;) {
        const uint32_t t = atomic_fetch_add_explicit(&s->wr, 1u, memory_order_relaxed);
        mw_slot_ent_t *e = &s->e[t % MW_SLOT_N];
        uint32_t sq = atomic_load_explicit(&e->seq, memory_order_relaxed);
        uint32_t cur;
        /* claim the entry: even -> odd. Odd (or a lost race) = a lapped writer
         * still owns it: take the next ticket, never wait. */
        if ((sq & 1u) != 0u ||
            !atomic_compare_exchange_strong_explicit(&e->seq, &sq, sq + 1u, memory_order_relaxed,
                                                     memory_order_relaxed)) {
            continue;
        }
        atomic_thread_fence(memory_order_release);      /* seq odd before the data, as mw_seq_write_begin */
        e->p.ticket = t;
        e->p.rx_tick = rx_tick;
        e->p.pid = pid;
        e->p.len = n;
        memcpy(e->p.data, data, n);
        atomic_store_explicit(&e->seq, sq + 2u, memory_order_release);
        if (t + 1u == 0u) {
            return;                  /* ticket wrap after 2^32 writes: skip one publication */
        }
        cur = atomic_load_explicit(&s->latest, memory_order_relaxed);
        while (cur == 0u || (int32_t)((t + 1u) - cur) > 0) {     /* publish only if newer */
            if (atomic_compare_exchange_weak_explicit(&s->latest, &cur, t + 1u, memory_order_release,
                                                      memory_order_relaxed)) {
                break;
            }
        }
        return;
    }
}

/* 1 = *out holds the newest consistent entry; 0 = none yet (or no consistent
 * copy right now: the caller keeps its previous copy). */
static inline int mw_slot_get(mw_slot_t *s, mw_slot_payload_t *out)
{
    for (uint32_t k = 0u; k < 4u; k++) {
        const uint32_t l = atomic_load_explicit(&s->latest, memory_order_acquire);
        mw_slot_ent_t *e;
        if (l == 0u) {
            return 0;
        }
        e = &s->e[(l - 1u) % MW_SLOT_N];
        if (mw_seq_read(&e->seq, out, &e->p, sizeof *out) != 0 && out->ticket == l - 1u) {
            return 1;
        }
    }
    return 0;
}

/* ---- SPSC event queue: control thread -> evidence thread ---- */
#define MW_EVQ_N        1024u

typedef struct mw_evq_item {
    uint64_t t_ns;
    uint32_t tick;
    uint32_t bit;                    /* MW_EV_* bit index */
    int32_t  v[MW_EVIDENCE_NV];
} mw_evq_item_t;

typedef struct mw_evq {
    _Atomic uint32_t head;           /* producer */
    _Atomic uint32_t tail;           /* consumer */
    _Atomic uint32_t dropped;
    uint32_t         _pad0;
    mw_evq_item_t    q[MW_EVQ_N];
} mw_evq_t;

static inline void mw_evq_init(mw_evq_t *r)
{
    memset(r, 0, sizeof *r);
    atomic_init(&r->head, 0u);
    atomic_init(&r->tail, 0u);
    atomic_init(&r->dropped, 0u);
}

static inline int mw_evq_push(mw_evq_t *r, const mw_evq_item_t *it)
{
    const uint32_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    const uint32_t t = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (h - t >= MW_EVQ_N) {
        atomic_fetch_add_explicit(&r->dropped, 1u, memory_order_relaxed);
        return 0;
    }
    r->q[h % MW_EVQ_N] = *it;
    atomic_store_explicit(&r->head, h + 1u, memory_order_release);
    return 1;
}

static inline int mw_evq_pop(mw_evq_t *r, mw_evq_item_t *it)
{
    const uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    const uint32_t h = atomic_load_explicit(&r->head, memory_order_acquire);
    if (t == h) {
        return 0;
    }
    *it = r->q[t % MW_EVQ_N];
    atomic_store_explicit(&r->tail, t + 1u, memory_order_release);
    return 1;
}

/* ---- Evidence store: evidence thread -> /dev/mindwire/evidence readers ---- */
#define MW_EVS_N        1024u
#define MW_EVS_GET_NONE 0
#define MW_EVS_GET_OK   1
#define MW_EVS_GET_LOST (-1)

typedef struct mw_evstore {
    _Atomic uint64_t pub;            /* records published so far */
    mw_evidence_t    r[MW_EVS_N];
} mw_evstore_t;

static inline void mw_evstore_init(mw_evstore_t *s)
{
    memset(s, 0, sizeof *s);
    atomic_init(&s->pub, 0u);
}

static inline uint64_t mw_evstore_count(mw_evstore_t *s)
{
    return atomic_load_explicit(&s->pub, memory_order_acquire);
}

static inline void mw_evstore_put(mw_evstore_t *s, const mw_evidence_t *e)
{
    const uint64_t k = atomic_load_explicit(&s->pub, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);   /* the previous pub store before this record's data (ARM) */
    s->r[k % MW_EVS_N] = *e;
    atomic_store_explicit(&s->pub, k + 1u, memory_order_release);
}

/* Copy record number idx. LOST if it was already overwritten (or is being). */
static inline int mw_evstore_get(mw_evstore_t *s, uint64_t idx, mw_evidence_t *out)
{
    const uint64_t p = atomic_load_explicit(&s->pub, memory_order_acquire);
    uint64_t p2;
    if (idx >= p) {
        return MW_EVS_GET_NONE;
    }
    if (p - idx >= MW_EVS_N) {
        return MW_EVS_GET_LOST;
    }
    memcpy(out, &s->r[idx % MW_EVS_N], sizeof *out);
    atomic_thread_fence(memory_order_acquire);
    p2 = atomic_load_explicit(&s->pub, memory_order_relaxed);
    return (p2 - idx >= MW_EVS_N) ? MW_EVS_GET_LOST : MW_EVS_GET_OK;
}

#endif /* MW_SLOT_H */
