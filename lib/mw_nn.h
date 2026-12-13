/* SPDX-License-Identifier: MIT
 * MINDWIRE: C forward pass for the models described by include/mw_weights_abi.h
 * (ABI v1, magic "MWNN"). Portable C11 + <math.h>, no heap, no globals.
 * It runs in driver_detd (mind_net) and rescue_aid (rescue_net), never inside
 * the proven core; callers convert the float outputs to wire integers and the
 * arbiter validates them again.
 *
 * Tensor conventions (Track B's export must match them; ml/vectors_*.json
 * checks it to 1e-4):
 *  - Input `in` is time-major, oldest step first: in[t * in_features + f],
 *    t = 0 .. in_steps-1. Each value is normalised as (x - mean[f]) / std[f].
 *  - Activations between layers are [steps][channels], time-major.
 *  - MW_NN_CONV1D_CAUSAL keeps the step count. Weights w[o][c][j] (row-major
 *    [out][in][kernel], as PyTorch Conv1d). Tap j reads step
 *    t - (kernel - 1 - j) * dilation, so tap kernel-1 is the CURRENT (newest)
 *    step and tap 0 the oldest; a step before t = 0 reads 0 (left zero padding
 *    of (kernel - 1) * dilation, as F.pad(x, (pad, 0)) + Conv1d(padding=0)).
 *  - MW_NN_DENSE (kernel = dilation = 1, weights [out][in] as nn.Linear):
 *      in_ch == channels          -> uses the newest step only;
 *      in_ch == steps * channels  -> uses all steps, flattened time-major
 *                                    (index t * channels + c; from a PyTorch
 *                                    [N, C, T] tensor that is x.transpose(1, 2).flatten(1)).
 *    Either way the result has one step.
 *  - The model output is the newest step of the last layer (out_ch == out_features).
 *  - Accumulation is in double, activations are stored as float.
 *  - scratch: mw_nn_scratch_need() floats = 2 * the largest steps * channels
 *    of the input and every layer output (two ping-pong buffers). The model's
 *    scratch_len must be at least that.
 * Owner: Track A.
 */
#ifndef MW_NN_H
#define MW_NN_H

#include <stdint.h>
#include "mw_weights_abi.h"

/* mw_nn_forward() results (anything non-zero: do not use the outputs) */
#define MW_NN_OK            0
#define MW_NN_E_MODEL       (-1)   /* invalid header/pool bounds, or scratch too small */
#define MW_NN_E_INPUT       (-2)   /* an input (or its normalised value) is NaN/Inf */
#define MW_NN_E_OUTPUT      (-3)   /* an activation or output is NaN/Inf */

/* Structural limits enforced by the validator (well above the shipped models). */
#define MW_NN_MAX_STEPS     1024u
#define MW_NN_MAX_CH        512u
#define MW_NN_MAX_KERNEL    64u
#define MW_NN_MAX_DILATION  256u
#define MW_NN_MAX_ACT       65536u /* largest steps * channels of any activation */

/* Floats of scratch mw_nn_forward() needs; 0 if the header is structurally invalid
 * (it checks the layer chain and the offsets against pool_len, not the pool). */
uint32_t mw_nn_scratch_need(const mw_nn_model_t *m);

/* Full check, once at load time. pool_avail = floats really present in the pool
 * array (sizeof POOL / sizeof POOL[0]). Checks magic, ABI version, model id,
 * shapes and the layer chain, every offset + length against pool_len and
 * pool_len against pool_avail, std > 0, every pool float finite, unused layer
 * slots zero, and scratch_len >= mw_nn_scratch_need(). Returns 0 if valid. */
int32_t mw_nn_validate(const mw_nn_model_t *m, const float *pool, uint32_t pool_avail);

/* 0 if the model has exactly this role and shape (e.g. MW_MODEL_ID_MIND,
 * MW_MIND_IN_STEPS, MW_MIND_IN_FEATURES, MW_MIND_OUT_FEATURES). */
int32_t mw_nn_expect(const mw_nn_model_t *m, uint32_t model_id, uint32_t in_steps,
                     uint32_t in_features, uint32_t out_features);

/* int32_t mw_nn_forward(m, pool, in, out, scratch, scratch_len): declared in
 * mw_weights_abi.h. It re-checks the structure and std > 0 on every call (not
 * the whole pool: that is mw_nn_validate's job), rejects NaN/Inf inputs, and
 * checks every activation and output with isfinite(). Returns MW_NN_*. */

#endif /* MW_NN_H */
