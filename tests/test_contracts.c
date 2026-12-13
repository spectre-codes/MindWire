/* SPDX-License-Identifier: MIT
 * Contract check: every shared header compiles cleanly on the host (gcc) and
 * on QNX (qcc x86_64 and aarch64le) with -Wall -Wextra -Werror -Wpadded, the
 * wire layouts match, and the seqlock behaves (including a writer that never
 * finishes). Run: make host-test, or the QNX binary on the target.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "mw_units.h"
#include "mw_wire.h"
#include "mw_core.h"
#include "mw_weights_abi.h"
#include "mw_shm.h"
#ifdef __QNX__
#include "mw_qnx.h"
#endif

/* Offsets that other tracks rely on (bridge decoder, WASM build, Colab export). */
_Static_assert(offsetof(mw_plant_state_t, ego) == 16u, "ego offset");
_Static_assert(offsetof(mw_plant_state_t, twin) == 64u, "twin offset");
_Static_assert(offsetof(mw_plant_state_t, road) == 112u, "road offset");
_Static_assert(offsetof(mw_plant_state_t, targets) == 168u, "targets offset");
_Static_assert(offsetof(mw_status_t, counters) == 64u, "status counters offset");
_Static_assert(offsetof(mw_status_t, tick_gap_worst_ns) == 112u, "status timing offset");
_Static_assert(offsetof(mw_evidence_t, prev_hash) == 64u, "evidence chain offset");
_Static_assert(offsetof(mw_nn_model_t, train_id) == 48u, "nn train_id offset");
_Static_assert(offsetof(mw_shm_plant_t, s) == 8u, "shm payload offset");
_Static_assert(MW_DRV_F_KNOWN == 0x0F0Fu, "driver flag mask");
_Static_assert(MW_ROAD_WHEEL_STEP_MAX_URAD == 700, "road-wheel step per tick");

#ifdef __QNX__
/* devctl encodes the payload size in 14 bits. */
_Static_assert(sizeof(mw_status_t) < 0x4000u, "devctl payload too large");
_Static_assert((MW_DCMD_STEER_DRIVER & 0xFF) == 0x41, "devctl command byte");
#endif

static int check_seqlock(void)
{
    static mw_shm_plant_t shm;
    mw_plant_state_t copy;

    mw_seq_write_begin(&shm.seq);
    shm.s.tick = 42u;
    shm.s.ego.speed_mm_s = 30556;          /* 110 km/h */
    mw_seq_write_end(&shm.seq);
    if (mw_seq_read(&shm.seq, &copy, &shm.s, sizeof copy) != 1) {
        return 1;
    }
    if ((copy.tick != 42u) || (copy.ego.speed_mm_s != 30556)) {
        return 2;
    }

    /* A writer that died mid-update: the reader must give up, not hang. */
    mw_seq_write_begin(&shm.seq);
    if (mw_seq_read(&shm.seq, &copy, &shm.s, sizeof copy) != 0) {
        return 3;
    }
    mw_seq_write_end(&shm.seq);
    return 0;
}

int main(void)
{
    printf("mw_hdr_t          %zu\n", sizeof(mw_hdr_t));
    printf("mw_driver_prop_t  %zu\n", sizeof(mw_driver_prop_t));
    printf("mw_rescue_prop_t  %zu\n", sizeof(mw_rescue_prop_t));
    printf("mw_actuate_t      %zu\n", sizeof(mw_actuate_t));
    printf("mw_plant_state_t  %zu\n", sizeof(mw_plant_state_t));
    printf("mw_status_t       %zu\n", sizeof(mw_status_t));
    printf("mw_evidence_t     %zu\n", sizeof(mw_evidence_t));
    printf("mw_nn_model_t     %zu\n", sizeof(mw_nn_model_t));
    printf("mw_core_in_t      %zu\n", sizeof(mw_core_in_t));
    printf("mw_core_state_t   %zu\n", sizeof(mw_core_state_t));

    int rc = check_seqlock();
    if (rc != 0) {
        printf("seqlock check FAILED (%d)\n", rc);
        return 1;
    }
    printf("contracts OK (wire v%u)\n", (unsigned)MW_WIRE_VERSION);
    return 0;
}
