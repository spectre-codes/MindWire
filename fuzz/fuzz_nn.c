/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: libFuzzer target for lib/mw_nn.c on arbitrary model bytes:
 * mw_nn_validate(), mw_nn_scratch_need(), mw_nn_expect() and mw_nn_forward().
 * Input layout (all little-endian, any byte values):
 *   [sizeof(mw_nn_model_t) bytes]  the model header, copied as is (any magic, shapes, offsets)
 *   [u32 k]                        the pool gets min(k, floats left) floats; the rest of the input is
 *   [k floats][input floats]       the forward-pass input, repeated to fill in_steps * in_features
 * Pool, input, scratch and output each live in their own heap object of EXACTLY the size the contract
 * says (pool_avail floats; in_steps * in_features; mw_nn_scratch_need() floats; out_features), so ASan
 * reports any access outside them. (The header's scratch_len may be any value >= the need; forward takes
 * the caller's scratch_len argument, so the harness passes exactly the need.) Properties:
 *   M1 mw_nn_validate() never touches memory outside the pool it was given (ASan) and returns 0 or < 0
 *   M2 validate == 0 => mw_nn_scratch_need() is non-zero and <= scratch_len, pool_len <= pool_avail,
 *      in_steps * in_features and out_features within the ABI limits
 *   M3 validate == 0 => mw_nn_forward() returns MW_NN_OK / E_INPUT / E_OUTPUT (never E_MODEL), stays inside
 *      its buffers, and on MW_NN_OK every output is finite; any non-finite input => MW_NN_E_INPUT
 *   M4 forward is deterministic: a second call gives the same code and bit-identical outputs
 *   M5 a scratch argument one float short of the need gives MW_NN_E_MODEL
 * mw_nn_forward() is only called on models that passed mw_nn_validate(): that is its documented contract
 * (it re-checks the structure, not that pool_len floats really exist).
 */
#include <math.h>
#include "fz_common.h"
#include "mw_nn.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    mw_nn_model_t m;
    fz_rd_t r = { data, size };
    uint32_t k, avail, need, n_in, i;
    float *pool, *in, *out, *out2, *scratch;
    int32_t rc, f1, f2;
    int nonfinite = 0;
    if (!fz_take(&r, &m, sizeof m) || !fz_u32(&r, &k)) {
        return 0;
    }
    avail = (uint32_t)(r.n / sizeof(float));
    avail = (k < avail) ? k : avail;
    pool = malloc((avail > 0u ? avail : 1u) * sizeof(float));
    FZ_CHECK(pool != NULL, "malloc");
    if (avail > 0u) {
        memcpy(pool, r.p, avail * sizeof(float));
    }
    r.p += (size_t)avail * sizeof(float);
    r.n -= (size_t)avail * sizeof(float);
    rc = mw_nn_validate(&m, (avail > 0u) ? pool : NULL, avail);
    need = mw_nn_scratch_need(&m);
    (void)mw_nn_expect(&m, MW_MODEL_ID_MIND, MW_MIND_IN_STEPS, MW_MIND_IN_FEATURES, MW_MIND_OUT_FEATURES);
    FZ_CHECK(rc <= 0, "M1 validate returns 0 or a negative code");
    if (rc != 0) {
        free(pool);
        return 0;
    }
    FZ_CHECK(need > 0u && need <= m.scratch_len, "M2 a valid model's scratch_len covers mw_nn_scratch_need()");
    FZ_CHECK(m.pool_len <= avail, "M2 pool_len <= floats present");
    FZ_CHECK(m.in_steps >= 1u && m.in_steps <= MW_NN_MAX_STEPS && m.in_features >= 1u &&
             (uint64_t)m.in_steps * m.in_features <= MW_NN_MAX_ACT && m.out_features >= 1u &&
             m.out_features <= MW_NN_MAX_CH, "M2 shapes within the ABI limits");
    n_in = m.in_steps * m.in_features;
    in = malloc(n_in * sizeof(float));
    out = malloc(m.out_features * sizeof(float));
    out2 = malloc(m.out_features * sizeof(float));
    scratch = malloc(need * sizeof(float));
    FZ_CHECK(in != NULL && out != NULL && out2 != NULL && scratch != NULL, "malloc");
    for (i = 0u; i < n_in; i++) {
        const size_t nf = r.n / sizeof(float);
        float x = 0.0f;
        if (nf > 0u) {
            memcpy(&x, r.p + (i % nf) * sizeof(float), sizeof x);
        }
        in[i] = x;
        nonfinite |= !isfinite(x);
    }
    f1 = mw_nn_forward(&m, pool, in, out, scratch, need);
    FZ_CHECK(f1 == MW_NN_OK || f1 == MW_NN_E_INPUT || f1 == MW_NN_E_OUTPUT,
             "M3 a validated model never gives MW_NN_E_MODEL");
    FZ_CHECK(!nonfinite || f1 == MW_NN_E_INPUT, "M3 a NaN/Inf input is rejected");
    if (f1 == MW_NN_OK) {
        for (i = 0u; i < m.out_features; i++) {
            FZ_CHECK(isfinite(out[i]), "M3 MW_NN_OK => every output finite");
        }
    }
    f2 = mw_nn_forward(&m, pool, in, out2, scratch, need);
    FZ_CHECK(f1 == f2, "M4 same model and input, same code");
    if (f1 == MW_NN_OK) {
        FZ_CHECK(memcmp(out, out2, m.out_features * sizeof(float)) == 0, "M4 bit-identical outputs");
    }
    FZ_CHECK(mw_nn_forward(&m, pool, in, out2, scratch, need - 1u) == MW_NN_E_MODEL,
             "M5 scratch one float short of mw_nn_scratch_need() is rejected");
    free(scratch);
    free(out2);
    free(out);
    free(in);
    free(pool);
    return 0;
}
