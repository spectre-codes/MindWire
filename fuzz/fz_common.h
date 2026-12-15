/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: shared helpers for the libFuzzer targets in fuzz/ (Track A). Not product code.
 * Every target is a plain LLVMFuzzerTestOneInput(); fuzz/standalone.c gives the same targets a main()
 * that replays files (reproducers, the coverage build, the stats pass), so a crash can be re-run with gcc.
 */
#ifndef FZ_COMMON_H
#define FZ_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A property the target states about the code under test. A failure is a finding: print, then abort so
 * libFuzzer saves the input as crash-<sha1>. */
#define FZ_CHECK(c, msg)                                                                              \
    do {                                                                                              \
        if (!(c)) {                                                                                   \
            fprintf(stderr, "FUZZ PROPERTY FAILED: %s (%s:%d)\n", (msg), __FILE__, __LINE__);         \
            abort();                                                                                  \
        }                                                                                             \
    } while (0)

/* Byte reader over the fuzz input. Every take is bounds-checked; 0 = not enough bytes left. */
typedef struct fz_rd {
    const uint8_t *p;
    size_t         n;
} fz_rd_t;

static inline int fz_take(fz_rd_t *r, void *out, size_t k)
{
    if (r->n < k) {
        return 0;
    }
    memcpy(out, r->p, k);
    r->p += k;
    r->n -= k;
    return 1;
}

static inline int fz_u8(fz_rd_t *r, uint8_t *v) { return fz_take(r, v, 1u); }

static inline int fz_u16(fz_rd_t *r, uint16_t *v)
{
    uint8_t b[2];
    if (!fz_take(r, b, 2u)) {
        return 0;
    }
    *v = (uint16_t)(b[0] | (b[1] << 8));
    return 1;
}

static inline int fz_u32(fz_rd_t *r, uint32_t *v)
{
    uint8_t b[4];
    if (!fz_take(r, b, 4u)) {
        return 0;
    }
    *v = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#endif /* FZ_COMMON_H */
