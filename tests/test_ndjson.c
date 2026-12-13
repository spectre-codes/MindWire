/* SPDX-License-Identifier: MIT
 * Host tests for lib/mw_ndjson.c and lib/mw_sha512.c: good and bad wheel/ctl
 * lines, writers that stay inside their buffers, SHA-512 test vectors, the
 * evidence chain and its tamper check, and a random-bytes run of the parser.
 * Run: make ndjson-test
 */
#define _DEFAULT_SOURCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "mw_ndjson.h"
#include "mw_sha512.h"

static char *g_guard_end;            /* first byte of a PROT_NONE page */
static int g_fail = 0, g_checks = 0;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int parse(const char *s, mw_nj_wheel_t *w, mw_nj_ctl_t *c)
{
    return mw_nj_parse(s, strlen(s), w, c);
}

static void test_parse(void)
{
    mw_nj_wheel_t w;
    mw_nj_ctl_t c;
    static const char *const bad[] = {
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":9001,\"src\":\"mouse\"}",     /* range */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":1.5,\"src\":\"mouse\"}",      /* float */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":1,\"src\":\"keyboard\"}",    /* src */
        "{\"t\":\"wheel\",\"v\":2,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":1,\"src\":\"mouse\"}",       /* version */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"src\":\"mouse\"}",                       /* missing */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":1,\"src\":\"mouse\",\"x\":1}", /* extra key */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":-1,\"t_host_ms\":5,\"wheel_mrad\":1,\"src\":\"mouse\"}",      /* uint */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"seq\":2,\"t_host_ms\":5,\"wheel_mrad\":1,\"src\":\"mouse\"}", /* dup */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":1,\"src\":\"mouse\",\"face\":1}", /* bool */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":01,\"src\":\"mouse\"}",      /* leading 0 */
        "{\"t\":\"wheel\",\"v\":1,\"seq\":1,\"t_host_ms\":5,\"wheel_mrad\":1,\"src\":\"mouse\"} x",    /* trailing */
        "{\"t\":\"ctl\",\"v\":1,\"cmd\":\"chaos\",\"arg\":\"rm -rf\"}",
        "{\"t\":\"ctl\",\"v\":1,\"cmd\":\"driver\",\"arg\":\"replay:../etc/passwd\"}",
        "{\"t\":\"ctl\",\"v\":1,\"cmd\":\"record\",\"arg\":\"start:\"}",
        "{\"t\":\"ctl\",\"v\":1,\"cmd\":\"shell\",\"arg\":\"x\"}",
        "{\"t\":\"ctl\",\"v\":1,\"cmd\":\"scenario\",\"arg\":\"straight\",\"extra\":{}}",
        "{\"t\":\"wheel\"", "", "[]", "{}", "null", "{\"t\":\"wheel\",\"v\":1,}",
    };
    CHECK(parse("{\"t\":\"wheel\",\"v\":1,\"seq\":7,\"t_host_ms\":1765459200123,\"wheel_mrad\":-120,\"src\":\"phone\","
                "\"eyes_open\":true,\"face\":false}", &w, &c) == MW_NJ_WHEEL &&
          w.seq == 7u && w.wheel_mrad == -120 && w.src_flag == MW_DRV_F_SRC_PHONE && w.eyes_open == 1 && w.face == 0,
          "good wheel line with epoch-ms timestamp");
    CHECK(parse(" { \"src\" : \"mouse\" , \"wheel_mrad\" : 9000 , \"t_host_ms\" : 0 , \"seq\" : 0 , \"v\" : 1 , \"t\" : \"wheel\" } \r",
                &w, &c) == MW_NJ_WHEEL && w.eyes_open == -1 && w.face == -1, "key order and whitespace; absent eyes/face");
    CHECK(parse("{\"t\":\"ctl\",\"v\":1,\"cmd\":\"driver\",\"arg\":\"replay:run_01.jsonl\"}", &w, &c) == MW_NJ_CTL &&
          strcmp(c.arg, "replay:run_01.jsonl") == 0, "ctl driver replay");
    CHECK(parse("{\"t\":\"ctl\",\"v\":1,\"cmd\":\"record\",\"arg\":\"start:me_1\"}", &w, &c) == MW_NJ_CTL, "ctl record");
    CHECK(parse("{\"t\":\"ctl\",\"v\":1,\"cmd\":\"chaos\",\"arg\":\"rescue_hallucinate_gap\"}", &w, &c) == MW_NJ_CTL, "ctl chaos");
    CHECK(parse("{\"t\":\"state\",\"v\":1}", &w, &c) == MW_NJ_ERR_TYPE, "QNX->host type on an input port");
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(parse(bad[i], &w, &c) < 0, "bad line %zu accepted: %s", i, bad[i]);
    }
}

static void hex(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02x", b[i]);
    }
}

static void test_sha512(void)
{
    static const char *const v_abc = "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                                     "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f";
    static const char *const v_empty = "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                                       "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e";
    static const char *const v_112 = "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
                                     "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909";
    static const char *const v_mil = "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
                                     "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b";
    uint8_t d[64];
    char h[129];
    static char mil[1000000];
    mw_sha512("abc", 3u, d); hex(d, 64, h);
    CHECK(strcmp(h, v_abc) == 0, "SHA-512(abc)");
    mw_sha512("", 0u, d); hex(d, 64, h);
    CHECK(strcmp(h, v_empty) == 0, "SHA-512(empty)");
    mw_sha512("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
              112u, d); hex(d, 64, h);
    CHECK(strcmp(h, v_112) == 0, "SHA-512(112-byte two-block vector)");
    memset(mil, 'a', sizeof mil);
    {
        mw_sha512_t c;                                /* streamed in odd-sized pieces */
        size_t off = 0;
        mw_sha512_init(&c);
        while (off < sizeof mil) {
            size_t n = (sizeof mil - off < 777u) ? sizeof mil - off : 777u;
            mw_sha512_update(&c, mil + off, n);
            off += n;
        }
        mw_sha512_final(&c, d);
    }
    hex(d, 64, h);
    CHECK(strcmp(h, v_mil) == 0, "SHA-512(10^6 x 'a'), streamed");
}

static void test_chain(void)
{
    mw_evchain_t ch;
    mw_evidence_t e[5], t;
    uint8_t prev[64] = { 0 };
    int32_t v[8] = { 1, -2, 3, -4, 5, -6, 7, -8 };
    char line[MW_NJ_LINE_MAX];
    mw_evchain_init(&ch);
    for (int i = 0; i < 5; i++) {
        mw_evchain_append(&ch, &e[i], 1000000ull * (uint64_t)i, (uint32_t)i, (uint32_t)i, v);
    }
    for (int i = 0; i < 5; i++) {
        CHECK(mw_evidence_verify(&e[i], prev) == 1, "chain record %d verifies", i);
        memcpy(prev, e[i].hash, 64u);
    }
    t = e[2];
    t.v[3] ^= 1;                                      /* one-bit tamper */
    CHECK(mw_evidence_verify(&t, e[1].hash) == 0, "one-bit change fails the chain");
    CHECK(sizeof(mw_evidence_t) == 256u && e[4].index == 4u, "record layout");
    CHECK(mw_nj_evidence(line, sizeof line, &e[1]) > 0u && strstr(line, "\"code\":\"Q1_PASS\"") != NULL,
          "evidence line written");
    CHECK(mw_nj_evidence(line, 100u, &e[1]) == 0u && strlen(line) < 100u, "writer stops at its buffer");
}

static void test_fuzz(uint32_t n)
{
    static const char *const seeds[] = {
        "{\"t\":\"wheel\",\"v\":1,\"seq\":7,\"t_host_ms\":12,\"wheel_mrad\":-120,\"src\":\"phone\",\"eyes_open\":true}",
        "{\"t\":\"ctl\",\"v\":1,\"cmd\":\"driver\",\"arg\":\"replay:run_01.jsonl\"}",
        "{\"t\":\"ctl\",\"v\":1,\"cmd\":\"record\",\"arg\":\"start:abc\"}",
    };
    static const char alphabet[] = "{}[]\":,-0123456789.eE tfnrul\\/abcwhel_xyz\x01\x7f\xff";
    char buf[512];
    mw_nj_wheel_t w;
    mw_nj_ctl_t c;
    uint32_t ok = 0u;
    uint64_t r = 88172645463325252ULL;
    for (uint32_t i = 0; i < n; i++) {
        size_t len;
        r ^= r << 13; r ^= r >> 7; r ^= r << 17;
        if (r & 1u) {                                  /* mutate a valid line */
            const char *s = seeds[(r >> 1) % 3u];
            len = strlen(s);
            memcpy(buf, s, len);
            for (int k = 0; k < 1 + (int)((r >> 8) % 4u); k++) {
                r ^= r << 13; r ^= r >> 7; r ^= r << 17;
                buf[(r >> 16) % len] = alphabet[(r >> 40) % (sizeof alphabet - 1u)];
            }
            if ((r >> 20) % 5u == 0u) {
                len = (r >> 24) % len;                /* truncate */
            }
        } else {                                       /* random bytes */
            len = (r >> 1) % sizeof buf;
            for (size_t k = 0; k < len; k++) {
                r ^= r << 13; r ^= r >> 7; r ^= r << 17;
                buf[k] = (char)(r >> 32);
            }
        }
        /* the input ends exactly at a PROT_NONE page: reading past len faults */
        memcpy(g_guard_end - len, buf, len);
        ok += (mw_nj_parse(g_guard_end - len, len, &w, &c) > 0) ? 1u : 0u;
    }
    printf("  parser random run: %u inputs, %u accepted, no crash\n", n, ok);
    CHECK(1, "fuzz");
}

/* Phase 4: the proc writer and the evidence-line reader (mw-verify). */
static void test_proc_evidence(void)
{
    mw_nj_proc_ent_t p[17];
    mw_evchain_t ch;
    mw_evidence_t e, back;
    int32_t v[8] = { -7, 0, 2147483647, -2147483647 - 1, 5, 6, 7, 8 };
    char line[MW_NJ_LINE_MAX], bad[MW_NJ_LINE_MAX];
    size_t n;
    uint64_t r = 0x9E3779B97F4A7C15ULL;
    uint32_t ok = 0u;
    memset(p, 0, sizeof p);
    p[0].name = MW_NJ_PROC_SUPERVISORD; p[0].pid = 5u; p[0].state = MW_NJ_PST_RUNNING;
    p[1].name = MW_NJ_PROC_RESCUE_AID; p[1].pid = 77u; p[1].state = MW_NJ_PST_DEAD; p[1].restarts = 2u;
    n = mw_nj_proc(line, sizeof line, p, 2u);
    CHECK(n > 0u && strcmp(line, "{\"t\":\"proc\",\"v\":1,\"procs\":[{\"name\":\"supervisord\",\"pid\":5,\"state\":"
                                 "\"running\",\"restarts\":0},{\"name\":\"rescue_aid\",\"pid\":77,\"state\":\"dead\","
                                 "\"restarts\":2}]}\n") == 0, "proc line bytes: %s", line);
    CHECK(mw_nj_proc(line, sizeof line, p, 0u) > 0u && strcmp(line, "{\"t\":\"proc\",\"v\":1,\"procs\":[]}\n") == 0,
          "empty proc line");
    for (int i = 0; i < 17; i++) {
        p[i].name = (uint32_t)i % MW_NJ_PROC_N;
        p[i].pid = 4294967295u;
        p[i].state = MW_NJ_PST_RESPAWNING;
        p[i].restarts = 4294967295u;
    }
    CHECK(mw_nj_proc(line, sizeof line, p, 16u) > 0u && strlen(line) < MW_NJ_LINE_MAX, "16 entries fit a line");
    CHECK(mw_nj_proc(line, sizeof line, p, 17u) == 0u, "17 entries refused (schema maxItems 16)");
    p[3].name = MW_NJ_PROC_N;
    CHECK(mw_nj_proc(line, sizeof line, p, 4u) == 0u, "unknown process name refused");
    p[3].name = 0u;
    p[2].state = MW_NJ_PST_N;
    CHECK(mw_nj_proc(line, sizeof line, p, 4u) == 0u, "unknown process state refused");
    CHECK(mw_nj_proc(line, 40u, p, 1u) == 0u, "proc writer stops at its buffer");

    /* evidence: write -> read back gives the record (t_ns aside, which is not on the line) */
    mw_evchain_init(&ch);
    mw_evchain_append(&ch, &e, 0u, 1u, 0u, v);
    mw_evchain_append(&ch, &e, 123000000u, 123456u, 20u, v);
    memset(e.sig, 0xA7, sizeof e.sig);
    n = mw_nj_evidence(line, sizeof line, &e);
    CHECK(n > 0u && mw_nj_parse_evidence(line, n - 1u, &back) == 0, "evidence line reads back");
    CHECK(back.index == 1u && back.tick == 123456u && back.event == 20u && memcmp(back.v, v, sizeof v) == 0 &&
          memcmp(back.prev_hash, e.prev_hash, 64u) == 0 && memcmp(back.hash, e.hash, 64u) == 0 &&
          memcmp(back.sig, e.sig, 64u) == 0 && back.magic == MW_EVIDENCE_MAGIC &&
          back.version == MW_EVIDENCE_VERSION && back.t_ns == 0u, "evidence round trip, every field");
    {
        /* blanks between tokens are fine (a re-encoded capture); anything else is not */
        static const char *const subs[][2] = {
            { "\"v\":1,", "\"v\":2," }, { "\"code\":\"PROP_REJECTED\"", "\"code\":\"NOPE\"" },
            { "\"tick\":123456,", "" }, { "{\"t\":\"evidence\",", "{\"t\":\"evidence\",\"x\":1," },
            { "\"index\":1,\"tick\":123456,", "\"tick\":123456,\"index\":1," }, { "a7a7", "A7a7" },
            { "\"values\":[-7,", "\"values\":[" }, { "\"index\":1,", "\"index\":-1," }, { "}\n", "} x\n" },
        };
        size_t k;
        char *q;
        strcpy(bad, line);
        for (k = 0u; bad[k] != '\0'; k++) {
            if (bad[k] == ',' || bad[k] == ':') {
                memmove(bad + k + 2, bad + k + 1, strlen(bad + k + 1) + 1u);
                bad[k + 1] = ' ';
                k++;
            }
        }
        CHECK(mw_nj_parse_evidence(bad, strlen(bad) - 1u, &back) == 0 && back.tick == 123456u,
              "evidence line with blanks after , and : reads back");
        for (k = 0u; k < sizeof subs / sizeof subs[0]; k++) {
            q = strstr(line, subs[k][0]);
            if (q == NULL) {
                CHECK(0, "test setup: %s not in the line", subs[k][0]);
                continue;
            }
            snprintf(bad, sizeof bad, "%.*s%s%s", (int)(q - line), line, subs[k][1], q + strlen(subs[k][0]));
            CHECK(mw_nj_parse_evidence(bad, strlen(bad) - 1u, &back) != 0, "evidence reader refuses change %zu", k);
        }
    }
    CHECK(mw_nj_parse_evidence("{\"t\":\"state\",\"v\":1}", 19u, &back) == MW_NJ_ERR_TYPE, "other types: ERR_TYPE");
    /* random mutations of an evidence line, ending at a PROT_NONE page */
    n = strlen(line) - 1u;
    for (uint32_t i = 0u; i < 300000u; i++) {
        size_t len = n;
        memcpy(bad, line, n);
        for (int k = 0; k < 1 + (int)(i % 3u); k++) {
            r ^= r << 13; r ^= r >> 7; r ^= r << 17;
            bad[(r >> 16) % n] = (char)(r >> 40);
        }
        if (i % 7u == 0u) {
            len = (size_t)((r >> 24) % n);
        }
        memcpy(g_guard_end - len, bad, len);
        ok += (mw_nj_parse_evidence(g_guard_end - len, len, &back) == 0) ? 1u : 0u;
    }
    printf("  evidence reader random run: 300000 mutated lines, %u still parsed, no crash\n", ok);
}

int main(int argc, char **argv)
{
    const long pg = sysconf(_SC_PAGESIZE);
    char *m = mmap(NULL, (size_t)pg * 2u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED || mprotect(m + pg, (size_t)pg, PROT_NONE) != 0) {
        perror("guard page");
        return 2;
    }
    g_guard_end = m + pg;
    test_parse();
    test_sha512();
    test_chain();
    test_proc_evidence();
    test_fuzz((argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 2000000u);
    printf("%s: %d checks, %d failed\n", g_fail ? "ndjson tests FAILED" : "ndjson tests OK", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
