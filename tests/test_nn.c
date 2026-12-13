/* SPDX-License-Identifier: MIT
 * Host and target test for lib/mw_nn.c (mw_weights_abi.h ABI v1).
 *
 *   test_nn                  hand-computed Dense and dilated causal Conv1D models
 *                            (within 1e-4), causality, NaN/Inf/bounds/magic/scratch
 *                            rejection; then every compiled-in generated model
 *                            (-DMW_HAS_MIND_NET / -DMW_HAS_RESCUE_NET) is validated
 *                            and, if ml/vectors_<name>.json exists, checked.
 *                            No generated model compiled in: those checks print SKIP.
 *   test_nn --vectors FILE   check one Track B vector file against the compiled-in
 *                            model it names. Exit 0 pass, 1 mismatch, 2 cannot check.
 *
 * Vector file (ml/vectors_<name>.json, written by ml/export_weights.py):
 *   {"model": "mind" | "rescue",
 *    "vectors": [ {"in": [in_steps * in_features numbers], "out": [out_features numbers]}, ... ]}
 * "in" holds RAW inputs (before mean/std), time-major, oldest step first, exactly as
 * mw_nn_forward() takes them; "out" is PyTorch's float32 output. Other keys are
 * ignored. A vector passes when every |C - PyTorch| <= 1e-4 * max(1, |PyTorch|).
 * The same binary runs on x86_64 and aarch64le (qcc), so the check covers both.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mw_nn.h"
#ifdef MW_HAS_MIND_NET
#include "generated/mw_model_mind.h"
#endif
#ifdef MW_HAS_RESCUE_NET
#include "generated/mw_model_rescue.h"
#endif

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

#define TOL 1e-4
static int close_to(double got, double ref)
{
    return fabs(got - ref) <= TOL * ((fabs(ref) > 1.0) ? fabs(ref) : 1.0);
}

static float g_scratch[4096];

static mw_nn_layer_t layer(uint32_t type, uint32_t a, uint32_t in, uint32_t out, uint32_t k, uint32_t dil,
                           uint32_t w_off, uint32_t b_off)
{
    mw_nn_layer_t L;
    L.type = type;
    L.activation = a;
    L.in_ch = in;
    L.out_ch = out;
    L.kernel = k;
    L.dilation = dil;
    L.w_off = w_off;
    L.b_off = b_off;
    return L;
}

static mw_nn_model_t header(uint32_t id, uint32_t n_layers, uint32_t steps, uint32_t in, uint32_t out,
                            uint32_t pool_len, uint32_t scratch)
{
    mw_nn_model_t m;
    memset(&m, 0, sizeof m);
    m.magic = MW_NN_MAGIC;
    m.abi_version = MW_NN_ABI_VERSION;
    m.model_id = id;
    m.n_layers = n_layers;
    m.in_steps = steps;
    m.in_features = in;
    m.out_features = out;
    m.pool_len = pool_len;
    m.norm_mean_off = 0u;
    m.norm_std_off = in;
    m.scratch_len = scratch;
    return m;
}

/* ---- Model 1: MLP 3 -> 2 (relu) -> 2 (tanh) -> 2 (linear), with normalisation ----
 * x = [3, -2, 3.5], mean = [1, 2, 3], std = [2, 4, 0.5]  ->  z = [1, -1, 1]
 * L0: [1 2 3; -1 0.5 -2] z + [0.5; 1]  = [2.5; -2.5]  relu -> [2.5; 0]
 * L1: [0.2 0.4; -0.4 1] h + [0; 0]     = [0.5; -1]    tanh -> [tanh 0.5; -tanh 1]
 * L2: [2 0; 1 1] h + [0; -0.5]          = [2 tanh 0.5; tanh 0.5 - tanh 1 - 0.5] */
static const float POOL1[26] = {
    1.0f, 2.0f, 3.0f,  2.0f, 4.0f, 0.5f,                  /* mean, std */
    1.0f, 2.0f, 3.0f, -1.0f, 0.5f, -2.0f,  0.5f, 1.0f,    /* L0 w (6) at 6, b at 12 */
    0.2f, 0.4f, -0.4f, 1.0f,  0.0f, 0.0f,                 /* L1 w at 14, b at 18 */
    2.0f, 0.0f, 1.0f, 1.0f,  0.0f, -0.5f                  /* L2 w at 20, b at 24 */
};
static mw_nn_model_t model1(void)
{
    mw_nn_model_t m = header(MW_MODEL_ID_RESCUE, 3u, 1u, 3u, 2u, 26u, 6u);
    m.layers[0] = layer(MW_NN_DENSE, MW_NN_ACT_RELU, 3u, 2u, 1u, 1u, 6u, 12u);
    m.layers[1] = layer(MW_NN_DENSE, MW_NN_ACT_TANH, 2u, 2u, 1u, 1u, 14u, 18u);
    m.layers[2] = layer(MW_NN_DENSE, MW_NN_ACT_LINEAR, 2u, 2u, 1u, 1u, 20u, 24u);
    return m;
}

/* ---- Model 2: two dilated causal convs over 5 steps x 2 features, then a flattening dense ----
 * mean = [1, 0], std = [1, 0.5]; raw in (time-major) t0..t4 = [2,0] [3,0.5] [4,-0.5] [5,1] [6,0]
 *   -> z0 = [1 2 3 4 5], z1 = [0 1 -1 2 0]
 * C0 (2 -> 1, kernel 2, dilation 2, linear): w[0][0] = [0.5 1], w[0][1] = [-1 2], b = 0.1
 *   y[t] = 0.1 + 0.5 z0[t-2] + z0[t] - z1[t-2] + 2 z1[t]  ->  y = [1.1 4.1 1.6 8.1 7.6]
 * C1 (1 -> 2, kernel 3, dilation 1, relu): w[0][0] = [1 -1 0.5], w[1][0] = [0 0 -1], b = [0 2]
 *   u0 = y[t-2] - y[t-1] + 0.5 y[t] = [0.55 0.95 -2.2 6.55 -2.7] -> [0.55 0.95 0 6.55 0]
 *   u1 = 2 - y[t]                    = [0.9 -2.1 0.4 -6.1 -5.6]  -> [0.9 0 0.4 0 0]
 * D (10 -> 1, flattened time-major [u0(0) u1(0) u0(1) u1(1) ...]): w = [1 .. 10], b = -0.45
 *   = 0.55 + 1.8 + 2.85 + 0 + 0 + 2.4 + 45.85 + 0 + 0 + 0 - 0.45 = 53 */
static const float POOL2[28] = {
    1.0f, 0.0f,  1.0f, 0.5f,                               /* mean, std */
    0.5f, 1.0f, -1.0f, 2.0f,  0.1f,                        /* C0 w at 4, b at 8 */
    1.0f, -1.0f, 0.5f, 0.0f, 0.0f, -1.0f,  0.0f, 2.0f,     /* C1 w at 9, b at 15 */
    1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f, 10.0f,  -0.45f   /* D w at 17, b at 27 */
};
static const float IN2[10] = { 2.0f, 0.0f, 3.0f, 0.5f, 4.0f, -0.5f, 5.0f, 1.0f, 6.0f, 0.0f };
static mw_nn_model_t model2(void)
{
    mw_nn_model_t m = header(MW_MODEL_ID_MIND, 3u, 5u, 2u, 1u, 28u, 20u);
    m.layers[0] = layer(MW_NN_CONV1D_CAUSAL, MW_NN_ACT_LINEAR, 2u, 1u, 2u, 2u, 4u, 8u);
    m.layers[1] = layer(MW_NN_CONV1D_CAUSAL, MW_NN_ACT_RELU, 1u, 2u, 3u, 1u, 9u, 15u);
    m.layers[2] = layer(MW_NN_DENSE, MW_NN_ACT_LINEAR, 10u, 1u, 1u, 1u, 17u, 27u);
    return m;
}

/* ---- Model 3: C0 of model 2, then a dense on the newest step only ----
 * tanh(0.5 * y[4] - 3.3) = tanh(0.5 * 7.6 - 3.3) = tanh(0.5). y[4] reads steps 4 and 2 only. */
static const float POOL3[11] = { 1.0f, 0.0f, 1.0f, 0.5f, 0.5f, 1.0f, -1.0f, 2.0f, 0.1f, 0.5f, -3.3f };
static mw_nn_model_t model3(void)
{
    mw_nn_model_t m = header(MW_MODEL_ID_MIND, 2u, 5u, 2u, 1u, 11u, 20u);
    m.layers[0] = layer(MW_NN_CONV1D_CAUSAL, MW_NN_ACT_LINEAR, 2u, 1u, 2u, 2u, 4u, 8u);
    m.layers[1] = layer(MW_NN_DENSE, MW_NN_ACT_TANH, 1u, 1u, 1u, 1u, 9u, 10u);
    return m;
}

static const double TANH_HALF = 0.46211715726000974;   /* tanh(0.5) */
static const double TANH_ONE = 0.7615941559557649;     /* tanh(1)   */

static void test_reference(void)
{
    const float in1[3] = { 3.0f, -2.0f, 3.5f };
    float out[2] = { 0.0f, 0.0f }, in[10];
    mw_nn_model_t m = model1();
    int32_t rc;
    CHECK(mw_nn_validate(&m, POOL1, 26u) == 0, "model 1 validates");
    CHECK(mw_nn_scratch_need(&m) == 6u, "model 1 scratch need %u", mw_nn_scratch_need(&m));
    rc = mw_nn_forward(&m, POOL1, in1, out, g_scratch, 6u);
    CHECK(rc == MW_NN_OK, "model 1 forward rc %d", (int)rc);
    CHECK(close_to(out[0], 2.0 * TANH_HALF), "dense out0 %.7f vs %.7f", (double)out[0], 2.0 * TANH_HALF);
    CHECK(close_to(out[1], TANH_HALF - TANH_ONE - 0.5), "dense out1 %.7f vs %.7f", (double)out[1],
          TANH_HALF - TANH_ONE - 0.5);

    m = model2();
    CHECK(mw_nn_validate(&m, POOL2, 28u) == 0, "model 2 validates");
    CHECK(mw_nn_scratch_need(&m) == 20u, "model 2 scratch need %u", mw_nn_scratch_need(&m));
    rc = mw_nn_forward(&m, POOL2, IN2, out, g_scratch, 20u);
    CHECK(rc == MW_NN_OK && close_to(out[0], 53.0), "conv chain + flatten: rc %d out %.6f vs 53", (int)rc,
          (double)out[0]);

    m = model3();
    CHECK(mw_nn_validate(&m, POOL3, 11u) == 0, "model 3 validates");
    rc = mw_nn_forward(&m, POOL3, IN2, out, g_scratch, 20u);
    CHECK(rc == MW_NN_OK && close_to(out[0], TANH_HALF), "conv + newest-step dense: %.7f vs %.7f", (double)out[0],
          TANH_HALF);
    /* causality and dilation: y[4] reads steps 4 and 2 only */
    memcpy(in, IN2, sizeof in);
    in[3 * 2 + 0] = 100.0f;
    in[3 * 2 + 1] = -100.0f;
    in[1 * 2 + 0] = 50.0f;
    rc = mw_nn_forward(&m, POOL3, in, out, g_scratch, 20u);
    CHECK(rc == MW_NN_OK && close_to(out[0], TANH_HALF), "steps 1 and 3 are outside the dilated kernel");
    memcpy(in, IN2, sizeof in);
    in[2 * 2 + 0] = 5.0f;                                  /* z0[2] 3 -> 4: y[4] += 0.5 */
    rc = mw_nn_forward(&m, POOL3, in, out, g_scratch, 20u);
    CHECK(rc == MW_NN_OK && close_to(out[0], tanh(0.75)), "step t-2 is the oldest tap: %.7f vs %.7f",
          (double)out[0], tanh(0.75));
}

static void test_reject(void)
{
    const float in1[3] = { 3.0f, -2.0f, 3.5f };
    float pool[26], out[2], in[10];
    mw_nn_model_t m = model1(), b;
    const float nan = (float)NAN, inf = (float)INFINITY;

    b = m; b.magic ^= 1u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0 && mw_nn_forward(&b, POOL1, in1, out, g_scratch, 6u) == MW_NN_E_MODEL,
          "bad magic");
    b = m; b.abi_version = 2u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0 && mw_nn_forward(&b, POOL1, in1, out, g_scratch, 6u) == MW_NN_E_MODEL,
          "bad ABI version");
    b = m; b.model_id = 7u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "unknown model id");
    b = m; b.n_layers = 0u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0 && mw_nn_forward(&b, POOL1, in1, out, g_scratch, 6u) == MW_NN_E_MODEL,
          "zero layers");
    b = m; b.n_layers = MW_NN_MAX_LAYERS + 1u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "nine layers");
    b = m; b.layers[2].b_off = 25u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0 && mw_nn_forward(&b, POOL1, in1, out, g_scratch, 6u) == MW_NN_E_MODEL,
          "bias past pool_len");
    b = m; b.layers[0].w_off = 0xFFFFFFF0u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "offset wrap-around");
    b = m; b.norm_std_off = 24u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "std past pool_len");
    CHECK(mw_nn_validate(&m, POOL1, 25u) != 0, "pool_len larger than the pool array");
    b = m; b.layers[1].in_ch = 3u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "layer chain mismatch");
    b = m; b.layers[2].out_ch = 1u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "last layer != out_features");
    b = m; b.layers[0].kernel = 2u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "dense with kernel 2");
    b = m; b.layers[0].activation = 3u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "unknown activation");
    b = m; b.layers[0].type = 3u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "unknown layer type");
    b = m; b.layers[5].w_off = 1u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "unused layer slot not zero");
    b = m; b.scratch_len = 5u;
    CHECK(mw_nn_validate(&b, POOL1, 26u) != 0, "header scratch_len too small");
    CHECK(mw_nn_forward(&m, POOL1, in1, out, g_scratch, 5u) == MW_NN_E_MODEL, "caller scratch too small");
    CHECK(mw_nn_forward(&m, POOL1, in1, out, NULL, 6u) == MW_NN_E_MODEL, "NULL scratch");
    CHECK(mw_nn_forward(NULL, POOL1, in1, out, g_scratch, 6u) == MW_NN_E_MODEL, "NULL model");

    memcpy(pool, POOL1, sizeof POOL1);
    pool[4] = 0.0f;
    CHECK(mw_nn_validate(&m, pool, 26u) != 0 && mw_nn_forward(&m, pool, in1, out, g_scratch, 6u) == MW_NN_E_MODEL,
          "std = 0");
    pool[4] = -4.0f;
    CHECK(mw_nn_validate(&m, pool, 26u) != 0, "std < 0");
    memcpy(pool, POOL1, sizeof POOL1);
    pool[17] = nan;
    CHECK(mw_nn_validate(&m, pool, 26u) != 0, "NaN weight");
    pool[17] = inf;
    CHECK(mw_nn_validate(&m, pool, 26u) != 0, "Inf weight");

    memcpy(in, in1, sizeof in1);
    in[1] = nan;
    CHECK(mw_nn_forward(&m, POOL1, in, out, g_scratch, 6u) == MW_NN_E_INPUT, "NaN input");
    in[1] = -inf;
    CHECK(mw_nn_forward(&m, POOL1, in, out, g_scratch, 6u) == MW_NN_E_INPUT, "-Inf input");
    in[1] = 3e38f;
    memcpy(pool, POOL1, sizeof POOL1);
    pool[4] = 1e-30f;                                      /* finite input, normalised value overflows */
    CHECK(mw_nn_forward(&m, pool, in, out, g_scratch, 6u) == MW_NN_E_INPUT, "normalised input overflow");
    memcpy(pool, POOL1, sizeof POOL1);
    pool[20] = 3e38f;                                      /* finite weights and bias, the sum overflows float */
    pool[24] = 3e38f;
    memcpy(in, in1, sizeof in1);
    CHECK(mw_nn_forward(&m, pool, in, out, g_scratch, 6u) == MW_NN_E_OUTPUT, "overflowing output");

    b = model2();
    memcpy(in, IN2, sizeof in);
    in[9] = nan;
    CHECK(mw_nn_forward(&b, POOL2, in, out, g_scratch, 20u) == MW_NN_E_INPUT, "NaN at the newest step");
    b.layers[2].in_ch = 8u;
    CHECK(mw_nn_validate(&b, POOL2, 28u) != 0, "dense in_ch neither channels nor steps x channels");
    CHECK(mw_nn_expect(&m, MW_MODEL_ID_RESCUE, 1u, 3u, 2u) == 0 &&
          mw_nn_expect(&m, MW_MODEL_ID_RESCUE, 1u, MW_RSC_IN_FEATURES, MW_RSC_OUT_FEATURES) != 0,
          "shape expectation");
}

/* ---- Track B vector files ---- */

typedef struct {
    const char *name;
    const mw_nn_model_t *m;
    const float *pool;
    uint32_t pool_avail;
    uint32_t _pad0;
} gen_t;

static const gen_t GEN[] = {
#ifdef MW_HAS_MIND_NET
    { "mind", &MW_MODEL_MIND, MW_MODEL_MIND_POOL,
      (uint32_t)(sizeof MW_MODEL_MIND_POOL / sizeof MW_MODEL_MIND_POOL[0]), 0u },
#endif
#ifdef MW_HAS_RESCUE_NET
    { "rescue", &MW_MODEL_RESCUE, MW_MODEL_RESCUE_POOL,
      (uint32_t)(sizeof MW_MODEL_RESCUE_POOL / sizeof MW_MODEL_RESCUE_POOL[0]), 0u },
#endif
    { NULL, NULL, NULL, 0u, 0u }
};

static const gen_t *gen_find(const char *name)
{
    for (const gen_t *g = GEN; g->name != NULL; g++) {
        if (strcmp(g->name, name) == 0) {
            return g;
        }
    }
    return NULL;
}

#define VEC_FILE_MAX   (16u << 20)
#define VEC_NUM_MAX    8192u
static char g_file[VEC_FILE_MAX + 1u];
static float g_vin[VEC_NUM_MAX], g_vout[256], g_vref[256];

/* After key "name": the position past ':' or NULL. */
static const char *after_key(const char *p, const char *name)
{
    char k[40];
    const char *q;
    snprintf(k, sizeof k, "\"%s\"", name);
    q = strstr(p, k);
    if (q == NULL) {
        return NULL;
    }
    q += strlen(k);
    while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') {
        q++;
    }
    return (*q == ':') ? q + 1 : NULL;
}

/* Parses "[n, n, ...]" at p into v (at most max). Returns the count or -1. */
static long num_array(const char **pp, float *v, uint32_t max)
{
    const char *p = *pp;
    long n = 0;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }
    if (*p++ != '[') {
        return -1;
    }
    for (;;) {
        char *end;
        double x;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ',') {
            p++;
        }
        if (*p == ']') {
            *pp = p + 1;
            return n;
        }
        x = strtod(p, &end);
        if (end == p || (uint32_t)n >= max) {
            return -1;
        }
        v[n++] = (float)x;
        p = end;
    }
}

/* 0 pass, 1 mismatch, 2 cannot check */
static int check_vectors(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t len;
    const char *p, *q;
    char name[32];
    const gen_t *g;
    uint32_t n_in, n_vec = 0u, n_bad = 0u;
    double worst = 0.0;
    if (f == NULL) {
        printf("vectors %s: cannot open\n", path);
        return 2;
    }
    len = fread(g_file, 1u, VEC_FILE_MAX, f);
    fclose(f);
    g_file[len] = '\0';
    p = after_key(g_file, "model");
    while (p != NULL && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    if (p == NULL || *p != '"' || sscanf(p, "\"%31[A-Za-z_]\"", name) != 1) {
        printf("vectors %s: no \"model\" name\n", path);
        return 2;
    }
    g = gen_find(name);
    if (g == NULL) {
        printf("vectors %s: model '%s' is not compiled in (build with include/generated/mw_model_%s.h)\n", path,
               name, name);
        return 2;
    }
    if (mw_nn_validate(g->m, g->pool, g->pool_avail) != 0 || mw_nn_scratch_need(g->m) > 4096u) {
        printf("vectors %s: compiled-in model '%s' fails mw_nn_validate\n", path, name);
        return 1;
    }
    n_in = g->m->in_steps * g->m->in_features;
    q = after_key(g_file, "vectors");
    if (q == NULL || n_in > VEC_NUM_MAX) {
        printf("vectors %s: no \"vectors\" array\n", path);
        return 2;
    }
    for (;;) {
        const char *pi = after_key(q, "in"), *po;
        long ni, no;
        int32_t rc;
        if (pi == NULL) {
            break;
        }
        ni = num_array(&pi, g_vin, VEC_NUM_MAX);
        po = after_key(pi, "out");
        no = (po != NULL) ? num_array(&po, g_vref, 256u) : -1;
        if (ni != (long)n_in || no != (long)g->m->out_features) {
            printf("vectors %s: vector %u has %ld inputs / %ld outputs, model needs %u / %u\n", path, n_vec, ni, no,
                   n_in, g->m->out_features);
            return 2;
        }
        rc = mw_nn_forward(g->m, g->pool, g_vin, g_vout, g_scratch, 4096u);
        for (uint32_t o = 0u; o < g->m->out_features; o++) {
            const double e = fabs((double)g_vout[o] - (double)g_vref[o]) /
                             ((fabs((double)g_vref[o]) > 1.0) ? fabs((double)g_vref[o]) : 1.0);
            worst = (e > worst) ? e : worst;
            if (rc != MW_NN_OK || e > TOL) {
                n_bad++;
                printf("vectors %s: vector %u output %u: C %.7g (rc %d) vs PyTorch %.7g\n", path, n_vec, o,
                       (double)g_vout[o], (int)rc, (double)g_vref[o]);
            }
        }
        n_vec++;
        q = po;
    }
    printf("vectors %s: model %s train_id %016llx, %u vectors, worst scaled error %.3g, %s\n", path, name,
           (unsigned long long)g->m->train_id, n_vec, worst, (n_vec > 0u && n_bad == 0u) ? "PASS" : "FAIL");
    return (n_vec > 0u && n_bad == 0u) ? 0 : 1;
}

static void test_generated(void)
{
    if (GEN[0].name == NULL) {
        printf("SKIP generated models: none compiled in (no include/generated/mw_model_*.h)\n");
        return;
    }
    for (const gen_t *g = GEN; g->name != NULL; g++) {
        static float in[VEC_NUM_MAX];
        float out[256];
        char path[64];
        FILE *f;
        const uint32_t n_in = g->m->in_steps * g->m->in_features;
        const int ok = mw_nn_validate(g->m, g->pool, g->pool_avail) == 0 && mw_nn_scratch_need(g->m) <= 4096u &&
                       n_in <= VEC_NUM_MAX;
        CHECK(ok, "generated model %s validates", g->name);
        if (!ok) {
            continue;
        }
        for (uint32_t i = 0u; i < n_in; i++) {
            in[i] = g->pool[g->m->norm_mean_off + i % g->m->in_features];     /* the training mean */
        }
        CHECK(mw_nn_forward(g->m, g->pool, in, out, g_scratch, 4096u) == MW_NN_OK, "generated %s runs on its mean",
              g->name);
        snprintf(path, sizeof path, "ml/vectors_%s.json", g->name);
        f = fopen(path, "rb");
        if (f == NULL) {
            printf("SKIP %s: not found\n", path);
            continue;
        }
        fclose(f);
        CHECK(check_vectors(path) == 0, "%s matches within 1e-4", path);
    }
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--vectors") == 0) {
        return check_vectors(argv[2]);
    }
    if (argc != 1) {
        fprintf(stderr, "usage: test_nn [--vectors ml/vectors_<name>.json]\n");
        return 2;
    }
    test_reference();
    test_reject();
    test_generated();
    printf("test_nn: %d checks, %d failed\n", g_checks, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
