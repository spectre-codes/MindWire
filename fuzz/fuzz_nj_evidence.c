/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: libFuzzer target for mw_nj_parse_evidence() (lib/mw_ndjson.c), the strict
 * evidence-line reader behind tools/mw-verify (it reads captures that may have been tampered with).
 * One line without a terminator, in libFuzzer's exact-size heap buffer (ASan: no read past len).
 * Properties on every input:
 *   E1 the result is 0 or an MW_NJ_ERR_*; len > MW_NJ_LINE_MAX is rejected
 *   E2 deterministic: a second parse gives the same result and the same record
 *   E3 accepted => magic/version are the constants, t_ns is 0 (not on the line), the event is a schema event
 *   E4 accepted => round trip: mw_nj_evidence() writes the record back as a line that parses to the
 *      identical 256-byte record (the writer and the reader agree on every accepted value)
 */
#include "fz_common.h"
#include "mw_ndjson.h"
#include "mw_units.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    mw_evidence_t e1, e2, e3;
    static char line[MW_NJ_LINE_MAX + 1u];
    size_t n;
    int r1, r2;
    memset(&e1, 0xA5, sizeof e1);
    r1 = mw_nj_parse_evidence((const char *)data, size, &e1);
    FZ_CHECK(r1 == 0 || r1 == MW_NJ_ERR_SYNTAX || r1 == MW_NJ_ERR_SCHEMA || r1 == MW_NJ_ERR_TYPE,
             "E1 result is 0 or a documented error");
    FZ_CHECK(size <= MW_NJ_LINE_MAX || r1 != 0, "E1 a line longer than MW_NJ_LINE_MAX is rejected");
    memset(&e2, 0x5A, sizeof e2);
    r2 = mw_nj_parse_evidence((const char *)data, size, &e2);
    FZ_CHECK(r1 == r2, "E2 same bytes, same result");
    if (r1 != 0) {
        return 0;
    }
    FZ_CHECK(memcmp(&e1, &e2, sizeof e1) == 0, "E2 every record byte written, same values");
    FZ_CHECK(e1.magic == MW_EVIDENCE_MAGIC && e1.version == MW_EVIDENCE_VERSION && e1.t_ns == 0u,
             "E3 magic/version constant, t_ns left 0");
    FZ_CHECK(mw_nj_event_name(e1.event) != NULL, "E3 the event is a schema event_code");
    n = mw_nj_evidence(line, sizeof line, &e1);
    FZ_CHECK(n > 1u && n < sizeof line && line[n - 1u] == '\n', "E4 an accepted record can be written back");
    n--;                                            /* the writer ends the line with '\n'; the reader takes it without */
    memset(&e3, 0x3C, sizeof e3);
    FZ_CHECK(mw_nj_parse_evidence(line, n, &e3) == 0, "E4 the written line parses");
    FZ_CHECK(memcmp(&e1, &e3, sizeof e1) == 0, "E4 round trip gives the identical record");
    return 0;
}
