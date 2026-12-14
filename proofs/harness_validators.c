/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 2(a), P8: mw_validate_driver_prop() / mw_validate_rescue_prop().
 * Each proposal lives in its own heap object of exactly sizeof(the struct), filled with arbitrary
 * bytes; n_lanes is any int32. --pointer-check/--bounds-check flag any read outside *p. Checked:
 *   P8a  the call reads only inside *p (pointer/bounds checks) and never writes it (byte compare)
 *   P8b  accepted (MW_OK) => every field inside its documented range (soundness, the contract)
 *   P8c  every field inside its range => accepted (completeness; the contract does not require it)
 *   P8d  NULL => MW_E_TYPE; the result is one of the documented return codes
 * The validators read no globals (by inspection of core/mw_core.c: they use only *p, n_lanes and
 * literals); CBMC would also report any out-of-object read through p.
 */
#include <stdlib.h>
#include <string.h>
#include "mw_proof.h"

static int in_rng(int32_t x, int32_t lo, int32_t hi)
{
    return (x >= lo) && (x <= hi);
}

static void check_driver(void)
{
    mw_driver_prop_t v;                                  /* arbitrary contents */
    mw_driver_prop_t *p = malloc(sizeof *p);
    mw_driver_prop_t copy;
    uint32_t src;
    int ranges;
    int32_t r;
    MWP_ASSUME(p != 0);
    *p = v;
    copy = *p;
    r = mw_validate_driver_prop(p);
    src = p->flags & (MW_DRV_F_SRC_PHONE | MW_DRV_F_SRC_MOUSE | MW_DRV_F_SRC_REPLAY | MW_DRV_F_SRC_SYNTH);
    ranges = (p->hdr.type == MW_MSG_DRIVER_PROP) && (p->hdr.version == MW_WIRE_VERSION) &&
             in_rng(p->hand_wheel_mrad, -MW_HAND_WHEEL_MAX_MRAD, MW_HAND_WHEEL_MAX_MRAD) &&
             in_rng(p->hand_wheel_rate_mrad_s, -MW_HW_RATE_MAX_MRAD_S, MW_HW_RATE_MAX_MRAD_S) &&
             in_rng(p->accel_pedal_pm, 0, MW_PM_MAX) && in_rng(p->brake_pedal_pm, 0, MW_PM_MAX) &&
             in_rng(p->mind_score_pm, 0, MW_PM_MAX) && ((p->flags & ~MW_DRV_F_KNOWN) == 0u) &&
             ((src == 0u) || (src == MW_DRV_F_SRC_PHONE) || (src == MW_DRV_F_SRC_MOUSE) ||
              (src == MW_DRV_F_SRC_REPLAY) || (src == MW_DRV_F_SRC_SYNTH));
    MWP_ASSERT(memcmp(&copy, p, sizeof copy) == 0, "P8a driver validator does not write its argument");
    MWP_ASSERT((r != MW_OK) || ranges, "P8b driver: accepted => type, version, every field in range, <= 1 source bit");
    MWP_ASSERT(!ranges || (r == MW_OK), "P8c driver: every field in range => accepted");
    MWP_ASSERT((r == MW_OK) || (r == MW_E_TYPE) || (r == MW_E_VERSION) || (r == MW_E_RANGE) || (r == MW_E_FLAGS),
               "P8d driver: result is a documented code");
    MWP_ASSERT(mw_validate_driver_prop(0) == MW_E_TYPE, "P8d driver: NULL => MW_E_TYPE");
    free(p);
}

static void check_rescue(void)
{
    mw_rescue_prop_t v;
    mw_rescue_prop_t *p = malloc(sizeof *p);
    mw_rescue_prop_t copy;
    int32_t n_lanes;
    int ranges;
    int lane_ok;
    int32_t r;
    uint32_t i;
    MWP_ASSUME(p != 0);
    *p = v;
    copy = *p;
    r = mw_validate_rescue_prop(p, n_lanes);
    lane_ok = (p->target_lane == MW_LANE_SHOULDER) ||
              ((n_lanes >= 1) && (n_lanes <= MWP_CORE_N_LANES_MAX) && (p->target_lane >= 0) && (p->target_lane < n_lanes));
    ranges = (p->hdr.type == MW_MSG_RESCUE_PROP) && (p->hdr.version == MW_WIRE_VERSION) &&
             in_rng(p->road_wheel_urad, -MW_ROAD_WHEEL_MAX_URAD, MW_ROAD_WHEEL_MAX_URAD) &&
             in_rng(p->accel_mm_s2, -MW_ACCEL_MAX_MM_S2, MW_ACCEL_MAX_MM_S2) &&
             ((p->flags & ~MW_RSC_F_KNOWN) == 0u) && lane_ok;
    for (i = 0u; i < MW_PRED_N; i++) {
        ranges = ranges && in_rng(p->pred_d_mm[i], -MW_LATERAL_MAX_MM, MW_LATERAL_MAX_MM) &&
                 in_rng(p->pred_sigma_mm[i], 0, MW_SIGMA_MAX_MM);
    }
    MWP_ASSERT(memcmp(&copy, p, sizeof copy) == 0, "P8a rescue validator does not write its argument");
    MWP_ASSERT((r != MW_OK) || ranges,
               "P8b rescue: accepted => type, version, every field in range, target lane shoulder or 0..n_lanes-1 (n_lanes 1..6)");
    MWP_ASSERT(!ranges || (r == MW_OK), "P8c rescue: every field in range => accepted");
    MWP_ASSERT((r == MW_OK) || (r == MW_E_TYPE) || (r == MW_E_VERSION) || (r == MW_E_RANGE) || (r == MW_E_FLAGS) ||
               (r == MW_E_LANE), "P8d rescue: result is a documented code");
    MWP_ASSERT(mw_validate_rescue_prop(0, n_lanes) == MW_E_TYPE, "P8d rescue: NULL => MW_E_TYPE");
    free(p);
}

/* The two exposed pure helpers, for every argument: no UB (flags), documented saturation. */
static void check_helpers(void)
{
    int64_t gap;
    int32_t vr, ve, v, rw, curv;
    const int32_t req = mw_rear_decel_required_mm_s2(gap, vr, ve);
    const int32_t lat = mw_lat_accel_mm_s2(v, rw, curv);
    MWP_ASSERT(req >= 0, "HLP1 rear decel requirement is never negative");
    MWP_ASSERT((gap >= (int64_t)MW_REAR_MIN_GAP_MM) || (req == INT32_MAX),
               "HLP2 a gap under MW_REAR_MIN_GAP_MM saturates to INT32_MAX (= reject)");
    MWP_ASSERT((rw != 0) || (curv != 0) || (lat == 0), "HLP3 no steering and a straight road: no lateral acceleration");
}

int main(void)
{
    check_driver();
    check_rescue();
    check_helpers();
    return 0;
}
