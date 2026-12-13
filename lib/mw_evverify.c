/* SPDX-License-Identifier: MIT
 * MINDWIRE: NDJSON evidence capture verifier. See lib/mw_evverify.h.
 */
#include <stdio.h>
#include <string.h>
#include "mw_evverify.h"
#include "mw_ndjson.h"

#define TICK_NS 1000000ull

void mw_vfy_init(mw_vfy_t *v, const uint8_t pk[MW_ED25519_PK_LEN], int32_t tns_mode)
{
    memset(v, 0, sizeof *v);
    memcpy(v->pk, pk, MW_ED25519_PK_LEN);
    v->tns_mode = tns_mode;
}

const char *mw_vfy_tns_name(int32_t mode)
{
    return (mode == MW_VFY_TNS_TICK) ? "t_ns = tick ms (arbiterd)"
         : (mode == MW_VFY_TNS_TICK1) ? "t_ns = (tick+1) ms (mw_hostsim)" : "t_ns not fixed yet";
}

static int fail(mw_vfy_t *v, const char *what, uint64_t index)
{
    snprintf(v->err, sizeof v->err, "index %llu: %s", (unsigned long long)index, what);
    v->failed++;
    return MW_VFY_FAIL;
}

/* 1 if needle occurs in the first len bytes of hay (bounded; hay need not be NUL-terminated) */
static int contains(const char *hay, size_t len, const char *needle)
{
    const size_t n = strlen(needle);
    for (size_t i = 0u; n <= len && i <= len - n; i++) {
        if (memcmp(hay + i, needle, n) == 0) {
            return 1;
        }
    }
    return 0;
}

static int is_zero(const uint8_t *p, size_t n)
{
    uint8_t acc = 0u;
    for (size_t i = 0u; i < n; i++) {
        acc |= p[i];
    }
    return acc == 0u;
}

/* The record hash under one t_ns convention. */
static int hash_ok(mw_evidence_t *e, int32_t mode)
{
    uint8_t h[64];
    e->t_ns = ((uint64_t)e->tick + ((mode == MW_VFY_TNS_TICK1) ? 1u : 0u)) * TICK_NS;
    mw_evidence_hash(e, h);
    return memcmp(h, e->hash, 64u) == 0;
}

/* A line that starts {"t":"<schema type other than evidence>" (blanks allowed). */
static int other_message(const char *line, size_t len)
{
    static const char *const types[] = { "hello", "state", "event", "timing", "proc", "wheel", "ctl" };
    size_t i = 0u;
    const char *key = "{\"t\":\"";
    for (const char *k = key; *k != '\0'; k++) {
        while (i < len && (line[i] == ' ' || line[i] == '\t')) {
            i++;
        }
        if (i >= len || line[i] != *k) {
            return 0;
        }
        i++;
    }
    for (size_t t = 0u; t < sizeof types / sizeof types[0]; t++) {
        const size_t n = strlen(types[t]);
        if (len - i > n && memcmp(line + i, types[t], n) == 0 && line[i + n] == '"') {
            return 1;
        }
    }
    return 0;
}

int mw_vfy_line(mw_vfy_t *v, const char *line, size_t len)
{
    mw_evidence_t e;
    int rc, hok;
    size_t blank = 0u;
    while (blank < len && (line[blank] == ' ' || line[blank] == '\t' || line[blank] == '\r')) {
        blank++;
    }
    if (blank == len) {
        v->other++;                            /* an empty line */
        return MW_VFY_SKIP;
    }
    rc = mw_nj_parse_evidence(line, len, &e);
    if (rc != 0 && other_message(line, len)) {
        v->other++;
        return MW_VFY_SKIP;
    }
    if (rc != 0) {
        /* neither an evidence line nor another schema message: a damaged capture. A
         * flipped bit in an evidence line's "t" must not let the record vanish quietly. */
        v->records++;
        return fail(v, contains(line, len, "\"evidence\"")
                       ? "malformed evidence line (does not parse as the schema's evidence object)"
                       : "unrecognised line (not a schema message): damaged capture",
                    v->next_index);
    }
    v->records++;
    /* 1. index continuity */
    if (v->have_prev == 0) {
        v->first_index = e.index;
        if (e.index == 0u && !is_zero(e.prev_hash, 64u)) {
            v->have_prev = 1;
            v->next_index = 1u;
            memcpy(v->last_hash, e.hash, 64u);
            return fail(v, "genesis record (index 0) has a non-zero prev_hash", 0u);
        }
    } else if (e.index != v->next_index) {
        char what[96];
        if (e.index > v->next_index) {
            snprintf(what, sizeof what, "missing index %llu..%llu (chain gap)", (unsigned long long)v->next_index,
                     (unsigned long long)(e.index - 1u));
        } else {
            snprintf(what, sizeof what, "index out of order or repeated (expected %llu)",
                     (unsigned long long)v->next_index);
        }
        v->next_index = e.index + 1u;
        memcpy(v->last_hash, e.hash, 64u);
        return fail(v, what, e.index);
    }
    /* 2. linkage */
    if (v->have_prev != 0 && memcmp(e.prev_hash, v->last_hash, 64u) != 0) {
        v->next_index = e.index + 1u;
        memcpy(v->last_hash, e.hash, 64u);
        return fail(v, "chain break: prev_hash is not the previous record's hash", e.index);
    }
    v->have_prev = 1;
    v->next_index = e.index + 1u;
    memcpy(v->last_hash, e.hash, 64u);
    /* 3. record hash (t_ns rebuilt from tick) */
    if (v->tns_mode == MW_VFY_TNS_AUTO) {
        if (hash_ok(&e, MW_VFY_TNS_TICK)) {
            v->tns_mode = MW_VFY_TNS_TICK;
            hok = 1;
        } else if (hash_ok(&e, MW_VFY_TNS_TICK1)) {
            v->tns_mode = MW_VFY_TNS_TICK1;
            hok = 1;
        } else {
            hok = 0;
        }
    } else {
        hok = hash_ok(&e, v->tns_mode);
    }
    if (!hok) {
        return fail(v, "hash does not match the record (payload or hash altered)", e.index);
    }
    /* 4. signature */
    if (is_zero(e.sig, 64u)) {
        return fail(v, "unsigned record (sig is all zeros)", e.index);
    }
    if (mw_evidence_sig_ok(e.hash, e.sig, v->pk) != 1) {
        return fail(v, "bad Ed25519 signature (wrong key, or hash/sig altered)", e.index);
    }
    v->passed++;
    return MW_VFY_OK;
}

int mw_vfy_passed(const mw_vfy_t *v)
{
    return (v->records > 0u && v->failed == 0u && v->passed == v->records) ? 1 : 0;
}
