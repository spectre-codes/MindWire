/* SPDX-License-Identifier: MIT
 * MINDWIRE: weights ABI shared by the Colab training export (ml/) and the
 * C inference code in driver_detd and rescue_aid.
 *
 * Neural code never runs inside the proven core. Its outputs are converted to
 * the integer wire format (mw_wire.h) by the client, with NaN/Inf rejected,
 * and the arbiter validates them again.
 *
 * Export convention: ml/export_weights.py writes include/generated/mw_model_<name>.h
 * containing exactly
 *     static const mw_nn_model_t MW_MODEL_<NAME>;
 *     static const float         MW_MODEL_<NAME>_POOL[];
 * The pool holds, in order: input mean[in_features], input std[in_features],
 * then each layer's weights (row-major [out][in][kernel]) and biases.
 * No pointers in these structs, so the layout is identical on x86_64,
 * aarch64le and wasm32.
 * Owner: Track A (ABI), Track B (generated files).
 */
#ifndef MW_WEIGHTS_ABI_H
#define MW_WEIGHTS_ABI_H

#include <stdint.h>

#define MW_NN_MAGIC              0x4E4E574Du  /* "MWNN" little-endian */
#define MW_NN_ABI_VERSION        1u
#define MW_NN_MAX_LAYERS         8u

/* ---- Model ids ---- */
#define MW_MODEL_ID_MIND         1u   /* "is anyone answering the road" score */
#define MW_MODEL_ID_RESCUE       2u   /* rescue planner with path predictions */

/* ---- Layer types and activations ---- */
#define MW_NN_DENSE              1u
#define MW_NN_CONV1D_CAUSAL      2u   /* dilated causal convolution over time */

#define MW_NN_ACT_LINEAR         0u
#define MW_NN_ACT_RELU           1u
#define MW_NN_ACT_TANH           2u

typedef struct mw_nn_layer {
    uint32_t type;           /* MW_NN_DENSE or MW_NN_CONV1D_CAUSAL */
    uint32_t activation;     /* MW_NN_ACT_* */
    uint32_t in_ch;          /* dense: input features; conv: input channels */
    uint32_t out_ch;
    uint32_t kernel;         /* conv only; 1 for dense */
    uint32_t dilation;       /* conv only; 1 for dense */
    uint32_t w_off;          /* float offset of the weights in the pool */
    uint32_t b_off;          /* float offset of the biases in the pool */
} mw_nn_layer_t;

typedef struct mw_nn_model {
    uint32_t      magic;           /* MW_NN_MAGIC */
    uint32_t      abi_version;     /* MW_NN_ABI_VERSION */
    uint32_t      model_id;        /* MW_MODEL_ID_* */
    uint32_t      n_layers;
    uint32_t      in_steps;        /* time steps; 1 for a plain MLP */
    uint32_t      in_features;
    uint32_t      out_features;
    uint32_t      pool_len;        /* floats in the pool */
    uint32_t      norm_mean_off;   /* per-input-feature mean */
    uint32_t      norm_std_off;    /* per-input-feature std (never 0) */
    uint32_t      scratch_len;     /* floats of scratch mw_nn_forward() needs */
    uint32_t      _pad0;
    uint64_t      train_id;        /* first 8 bytes of SHA-512(training config + data list) */
    mw_nn_layer_t layers[MW_NN_MAX_LAYERS];
} mw_nn_model_t;

_Static_assert(sizeof(mw_nn_layer_t) == 32u, "mw_nn_layer_t size");
_Static_assert(sizeof(mw_nn_model_t) == 312u, "mw_nn_model_t size");

/* ---- mind_net: inputs (raw units; the model normalises with mean/std) ----
 * 64 steps at 20 Hz = 3.2 s window, oldest first. */
#define MW_MIND_IN_STEPS         64u
#define MW_MIND_SAMPLE_HZ        20u
#define MW_MIND_F_HW_MRAD        0u   /* hand-wheel angle */
#define MW_MIND_F_HW_RATE        1u   /* hand-wheel rate, mrad/s */
#define MW_MIND_F_LANE_ERR_MM    2u   /* lateral offset from the current lane centre */
#define MW_MIND_F_HEADING_URAD   3u
#define MW_MIND_F_CURV_1S_UPM    4u   /* road curvature 1 s ahead */
#define MW_MIND_F_SPEED_MM_S     5u
#define MW_MIND_IN_FEATURES      6u
/* outputs */
#define MW_MIND_O_LOGIT          0u   /* score_pm = 1000 * sigmoid(logit) */
#define MW_MIND_O_LOGVAR         1u
#define MW_MIND_OUT_FEATURES     2u

/* ---- rescue_net: inputs (one step) ---- */
#define MW_RSC_F_D_MM            0u   /* ego lateral position (road frame) */
#define MW_RSC_F_HEADING_URAD    1u
#define MW_RSC_F_SPEED_MM_S      2u
#define MW_RSC_F_CURV_UPM        3u
#define MW_RSC_F_TARGET_D_MM     4u   /* centre of the approved target lane */
#define MW_RSC_F_LC_ALLOWED      5u   /* 0/1: the 5 s rule has passed */
#define MW_RSC_F_T_RMF_MS        6u   /* time since the intervention started */
#define MW_RSC_F_FRONT_GAP_MM    7u   /* current lane */
#define MW_RSC_F_FRONT_REL_MM_S  8u
#define MW_RSC_F_TREAR_GAP_MM    9u   /* target lane, vehicle behind */
#define MW_RSC_F_TREAR_REL_MM_S  10u
#define MW_RSC_F_TFRONT_GAP_MM   11u  /* target lane, vehicle ahead */
#define MW_RSC_F_TFRONT_REL_MM_S 12u
#define MW_RSC_F_SHOULDER_OK_MM  13u
#define MW_RSC_F_APPLIED_RW_URAD 14u  /* applied road-wheel angle (not its own command) */
#define MW_RSC_F_LAT_ACCEL_MM_S2 15u
#define MW_RSC_IN_FEATURES       16u
/* outputs */
#define MW_RSC_O_RW_URAD         0u
#define MW_RSC_O_ACCEL_MM_S2     1u
#define MW_RSC_O_REQ_LC_LOGIT    2u
#define MW_RSC_O_PRED_D0_MM      3u   /* +100 ms */
#define MW_RSC_O_PRED_D1_MM      4u   /* +250 ms */
#define MW_RSC_O_PRED_D2_MM      5u   /* +500 ms */
#define MW_RSC_O_LOGSIG0         6u
#define MW_RSC_O_LOGSIG1         7u
#define MW_RSC_O_LOGSIG2         8u
#define MW_RSC_O_REQ_STOP_LOGIT  9u
#define MW_RSC_OUT_FEATURES      10u

/* ---- Inference (implemented in lib/mw_nn.c, outside the proven core) ----
 * Returns 0 on success; -1 if the model header is invalid or scratch is too
 * small. Writes out_features floats to out; the caller checks isfinite(). */
int32_t mw_nn_forward(const mw_nn_model_t *m, const float *pool,
                      const float *in, float *out,
                      float *scratch, uint32_t scratch_len);

#endif /* MW_WEIGHTS_ABI_H */
