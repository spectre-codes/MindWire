/* SPDX-License-Identifier: MIT
 * Host tests for evidence signing (lib/mw_sha512: Monocypher 4.0.3 Ed25519)
 * and the capture verifier (lib/mw_evverify, used by tools/mw-verify):
 *  1. Ed25519 against Monocypher's own upstream vectors (tests/vectors.h of the
 *     SHA-256-verified 4.0.3 tarball; generated there with libsodium and
 *     ed25519-donna): seed -> public key, signature bytes, check.
 *  2. A genuine signed capture (both t_ns conventions, mixed with other
 *     schema lines) passes; an unsigned one, a wrong key, a forced wrong t_ns
 *     convention, a removed/reordered/duplicated record and an empty capture fail.
 *  3. Flipping ANY single bit of a record's payload (index, tick, event,
 *     values), prev_hash, hash or sig fails, for a middle and the last record;
 *     and any single-bit flip of the text of those evidence lines fails too.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mw_evverify.h"
#include "mw_ndjson.h"
#include "mw_sha512.h"

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

static void unhex(const char *s, uint8_t *out, size_t n)
{
    if (mw_unhex(s, strlen(s), out, n) != 0) {
        printf("bad test vector\n");
        exit(2);
    }
}

/* ---- 1. upstream vectors ---- */
static void test_vectors(void)
{
    static const struct { const char *seed, *pk, *msg, *sig; } V[] = {
        { "e4e4c4054fe35a75d9c0f679ad8770d8227e68e4c1e68ce67ee88e6be251a207",
          "53bbbdb18a3aba5405f4d61f2535bfd9f4b448280f975f7f31968025ddeff96f", "",
          "fd6abddb65c6bb74c1bd9ead2a58517546cbcfcd69abaa1b60873ceee62793a2"
          "a069ccd9b1b320d318a1bc9a80de2c8b228245e5993b975c438a6adaf3ed3e05" },
        { "cfdf9af9be1382c2e3c143f23f7daef0ec42fc8e1862e2b469e4c60102746ad5",
          "9f4bd6313f00c4f7c80925531673395f595d4782910c477f930ca9a50e7d9f90",
          "86ee1b1e5885fe5fc83294fa00d29e7a067cab45136e4d1410a125eb546eedf1"
          "b48f0f91f5e3f2fa3ff193095f1c89dbfacc2111d1cccdab03f8850e972b256d",
          "b5283e16d4fd1508c35e3297b2794f260c1f482cc6cf8819b56012e0208df26e"
          "74d5a338e09a248d69e4e47d2cb4f3852d47e6db5daa4c3ac859f8bc80a7710b" },
    };
    for (size_t i = 0u; i < sizeof V / sizeof V[0]; i++) {
        uint8_t seed[32], pk[32], msg[64], sig[64], got[64], zero[32] = { 0 };
        const size_t mlen = strlen(V[i].msg) / 2u;
        mw_evkey_t k;
        unhex(V[i].seed, seed, 32u);
        unhex(V[i].pk, pk, 32u);
        unhex(V[i].sig, sig, 64u);
        if (mlen > 0u) {
            unhex(V[i].msg, msg, mlen);
        }
        mw_evkey_from_seed(&k, seed);
        CHECK(memcmp(k.pk, pk, 32u) == 0, "vector %zu: public key from seed", i);
        CHECK(memcmp(seed, zero, 32u) == 0, "vector %zu: seed wiped by key derivation", i);
        crypto_ed25519_sign(got, k.sk, msg, mlen);
        CHECK(memcmp(got, sig, 64u) == 0, "vector %zu: signature bytes", i);
        CHECK(crypto_ed25519_check(sig, pk, msg, mlen) == 0, "vector %zu: check", i);
        if (mlen == 64u) {                   /* exactly what the evidence helper signs */
            mw_evidence_t e;
            memset(&e, 0, sizeof e);
            memcpy(e.hash, msg, 64u);
            mw_evidence_sign(&e, &k);
            CHECK(memcmp(e.sig, sig, 64u) == 0, "vector %zu: mw_evidence_sign", i);
            CHECK(mw_evidence_sig_ok(msg, sig, pk) == 1, "vector %zu: mw_evidence_sig_ok", i);
            sig[17] ^= 0x08u;
            CHECK(mw_evidence_sig_ok(msg, sig, pk) == 0, "vector %zu: flipped signature bit rejected", i);
        }
        mw_evkey_wipe(&k);
        CHECK(k.sk[0] == 0u && k.sk[63] == 0u && k.pk[31] == 0u, "vector %zu: key wiped", i);
    }
}

/* ---- 2/3. captures ---- */

#define NREC     12
#define NLINES   (2 * NREC + 3)
#define LINE_MAX_T 1024

typedef struct {
    char line[NLINES][LINE_MAX_T];
    int  ev_line[NREC];                  /* which line holds record i */
} capture_t;

static mw_evkey_t g_key;
static mw_evidence_t g_rec[NREC];

/* NREC signed records; t_ns = (tick + plus) ms like arbiterd (0) or mw_hostsim (1) */
static void make_records(mw_evidence_t *r, int n, uint32_t plus, const mw_evkey_t *key)
{
    mw_evchain_t ch;
    mw_evchain_init(&ch);
    mw_evchain_set_key(&ch, key);
    for (int i = 0; i < n; i++) {
        const uint32_t tick = 4000u + 731u * (uint32_t)i;
        int32_t v[8];
        for (int k = 0; k < 8; k++) {
            v[k] = (int32_t)(i * 1000 + k * 37) - 3000;
        }
        mw_evchain_append(&ch, &r[i], ((uint64_t)tick + plus) * 1000000u, tick, (uint32_t)(i % 21), v);
    }
}

static void build_capture(capture_t *c, const mw_evidence_t *r, int n)
{
    int L = 0;
    memset(c, 0, sizeof *c);
    (void)mw_nj_hello(c->line[L++], LINE_MAX_T, "QNX test 8.0.0", "test_verify");
    for (int i = 0; i < n; i++) {
        c->ev_line[i] = L;
        (void)mw_nj_evidence(c->line[L++], LINE_MAX_T, &r[i]);
        (void)mw_nj_event(c->line[L++], LINE_MAX_T, r[i].tick, r[i].event, r[i].v, (int64_t)r[i].index);
    }
    (void)mw_nj_timing(c->line[L++], LINE_MAX_T, 1000u, 0u, 1100000u, 1020000u);
    (void)mw_nj_timing(c->line[L++], LINE_MAX_T, 2000u, 1u, 2100000u, 1020000u);
}

/* Verifies lines [0, nl) (each may hold a trailing newline); stops at the first failure. */
static int run(const capture_t *c, int nl, const uint8_t pk[32], int32_t mode, mw_vfy_t *v)
{
    mw_vfy_init(v, pk, mode);
    for (int i = 0; i < nl; i++) {
        size_t n = strlen(c->line[i]);
        while (n > 0u && c->line[i][n - 1u] == '\n') {
            n--;
        }
        if (mw_vfy_line(v, c->line[i], n) == MW_VFY_FAIL) {
            return 0;
        }
    }
    return mw_vfy_passed(v);
}

static void test_genuine(void)
{
    static capture_t c, d;
    static mw_evidence_t r1[NREC], un[NREC];
    mw_evkey_t other;
    uint8_t seed[32];
    mw_vfy_t v;
    const int nl = 2 * NREC + 3;
    build_capture(&c, g_rec, NREC);
    CHECK(run(&c, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 1 && v.passed == NREC && v.tns_mode == MW_VFY_TNS_TICK &&
          v.other == NREC + 3u, "genuine capture (arbiterd t_ns) passes: %u/%u, other %u, %s", v.passed, v.records,
          v.other, v.err);
    CHECK(run(&c, nl, g_key.pk, MW_VFY_TNS_TICK, &v) == 1, "genuine capture with --t-ns tick passes");
    CHECK(run(&c, nl, g_key.pk, MW_VFY_TNS_TICK1, &v) == 0, "forced wrong t_ns convention fails: %s", v.err);

    make_records(r1, NREC, 1u, &g_key);
    build_capture(&d, r1, NREC);
    CHECK(run(&d, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 1 && v.tns_mode == MW_VFY_TNS_TICK1,
          "genuine capture (mw_hostsim t_ns) passes: %s", v.err);

    for (int i = 0; i < 32; i++) {
        seed[i] = (uint8_t)(0xA5 ^ i);
    }
    mw_evkey_from_seed(&other, seed);
    CHECK(run(&c, nl, other.pk, MW_VFY_TNS_AUTO, &v) == 0 && strstr(v.err, "signature") != NULL,
          "wrong public key fails: %s", v.err);
    mw_evkey_wipe(&other);

    make_records(un, NREC, 0u, NULL);
    build_capture(&d, un, NREC);
    CHECK(run(&d, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 0 && strstr(v.err, "unsigned") != NULL,
          "unsigned capture fails: %s", v.err);

    d = c;                                        /* drop record 5 */
    d.line[d.ev_line[5]][0] = '\0';
    CHECK(run(&d, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 0 && strstr(v.err, "missing index 5..5") != NULL,
          "missing record fails: %s", v.err);
    d = c;                                        /* swap records 3 and 4 */
    memcpy(d.line[d.ev_line[3]], c.line[c.ev_line[4]], LINE_MAX_T);
    memcpy(d.line[d.ev_line[4]], c.line[c.ev_line[3]], LINE_MAX_T);
    CHECK(run(&d, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 0, "reordered records fail: %s", v.err);
    d = c;                                        /* record 6 repeated in place of 7 */
    memcpy(d.line[d.ev_line[7]], c.line[c.ev_line[6]], LINE_MAX_T);
    CHECK(run(&d, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 0 && strstr(v.err, "repeated") != NULL,
          "repeated record fails: %s", v.err);
    d = c;                                        /* genesis must have a zero prev_hash */
    {
        mw_evidence_t g = g_rec[0];
        g.prev_hash[3] = 1u;
        mw_evidence_hash(&g, g.hash);
        mw_evidence_sign(&g, &g_key);
        (void)mw_nj_evidence(d.line[d.ev_line[0]], LINE_MAX_T, &g);
    }
    CHECK(run(&d, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 0 && strstr(v.err, "genesis") != NULL,
          "forged genesis fails: %s", v.err);
    CHECK(run(&c, 1, g_key.pk, MW_VFY_TNS_AUTO, &v) == 0 && v.records == 0u, "no evidence records fails");
    /* a capture that starts mid-chain is anchored at its first record */
    CHECK(run(&c, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 1, "baseline");
    {
        capture_t m = c;
        m.line[m.ev_line[0]][0] = '\0';
        m.line[m.ev_line[1]][0] = '\0';
        CHECK(run(&m, nl, g_key.pk, MW_VFY_TNS_AUTO, &v) == 1 && v.first_index == 2u,
              "capture anchored mid-chain (index 2..) passes as anchored: %s", v.err);
    }
}

/* Every single-bit flip of one record's fields (payload, prev_hash, hash, sig).
 * An event id the schema's event_code enum cannot name (>= 21) has no NDJSON
 * form at all, so such a flip cannot occur in a capture: counted in *unrep. */
static int g_unrep;

static int flip_fields(int rec_i, int nrec, int *flips)
{
    static capture_t c;
    mw_vfy_t v;
    int passed = 0;
    const int nl = 2 * nrec + 1;
    struct { size_t off, len; } F[] = {
        { offsetof(mw_evidence_t, index), sizeof g_rec[0].index },
        { offsetof(mw_evidence_t, tick), sizeof g_rec[0].tick },
        { offsetof(mw_evidence_t, event), sizeof g_rec[0].event },
        { offsetof(mw_evidence_t, v), sizeof g_rec[0].v },
        { offsetof(mw_evidence_t, prev_hash), 64u },
        { offsetof(mw_evidence_t, hash), 64u },
        { offsetof(mw_evidence_t, sig), 64u },
    };
    build_capture(&c, g_rec, nrec);
    for (size_t f = 0u; f < sizeof F / sizeof F[0]; f++) {
        for (size_t bit = 0u; bit < F[f].len * 8u; bit++) {
            mw_evidence_t t = g_rec[rec_i];
            uint8_t *p = (uint8_t *)&t + F[f].off;
            char keep[LINE_MAX_T];
            p[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
            memcpy(keep, c.line[c.ev_line[rec_i]], LINE_MAX_T);
            if (mw_nj_evidence(c.line[c.ev_line[rec_i]], LINE_MAX_T, &t) == 0u) {
                g_unrep++;                       /* not representable on the wire */
                continue;
            }
            passed += run(&c, nl, g_key.pk, MW_VFY_TNS_AUTO, &v);
            memcpy(c.line[c.ev_line[rec_i]], keep, LINE_MAX_T);
            (*flips)++;
        }
    }
    return passed;
}

/* Every single-bit flip of the text of one evidence line. */
static int flip_text(int rec_i, int nrec, int *flips)
{
    static capture_t c;
    mw_vfy_t v;
    int passed = 0;
    const int nl = 2 * nrec + 1;
    build_capture(&c, g_rec, nrec);
    {
        char *line = c.line[c.ev_line[rec_i]];
        const size_t n = strlen(line) - 1u;      /* not the newline */
        for (size_t i = 0u; i < n; i++) {
            for (unsigned b = 0u; b < 8u; b++) {
                line[i] ^= (char)(1u << b);
                if (line[i] != '\0' && line[i] != '\n') {   /* those would end or split the line: not one line */
                    passed += run(&c, nl, g_key.pk, MW_VFY_TNS_AUTO, &v);
                    (*flips)++;
                }
                line[i] ^= (char)(1u << b);
            }
        }
    }
    return passed;
}

int main(void)
{
    uint8_t seed[32];
    int flips = 0, passed;
    const clock_t t0 = clock();
    for (int i = 0; i < 32; i++) {
        seed[i] = (uint8_t)(i * 7 + 1);
    }
    mw_evkey_from_seed(&g_key, seed);
    make_records(g_rec, NREC, 0u, &g_key);

    test_vectors();
    test_genuine();
    /* a middle record (its hash also links the next one) and the last (only the signature covers its hash) */
    passed = flip_fields(1, 3, &flips) + flip_fields(2, 3, &flips);
    CHECK(passed == 0, "single-bit field flips: %d of %d passed verification", passed, flips);
    {
        int tf = 0;
        passed = flip_text(1, 3, &tf) + flip_text(2, 3, &tf);
        CHECK(passed == 0, "single-bit text flips: %d of %d passed verification", passed, tf);
        flips += tf;
    }
    mw_evkey_wipe(&g_key);
    CHECK(g_unrep == 2 * 27, "unrepresentable flips are exactly event-id bits 5..31: %d", g_unrep);
    printf("test_verify: %d checks, %d single-bit tampers all rejected%s (%d event-id flips have no NDJSON form), "
           "%.2f s: %s\n", g_checks, flips, g_fail ? " (NOT all)" : "", g_unrep,
           (double)(clock() - t0) / CLOCKS_PER_SEC, g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
