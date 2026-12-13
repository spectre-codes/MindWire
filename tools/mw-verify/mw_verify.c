/* SPDX-License-Identifier: MIT
 * mw-verify: offline check of a MINDWIRE evidence capture (NDJSON from port
 * 7002, mw_hostsim --telemetry-out, or a bridge capture forwarded unchanged).
 *
 *   mw-verify --pubkey HEX|FILE [--t-ns auto|tick|tick1] [--quiet] CAPTURE|-
 *
 * --pubkey  the 64-hex-digit Ed25519 public key, or a file holding it (the
 *           .pub sidecar: /tmp/mindwire/evidence.pub on QNX, <capture>.pub or
 *           <recording>.pub from mw_hostsim). The key must come from a channel
 *           you trust, not from the capture itself.
 * --t-ns    how the record's t_ns is rebuilt from tick (lib/mw_evverify.h):
 *           tick = arbiterd, tick1 = mw_hostsim, auto (default) = first record.
 *
 * Every evidence line must pass: index continuity (no gap, no repeat), the
 * SHA-512 chain linkage, the record hash, and the Ed25519 signature over the
 * 64-byte hash (lib/mw_sha512, Monocypher 4.0.3). Other lines are skipped.
 * Exit 0 = at least one record and all passed; 1 = any failure or no record;
 * 2 = usage or I/O error. Diagnostics go to stderr, one line per failure.
 * Owner: Track A.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mw_evverify.h"
#include "mw_ndjson.h"

#define MAX_DIAG 20u

static void usage(void)
{
    fprintf(stderr, "usage: mw-verify --pubkey HEX|FILE [--t-ns auto|tick|tick1] [--quiet] CAPTURE.ndjson|-\n");
    exit(2);
}

/* 64 hex digits, given directly or as the first token of a file */
static int load_pubkey(const char *arg, uint8_t pk[MW_ED25519_PK_LEN])
{
    char buf[160];
    size_t n = 0u;
    FILE *f;
    if (strlen(arg) == 2u * MW_ED25519_PK_LEN && mw_unhex(arg, strlen(arg), pk, MW_ED25519_PK_LEN) == 0) {
        return 0;
    }
    f = fopen(arg, "r");
    if (f == NULL) {
        fprintf(stderr, "mw-verify: --pubkey %s: not 64 hex digits and not a readable file\n", arg);
        return -1;
    }
    n = fread(buf, 1u, sizeof buf - 1u, f);
    fclose(f);
    buf[n] = '\0';
    while (n > 0u && isspace((unsigned char)buf[n - 1u])) {
        buf[--n] = '\0';
    }
    if (mw_unhex(buf, n, pk, MW_ED25519_PK_LEN) != 0) {
        fprintf(stderr, "mw-verify: %s does not hold exactly one 64-hex-digit public key\n", arg);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *pub = NULL, *path = NULL;
    int32_t mode = MW_VFY_TNS_AUTO;
    int quiet = 0;
    uint8_t pk[MW_ED25519_PK_LEN];
    char line[MW_NJ_LINE_MAX + 2u], pkhex[2u * MW_ED25519_PK_LEN + 1u];
    unsigned long lineno = 0u, longlines = 0u;
    uint32_t diag = 0u;
    mw_vfy_t v;
    FILE *f;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--pubkey") == 0 && i + 1 < argc) {
            pub = argv[++i];
        } else if (strcmp(argv[i], "--t-ns") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            mode = (strcmp(m, "tick") == 0) ? MW_VFY_TNS_TICK : (strcmp(m, "tick1") == 0) ? MW_VFY_TNS_TICK1
                 : (strcmp(m, "auto") == 0) ? MW_VFY_TNS_AUTO : -1;
            if (mode < 0) {
                usage();
            }
        } else if (strcmp(argv[i], "--quiet") == 0) {
            quiet = 1;
        } else if (path == NULL && (argv[i][0] != '-' || strcmp(argv[i], "-") == 0)) {
            path = argv[i];
        } else {
            usage();
        }
    }
    if (pub == NULL || path == NULL) {
        usage();
    }
    if (load_pubkey(pub, pk) != 0) {
        return 2;
    }
    f = (strcmp(path, "-") == 0) ? stdin : fopen(path, "r");
    if (f == NULL) {
        perror(path);
        return 2;
    }
    mw_vfy_init(&v, pk, mode);
    while (fgets(line, (int)sizeof line, f) != NULL) {
        size_t n = strlen(line);
        int rc;
        lineno++;
        if (n > 0u && line[n - 1u] != '\n' && !feof(f)) {
            int ch;
            longlines++;                                  /* over the 4096-byte line limit: skip the rest */
            while ((ch = fgetc(f)) != EOF && ch != '\n') {
            }
            continue;
        }
        while (n > 0u && (line[n - 1u] == '\n' || line[n - 1u] == '\r')) {
            line[--n] = '\0';
        }
        rc = mw_vfy_line(&v, line, n);
        if (rc == MW_VFY_FAIL && diag++ < MAX_DIAG) {
            fprintf(stderr, "mw-verify: FAIL line %lu: %s\n", lineno, v.err);
        }
    }
    if (f != stdin) {
        fclose(f);
    }
    mw_hex(pk, sizeof pk, pkhex);
    if (diag > MAX_DIAG) {
        fprintf(stderr, "mw-verify: ... %u more failures not shown\n", diag - MAX_DIAG);
    }
    if (longlines > 0u) {
        fprintf(stderr, "mw-verify: %lu over-long lines skipped (not evidence: those are under 1 KiB)\n", longlines);
    }
    if (v.records == 0u) {
        fprintf(stderr, "mw-verify: FAIL: no evidence records in %s (%u other lines)\n", path, v.other);
        return 1;
    }
    if (!quiet || !mw_vfy_passed(&v)) {
        printf("mw-verify: %s: %u evidence records (index %llu..%llu%s), %u passed, %u failed; %u other lines\n",
               mw_vfy_passed(&v) ? "PASS" : "FAIL", v.records, (unsigned long long)v.first_index,
               (unsigned long long)((v.next_index > 0u) ? v.next_index - 1u : 0u), (v.first_index == 0u) ? ", from genesis" : ", anchored mid-chain",
               v.passed, v.failed, v.other);
        printf("mw-verify: Ed25519 key %s; %s\n", pkhex, mw_vfy_tns_name(v.tns_mode));
    }
    return mw_vfy_passed(&v) ? 0 : 1;
}
