/* SPDX-License-Identifier: MIT
 * Phase 3 host tests for the QNX daemons' portable parts (qnx/common):
 *  - layouts of the private QNX-only structures; wire v1 sizes unchanged
 *  - twin checks in twin.status bits 8-10: round trip, and the NDJSON state
 *    line is byte-identical to mw_hostsim's (wire v1, Track C sees the same
 *    bytes) over a whole highway_truck freeze run
 *  - lock-free hand-offs under contention: the latest-value slot (4 writers,
 *    1 reader; no torn or stale-going-backwards copy), the SPSC event queue
 *    (order, no loss without a drop count) and the evidence store (no torn
 *    record; a reader that falls behind gets "lost")
 * Run: make host-test
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mw_ndjson.h"
#include "mw_plant.h"
#include "mw_qxwire.h"
#include "mw_sim.h"
#include "mw_slot.h"

static int g_fail = 0, g_checks = 0;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- layouts ---- */

static void test_layouts(void)
{
    CHECK(sizeof(mw_hdr_t) == 16u, "header %zu", sizeof(mw_hdr_t));
    CHECK(sizeof(mw_driver_prop_t) == 48u, "driver proposal %zu", sizeof(mw_driver_prop_t));
    CHECK(sizeof(mw_rescue_prop_t) == 64u, "rescue proposal %zu", sizeof(mw_rescue_prop_t));
    CHECK(sizeof(mw_actuate_t) == 48u, "actuate %zu", sizeof(mw_actuate_t));
    CHECK(sizeof(mw_plant_state_t) == 424u, "plant state %zu", sizeof(mw_plant_state_t));
    CHECK(sizeof(mw_status_t) == 144u, "status %zu", sizeof(mw_status_t));
    CHECK(sizeof(mw_shm_grant_t) == 24u, "grant %zu", sizeof(mw_shm_grant_t));
    CHECK(sizeof(mw_evidence_t) == 256u, "evidence %zu", sizeof(mw_evidence_t));
    CHECK(MW_WIRE_VERSION == 1u, "wire version %u", (unsigned)MW_WIRE_VERSION);
    CHECK(sizeof(mw_qx_telem_t) == 176u, "telem %zu", sizeof(mw_qx_telem_t));
    CHECK(offsetof(mw_qx_telem_t, drv_flags) == sizeof(mw_status_t), "telem starts with the status");
    CHECK(sizeof(mw_qx_plant_ctl_t) == 16u, "plant ctl %zu", sizeof(mw_qx_plant_ctl_t));
    CHECK(sizeof(mw_slot_payload_t) == 16u + MW_SLOT_BYTES, "slot payload %zu", sizeof(mw_slot_payload_t));
    CHECK(sizeof(mw_driver_prop_t) <= MW_SLOT_BYTES && sizeof(mw_rescue_prop_t) <= MW_SLOT_BYTES &&
          sizeof(mw_actuate_t) <= MW_SLOT_BYTES && sizeof(mw_qx_plant_ctl_t) <= MW_SLOT_BYTES,
          "every slotted message fits a slot");
    CHECK(sizeof(mw_evq_item_t) == 16u + 4u * MW_EVIDENCE_NV, "evq item %zu", sizeof(mw_evq_item_t));
    /* the twin bits must stay clear of every vehicle status bit */
    CHECK((MW_QX_TWIN_MASK & MW_QX_VEH_S_KNOWN) == 0u, "twin bits overlap the vehicle bits");
    CHECK((MW_TWIN_EYES | MW_TWIN_HANDS | MW_TWIN_ACTIVE) == MW_QX_TWIN_BITS, "twin check bits moved");
}

/* ---- twin checks ---- */

static void test_twin_pack(void)
{
    uint32_t bad = 0u;
    for (uint32_t st = 0u; st <= MW_QX_VEH_S_KNOWN; st++) {
        for (uint32_t tc = 0u; tc < 16u; tc++) {         /* bit 3 (EDSS) is not carried */
            const uint32_t p = mw_qx_twin_pack(st, tc);
            bad += (mw_qx_twin_unpack(p) != (tc & MW_QX_TWIN_BITS)) ? 1u : 0u;
            bad += ((p & MW_QX_VEH_S_KNOWN) != st) ? 1u : 0u;
            bad += (mw_qx_twin_pack(p, tc) != p) ? 1u : 0u;  /* idempotent: plantd packs a fresh copy */
        }
    }
    CHECK(bad == 0u, "twin pack/unpack: %u mismatches", bad);
}

static mw_sim_t g_sim;

static void build_status(const mw_sim_t *s, const mw_plant_state_t *ps, mw_status_t *st)
{
    memset(st, 0, sizeof *st);                         /* as mw_hostsim's emit_state() */
    st->t_ns = ps->t_ns;
    st->tick = ps->tick;
    st->phase = s->arb.out.phase;
    st->authority = s->arb.out.authority;
    st->cue = s->arb.out.cue;
    st->hmi = s->arb.out.hmi;
    st->mind_score_pm = s->drv.score_pm;
    st->ai_trust_pm = s->arb.out.ai_trust_pm;
    st->lc_countdown_ms = s->arb.out.lc_countdown_ms;
    st->q_elapsed_ms = s->arb.out.q_elapsed_ms;
    st->cmd_road_wheel_urad = s->arb.out.road_wheel_urad;
    st->cmd_accel_mm_s2 = s->arb.out.accel_mm_s2;
    memcpy(st->counters, s->arb.st.counters, sizeof st->counters);
}

/* The state line written from the QNX path (twin checks travelling in
 * twin.status bits 8-10, unpacked and masked by telemetryd) must equal the
 * line mw_hostsim writes from the same world, byte for byte. */
static void test_ndjson_identity(void)
{
    static char a[MW_NJ_LINE_MAX], b[MW_NJ_LINE_MAX], c[MW_NJ_LINE_MAX];
    mw_sim_t *s = &g_sim;
    uint32_t lines = 0u, diff = 0u, extra_bits = 0u, seen_tc = 0u, seen_twin_st = 0u;
    mw_sim_init(s, MW_SCN_HIGHWAY_TRUCK, 7u);
    (void)mw_sim_ctl(s, "driver", "freeze");
    for (uint32_t t = 0u; t < 60000u; t++) {
        mw_plant_state_t ps, q;
        mw_status_t st;
        uint32_t tc;
        size_t na, nb, nc;
        mw_sim_step(s);
        if ((uint32_t)(((uint64_t)s->plant.tick * 60u) / 1000u) == (uint32_t)(((uint64_t)(s->plant.tick - 1u) * 60u) / 1000u)) {
            continue;                                   /* 60 Hz in plant time, like telemetryd */
        }
        mw_plant_publish(&s->plant, &ps);
        build_status(s, &ps, &st);
        extra_bits |= (ps.ego.status | ps.twin.status) & ~MW_QX_VEH_S_KNOWN;
        seen_tc |= 1u << (s->plant.twin_checks & MW_QX_TWIN_BITS);
        seen_twin_st |= ps.twin.status;
        /* host: mw_hostsim */
        na = mw_nj_state(a, sizeof a, &ps, &st, s->plant.twin_checks, "highway_truck", "none", 1000000u, 1);
        /* QNX: plantd packs, telemetryd unpacks and masks */
        q = ps;
        q.twin.status = mw_qx_twin_pack(q.twin.status, s->plant.twin_checks);
        tc = mw_qx_twin_unpack(q.twin.status);
        q.twin.status &= MW_QX_VEH_S_KNOWN;
        nb = mw_nj_state(b, sizeof b, &q, &st, tc, "highway_truck", "none", 1000000u, 1);
        /* even unmasked, mw_nj_state names only the 7 vehicle bits */
        q.twin.status = mw_qx_twin_pack(ps.twin.status, s->plant.twin_checks);
        nc = mw_nj_state(c, sizeof c, &q, &st, tc, "highway_truck", "none", 1000000u, 1);
        lines++;
        if (na == 0u || na != nb || na != nc || memcmp(a, b, na) != 0 || memcmp(a, c, na) != 0) {
            if (diff++ == 0u) {
                printf("first difference at tick %u:\n  host %.*s  qnx  %.*s", s->plant.tick, (int)na, a, (int)nb, b);
            }
        }
    }
    CHECK(lines > 3000u, "only %u state lines", lines);
    CHECK(diff == 0u, "%u of %u state lines differ from mw_hostsim's", diff, lines);
    CHECK(extra_bits == 0u, "the plant set status bits 0x%x above bit 6 (they would collide)", extra_bits);
    CHECK(__builtin_popcount(seen_tc) >= 2, "the run exercised only one twin check combination (0x%x)", seen_tc);
    CHECK((seen_twin_st & MW_VEH_S_CRASHED) != 0u, "the red twin never crashed in the freeze run");
    printf("ndjson identity: %u state lines identical; twin check combinations seen 0x%02x\n", lines, seen_tc);
}

/* ---- latest-value slot under contention ---- */

#define SLOT_WRITERS   4u
#define SLOT_WRITES    400000u

static mw_slot_t g_slot;
static atomic_int g_slot_go, g_slot_done;

static uint8_t pat(uint32_t ticket, uint32_t pid, uint32_t i)
{
    return (uint8_t)((ticket * 2654435761u) ^ (pid * 40503u) ^ (i * 197u));
}

static void *slot_writer(void *arg)
{
    const uint32_t id = (uint32_t)(uintptr_t)arg;
    uint8_t buf[MW_SLOT_BYTES];
    while (atomic_load(&g_slot_go) == 0) {
    }
    for (uint32_t k = 0u; k < SLOT_WRITES; k++) {
        /* the payload is a function of (rx_tick, pid): a torn copy cannot pass */
        const uint32_t len = 8u + (k % (MW_SLOT_BYTES - 7u));
        for (uint32_t i = 0u; i < len; i++) {
            buf[i] = pat(k, id, i);
        }
        mw_slot_put(&g_slot, buf, len, k, id);
    }
    atomic_fetch_add(&g_slot_done, 1);
    return NULL;
}

static void test_slot(void)
{
    pthread_t w[SLOT_WRITERS];
    mw_slot_payload_t p;
    uint64_t reads = 0u, ok = 0u, torn = 0u, back = 0u;
    uint32_t last = 0u, have = 0u;
    mw_slot_init(&g_slot);
    CHECK(mw_slot_get(&g_slot, &p) == 0, "empty slot returned data");
    for (uint32_t i = 0u; i < SLOT_WRITERS; i++) {
        pthread_create(&w[i], NULL, slot_writer, (void *)(uintptr_t)(i + 1u));
    }
    atomic_store(&g_slot_go, 1);
    while (atomic_load(&g_slot_done) < (int)SLOT_WRITERS || reads == 0u) {
        reads++;
        if (mw_slot_get(&g_slot, &p) == 0) {
            continue;
        }
        ok++;
        if (p.len < 8u || p.len > MW_SLOT_BYTES || p.pid == 0u || p.pid > SLOT_WRITERS) {
            torn++;
            continue;
        }
        for (uint32_t i = 0u; i < p.len; i++) {
            if (p.data[i] != pat(p.rx_tick, p.pid, i)) {
                torn++;
                break;
            }
        }
        if (have != 0u && (int32_t)(p.ticket - last) < 0) {
            back++;
        }
        last = p.ticket;
        have = 1u;
    }
    for (uint32_t i = 0u; i < SLOT_WRITERS; i++) {
        pthread_join(w[i], NULL);
    }
    CHECK(torn == 0u, "slot: %llu torn copies", (unsigned long long)torn);
    CHECK(back == 0u, "slot: newest went backwards %llu times", (unsigned long long)back);
    CHECK(ok > 0u, "slot: the reader never got a copy");
    CHECK(mw_slot_get(&g_slot, &p) == 1 && p.ticket + 1u == atomic_load(&g_slot.latest), "slot: final read");
    CHECK(atomic_load(&g_slot.wr) >= SLOT_WRITERS * SLOT_WRITES, "slot: tickets %u", atomic_load(&g_slot.wr));
    printf("slot: %u writers x %u writes, %llu reads, %llu copies, %u tickets (%u skipped: entry still owned)\n",
           SLOT_WRITERS, SLOT_WRITES, (unsigned long long)reads, (unsigned long long)ok, atomic_load(&g_slot.wr),
           atomic_load(&g_slot.wr) - SLOT_WRITERS * SLOT_WRITES);
}

/* ---- SPSC event queue ---- */

#define EVQ_ITEMS 2000000u

static mw_evq_t g_evq;
static atomic_int g_evq_done;

static void *evq_producer(void *arg)
{
    uint32_t *pushed = (uint32_t *)arg;
    for (uint32_t k = 0u; k < EVQ_ITEMS; k++) {
        mw_evq_item_t it;
        memset(&it, 0, sizeof it);
        it.tick = k;
        it.bit = k % 32u;
        for (uint32_t i = 0u; i < MW_EVIDENCE_NV; i++) {
            it.v[i] = (int32_t)(k * 31u + i);
        }
        it.t_ns = (uint64_t)k * 1000u;
        *pushed += (uint32_t)mw_evq_push(&g_evq, &it);
    }
    atomic_store(&g_evq_done, 1);
    return NULL;
}

static void test_evq(void)
{
    pthread_t prod;
    mw_evq_item_t it;
    uint32_t pushed = 0u, popped = 0u, bad = 0u, order = 0u, prev = 0u, have = 0u;
    mw_evq_init(&g_evq);
    CHECK(mw_evq_pop(&g_evq, &it) == 0, "empty queue popped");
    pthread_create(&prod, NULL, evq_producer, &pushed);
    for (;;) {
        const int done = atomic_load(&g_evq_done);
        while (mw_evq_pop(&g_evq, &it) != 0) {
            popped++;
            bad += (it.t_ns != (uint64_t)it.tick * 1000u || it.bit != it.tick % 32u ||
                    it.v[MW_EVIDENCE_NV - 1u] != (int32_t)(it.tick * 31u + MW_EVIDENCE_NV - 1u)) ? 1u : 0u;
            order += (have != 0u && it.tick <= prev) ? 1u : 0u;
            prev = it.tick;
            have = 1u;
        }
        if (done != 0) {
            break;
        }
    }
    pthread_join(prod, NULL);
    while (mw_evq_pop(&g_evq, &it) != 0) {
        popped++;
    }
    CHECK(bad == 0u, "evq: %u torn items", bad);
    CHECK(order == 0u, "evq: %u out of order", order);
    CHECK(popped == pushed, "evq: pushed %u popped %u", pushed, popped);
    CHECK(pushed + atomic_load(&g_evq.dropped) == EVQ_ITEMS, "evq: %u pushed + %u dropped != %u", pushed,
          atomic_load(&g_evq.dropped), EVQ_ITEMS);
    /* a full queue drops and counts, never blocks */
    mw_evq_init(&g_evq);
    memset(&it, 0, sizeof it);
    for (uint32_t k = 0u; k < MW_EVQ_N + 5u; k++) {
        (void)mw_evq_push(&g_evq, &it);
    }
    CHECK(atomic_load(&g_evq.dropped) == 5u, "evq: full queue dropped %u", atomic_load(&g_evq.dropped));
    printf("evq: %u items, %u through, %u dropped by a full queue\n", EVQ_ITEMS, popped, EVQ_ITEMS - pushed);
}

/* ---- evidence store ---- */

#define EVS_RECORDS 3000000u

static mw_evstore_t g_evs;
static atomic_int g_evs_done;

static void *evs_writer(void *arg)
{
    (void)arg;
    for (uint32_t k = 0u; k < EVS_RECORDS; k++) {
        mw_evidence_t e;
        memset(&e, 0, sizeof e);
        e.index = k;
        e.tick = k * 3u;
        for (uint32_t i = 0u; i < MW_EVIDENCE_NV; i++) {
            e.v[i] = (int32_t)(k ^ (i * 0x9E37u));
        }
        e.hash[0] = (uint8_t)k;
        e.hash[63] = (uint8_t)(k >> 8);
        mw_evstore_put(&g_evs, &e);
    }
    atomic_store(&g_evs_done, 1);
    return NULL;
}

static void test_evstore(void)
{
    pthread_t w;
    mw_evidence_t e;
    uint64_t cur = 0u, got = 0u, lost_runs = 0u, torn = 0u;
    mw_evstore_init(&g_evs);
    CHECK(mw_evstore_get(&g_evs, 0u, &e) == MW_EVS_GET_NONE, "empty store");
    pthread_create(&w, NULL, evs_writer, NULL);
    for (;;) {
        const int done = atomic_load(&g_evs_done);
        int r;
        while ((r = mw_evstore_get(&g_evs, cur, &e)) != MW_EVS_GET_NONE) {
            if (r == MW_EVS_GET_LOST) {
                /* as arbiterd's evid_read: skip to the oldest record still held */
                const uint64_t p = mw_evstore_count(&g_evs);
                lost_runs++;
                cur = (p > MW_EVS_N - 1u) ? p - (MW_EVS_N - 1u) : 0u;
                continue;
            }
            got++;
            torn += (e.index != cur || e.tick != (uint32_t)cur * 3u ||
                     e.v[MW_EVIDENCE_NV - 1u] != (int32_t)((uint32_t)cur ^ ((MW_EVIDENCE_NV - 1u) * 0x9E37u)) ||
                     e.hash[0] != (uint8_t)cur || e.hash[63] != (uint8_t)(cur >> 8)) ? 1u : 0u;
            cur++;
        }
        if (done != 0) {
            break;
        }
    }
    pthread_join(w, NULL);
    CHECK(torn == 0u, "evstore: %llu torn records", (unsigned long long)torn);
    CHECK(got > 0u, "evstore: nothing read");
    CHECK(mw_evstore_count(&g_evs) == EVS_RECORDS, "evstore: count");
    /* a reader far behind is told so */
    CHECK(mw_evstore_get(&g_evs, 0u, &e) == MW_EVS_GET_LOST, "evstore: old record not reported lost");
    CHECK(mw_evstore_get(&g_evs, EVS_RECORDS - 1u, &e) == MW_EVS_GET_OK && e.index == EVS_RECORDS - 1u,
          "evstore: newest record");
    printf("evstore: %u records, %llu read in order, %llu catch-ups after falling behind\n", EVS_RECORDS,
           (unsigned long long)got, (unsigned long long)lost_runs);
}

int main(void)
{
    test_layouts();
    test_twin_pack();
    test_ndjson_identity();
    test_slot();
    test_evq();
    test_evstore();
    printf("phase3 tests: %d checks, %d failed\n", g_checks, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
