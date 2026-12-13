/* SPDX-License-Identifier: MIT
 * MINDWIRE: thin wrappers over Monocypher 4.0.3 SHA-512 / Ed25519, and the
 * evidence chain. See lib/mw_sha512.h. No cryptography is implemented here.
 */
#include <string.h>
#include "mw_sha512.h"

void mw_sha512_init(mw_sha512_t *c)
{
    crypto_sha512_init(&c->ctx);
}

void mw_sha512_update(mw_sha512_t *c, const void *data, size_t n)
{
    crypto_sha512_update(&c->ctx, (const uint8_t *)data, n);
}

void mw_sha512_final(mw_sha512_t *c, uint8_t out[64])
{
    crypto_sha512_final(&c->ctx, out);
}

void mw_sha512(const void *data, size_t n, uint8_t out[64])
{
    crypto_sha512(out, (const uint8_t *)data, n);
}

/* ---- Keys ---- */

void mw_evkey_from_seed(mw_evkey_t *k, uint8_t seed[MW_ED25519_SEED_LEN])
{
    crypto_ed25519_key_pair(k->sk, k->pk, seed);     /* wipes seed */
}

void mw_evkey_wipe(mw_evkey_t *k)
{
    crypto_wipe(k, sizeof *k);
}

/* ---- Evidence chain ---- */

void mw_evchain_init(mw_evchain_t *ch)
{
    memset(ch, 0, sizeof *ch);
    ch->key = NULL;
}

void mw_evchain_set_key(mw_evchain_t *ch, const mw_evkey_t *key)
{
    ch->key = key;
}

void mw_evidence_hash(const mw_evidence_t *e, uint8_t out[64])
{
    mw_evidence_t tmp = *e;
    memset(tmp.hash, 0, sizeof tmp.hash);
    memset(tmp.sig, 0, sizeof tmp.sig);
    mw_sha512(&tmp, sizeof tmp, out);
}

void mw_evidence_sign(mw_evidence_t *e, const mw_evkey_t *key)
{
    crypto_ed25519_sign(e->sig, key->sk, e->hash, sizeof e->hash);
}

int mw_evidence_sig_ok(const uint8_t hash[64], const uint8_t sig[64], const uint8_t pk[MW_ED25519_PK_LEN])
{
    return (crypto_ed25519_check(sig, pk, hash, 64u) == 0) ? 1 : 0;
}

void mw_evchain_append(mw_evchain_t *ch, mw_evidence_t *e, uint64_t t_ns, uint32_t tick,
                       uint32_t ev_bit, const int32_t v[8])
{
    memset(e, 0, sizeof *e);
    e->magic = MW_EVIDENCE_MAGIC;
    e->version = MW_EVIDENCE_VERSION;
    e->index = ch->next_index++;
    e->t_ns = t_ns;
    e->tick = tick;
    e->event = ev_bit;
    memcpy(e->v, v, sizeof e->v);
    memcpy(e->prev_hash, ch->last_hash, sizeof e->prev_hash);
    mw_evidence_hash(e, e->hash);
    if (ch->key != NULL) {
        mw_evidence_sign(e, ch->key);
    }
    memcpy(ch->last_hash, e->hash, sizeof ch->last_hash);
}

int mw_evidence_verify(const mw_evidence_t *e, const uint8_t prev_hash[64])
{
    uint8_t h[64];
    mw_evidence_hash(e, h);
    return (memcmp(h, e->hash, 64u) == 0 && memcmp(prev_hash, e->prev_hash, 64u) == 0 &&
            e->magic == MW_EVIDENCE_MAGIC && e->version == MW_EVIDENCE_VERSION) ? 1 : 0;
}

int mw_evidence_verify_signed(const mw_evidence_t *e, const uint8_t prev_hash[64],
                              const uint8_t pk[MW_ED25519_PK_LEN])
{
    return (mw_evidence_verify(e, prev_hash) == 1 && mw_evidence_sig_ok(e->hash, e->sig, pk) == 1) ? 1 : 0;
}

/* ---- Hex ---- */

void mw_hex(const uint8_t *bytes, size_t n, char *out)
{
    static const char hexd[] = "0123456789abcdef";
    for (size_t i = 0u; i < n; i++) {
        out[2u * i] = hexd[bytes[i] >> 4];
        out[2u * i + 1u] = hexd[bytes[i] & 15u];
    }
    out[2u * n] = '\0';
}

static int nib(char h)
{
    return (h >= '0' && h <= '9') ? h - '0' : (h >= 'a' && h <= 'f') ? h - 'a' + 10
         : (h >= 'A' && h <= 'F') ? h - 'A' + 10 : -1;
}

int mw_unhex(const char *s, size_t slen, uint8_t *out, size_t n)
{
    if (s == NULL || slen != 2u * n) {
        return -1;
    }
    for (size_t i = 0u; i < n; i++) {
        const int hi = nib(s[2u * i]), lo = nib(s[2u * i + 1u]);
        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}
