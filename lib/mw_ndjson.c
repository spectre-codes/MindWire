/* SPDX-License-Identifier: MIT
 * MINDWIRE: bounded NDJSON for the host link. See lib/mw_ndjson.h.
 */
#include <string.h>
#include "mw_ndjson.h"

/* ---- Names from docs/telemetry_v1.schema.json ---- */

static const char *const k_events[21] = {
    "Q1_START", "Q1_PASS", "Q1_FAIL", "Q2_START", "Q2_PASS", "Q2_FAIL", "RMF_START",
    "LC_ALLOWED", "LC_APPROVED", "LC_REJECT_REAR", "LC_REJECT_LAT", "LC_REJECT_EARLY",
    "AI_DEMOTED", "AI_RESTORED", "AI_STALE", "AI_GONE", "DRIVER_STALE", "HANDBACK",
    "STOPPED", "AEB", "PROP_REJECTED"
};
static const char *const k_phases[7] = { "NORMAL", "ASK1", "ASK2", "RMF_HOLD", "RMF_LANE_CHANGE",
                                         "RMF_STOPPING", "RMF_STOPPED" };
static const char *const k_auth[4] = { "NONE", "DRIVER", "RESCUE", "FALLBACK" };
static const char *const k_cue[3] = { "NONE", "LEFT", "RIGHT" };

const char *mw_nj_event_name(uint32_t ev_bit)
{
    return (ev_bit < 21u) ? k_events[ev_bit] : NULL;
}

const char *mw_nj_phase_name(uint32_t phase)
{
    return (phase < 7u) ? k_phases[phase] : k_phases[0];
}

const char *mw_nj_auth_name(uint32_t auth)
{
    return (auth < 4u) ? k_auth[auth] : k_auth[0];
}

const char *mw_nj_cue_name(uint32_t cue)
{
    return (cue < 3u) ? k_cue[cue] : k_cue[0];
}

/* ---- Bounded writer ---- */

void mw_nj_begin(mw_nj_buf_t *b, char *mem, size_t cap)
{
    b->p = mem;
    b->len = 0u;
    b->cap = cap;
    b->ok = (cap > 0u) ? 1 : 0;
    b->_pad0 = 0;
    if (cap > 0u) {
        mem[0] = '\0';
    }
}

static void put(mw_nj_buf_t *b, char c)
{
    if (b->ok && b->len + 1u < b->cap) {
        b->p[b->len++] = c;
        b->p[b->len] = '\0';
    } else {
        b->ok = 0;
    }
}

void mw_nj_raw(mw_nj_buf_t *b, const char *s)
{
    while (s != NULL && *s != '\0') {
        put(b, *s++);
    }
}

void mw_nj_int(mw_nj_buf_t *b, int64_t v)
{
    char tmp[24];
    int n = 0;
    uint64_t u = (v < 0) ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
    do {
        tmp[n++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u != 0u && n < 23);
    if (v < 0) {
        put(b, '-');
    }
    while (n > 0) {
        put(b, tmp[--n]);
    }
}

void mw_nj_str(mw_nj_buf_t *b, const char *s)
{
    static const char hexd[] = "0123456789abcdef";
    put(b, '"');
    while (s != NULL && *s != '\0') {
        const unsigned char c = (unsigned char)*s++;
        if (c == '"' || c == '\\') {
            put(b, '\\');
            put(b, (char)c);
        } else if (c < 0x20u) {
            put(b, '\\');
            put(b, 'u');
            put(b, '0');
            put(b, '0');
            put(b, hexd[c >> 4]);
            put(b, hexd[c & 15u]);
        } else {
            put(b, (char)c);
        }
    }
    put(b, '"');
}

void mw_nj_key(mw_nj_buf_t *b, const char *k)
{
    if (b->len > 0u && b->p[b->len - 1u] != '{' && b->p[b->len - 1u] != '[') {
        put(b, ',');
    }
    mw_nj_str(b, k);
    put(b, ':');
}

void mw_nj_kint(mw_nj_buf_t *b, const char *k, int64_t v)
{
    mw_nj_key(b, k);
    mw_nj_int(b, v);
}

void mw_nj_kstr(mw_nj_buf_t *b, const char *k, const char *v)
{
    mw_nj_key(b, k);
    mw_nj_str(b, v);
}

void mw_nj_kbool(mw_nj_buf_t *b, const char *k, int v)
{
    mw_nj_key(b, k);
    mw_nj_raw(b, v ? "true" : "false");
}

void mw_nj_hex(mw_nj_buf_t *b, const uint8_t *bytes, size_t n)
{
    static const char hexd[] = "0123456789abcdef";
    put(b, '"');
    for (size_t i = 0u; i < n; i++) {
        put(b, hexd[bytes[i] >> 4]);
        put(b, hexd[bytes[i] & 15u]);
    }
    put(b, '"');
}

static size_t finish(mw_nj_buf_t *b)
{
    put(b, '\n');
    return b->ok ? b->len : 0u;
}

size_t mw_nj_hello(char *buf, size_t cap, const char *uname, const char *build)
{
    mw_nj_buf_t b;
    char un[257], bd[65];
    strncpy(un, (uname != NULL) ? uname : "", sizeof un - 1u);
    un[sizeof un - 1u] = '\0';
    strncpy(bd, (build != NULL) ? build : "", sizeof bd - 1u);
    bd[sizeof bd - 1u] = '\0';
    mw_nj_begin(&b, buf, cap);
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "t", "hello");
    mw_nj_kint(&b, "v", 1);
    mw_nj_kint(&b, "wire_version", MW_WIRE_VERSION);
    mw_nj_kstr(&b, "uname", un);
    mw_nj_kstr(&b, "build", bd);
    mw_nj_raw(&b, "}");
    return finish(&b);
}

size_t mw_nj_event(char *buf, size_t cap, uint32_t tick, uint32_t ev_bit, const int32_t v[8], int64_t evidence_index)
{
    mw_nj_buf_t b;
    const char *name = mw_nj_event_name(ev_bit);
    if (name == NULL) {
        return 0u;
    }
    mw_nj_begin(&b, buf, cap);
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "t", "event");
    mw_nj_kint(&b, "v", 1);
    mw_nj_kint(&b, "tick", tick);
    mw_nj_kstr(&b, "code", name);
    mw_nj_key(&b, "values");
    mw_nj_raw(&b, "[");
    for (int i = 0; i < 8; i++) {
        if (i > 0) {
            mw_nj_raw(&b, ",");
        }
        mw_nj_int(&b, v[i]);
    }
    mw_nj_raw(&b, "]");
    if (evidence_index >= 0) {
        mw_nj_kint(&b, "evidence_index", evidence_index);
    }
    mw_nj_raw(&b, "}");
    return finish(&b);
}

size_t mw_nj_timing(char *buf, size_t cap, uint64_t total, uint64_t late, uint64_t worst_ns, uint64_t p99_ns)
{
    mw_nj_buf_t b;
    mw_nj_begin(&b, buf, cap);
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "t", "timing");
    mw_nj_kint(&b, "v", 1);
    mw_nj_kint(&b, "ticks_total", (int64_t)total);
    mw_nj_kint(&b, "ticks_late", (int64_t)late);
    mw_nj_kint(&b, "gap_worst_ns", (int64_t)worst_ns);
    mw_nj_kint(&b, "gap_p99_ns", (int64_t)p99_ns);
    mw_nj_raw(&b, "}");
    return finish(&b);
}

size_t mw_nj_evidence(char *buf, size_t cap, const mw_evidence_t *e)
{
    mw_nj_buf_t b;
    const char *name = mw_nj_event_name(e->event);
    if (name == NULL) {
        return 0u;
    }
    mw_nj_begin(&b, buf, cap);
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "t", "evidence");
    mw_nj_kint(&b, "v", 1);
    mw_nj_kint(&b, "index", (int64_t)e->index);
    mw_nj_kint(&b, "tick", e->tick);
    mw_nj_kstr(&b, "code", name);
    mw_nj_key(&b, "values");
    mw_nj_raw(&b, "[");
    for (int i = 0; i < 8; i++) {
        if (i > 0) {
            mw_nj_raw(&b, ",");
        }
        mw_nj_int(&b, e->v[i]);
    }
    mw_nj_raw(&b, "]");
    mw_nj_key(&b, "prev_hash");
    mw_nj_hex(&b, e->prev_hash, 64u);
    mw_nj_key(&b, "hash");
    mw_nj_hex(&b, e->hash, 64u);
    mw_nj_key(&b, "sig");
    mw_nj_hex(&b, e->sig, 64u);
    mw_nj_raw(&b, "}");
    return finish(&b);
}

/* ---- Strict flat-object reader ---- */

#define NJ_MAX_FIELDS  10
#define NJ_KEY_MAX     24
#define NJ_STR_MAX     72
#define NJ_INT_MAX     9007199254740991LL      /* 2^53 - 1: what JavaScript can send exactly */

enum { F_INT = 1, F_STR = 2, F_BOOL = 3 };

typedef struct nj_field {
    char    key[NJ_KEY_MAX];
    char    s[NJ_STR_MAX + 1];
    char    _pad0[7];
    int64_t i;
    int     type;
    int     _pad1;
} nj_field_t;

typedef struct nj_cur {
    const char *p, *end;
} nj_cur_t;

static void nj_ws(nj_cur_t *c)
{
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) {
        c->p++;
    }
}

static int hexval(char h)
{
    return (h >= '0' && h <= '9') ? h - '0' : (h >= 'a' && h <= 'f') ? h - 'a' + 10
         : (h >= 'A' && h <= 'F') ? h - 'A' + 10 : -1;
}

/* A JSON string into out (at most cap-1 bytes). 0 ok, -1 error. */
static int nj_string(nj_cur_t *c, char *out, size_t cap)
{
    size_t n = 0u;
    if (c->p >= c->end || *c->p != '"') {
        return -1;
    }
    c->p++;
    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            out[n] = '\0';
            return 0;
        }
        if (ch < 0x20u) {
            return -1;
        }
        if (ch == '\\') {
            if (c->p >= c->end) {
                return -1;
            }
            ch = (unsigned char)*c->p++;
            switch (ch) {
            case '"': case '\\': case '/': break;
            case 'b': ch = '\b'; break;
            case 'f': ch = '\f'; break;
            case 'n': ch = '\n'; break;
            case 'r': ch = '\r'; break;
            case 't': ch = '\t'; break;
            case 'u': {
                int v = 0;
                if (c->end - c->p < 4) {
                    return -1;
                }
                for (int k = 0; k < 4; k++) {
                    int h = hexval(c->p[k]);
                    if (h < 0) {
                        return -1;
                    }
                    v = v * 16 + h;
                }
                c->p += 4;
                if (v < 0x20 || v > 0x7E) {
                    return -1;                     /* only printable ASCII escapes */
                }
                ch = (unsigned char)v;
                break;
            }
            default:
                return -1;
            }
        }
        if (n + 1u >= cap) {
            return -1;                             /* too long for any field we accept */
        }
        out[n++] = (char)ch;
    }
    return -1;
}

static int nj_int(nj_cur_t *c, int64_t *v)
{
    int neg = 0, digits = 0;
    int64_t x = 0;
    if (c->p < c->end && *c->p == '-') {
        neg = 1;
        c->p++;
    }
    if (c->p >= c->end || *c->p < '0' || *c->p > '9') {
        return -1;
    }
    if (*c->p == '0' && c->p + 1 < c->end && c->p[1] >= '0' && c->p[1] <= '9') {
        return -1;                                 /* no leading zeros */
    }
    while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
        if (++digits > 16) {
            return -1;
        }
        x = x * 10 + (*c->p++ - '0');
    }
    if (c->p < c->end && (*c->p == '.' || *c->p == 'e' || *c->p == 'E')) {
        return -2;                                 /* a number, but not an integer */
    }
    if (x > NJ_INT_MAX) {
        return -2;
    }
    *v = neg ? -x : x;
    return 0;
}

/* Read one flat object. Returns the field count, or an MW_NJ_ERR_*. */
static int nj_object(const char *line, size_t len, nj_field_t f[NJ_MAX_FIELDS])
{
    nj_cur_t c = { line, line + len };
    int n = 0, rc;
    nj_ws(&c);
    if (c.p >= c.end || *c.p != '{') {
        return MW_NJ_ERR_SYNTAX;
    }
    c.p++;
    nj_ws(&c);
    if (c.p < c.end && *c.p == '}') {
        return MW_NJ_ERR_SCHEMA;
    }
    for (;;) {
        nj_field_t *x;
        if (n >= NJ_MAX_FIELDS) {
            return MW_NJ_ERR_SCHEMA;
        }
        x = &f[n];
        memset(x, 0, sizeof *x);
        nj_ws(&c);
        if (nj_string(&c, x->key, sizeof x->key) != 0) {
            return MW_NJ_ERR_SYNTAX;
        }
        for (int k = 0; k < n; k++) {
            if (strcmp(f[k].key, x->key) == 0) {
                return MW_NJ_ERR_SCHEMA;           /* duplicate key */
            }
        }
        nj_ws(&c);
        if (c.p >= c.end || *c.p != ':') {
            return MW_NJ_ERR_SYNTAX;
        }
        c.p++;
        nj_ws(&c);
        if (c.p >= c.end) {
            return MW_NJ_ERR_SYNTAX;
        }
        if (*c.p == '"') {
            x->type = F_STR;
            if (nj_string(&c, x->s, sizeof x->s) != 0) {
                return MW_NJ_ERR_SCHEMA;
            }
        } else if (*c.p == '-' || (*c.p >= '0' && *c.p <= '9')) {
            x->type = F_INT;
            rc = nj_int(&c, &x->i);
            if (rc != 0) {
                return (rc == -2) ? MW_NJ_ERR_SCHEMA : MW_NJ_ERR_SYNTAX;
            }
        } else if (c.end - c.p >= 4 && memcmp(c.p, "true", 4u) == 0) {
            x->type = F_BOOL;
            x->i = 1;
            c.p += 4;
        } else if (c.end - c.p >= 5 && memcmp(c.p, "false", 5u) == 0) {
            x->type = F_BOOL;
            x->i = 0;
            c.p += 5;
        } else {
            return MW_NJ_ERR_SCHEMA;               /* null, objects, arrays: not on these ports */
        }
        n++;
        nj_ws(&c);
        if (c.p < c.end && *c.p == ',') {
            c.p++;
            continue;
        }
        if (c.p < c.end && *c.p == '}') {
            c.p++;
            break;
        }
        return MW_NJ_ERR_SYNTAX;
    }
    nj_ws(&c);
    return (c.p == c.end) ? n : MW_NJ_ERR_SYNTAX;
}

static const nj_field_t *get(const nj_field_t *f, int n, const char *key, int type)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(f[i].key, key) == 0) {
            return (f[i].type == type) ? &f[i] : NULL;
        }
    }
    return NULL;
}

static int only_keys(const nj_field_t *f, int n, const char *const *allowed, int na)
{
    for (int i = 0; i < n; i++) {
        int ok = 0;
        for (int k = 0; k < na; k++) {
            ok |= (strcmp(f[i].key, allowed[k]) == 0);
        }
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

static int in_list(const char *s, const char *const *list, int n)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(s, list[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* [A-Za-z0-9_.-]{min,max} (dot only if allow_dot) */
static int name_ok(const char *s, size_t min, size_t max, int allow_dot)
{
    size_t n = strlen(s);
    if (n < min || n > max) {
        return 0;
    }
    for (size_t i = 0u; i < n; i++) {
        const char ch = s[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
              ch == '_' || ch == '-' || (allow_dot && ch == '.'))) {
            return 0;
        }
    }
    return 1;
}

static int ctl_arg_ok(const char *cmd, const char *arg)
{
    static const char *const chaos[] = { "rescue_kill", "rescue_stop", "rescue_cont", "rescue_nan",
                                         "rescue_hallucinate_gap", "cpu_hog_on", "cpu_hog_off",
                                         "breakout_probe", "driver_kill", "link_drop" };
    static const char *const driver[] = { "live", "freeze", "automatism", "clonic", "slow_drift", "stuck_throttle" };
    static const char *const scen[] = { "straight", "curve", "highway_truck", "volunteer_protocol" };
    if (strcmp(cmd, "chaos") == 0) {
        return in_list(arg, chaos, 10);
    }
    if (strcmp(cmd, "driver") == 0) {
        return in_list(arg, driver, 6) || (strncmp(arg, "replay:", 7u) == 0 && name_ok(arg + 7, 1u, 57u, 1));
    }
    if (strcmp(cmd, "scenario") == 0) {
        return in_list(arg, scen, 4);
    }
    if (strcmp(cmd, "record") == 0) {
        return strcmp(arg, "stop") == 0 || (strncmp(arg, "start:", 6u) == 0 && name_ok(arg + 6, 1u, 32u, 0));
    }
    return 0;
}

int mw_nj_parse(const char *line, size_t len, mw_nj_wheel_t *wheel, mw_nj_ctl_t *ctl)
{
    static const char *const wheel_keys[] = { "t", "v", "seq", "t_host_ms", "wheel_mrad", "src", "eyes_open", "face" };
    static const char *const ctl_keys[] = { "t", "v", "cmd", "arg" };
    static const char *const out_types[] = { "hello", "state", "event", "timing", "proc", "evidence" };
    nj_field_t f[NJ_MAX_FIELDS];
    const nj_field_t *t, *v, *a, *b, *c, *d, *e, *g;
    int n;
    if (line == NULL || len > MW_NJ_LINE_MAX) {
        return MW_NJ_ERR_SYNTAX;
    }
    n = nj_object(line, len, f);
    if (n < 0) {
        return n;
    }
    t = get(f, n, "t", F_STR);
    v = get(f, n, "v", F_INT);
    if (t == NULL || v == NULL) {
        return MW_NJ_ERR_SCHEMA;
    }
    if (strcmp(t->s, "wheel") == 0) {
        a = get(f, n, "seq", F_INT);
        b = get(f, n, "t_host_ms", F_INT);
        c = get(f, n, "wheel_mrad", F_INT);
        d = get(f, n, "src", F_STR);
        if (!only_keys(f, n, wheel_keys, 8) || v->i != 1 || a == NULL || b == NULL || c == NULL || d == NULL ||
            a->i < 0 || b->i < 0 || c->i < -MW_HAND_WHEEL_MAX_MRAD || c->i > MW_HAND_WHEEL_MAX_MRAD) {
            return MW_NJ_ERR_SCHEMA;
        }
        e = get(f, n, "eyes_open", F_BOOL);
        g = get(f, n, "face", F_BOOL);
        for (int i = 0; i < n; i++) {             /* optional keys must be booleans when present */
            if ((strcmp(f[i].key, "eyes_open") == 0 || strcmp(f[i].key, "face") == 0) && f[i].type != F_BOOL) {
                return MW_NJ_ERR_SCHEMA;
            }
        }
        if (strcmp(d->s, "phone") == 0) {
            wheel->src_flag = MW_DRV_F_SRC_PHONE;
        } else if (strcmp(d->s, "mouse") == 0) {
            wheel->src_flag = MW_DRV_F_SRC_MOUSE;
        } else if (strcmp(d->s, "replay") == 0) {
            wheel->src_flag = MW_DRV_F_SRC_REPLAY;
        } else {
            return MW_NJ_ERR_SCHEMA;
        }
        wheel->seq = (uint32_t)(uint64_t)a->i;
        wheel->t_host_ms = (uint32_t)(uint64_t)b->i;
        wheel->wheel_mrad = (int32_t)c->i;
        wheel->eyes_open = (e != NULL) ? (int32_t)e->i : -1;
        wheel->face = (g != NULL) ? (int32_t)g->i : -1;
        return MW_NJ_WHEEL;
    }
    if (strcmp(t->s, "ctl") == 0) {
        a = get(f, n, "cmd", F_STR);
        b = get(f, n, "arg", F_STR);
        if (!only_keys(f, n, ctl_keys, 4) || v->i != 1 || a == NULL || b == NULL ||
            strlen(b->s) > MW_NJ_ARG_MAX || strlen(a->s) >= sizeof ctl->cmd || !ctl_arg_ok(a->s, b->s)) {
            return MW_NJ_ERR_SCHEMA;
        }
        memset(ctl, 0, sizeof *ctl);
        strcpy(ctl->cmd, a->s);
        strcpy(ctl->arg, b->s);
        return MW_NJ_CTL;
    }
    return in_list(t->s, out_types, 6) ? MW_NJ_ERR_TYPE : MW_NJ_ERR_SCHEMA;
}

/* ---- state ---- */

static int64_t nonneg(int64_t x)
{
    return (x < 0) ? 0 : x;
}

static void flags_array(mw_nj_buf_t *b, const char *key, uint32_t bits, const char *const *names, uint32_t n)
{
    int first = 1;
    mw_nj_key(b, key);
    mw_nj_raw(b, "[");
    for (uint32_t i = 0u; i < n; i++) {
        if ((bits & (1u << i)) != 0u) {
            if (!first) {
                mw_nj_raw(b, ",");
            }
            mw_nj_str(b, names[i]);
            first = 0;
        }
    }
    mw_nj_raw(b, "]");
}

static void vehicle(mw_nj_buf_t *b, const char *key, const mw_vehicle_t *v)
{
    static const char *const st[7] = { "hazards", "stopped", "on_shoulder", "crashed", "unlocked", "ecall_sent", "parked" };
    mw_nj_key(b, key);
    mw_nj_raw(b, "{");
    mw_nj_kint(b, "s_mm", v->s_mm);
    mw_nj_kint(b, "d_mm", v->d_mm);
    mw_nj_kint(b, "heading_urad", v->heading_urad);
    mw_nj_kint(b, "speed_mm_s", v->speed_mm_s);
    mw_nj_kint(b, "accel_mm_s2", v->accel_mm_s2);
    mw_nj_kint(b, "lat_accel_mm_s2", v->lat_accel_mm_s2);
    mw_nj_kint(b, "yaw_rate_urad_s", v->yaw_rate_urad_s);
    mw_nj_kint(b, "road_wheel_urad", v->road_wheel_urad);
    mw_nj_kint(b, "hand_wheel_mrad", v->hand_wheel_mrad);
    flags_array(b, "status", v->status, st, 7u);
    mw_nj_raw(b, "}");
}

size_t mw_nj_state(char *buf, size_t cap, const mw_plant_state_t *ps, const mw_status_t *st,
                   uint32_t twin_checks, const char *scenario, const char *input_src,
                   uint32_t input_age_ms, int synthetic)
{
    static const char *const hmi[4] = { "chime", "voice_checkin", "takeover_banner", "handback_banner" };
    mw_nj_buf_t b;
    const int32_t nl = (ps->road.n_lanes < 1) ? 1 : ((ps->road.n_lanes > 6) ? 6 : ps->road.n_lanes);
    const int32_t sc = (st->mind_score_pm < 0) ? 0 : ((st->mind_score_pm > 1000) ? 1000 : st->mind_score_pm);
    const int32_t tr = (st->ai_trust_pm < 0) ? 0 : ((st->ai_trust_pm > 1000) ? 1000 : st->ai_trust_pm);
    mw_nj_begin(&b, buf, cap);
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "t", "state");
    mw_nj_kint(&b, "v", 1);
    mw_nj_kint(&b, "tick", ps->tick);
    mw_nj_kint(&b, "sim_ms", (int64_t)(ps->t_ns / 1000000u));
    mw_nj_kstr(&b, "scenario", (scenario != NULL) ? scenario : "");
    vehicle(&b, "ego", &ps->ego);
    vehicle(&b, "twin", &ps->twin);
    mw_nj_key(&b, "twin_checks");
    mw_nj_raw(&b, "{");
    mw_nj_kbool(&b, "eyes", (twin_checks & 1u) != 0u);
    mw_nj_kbool(&b, "hands", (twin_checks & 2u) != 0u);
    mw_nj_kbool(&b, "active", (twin_checks & 4u) != 0u);
    mw_nj_raw(&b, "}");
    mw_nj_key(&b, "road");
    mw_nj_raw(&b, "{");
    mw_nj_kint(&b, "lane_width_mm", nonneg(ps->road.lane_width_mm));
    mw_nj_kint(&b, "shoulder_width_mm", nonneg(ps->road.shoulder_width_mm));
    mw_nj_kint(&b, "n_lanes", nl);
    mw_nj_kint(&b, "shoulder_ok_mm", nonneg(ps->road.shoulder_ok_mm));
    mw_nj_key(&b, "curv_upm");
    mw_nj_raw(&b, "[");
    for (uint32_t i = 0u; i < MW_CURV_N; i++) {
        if (i > 0u) {
            mw_nj_raw(&b, ",");
        }
        mw_nj_int(&b, ps->road.curv_upm[i]);
    }
    mw_nj_raw(&b, "]");
    mw_nj_kint(&b, "speed_limit_mm_s", nonneg(ps->road.speed_limit_mm_s));
    mw_nj_raw(&b, "}");
    mw_nj_key(&b, "targets");
    mw_nj_raw(&b, "[");
    for (uint32_t i = 0u; i < ps->n_targets && i < MW_MAX_TARGETS; i++) {
        const mw_target_t *t = &ps->targets[i];
        mw_nj_raw(&b, (i > 0u) ? ",{" : "{");
        mw_nj_kint(&b, "id", t->id);
        mw_nj_kstr(&b, "kind", (t->kind == MW_TGT_TRUCK) ? "truck" : "car");
        mw_nj_kint(&b, "s_mm", t->s_mm);
        mw_nj_kint(&b, "d_mm", t->d_mm);
        mw_nj_kint(&b, "speed_mm_s", t->speed_mm_s);
        mw_nj_kint(&b, "length_mm", nonneg(t->length_mm));
        mw_nj_kint(&b, "width_mm", nonneg(t->width_mm));
        mw_nj_raw(&b, "}");
    }
    mw_nj_raw(&b, "]");
    mw_nj_key(&b, "mw");
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "phase", mw_nj_phase_name(st->phase));
    mw_nj_kstr(&b, "authority", mw_nj_auth_name(st->authority));
    mw_nj_kstr(&b, "cue", mw_nj_cue_name(st->cue));
    flags_array(&b, "hmi", st->hmi, hmi, 4u);
    mw_nj_kint(&b, "score_pm", sc);
    mw_nj_kint(&b, "ai_trust_pm", tr);
    mw_nj_kint(&b, "lc_countdown_ms", st->lc_countdown_ms);
    mw_nj_kint(&b, "q_elapsed_ms", st->q_elapsed_ms);
    mw_nj_key(&b, "cmd");
    mw_nj_raw(&b, "{");
    mw_nj_kint(&b, "road_wheel_urad", st->cmd_road_wheel_urad);
    mw_nj_kint(&b, "accel_mm_s2", st->cmd_accel_mm_s2);
    mw_nj_raw(&b, "}");
    mw_nj_kint(&b, "rear_decel_req_mm_s2", st->rear_decel_req_mm_s2);
    mw_nj_kint(&b, "lc_lat_accel_mm_s2", st->lc_lat_accel_mm_s2);
    mw_nj_raw(&b, "}");
    mw_nj_key(&b, "input");
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "src", (input_src != NULL) ? input_src : "none");
    mw_nj_kint(&b, "age_ms", input_age_ms);
    mw_nj_kbool(&b, "synthetic", synthetic);
    mw_nj_raw(&b, "}");
    mw_nj_raw(&b, "}");
    return finish(&b);
}

/* ---- proc ---- */

static const char *const k_proc_names[MW_NJ_PROC_N] = { "plantd", "arbiterd", "driver_detd", "rescue_aid",
                                                        "supervisord", "telemetryd", "hogd" };
static const char *const k_proc_states[MW_NJ_PST_N] = { "running", "stopped", "dead", "respawning" };

const char *mw_nj_proc_name(uint32_t name)
{
    return (name < MW_NJ_PROC_N) ? k_proc_names[name] : NULL;
}

const char *mw_nj_proc_state(uint32_t state)
{
    return (state < MW_NJ_PST_N) ? k_proc_states[state] : NULL;
}

size_t mw_nj_proc(char *buf, size_t cap, const mw_nj_proc_ent_t *p, uint32_t n)
{
    mw_nj_buf_t b;
    if (n > MW_NJ_PROCS_MAX || (n > 0u && p == NULL)) {
        return 0u;
    }
    for (uint32_t i = 0u; i < n; i++) {
        if (mw_nj_proc_name(p[i].name) == NULL || mw_nj_proc_state(p[i].state) == NULL) {
            return 0u;
        }
    }
    mw_nj_begin(&b, buf, cap);
    mw_nj_raw(&b, "{");
    mw_nj_kstr(&b, "t", "proc");
    mw_nj_kint(&b, "v", 1);
    mw_nj_key(&b, "procs");
    mw_nj_raw(&b, "[");
    for (uint32_t i = 0u; i < n; i++) {
        mw_nj_raw(&b, (i > 0u) ? ",{" : "{");
        mw_nj_kstr(&b, "name", mw_nj_proc_name(p[i].name));
        mw_nj_kint(&b, "pid", p[i].pid);
        mw_nj_kstr(&b, "state", mw_nj_proc_state(p[i].state));
        mw_nj_kint(&b, "restarts", p[i].restarts);
        mw_nj_raw(&b, "}");
    }
    mw_nj_raw(&b, "]");
    mw_nj_raw(&b, "}");
    return finish(&b);
}

/* ---- evidence line reader (mw-verify) ---- */

/* the next non-blank byte must be ch */
static int ev_tok(nj_cur_t *c, char ch)
{
    nj_ws(c);
    if (c->p >= c->end || *c->p != ch) {
        return -1;
    }
    c->p++;
    return 0;
}

/* "key": */
static int ev_key(nj_cur_t *c, const char *key)
{
    char k[NJ_KEY_MAX];
    nj_ws(c);
    if (nj_string(c, k, sizeof k) != 0 || strcmp(k, key) != 0) {
        return -1;
    }
    return ev_tok(c, ':');
}

static int ev_int(nj_cur_t *c, int64_t *v, int64_t lo, int64_t hi)
{
    nj_ws(c);
    if (nj_int(c, v) != 0 || *v < lo || *v > hi) {
        return -1;
    }
    return 0;
}

/* lowercase hex digit (the schema pattern is ^[0-9a-f]{128}$), or -1 */
static int lhexval(char h)
{
    return (h >= 'A' && h <= 'F') ? -1 : hexval(h);
}

/* exactly 128 lowercase hex digits in quotes -> 64 bytes */
static int ev_hex64(nj_cur_t *c, uint8_t out[64])
{
    nj_ws(c);
    if (c->end - c->p < 130 || c->p[0] != '"' || c->p[129] != '"') {
        return -1;
    }
    for (int i = 0; i < 64; i++) {
        const int hi = lhexval(c->p[1 + 2 * i]), lo = lhexval(c->p[2 + 2 * i]);
        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    c->p += 130;
    return 0;
}

int mw_nj_parse_evidence(const char *line, size_t len, mw_evidence_t *e)
{
    nj_cur_t c;
    char s[NJ_STR_MAX + 1];
    int64_t x;
    uint32_t bit = 0u;
    if (line == NULL || e == NULL || len > MW_NJ_LINE_MAX) {
        return MW_NJ_ERR_SYNTAX;
    }
    c.p = line;
    c.end = line + len;
    memset(e, 0, sizeof *e);
    e->magic = MW_EVIDENCE_MAGIC;
    e->version = MW_EVIDENCE_VERSION;
    if (ev_tok(&c, '{') != 0 || ev_key(&c, "t") != 0) {
        return MW_NJ_ERR_SYNTAX;
    }
    nj_ws(&c);
    if (nj_string(&c, s, sizeof s) != 0 || strcmp(s, "evidence") != 0) {
        return MW_NJ_ERR_TYPE;
    }
    if (ev_tok(&c, ',') != 0 || ev_key(&c, "v") != 0 || ev_int(&c, &x, 1, 1) != 0 ||
        ev_tok(&c, ',') != 0 || ev_key(&c, "index") != 0 || ev_int(&c, &x, 0, NJ_INT_MAX) != 0) {
        return MW_NJ_ERR_SCHEMA;
    }
    e->index = (uint64_t)x;
    if (ev_tok(&c, ',') != 0 || ev_key(&c, "tick") != 0 || ev_int(&c, &x, 0, (int64_t)UINT32_MAX) != 0) {
        return MW_NJ_ERR_SCHEMA;
    }
    e->tick = (uint32_t)x;
    if (ev_tok(&c, ',') != 0 || ev_key(&c, "code") != 0) {
        return MW_NJ_ERR_SCHEMA;
    }
    nj_ws(&c);
    if (nj_string(&c, s, sizeof s) != 0) {
        return MW_NJ_ERR_SCHEMA;
    }
    while (bit < 21u && strcmp(k_events[bit], s) != 0) {
        bit++;
    }
    if (bit >= 21u) {
        return MW_NJ_ERR_SCHEMA;
    }
    e->event = bit;
    if (ev_tok(&c, ',') != 0 || ev_key(&c, "values") != 0 || ev_tok(&c, '[') != 0) {
        return MW_NJ_ERR_SCHEMA;
    }
    for (int i = 0; i < 8; i++) {
        if ((i > 0 && ev_tok(&c, ',') != 0) || ev_int(&c, &x, INT32_MIN, INT32_MAX) != 0) {
            return MW_NJ_ERR_SCHEMA;
        }
        e->v[i] = (int32_t)x;
    }
    if (ev_tok(&c, ']') != 0 ||
        ev_tok(&c, ',') != 0 || ev_key(&c, "prev_hash") != 0 || ev_hex64(&c, e->prev_hash) != 0 ||
        ev_tok(&c, ',') != 0 || ev_key(&c, "hash") != 0 || ev_hex64(&c, e->hash) != 0 ||
        ev_tok(&c, ',') != 0 || ev_key(&c, "sig") != 0 || ev_hex64(&c, e->sig) != 0 ||
        ev_tok(&c, '}') != 0) {
        return MW_NJ_ERR_SCHEMA;
    }
    nj_ws(&c);
    return (c.p == c.end) ? 0 : MW_NJ_ERR_SYNTAX;
}
