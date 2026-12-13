/* SPDX-License-Identifier: MIT
 * MINDWIRE: SHA-512 and Ed25519 for the evidence record, and the hash chain.
 *
 * All cryptography is Monocypher 4.0.3 (third_party/monocypher/, vendored
 * verbatim; crypto_sha512_* and crypto_ed25519_* from monocypher-ed25519.h).
 * This file only wraps it, so there is exactly one definition of what is
 * hashed and what is signed, shared by arbiterd, mw_hostsim and mw-verify:
 *
 *   hash = SHA-512 over the 256-byte mw_evidence_t with hash[] and sig[]
 *          zeroed (little-endian layout; prev_hash links the chain)
 *   sig  = Ed25519 (RFC 8032, pure, no context) over the 64 bytes of hash
 *
 * Signing the 64-byte hash, not the struct, keeps verification of an NDJSON
 * evidence line free of any struct-layout question. Crypto never runs in the
 * proven core or on the 1 kHz control thread.
 * Owner: Track A.
 */
#ifndef MW_SHA512_H
#define MW_SHA512_H

#include <stddef.h>
#include <stdint.h>
#include "mw_wire.h"
/* The vendored header is not ours: exempt only it from the -Wpadded layout
 * check (crypto_poly1305_ctx has tail padding). MINDWIRE structs keep it. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpadded"
#include "monocypher-ed25519.h"
#pragma GCC diagnostic pop

#define MW_ED25519_SEED_LEN   32u
#define MW_ED25519_PK_LEN     32u
#define MW_ED25519_SK_LEN     64u
#define MW_ED25519_SIG_LEN    64u

typedef struct mw_sha512 {
    crypto_sha512_ctx ctx;
} mw_sha512_t;

void mw_sha512_init(mw_sha512_t *c);
void mw_sha512_update(mw_sha512_t *c, const void *data, size_t n);
void mw_sha512_final(mw_sha512_t *c, uint8_t out[64]);
void mw_sha512(const void *data, size_t n, uint8_t out[64]);

/* Evidence signing key (Monocypher layout: sk = seed || public key). */
typedef struct mw_evkey {
    uint8_t sk[MW_ED25519_SK_LEN];
    uint8_t pk[MW_ED25519_PK_LEN];
} mw_evkey_t;

/* Derives the key pair from a 32-byte seed. The seed is wiped. */
void mw_evkey_from_seed(mw_evkey_t *k, uint8_t seed[MW_ED25519_SEED_LEN]);
/* Wipes the whole key (crypto_wipe: not optimised away). */
void mw_evkey_wipe(mw_evkey_t *k);

/* Evidence chain: hash over the record (see above); prev_hash links it. With a
 * key set, every appended record is also signed; without one sig[] is zero. */
typedef struct mw_evchain {
    uint64_t          next_index;
    uint8_t           last_hash[64];
    const mw_evkey_t *key;             /* not owned; NULL = unsigned */
} mw_evchain_t;

void mw_evchain_init(mw_evchain_t *ch);
void mw_evchain_set_key(mw_evchain_t *ch, const mw_evkey_t *key);
void mw_evchain_append(mw_evchain_t *ch, mw_evidence_t *e, uint64_t t_ns, uint32_t tick,
                       uint32_t ev_bit, const int32_t v[8]);

/* The record hash as defined above. */
void mw_evidence_hash(const mw_evidence_t *e, uint8_t out[64]);
/* sig = Ed25519(key, e->hash). */
void mw_evidence_sign(mw_evidence_t *e, const mw_evkey_t *key);
/* 1 if sig is a valid Ed25519 signature of the 64-byte hash under pk. */
int  mw_evidence_sig_ok(const uint8_t hash[64], const uint8_t sig[64], const uint8_t pk[MW_ED25519_PK_LEN]);
/* 1 if e->hash matches its contents and e->prev_hash matches prev_hash. */
int  mw_evidence_verify(const mw_evidence_t *e, const uint8_t prev_hash[64]);
/* mw_evidence_verify() and a valid signature under pk. */
int  mw_evidence_verify_signed(const mw_evidence_t *e, const uint8_t prev_hash[64],
                               const uint8_t pk[MW_ED25519_PK_LEN]);

/* Lowercase hex of n bytes into out (2n+1 bytes with the NUL). */
void mw_hex(const uint8_t *bytes, size_t n, char *out);
/* Exactly 2n hex digits (either case) into n bytes. 0 ok, -1 bad input. */
int  mw_unhex(const char *s, size_t slen, uint8_t *out, size_t n);

#endif /* MW_SHA512_H */
