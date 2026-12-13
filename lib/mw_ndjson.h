/* SPDX-License-Identifier: MIT
 * MINDWIRE: bounded NDJSON for the host link (docs/telemetry_v1.schema.json).
 * Portable C11, no heap. The parser is a small strict JSON reader for one
 * object per line: it never reads past `len`, rejects nesting it does not
 * expect, and fills fixed structs. Reused by driver_detd (wheel) and
 * telemetryd (ctl, all output lines) in Phase 3; fuzzed in Phase 5.
 * Owner: Track A.
 */
#ifndef MW_NDJSON_H
#define MW_NDJSON_H

#include <stddef.h>
#include <stdint.h>
#include "mw_wire.h"

#define MW_NJ_LINE_MAX      4096u      /* longest line accepted or produced */
#define MW_NJ_ARG_MAX       64u

#define MW_NJ_WHEEL         1
#define MW_NJ_CTL           2
#define MW_NJ_ERR_SYNTAX    (-1)
#define MW_NJ_ERR_SCHEMA    (-2)       /* valid JSON, not a valid wheel/ctl message */
#define MW_NJ_ERR_TYPE      (-3)       /* a message type that does not belong on this port */

typedef struct mw_nj_wheel {
    uint32_t seq;
    uint32_t t_host_ms;
    int32_t  wheel_mrad;
    uint32_t src_flag;                 /* MW_DRV_F_SRC_PHONE / _MOUSE / _REPLAY */
    int32_t  eyes_open;                /* 1, 0, or -1 if absent */
    int32_t  face;
} mw_nj_wheel_t;

typedef struct mw_nj_ctl {
    char cmd[16];                      /* scenario, chaos, driver, record */
    char arg[MW_NJ_ARG_MAX + 1u];
    char _pad0[7];
} mw_nj_ctl_t;

/* Parse one line (without the newline). Returns MW_NJ_WHEEL, MW_NJ_CTL or an
 * MW_NJ_ERR_*. Only the fields the schema allows are accepted; unknown keys,
 * wrong types, out-of-range values or a ctl arg that breaks its rule fail. */
int mw_nj_parse(const char *line, size_t len, mw_nj_wheel_t *wheel, mw_nj_ctl_t *ctl);

/* Bounded writer: appends to buf, never past cap; *ok becomes 0 on overflow. */
typedef struct mw_nj_buf {
    char  *p;
    size_t len, cap;
    int    ok;
    int    _pad0;
} mw_nj_buf_t;

void mw_nj_begin(mw_nj_buf_t *b, char *mem, size_t cap);
void mw_nj_raw(mw_nj_buf_t *b, const char *s);
void mw_nj_int(mw_nj_buf_t *b, int64_t v);
void mw_nj_str(mw_nj_buf_t *b, const char *s);      /* JSON-escaped, quoted */
void mw_nj_key(mw_nj_buf_t *b, const char *k);      /* "k": with a comma before if needed */
void mw_nj_kint(mw_nj_buf_t *b, const char *k, int64_t v);
void mw_nj_kstr(mw_nj_buf_t *b, const char *k, const char *v);
void mw_nj_kbool(mw_nj_buf_t *b, const char *k, int v);
void mw_nj_hex(mw_nj_buf_t *b, const uint8_t *bytes, size_t n);   /* quoted lowercase hex */

/* Message writers (one line each, with the trailing newline). Return length or 0. */
size_t mw_nj_hello(char *buf, size_t cap, const char *uname, const char *build);
size_t mw_nj_event(char *buf, size_t cap, uint32_t tick, uint32_t ev_bit, const int32_t v[8], int64_t evidence_index);
size_t mw_nj_timing(char *buf, size_t cap, uint64_t total, uint64_t late, uint64_t worst_ns, uint64_t p99_ns);
size_t mw_nj_evidence(char *buf, size_t cap, const mw_evidence_t *e);
/* The 60 Hz state line from what telemetryd reads in Phase 3: the plant
 * state and the arbiter status. twin_checks uses the MW_TWIN_EYES/HANDS/
 * ACTIVE bits of lib/mw_plant.h. input_src: "phone", "mouse", "replay", "none". */
size_t mw_nj_state(char *buf, size_t cap, const mw_plant_state_t *ps, const mw_status_t *st,
                   uint32_t twin_checks, const char *scenario, const char *input_src,
                   uint32_t input_age_ms, int synthetic);

/* proc line (schema "proc"): one entry per known process, at most 16.
 * name is an MW_NJ_PROC_* index, state an MW_NJ_PST_* index. */
#define MW_NJ_PROC_PLANTD       0u
#define MW_NJ_PROC_ARBITERD     1u
#define MW_NJ_PROC_DRIVER_DETD  2u
#define MW_NJ_PROC_RESCUE_AID   3u
#define MW_NJ_PROC_SUPERVISORD  4u
#define MW_NJ_PROC_TELEMETRYD   5u
#define MW_NJ_PROC_HOGD         6u
#define MW_NJ_PROC_N            7u
#define MW_NJ_PST_RUNNING       0u
#define MW_NJ_PST_STOPPED       1u
#define MW_NJ_PST_DEAD          2u
#define MW_NJ_PST_RESPAWNING    3u
#define MW_NJ_PST_N             4u
#define MW_NJ_PROCS_MAX         16u

typedef struct mw_nj_proc_ent {
    uint32_t name;                     /* MW_NJ_PROC_* */
    uint32_t pid;
    uint32_t state;                    /* MW_NJ_PST_* */
    uint32_t restarts;
} mw_nj_proc_ent_t;

/* Returns the line length, or 0 if n > 16, a name/state is unknown, or it does not fit. */
size_t mw_nj_proc(char *buf, size_t cap, const mw_nj_proc_ent_t *p, uint32_t n);
const char *mw_nj_proc_name(uint32_t name);          /* schema proc name, or NULL */
const char *mw_nj_proc_state(uint32_t state);        /* schema proc state, or NULL */

/* Reads one evidence line (without the newline) back into a record, for the
 * offline verifier. Keys must come in the order mw_nj_evidence() writes them
 * (whitespace between tokens is allowed); nothing else is accepted. magic and
 * version are set to their constants; t_ns is NOT on the line (the frozen
 * schema has no field for it) and is left 0 for the caller to reconstruct.
 * Returns 0, or an MW_NJ_ERR_*. Never reads past len. */
int mw_nj_parse_evidence(const char *line, size_t len, mw_evidence_t *e);

const char *mw_nj_event_name(uint32_t ev_bit);       /* schema event_code, or NULL */
const char *mw_nj_phase_name(uint32_t phase);
const char *mw_nj_auth_name(uint32_t auth);
const char *mw_nj_cue_name(uint32_t cue);

#endif /* MW_NDJSON_H */
