/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: writes seed inputs for fuzz_nn (layout in fuzz/fuzz_nn.c): the three
 * hand-checked reference models of tests/test_nn.c (same headers, pools and inputs), each valid for
 * mw_nn_validate(), plus a NaN-input and an empty-input variant. include/generated/ (Track B's real
 * models) does not exist yet, so no trained model is among the seeds.
 *   ./gen_nn_seeds OUTDIR
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mw_nn.h"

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

static const float POOL1[26] = { 1.0f, 2.0f, 3.0f, 2.0f, 4.0f, 0.5f, 1.0f, 2.0f, 3.0f, -1.0f, 0.5f, -2.0f, 0.5f,
                                 1.0f, 0.2f, 0.4f, -0.4f, 1.0f, 0.0f, 0.0f, 2.0f, 0.0f, 1.0f, 1.0f, 0.0f, -0.5f };
static const float IN1[3] = { 3.0f, -2.0f, 3.5f };
static const float POOL2[28] = { 1.0f, 0.0f, 1.0f, 0.5f, 0.5f, 1.0f, -1.0f, 2.0f, 0.1f, 1.0f, -1.0f, 0.5f, 0.0f, 0.0f,
                                 -1.0f, 0.0f, 2.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f, 10.0f, -0.45f };
static const float IN2[10] = { 2.0f, 0.0f, 3.0f, 0.5f, 4.0f, -0.5f, 5.0f, 1.0f, 6.0f, 0.0f };
static const float POOL3[11] = { 1.0f, 0.0f, 1.0f, 0.5f, 0.5f, 1.0f, -1.0f, 2.0f, 0.1f, 0.5f, -3.3f };

static void put(const char *dir, const char *name, const mw_nn_model_t *m, const float *pool, uint32_t np,
                const float *in, uint32_t ni)
{
    char path[1024];
    FILE *f;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    f = fopen(path, "wb");
    if (f == NULL || mw_nn_validate(m, pool, np) != 0) {
        fprintf(stderr, "gen_nn_seeds: %s: %s\n", name, (f == NULL) ? "cannot write" : "model does not validate");
        exit(1);
    }
    fwrite(m, sizeof *m, 1u, f);
    fwrite(&np, sizeof np, 1u, f);
    fwrite(pool, sizeof(float), np, f);
    fwrite(in, sizeof(float), ni, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    mw_nn_model_t m1 = header(MW_MODEL_ID_RESCUE, 3u, 1u, 3u, 2u, 26u, 6u);
    mw_nn_model_t m2 = header(MW_MODEL_ID_MIND, 3u, 5u, 2u, 1u, 28u, 20u);
    mw_nn_model_t m3 = header(MW_MODEL_ID_MIND, 2u, 5u, 2u, 1u, 11u, 20u);
    float nan_in[3] = { 1.0f, NAN, 2.0f };
    if (argc != 2) {
        fprintf(stderr, "usage: gen_nn_seeds OUTDIR\n");
        return 2;
    }
    m1.layers[0] = layer(MW_NN_DENSE, MW_NN_ACT_RELU, 3u, 2u, 1u, 1u, 6u, 12u);
    m1.layers[1] = layer(MW_NN_DENSE, MW_NN_ACT_TANH, 2u, 2u, 1u, 1u, 14u, 18u);
    m1.layers[2] = layer(MW_NN_DENSE, MW_NN_ACT_LINEAR, 2u, 2u, 1u, 1u, 20u, 24u);
    m2.layers[0] = layer(MW_NN_CONV1D_CAUSAL, MW_NN_ACT_LINEAR, 2u, 1u, 2u, 2u, 4u, 8u);
    m2.layers[1] = layer(MW_NN_CONV1D_CAUSAL, MW_NN_ACT_RELU, 1u, 2u, 3u, 1u, 9u, 15u);
    m2.layers[2] = layer(MW_NN_DENSE, MW_NN_ACT_LINEAR, 10u, 1u, 1u, 1u, 17u, 27u);
    m3.layers[0] = layer(MW_NN_CONV1D_CAUSAL, MW_NN_ACT_LINEAR, 2u, 1u, 2u, 2u, 4u, 8u);
    m3.layers[1] = layer(MW_NN_DENSE, MW_NN_ACT_TANH, 1u, 1u, 1u, 1u, 9u, 10u);
    put(argv[1], "model1_mlp", &m1, POOL1, 26u, IN1, 3u);
    put(argv[1], "model1_nan_input", &m1, POOL1, 26u, nan_in, 3u);
    put(argv[1], "model2_conv_flatten", &m2, POOL2, 28u, IN2, 10u);
    put(argv[1], "model3_conv_newest", &m3, POOL3, 11u, IN2, 10u);
    put(argv[1], "model3_no_input", &m3, POOL3, 11u, IN2, 0u);
    return 0;
}
