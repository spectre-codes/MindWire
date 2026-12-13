/* SPDX-License-Identifier: MIT
 * MINDWIRE: every structure that crosses a process boundary.
 *
 * Rules (docs/ARCHITECTURE.md §6):
 *  - Pure C11, fixed-width integer fields only. No floats, no pointers.
 *  - Natural alignment, explicit _pad fields, no packed attributes.
 *  - Every struct has a _Static_assert on its size; compiled with -Wpadded.
 *  - Changing any struct bumps MW_WIRE_VERSION.
 * Owner: Track A.
 */
#ifndef MW_WIRE_H
#define MW_WIRE_H

#include <stdint.h>
#include "mw_units.h"

#define MW_WIRE_VERSION          1u

/* ---- Message types (mw_hdr_t.type) ---- */
#define MW_MSG_DRIVER_PROP       1u
#define MW_MSG_RESCUE_PROP       2u
#define MW_MSG_ACTUATE           3u
#define MW_MSG_SHM_GRANT         4u

typedef struct mw_hdr {
    uint16_t type;               /* MW_MSG_* */
    uint16_t version;            /* MW_WIRE_VERSION */
    uint32_t seq;                /* sender's sequence number */
    uint64_t t_send_ns;          /* sender CLOCK_MONOTONIC */
} mw_hdr_t;

/* ---- Authority, phase, cue, HMI ---- */
#define MW_AUTH_NONE             0u
#define MW_AUTH_DRIVER           1u
#define MW_AUTH_RESCUE           2u
#define MW_AUTH_FALLBACK         3u

#define MW_PH_NORMAL             0u   /* driver drives; support rises as the score falls */
#define MW_PH_ASK1               1u   /* first steering question (also the R79 warning)  */
#define MW_PH_ASK2               2u   /* second question plus spoken check-in            */
#define MW_PH_RMF_HOLD           3u   /* intervention started; no lane change for 5 s    */
#define MW_PH_RMF_LANE_CHANGE    4u   /* approved move toward the target stop area       */
#define MW_PH_RMF_STOPPING       5u
#define MW_PH_RMF_STOPPED        6u   /* stopped; no move-away without manual input      */

#define MW_CUE_NONE              0u
#define MW_CUE_LEFT              1u
#define MW_CUE_RIGHT             2u

#define MW_HMI_CHIME             (1u << 0)
#define MW_HMI_VOICE_CHECKIN     (1u << 1)
#define MW_HMI_TAKEOVER_BANNER   (1u << 2)
#define MW_HMI_HANDBACK_BANNER   (1u << 3)

/* ---- Events raised by the core (bit index = evidence event code) ---- */
#define MW_EV_Q1_START           (1u << 0)
#define MW_EV_Q1_PASS            (1u << 1)
#define MW_EV_Q1_FAIL            (1u << 2)
#define MW_EV_Q2_START           (1u << 3)
#define MW_EV_Q2_PASS            (1u << 4)
#define MW_EV_Q2_FAIL            (1u << 5)
#define MW_EV_RMF_START          (1u << 6)
#define MW_EV_LC_ALLOWED         (1u << 7)    /* 5 s after the intervention started */
#define MW_EV_LC_APPROVED        (1u << 8)
#define MW_EV_LC_REJECT_REAR     (1u << 9)    /* would make the vehicle behind brake > 3.7 m/s^2 */
#define MW_EV_LC_REJECT_LAT      (1u << 10)   /* would add > 1 m/s^2 lateral acceleration */
#define MW_EV_LC_REJECT_EARLY    (1u << 11)   /* asked for inside the first 5 s */
#define MW_EV_AI_DEMOTED         (1u << 12)
#define MW_EV_AI_RESTORED        (1u << 13)
#define MW_EV_AI_STALE           (1u << 14)
#define MW_EV_AI_GONE            (1u << 15)   /* io_close_ocb(): rescue_aid died */
#define MW_EV_DRIVER_STALE       (1u << 16)
#define MW_EV_HANDBACK           (1u << 17)
#define MW_EV_STOPPED            (1u << 18)
#define MW_EV_AEB                (1u << 19)
#define MW_EV_PROP_REJECTED      (1u << 20)   /* a proposal failed validation */

/* ---- Counters (mw_status_t.counters index) ---- */
#define MW_CNT_Q_ASKED           0u
#define MW_CNT_Q_PASSED          1u
#define MW_CNT_Q_FAILED          2u
#define MW_CNT_TAKEOVERS         3u
#define MW_CNT_HANDBACKS         4u
#define MW_CNT_AI_DEMOTIONS      5u
#define MW_CNT_LC_REJECTS        6u
#define MW_CNT_PROP_REJECTS      7u
#define MW_CNT_N                 8u

/* ---- Driver proposal: driver_detd -> arbiterd (MW_DCMD_STEER_DRIVER) ---- */
#define MW_DRV_F_INPUT_VALID     (1u << 0)
#define MW_DRV_F_SCORE_VALID     (1u << 1)
#define MW_DRV_F_EYES_OPEN       (1u << 2)    /* host webcam check, feeds the twin's "today's checks" */
#define MW_DRV_F_FACE_SEEN       (1u << 3)
#define MW_DRV_F_SRC_PHONE       (1u << 8)
#define MW_DRV_F_SRC_MOUSE       (1u << 9)
#define MW_DRV_F_SRC_REPLAY      (1u << 10)
#define MW_DRV_F_SRC_SYNTH       (1u << 11)   /* scripted crisis pattern: always labelled on screen */
#define MW_DRV_F_KNOWN           0x0F0Fu

typedef struct mw_driver_prop {
    mw_hdr_t hdr;
    int32_t  hand_wheel_mrad;
    int32_t  hand_wheel_rate_mrad_s;   /* filtered by driver_detd */
    int32_t  accel_pedal_pm;
    int32_t  brake_pedal_pm;
    int32_t  mind_score_pm;            /* advisory and untrusted: can only trigger a question */
    uint32_t flags;                    /* MW_DRV_F_* */
    uint32_t sample_age_ms;            /* age of the newest host sample when sent */
    uint32_t host_seq;                 /* host input sequence number */
} mw_driver_prop_t;

/* ---- Rescue proposal: rescue_aid -> arbiterd (MW_DCMD_STEER_RESCUE) ---- */
#define MW_RSC_F_VALID           (1u << 0)
#define MW_RSC_F_REQ_LC          (1u << 1)    /* asks for a lane change to target_lane */
#define MW_RSC_F_REQ_STOP        (1u << 2)
#define MW_RSC_F_KNOWN           0x7u

#define MW_LANE_SHOULDER         (-1)         /* target stop area right of lane 0 */
#define MW_PRED_N                3u
#define MW_PRED_H0_MS            100u
#define MW_PRED_H1_MS            250u
#define MW_PRED_H2_MS            500u

typedef struct mw_rescue_prop {
    mw_hdr_t hdr;
    uint32_t plan_seq;
    uint32_t state_tick;               /* plant tick the plan was computed from */
    int32_t  road_wheel_urad;
    int32_t  accel_mm_s2;              /* negative = braking */
    int32_t  target_lane;              /* MW_LANE_SHOULDER or 0..n_lanes-1 */
    uint32_t flags;                    /* MW_RSC_F_* */
    int32_t  pred_d_mm[MW_PRED_N];     /* predicted lateral position at the horizons */
    int32_t  pred_sigma_mm[MW_PRED_N]; /* 1-sigma of each prediction */
} mw_rescue_prop_t;

/* ---- Actuator command: arbiterd -> plantd (MW_DCMD_RACK_ACTUATE) ---- */
#define MW_BODY_HAZARDS          (1u << 0)
#define MW_BODY_HORN             (1u << 1)
#define MW_BODY_ECALL            (1u << 2)
#define MW_BODY_UNLOCK           (1u << 3)    /* MINDWIRE's own step; R79 does not require it */
#define MW_BODY_BRAKE_LIGHTS     (1u << 4)
#define MW_BODY_PARK             (1u << 5)

typedef struct mw_actuate {
    mw_hdr_t hdr;
    uint32_t arbiter_tick;
    uint32_t authority;                /* MW_AUTH_* that produced this command */
    int32_t  road_wheel_urad;          /* MINDWIRE car */
    int32_t  accel_mm_s2;              /* MINDWIRE car, negative = braking */
    uint32_t body;                     /* MW_BODY_* */
    uint32_t twin_flags;               /* MW_DRV_F_* copied from the driver, for the twin's checks */
    int32_t  twin_hand_wheel_mrad;     /* raw driver input for the twin (red) car */
    int32_t  twin_accel_pedal_pm;
} mw_actuate_t;

/* ---- World state published by plantd (shared memory, seqlock in mw_shm.h) ----
 * Road frame: s along the road, d lateral (+ left). d = 0 is the centre of
 * lane 0 (rightmost travel lane); lane i centre is at i * lane_width_mm;
 * the shoulder centre is at -(lane_width_mm + shoulder_width_mm) / 2. */
#define MW_VEH_S_HAZARDS         (1u << 0)
#define MW_VEH_S_STOPPED         (1u << 1)
#define MW_VEH_S_ON_SHOULDER     (1u << 2)
#define MW_VEH_S_CRASHED         (1u << 3)
#define MW_VEH_S_UNLOCKED        (1u << 4)
#define MW_VEH_S_ECALL_SENT      (1u << 5)
#define MW_VEH_S_PARKED          (1u << 6)

typedef struct mw_vehicle {
    int64_t  s_mm;
    int32_t  d_mm;
    int32_t  heading_urad;             /* relative to the road tangent */
    int32_t  speed_mm_s;
    int32_t  accel_mm_s2;              /* measured longitudinal */
    int32_t  lat_accel_mm_s2;          /* measured lateral */
    int32_t  yaw_rate_urad_s;
    int32_t  road_wheel_urad;          /* applied */
    int32_t  hand_wheel_mrad;          /* driver's wheel as received */
    uint32_t status;                   /* MW_VEH_S_* */
    uint32_t _pad0;
} mw_vehicle_t;

#define MW_CURV_N                6u    /* curvature at the ego and 5 preview points */
#define MW_CURV_T0_MS            0u
#define MW_CURV_T1_MS            500u
#define MW_CURV_T2_MS            1000u
#define MW_CURV_T3_MS            1500u
#define MW_CURV_T4_MS            2000u
#define MW_CURV_T5_MS            3000u

typedef struct mw_road {
    int32_t  lane_width_mm;
    int32_t  shoulder_width_mm;
    int32_t  n_lanes;                  /* travel lanes; lane 0 is the rightmost */
    int32_t  shoulder_ok_mm;           /* usable shoulder length ahead; 0 = none */
    int32_t  curv_upm[MW_CURV_N];      /* at MW_CURV_T0_MS .. MW_CURV_T5_MS ahead */
    int32_t  speed_limit_mm_s;
    int32_t  _pad0;
} mw_road_t;

#define MW_TGT_CAR               1u
#define MW_TGT_TRUCK             2u
#define MW_MAX_TARGETS           8u

typedef struct mw_target {
    int64_t  s_mm;
    int32_t  d_mm;
    int32_t  speed_mm_s;
    int32_t  length_mm;
    int32_t  width_mm;
    uint32_t kind;                     /* MW_TGT_* */
    uint32_t id;
} mw_target_t;

typedef struct mw_plant_state {
    uint64_t     t_ns;                 /* simulation time */
    uint32_t     tick;                 /* plant 1 kHz tick counter */
    uint32_t     scenario;
    mw_vehicle_t ego;                  /* MINDWIRE car */
    mw_vehicle_t twin;                 /* red car using today's checks */
    mw_road_t    road;                 /* at the ego position */
    uint32_t     n_targets;
    uint32_t     _pad0;
    mw_target_t  targets[MW_MAX_TARGETS];
} mw_plant_state_t;

/* ---- Arbiter status (shared memory, read by telemetryd) ---- */
typedef struct mw_status {
    uint64_t t_ns;
    uint32_t tick;
    uint32_t phase;                    /* MW_PH_* */
    uint32_t authority;                /* MW_AUTH_* */
    uint32_t cue;                      /* MW_CUE_* */
    uint32_t hmi;                      /* MW_HMI_* */
    uint32_t events;                   /* MW_EV_* raised since the last publish */
    int32_t  mind_score_pm;
    int32_t  ai_trust_pm;
    uint32_t lc_countdown_ms;          /* time until a lane change is allowed */
    uint32_t q_elapsed_ms;
    int32_t  cmd_road_wheel_urad;
    int32_t  cmd_accel_mm_s2;
    int32_t  rear_decel_req_mm_s2;     /* for the candidate lane change */
    int32_t  lc_lat_accel_mm_s2;
    uint32_t counters[MW_CNT_N];
    uint32_t driver_age_ms;
    uint32_t rescue_age_ms;
    uint32_t rescue_pid;
    uint32_t driver_pid;
    uint64_t tick_gap_worst_ns;        /* signed ClockCycles() deltas, worst consecutive gap */
    uint64_t tick_gap_p99_ns;
    uint64_t ticks_total;
    uint64_t ticks_late;               /* gap > 2 ms */
} mw_status_t;

/* ---- Shared-memory grant: plantd -> client (MW_DCMD_PLANT_SHM) ----
 * plantd creates the handle with SHM_CREATE_HANDLE_OPT_NOFD for the caller's
 * PID; the client maps it with mmap_handle_pid(..., creator_pid, 0). */
#define MW_SHM_KIND_PLANT        1u
#define MW_SHM_KIND_STATUS       2u

typedef struct mw_shm_grant {
    uint64_t handle;                   /* shm_handle_t, valid for one client PID */
    uint32_t creator_pid;
    uint32_t size;                     /* bytes to map */
    uint32_t kind;                     /* request: MW_SHM_KIND_* */
    uint32_t _pad0;
} mw_shm_grant_t;

/* ---- Evidence record (hash-chained, signed; /dev/mindwire/evidence) ----
 * hash = SHA-512 over the record with hash[] and sig[] zeroed;
 * sig  = Ed25519 over hash. Crypto lives outside the proven core. */
#define MW_EVIDENCE_MAGIC        0x5645574Du  /* "MWEV" little-endian */
#define MW_EVIDENCE_VERSION      1u
#define MW_EVIDENCE_NV           8u

typedef struct mw_evidence {
    uint32_t magic;
    uint32_t version;
    uint64_t index;
    uint64_t t_ns;
    uint32_t tick;
    uint32_t event;                    /* bit index of one MW_EV_* flag */
    int32_t  v[MW_EVIDENCE_NV];        /* event-specific values (see ARCHITECTURE.md §9) */
    uint8_t  prev_hash[64];
    uint8_t  hash[64];
    uint8_t  sig[64];
} mw_evidence_t;

/* ---- Layout locks ---- */
_Static_assert(sizeof(mw_hdr_t) == 16u, "mw_hdr_t size");
_Static_assert(sizeof(mw_driver_prop_t) == 48u, "mw_driver_prop_t size");
_Static_assert(sizeof(mw_rescue_prop_t) == 64u, "mw_rescue_prop_t size");
_Static_assert(sizeof(mw_actuate_t) == 48u, "mw_actuate_t size");
_Static_assert(sizeof(mw_vehicle_t) == 48u, "mw_vehicle_t size");
_Static_assert(sizeof(mw_road_t) == 48u, "mw_road_t size");
_Static_assert(sizeof(mw_target_t) == 32u, "mw_target_t size");
_Static_assert(sizeof(mw_plant_state_t) == 424u, "mw_plant_state_t size");
_Static_assert(sizeof(mw_status_t) == 144u, "mw_status_t size");
_Static_assert(sizeof(mw_shm_grant_t) == 24u, "mw_shm_grant_t size");
_Static_assert(sizeof(mw_evidence_t) == 256u, "mw_evidence_t size");

#endif /* MW_WIRE_H */
