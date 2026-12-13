/* SPDX-License-Identifier: MIT
 * MINDWIRE: streaming verifier for NDJSON evidence captures (tools/mw-verify
 * and tests/test_verify.c). Portable C11, no heap.
 *
 * For every "evidence" line, in capture order:
 *   1. index: the first record anchors the chain (index 0 must have an all-zero
 *      prev_hash); every later record must be exactly the previous index + 1
 *   2. linkage: prev_hash equals the previous record's hash
 *   3. hash: SHA-512 over the rebuilt 256-byte record equals hash
 *   4. signature: Ed25519 over the 64-byte hash under the given public key
 *      (lib/mw_sha512: mw_evidence_sig_ok)
 *
 * t_ns is hashed but not on the NDJSON line (frozen schema). The record's
 * t_ns is plant time, tick x 1 ms: arbiterd stamps the tick it decided on
 * (t_ns = tick ms), mw_hostsim stamps after its plant step (t_ns = tick+1 ms).
 * MW_VFY_TNS_AUTO lets the first record choose; every later record must use
 * the same convention. Any other t_ns fails the hash check.
 * Owner: Track A.
 */
#ifndef MW_EVVERIFY_H
#define MW_EVVERIFY_H

#include <stddef.h>
#include <stdint.h>
#include "mw_sha512.h"

#define MW_VFY_TNS_AUTO     0
#define MW_VFY_TNS_TICK     1          /* arbiterd: t_ns = tick * 1 ms */
#define MW_VFY_TNS_TICK1    2          /* mw_hostsim: t_ns = (tick + 1) * 1 ms */

#define MW_VFY_OK           1          /* an evidence line that passed every check */
#define MW_VFY_SKIP         0          /* not an evidence line */
#define MW_VFY_FAIL         (-1)       /* an evidence line that failed; see err */

typedef struct mw_vfy {
    uint8_t  pk[MW_ED25519_PK_LEN];
    uint8_t  last_hash[64];
    uint64_t first_index;
    uint64_t next_index;
    uint32_t records, passed, failed, other;
    int32_t  tns_mode;                 /* MW_VFY_TNS_*; fixed by the first record in AUTO */
    int32_t  have_prev;
    char     err[200];                 /* the latest diagnostic */
} mw_vfy_t;

void mw_vfy_init(mw_vfy_t *v, const uint8_t pk[MW_ED25519_PK_LEN], int32_t tns_mode);
/* One capture line without its newline. Returns MW_VFY_OK, _SKIP or _FAIL. */
int  mw_vfy_line(mw_vfy_t *v, const char *line, size_t len);
/* 1 when at least one record was seen and none failed. */
int  mw_vfy_passed(const mw_vfy_t *v);
const char *mw_vfy_tns_name(int32_t mode);

#endif /* MW_EVVERIFY_H */
