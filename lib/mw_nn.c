/* SPDX-License-Identifier: MIT
 * MINDWIRE: C forward pass for mw_weights_abi.h models. See lib/mw_nn.h.
 */
#include <math.h>
#include <stddef.h>
#include "mw_nn.h"

/* off + n floats fit inside a pool of len floats (no 32-bit overflow). */
static int fits(uint32_t off, uint64_t n, uint32_t len)
{
    return ((uint64_t)off + n <= (uint64_t)len) ? 1 : 0;
}

/* Walks the layer chain. Returns the largest steps * channels of the input and
 * every layer output, or 0 if anything is out of range. */
static uint32_t structure(const mw_nn_model_t *m)
{
    uint32_t steps, ch, max_act;
    if (m == NULL || m->magic != MW_NN_MAGIC || m->abi_version != MW_NN_ABI_VERSION ||
        m->n_layers == 0u || m->n_layers > MW_NN_MAX_LAYERS ||
        m->in_steps == 0u || m->in_steps > MW_NN_MAX_STEPS ||
        m->in_features == 0u || m->in_features > MW_NN_MAX_CH ||
        m->out_features == 0u || m->out_features > MW_NN_MAX_CH ||
        fits(m->norm_mean_off, m->in_features, m->pool_len) == 0 ||
        fits(m->norm_std_off, m->in_features, m->pool_len) == 0) {
        return 0u;
    }
    steps = m->in_steps;
    ch = m->in_features;
    if ((uint64_t)steps * ch > MW_NN_MAX_ACT) {
        return 0u;
    }
    max_act = steps * ch;
    for (uint32_t l = 0u; l < m->n_layers; l++) {
        const mw_nn_layer_t *L = &m->layers[l];
        if (L->activation > MW_NN_ACT_TANH || L->out_ch == 0u || L->out_ch > MW_NN_MAX_CH ||
            L->kernel == 0u || L->kernel > MW_NN_MAX_KERNEL ||
            L->dilation == 0u || L->dilation > MW_NN_MAX_DILATION ||
            fits(L->w_off, (uint64_t)L->out_ch * L->in_ch * L->kernel, m->pool_len) == 0 ||
            fits(L->b_off, L->out_ch, m->pool_len) == 0) {
            return 0u;
        }
        if (L->type == MW_NN_DENSE) {
            if (L->kernel != 1u || L->dilation != 1u ||
                (L->in_ch != ch && (steps < 2u || (uint64_t)L->in_ch != (uint64_t)steps * ch))) {
                return 0u;
            }
            steps = 1u;
        } else if (L->type == MW_NN_CONV1D_CAUSAL) {
            if (L->in_ch != ch) {
                return 0u;
            }
        } else {
            return 0u;
        }
        ch = L->out_ch;
        if ((uint64_t)steps * ch > MW_NN_MAX_ACT) {
            return 0u;
        }
        max_act = (steps * ch > max_act) ? steps * ch : max_act;
    }
    return (ch == m->out_features) ? max_act : 0u;
}

uint32_t mw_nn_scratch_need(const mw_nn_model_t *m)
{
    return 2u * structure(m);
}

int32_t mw_nn_validate(const mw_nn_model_t *m, const float *pool, uint32_t pool_avail)
{
    const uint32_t need = mw_nn_scratch_need(m);
    if (need == 0u || pool == NULL || m->pool_len > pool_avail || m->scratch_len < need ||
        (m->model_id != MW_MODEL_ID_MIND && m->model_id != MW_MODEL_ID_RESCUE)) {
        return -1;
    }
    for (uint32_t l = m->n_layers; l < MW_NN_MAX_LAYERS; l++) {
        const mw_nn_layer_t *L = &m->layers[l];
        if ((L->type | L->activation | L->in_ch | L->out_ch | L->kernel | L->dilation | L->w_off | L->b_off) != 0u) {
            return -1;
        }
    }
    for (uint32_t i = 0u; i < m->pool_len; i++) {
        if (!isfinite(pool[i])) {
            return -1;
        }
    }
    for (uint32_t f = 0u; f < m->in_features; f++) {
        if (!(pool[m->norm_std_off + f] > 0.0f)) {
            return -1;
        }
    }
    return 0;
}

int32_t mw_nn_expect(const mw_nn_model_t *m, uint32_t model_id, uint32_t in_steps,
                     uint32_t in_features, uint32_t out_features)
{
    return (m != NULL && m->model_id == model_id && m->in_steps == in_steps &&
            m->in_features == in_features && m->out_features == out_features) ? 0 : -1;
}

static double act(uint32_t a, double x)
{
    if (a == MW_NN_ACT_RELU) {
        return (x < 0.0) ? 0.0 : x;          /* NaN passes through to the isfinite check */
    }
    return (a == MW_NN_ACT_TANH) ? tanh(x) : x;
}

int32_t mw_nn_forward(const mw_nn_model_t *m, const float *pool,
                      const float *in, float *out,
                      float *scratch, uint32_t scratch_len)
{
    const uint32_t half = structure(m);
    float *a, *b;
    uint32_t steps, ch;
    if (half == 0u || pool == NULL || in == NULL || out == NULL || scratch == NULL ||
        scratch_len / 2u < half) {
        return MW_NN_E_MODEL;
    }
    a = scratch;
    b = scratch + half;
    steps = m->in_steps;
    ch = m->in_features;
    for (uint32_t f = 0u; f < ch; f++) {
        const float s = pool[m->norm_std_off + f];
        if (!(s > 0.0f) || !isfinite(s) || !isfinite(pool[m->norm_mean_off + f])) {
            return MW_NN_E_MODEL;
        }
    }
    for (uint32_t t = 0u; t < steps; t++) {
        for (uint32_t f = 0u; f < ch; f++) {
            const float x = in[t * ch + f];
            float z;
            if (!isfinite(x)) {
                return MW_NN_E_INPUT;
            }
            z = (float)(((double)x - (double)pool[m->norm_mean_off + f]) / (double)pool[m->norm_std_off + f]);
            if (!isfinite(z)) {
                return MW_NN_E_INPUT;
            }
            a[t * ch + f] = z;
        }
    }
    for (uint32_t l = 0u; l < m->n_layers; l++) {
        const mw_nn_layer_t *L = &m->layers[l];
        const float *w = pool + L->w_off, *bias = pool + L->b_off;
        float *tmp;
        if (L->type == MW_NN_DENSE) {
            const float *src = (L->in_ch == ch) ? a + (steps - 1u) * ch : a;   /* newest step, or all flattened */
            for (uint32_t o = 0u; o < L->out_ch; o++) {
                double acc = bias[o];
                float y;
                for (uint32_t i = 0u; i < L->in_ch; i++) {
                    acc += (double)w[o * L->in_ch + i] * (double)src[i];
                }
                y = (float)act(L->activation, acc);
                if (!isfinite(y)) {
                    return MW_NN_E_OUTPUT;
                }
                b[o] = y;
            }
            steps = 1u;
        } else {
            for (uint32_t t = 0u; t < steps; t++) {
                for (uint32_t o = 0u; o < L->out_ch; o++) {
                    double acc = bias[o];
                    float y;
                    for (uint32_t c = 0u; c < L->in_ch; c++) {
                        const float *wc = w + ((size_t)o * L->in_ch + c) * L->kernel;
                        for (uint32_t j = 0u; j < L->kernel; j++) {
                            const uint32_t back = (L->kernel - 1u - j) * L->dilation;
                            if (back <= t) {                     /* before t = 0: zero padding */
                                acc += (double)wc[j] * (double)a[(t - back) * ch + c];
                            }
                        }
                    }
                    y = (float)act(L->activation, acc);
                    if (!isfinite(y)) {
                        return MW_NN_E_OUTPUT;
                    }
                    b[t * L->out_ch + o] = y;
                }
            }
        }
        ch = L->out_ch;
        tmp = a;
        a = b;
        b = tmp;
    }
    for (uint32_t o = 0u; o < ch; o++) {
        const float y = a[(steps - 1u) * ch + o];
        if (!isfinite(y)) {
            return MW_NN_E_OUTPUT;
        }
        out[o] = y;
    }
    return MW_NN_OK;
}
