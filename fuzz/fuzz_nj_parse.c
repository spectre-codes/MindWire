/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: libFuzzer target for mw_nj_parse() (lib/mw_ndjson.c), the strict wheel + ctl
 * line parser that driver_detd (TCP 7001) and telemetryd (ctl on 7002) run on untrusted host bytes.
 * The input is one line WITHOUT a terminator, in libFuzzer's exact-size heap buffer, so ASan reports any
 * read past `len` (the parser's contract: "never reads past len").
 * Properties on every input (each a finding if it fails):
 *   N1 the result is one of MW_NJ_WHEEL, MW_NJ_CTL, MW_NJ_ERR_SYNTAX/SCHEMA/TYPE; len > MW_NJ_LINE_MAX is rejected
 *   N2 deterministic: a second parse of the same bytes gives the same result and the same output struct
 *   N3 wheel: wheel_mrad within +/-MW_HAND_WHEEL_MAX_MRAD, src one of phone/mouse/replay, eyes_open/face in {-1,0,1}
 *   N4 ctl: cmd and arg NUL-terminated inside their arrays, cmd one of scenario/chaos/driver/record, and
 *      a record/replay file name only uses [A-Za-z0-9_-] (replay also '.'), as ctl_arg_ok() documents
 */
#include "fz_common.h"
#include "mw_ndjson.h"
#include "mw_units.h"

static int name_chars_ok(const char *s, int allow_dot)
{
    for (; *s != '\0'; s++) {
        const char ch = *s;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' ||
              ch == '-' || (allow_dot && ch == '.'))) {
            return 0;
        }
    }
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    mw_nj_wheel_t w1, w2;
    mw_nj_ctl_t c1, c2;
    int r1, r2;
    memset(&w1, 0xA5, sizeof w1);
    memset(&c1, 0xA5, sizeof c1);
    r1 = mw_nj_parse((const char *)data, size, &w1, &c1);
    FZ_CHECK(r1 == MW_NJ_WHEEL || r1 == MW_NJ_CTL || r1 == MW_NJ_ERR_SYNTAX || r1 == MW_NJ_ERR_SCHEMA ||
             r1 == MW_NJ_ERR_TYPE, "N1 result is a documented code");
    FZ_CHECK(size <= MW_NJ_LINE_MAX || r1 < 0, "N1 a line longer than MW_NJ_LINE_MAX is rejected");
    memset(&w2, 0x5A, sizeof w2);
    memset(&c2, 0x5A, sizeof c2);
    r2 = mw_nj_parse((const char *)data, size, &w2, &c2);
    FZ_CHECK(r1 == r2, "N2 same bytes, same result");
    if (r1 == MW_NJ_WHEEL) {
        FZ_CHECK(memcmp(&w1, &w2, sizeof w1) == 0, "N2 wheel: every output field written, same values");
        FZ_CHECK(w1.wheel_mrad >= -MW_HAND_WHEEL_MAX_MRAD && w1.wheel_mrad <= MW_HAND_WHEEL_MAX_MRAD,
                 "N3 wheel_mrad within the hand-wheel range");
        FZ_CHECK(w1.src_flag == MW_DRV_F_SRC_PHONE || w1.src_flag == MW_DRV_F_SRC_MOUSE ||
                 w1.src_flag == MW_DRV_F_SRC_REPLAY, "N3 src is phone, mouse or replay");
        FZ_CHECK(w1.eyes_open >= -1 && w1.eyes_open <= 1 && w1.face >= -1 && w1.face <= 1,
                 "N3 eyes_open/face are -1 (absent), 0 or 1");
    } else if (r1 == MW_NJ_CTL) {
        FZ_CHECK(memchr(c1.cmd, '\0', sizeof c1.cmd) != NULL && memchr(c1.arg, '\0', sizeof c1.arg) != NULL,
                 "N4 cmd/arg NUL-terminated inside their arrays");
        FZ_CHECK(memcmp(&c1, &c2, sizeof c1) == 0, "N2 ctl: same output");
        FZ_CHECK(strcmp(c1.cmd, "scenario") == 0 || strcmp(c1.cmd, "chaos") == 0 || strcmp(c1.cmd, "driver") == 0 ||
                 strcmp(c1.cmd, "record") == 0, "N4 cmd is scenario/chaos/driver/record");
        if (strncmp(c1.arg, "start:", 6u) == 0 && strcmp(c1.cmd, "record") == 0) {
            FZ_CHECK(name_chars_ok(c1.arg + 6, 0) && strlen(c1.arg + 6) >= 1u && strlen(c1.arg + 6) <= 32u,
                     "N4 record start:NAME, NAME 1..32 of [A-Za-z0-9_-]");
        }
        if (strncmp(c1.arg, "replay:", 7u) == 0 && strcmp(c1.cmd, "driver") == 0) {
            FZ_CHECK(name_chars_ok(c1.arg + 7, 1) && strlen(c1.arg + 7) >= 1u && strlen(c1.arg + 7) <= 57u,
                     "N4 driver replay:NAME, NAME 1..57 of [A-Za-z0-9_.-]");
        }
    }
    return 0;
}
