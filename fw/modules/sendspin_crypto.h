// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 9: Clean-Room Crypto Primitives & Noise KKpsk2 State Machine
// Freestanding C99 & C++ compatible (X25519, ChaCha20-Poly1305, SHA-256, HKDF, Noise_KKpsk2)

#ifndef SENDSPIN_CRYPTO_H
#define SENDSPIN_CRYPTO_H

#include <stdint.h>

static void ss_memzero(void *dst, uint32_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (uint32_t i = 0u; i < len; i++)
        p[i] = 0u;
}

static void ss_memcpy(void *dst, const void *src, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0u; i < len; i++)
        d[i] = s[i];
}

static int ss_ct_eq(const uint8_t *a, const uint8_t *b, uint32_t len)
{
    uint32_t diff = 0u;
    for (uint32_t i = 0u; i < len; i++)
        diff |= (uint32_t)(a[i] ^ b[i]);
    return (diff == 0u) ? 1 : 0;
}

static uint32_t ss_rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void ss_wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t ss_rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void ss_wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static inline uint32_t ss_rotr32(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static inline uint32_t ss_rotl32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

// -----------------------------------------------------------------------------
// SHA-256 & HMAC / HKDF-SHA256
// -----------------------------------------------------------------------------
typedef struct {
    uint32_t state[8];
    uint32_t count_lo;
    uint32_t count_hi;
    uint8_t  buf[64];
} ss_sha256_ctx_t;

static void ss_sha256_compress(ss_sha256_ctx_t *ctx, const uint8_t blk[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ss_rd32be(blk + i * 4);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ss_rotr32(w[i - 15], 7) ^ ss_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ss_rotr32(w[i - 2], 17) ^ ss_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1  = ss_rotr32(e, 6) ^ ss_rotr32(e, 11) ^ ss_rotr32(e, 25);
        uint32_t ch  = (e & f) ^ ((~e) & g);
        uint32_t t1  = h + S1 + ch + k[i] + w[i];
        uint32_t S0  = ss_rotr32(a, 2) ^ ss_rotr32(a, 13) ^ ss_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2  = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void ss_sha256_init(ss_sha256_ctx_t *ctx)
{
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->count_lo = 0u;
    ctx->count_hi = 0u;
}

static void ss_sha256_update(ss_sha256_ctx_t *ctx, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t buf_used = ctx->count_lo & 63u;
    uint32_t new_lo = ctx->count_lo + len;
    if (new_lo < ctx->count_lo)
        ctx->count_hi++;
    ctx->count_lo = new_lo;

    while (len > 0u) {
        uint32_t space = 64u - buf_used;
        uint32_t take  = (len < space) ? len : space;
        ss_memcpy(ctx->buf + buf_used, p, take);
        buf_used += take;
        p        += take;
        len      -= take;
        if (buf_used == 64u) {
            ss_sha256_compress(ctx, ctx->buf);
            buf_used = 0u;
        }
    }
}

static void ss_sha256_final(ss_sha256_ctx_t *ctx, uint8_t out[32])
{
    uint32_t bit_hi = (ctx->count_hi << 3) | (ctx->count_lo >> 29);
    uint32_t bit_lo = ctx->count_lo << 3;
    uint32_t idx    = ctx->count_lo & 63u;
    ctx->buf[idx++] = 0x80u;
    if (idx > 56u) {
        while (idx < 64u) ctx->buf[idx++] = 0u;
        ss_sha256_compress(ctx, ctx->buf);
        idx = 0u;
    }
    while (idx < 56u) ctx->buf[idx++] = 0u;
    ss_wr32be(ctx->buf + 56u, bit_hi);
    ss_wr32be(ctx->buf + 60u, bit_lo);
    ss_sha256_compress(ctx, ctx->buf);
    for (int i = 0; i < 8; i++)
        ss_wr32be(out + i * 4, ctx->state[i]);
}

static void ss_sha256(const void *data, uint32_t len, uint8_t out[32])
{
    ss_sha256_ctx_t ctx;
    ss_sha256_init(&ctx);
    if (len > 0u)
        ss_sha256_update(&ctx, data, len);
    ss_sha256_final(&ctx, out);
}

static void ss_hmac_sha256(const uint8_t *key, uint32_t key_len,
                           const uint8_t *msg, uint32_t msg_len,
                           uint8_t out[32])
{
    uint8_t kblk[64], ipad[64], opad[64], inner[32];
    ss_memzero(kblk, 64u);
    if (key_len > 64u)
        ss_sha256(key, key_len, kblk);
    else if (key_len > 0u)
        ss_memcpy(kblk, key, key_len);

    for (int i = 0; i < 64; i++) {
        ipad[i] = kblk[i] ^ 0x36u;
        opad[i] = kblk[i] ^ 0x5cu;
    }
    ss_sha256_ctx_t ctx;
    ss_sha256_init(&ctx);
    ss_sha256_update(&ctx, ipad, 64u);
    if (msg_len > 0u)
        ss_sha256_update(&ctx, msg, msg_len);
    ss_sha256_final(&ctx, inner);

    ss_sha256_init(&ctx);
    ss_sha256_update(&ctx, opad, 64u);
    ss_sha256_update(&ctx, inner, 32u);
    ss_sha256_final(&ctx, out);
}

static void ss_hkdf3(const uint8_t ck[32], const uint8_t *ikm, uint32_t ikm_len,
                     uint8_t out1[32], uint8_t out2[32], uint8_t out3[32])
{
    uint8_t temp_key[32];
    uint8_t buf[33];
    ss_hmac_sha256(ck, 32u, ikm, ikm_len, temp_key);

    buf[0] = 0x01u;
    ss_hmac_sha256(temp_key, 32u, buf, 1u, out1);

    if (out2) {
        ss_memcpy(buf, out1, 32u);
        buf[32] = 0x02u;
        ss_hmac_sha256(temp_key, 32u, buf, 33u, out2);
    }
    if (out3) {
        ss_memcpy(buf, out2, 32u);
        buf[32] = 0x03u;
        ss_hmac_sha256(temp_key, 32u, buf, 33u, out3);
    }
}

static void ss_hkdf2(const uint8_t ck[32], const uint8_t *ikm, uint32_t ikm_len,
                     uint8_t out1[32], uint8_t out2[32])
{
    ss_hkdf3(ck, ikm, ikm_len, out1, out2, 0);
}

// -----------------------------------------------------------------------------
// ChaCha20-Poly1305 AEAD (RFC 8439)
// -----------------------------------------------------------------------------
#define SS_CHACHA_QR(a, b, c, d) do { \
    a += b; d ^= a; d = ss_rotl32(d, 16); \
    c += d; b ^= c; b = ss_rotl32(b, 12); \
    a += b; d ^= a; d = ss_rotl32(d, 8);  \
    c += d; b ^= c; b = ss_rotl32(b, 7);  \
} while (0)

static void ss_chacha20_block(const uint8_t key[32], uint32_t counter,
                              const uint8_t nonce[12], uint8_t out[64])
{
    uint32_t st[16], x[16];
    st[0]  = 0x61707865u;
    st[1]  = 0x3320646eu;
    st[2]  = 0x79622d32u;
    st[3]  = 0x6b206574u;
    for (int i = 0; i < 8; i++)
        st[4 + i] = ss_rd32le(key + i * 4);
    st[12] = counter;
    st[13] = ss_rd32le(nonce + 0);
    st[14] = ss_rd32le(nonce + 4);
    st[15] = ss_rd32le(nonce + 8);

    for (int i = 0; i < 16; i++)
        x[i] = st[i];
    for (int r = 0; r < 10; r++) {
        SS_CHACHA_QR(x[0], x[4], x[8],  x[12]);
        SS_CHACHA_QR(x[1], x[5], x[9],  x[13]);
        SS_CHACHA_QR(x[2], x[6], x[10], x[14]);
        SS_CHACHA_QR(x[3], x[7], x[11], x[15]);
        SS_CHACHA_QR(x[0], x[5], x[10], x[15]);
        SS_CHACHA_QR(x[1], x[6], x[11], x[12]);
        SS_CHACHA_QR(x[2], x[7], x[8],  x[13]);
        SS_CHACHA_QR(x[3], x[4], x[9],  x[14]);
    }
    for (int i = 0; i < 16; i++)
        ss_wr32le(out + i * 4, x[i] + st[i]);
}

static void ss_chacha20_xor(const uint8_t key[32], uint32_t counter,
                            const uint8_t nonce[12], const uint8_t *in,
                            uint8_t *out, uint32_t len)
{
    uint8_t ks[64];
    uint32_t pos = 0u;
    while (pos < len) {
        ss_chacha20_block(key, counter++, nonce, ks);
        uint32_t take = len - pos;
        if (take > 64u) take = 64u;
        for (uint32_t i = 0u; i < take; i++)
            out[pos + i] = in[pos + i] ^ ks[i];
        pos += take;
    }
}

typedef struct {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t  buf[16];
    uint32_t leftover;
} ss_poly1305_t;

static void ss_poly1305_init(ss_poly1305_t *st, const uint8_t key[32])
{
    st->r[0] = (ss_rd32le(key + 0))       & 0x3ffffffu;
    st->r[1] = (ss_rd32le(key + 3) >> 2)  & 0x3ffff03u;
    st->r[2] = (ss_rd32le(key + 6) >> 4)  & 0x3ffc0ffu;
    st->r[3] = (ss_rd32le(key + 9) >> 6)  & 0x3f03fffu;
    st->r[4] = (ss_rd32le(key + 12) >> 8) & 0x00fffffu;
    for (int i = 0; i < 5; i++) st->h[i] = 0u;
    for (int i = 0; i < 4; i++) st->pad[i] = ss_rd32le(key + 16 + i * 4);
    st->leftover = 0u;
}

static void ss_poly1305_blocks(ss_poly1305_t *st, const uint8_t *m, uint32_t bytes, uint32_t hibit)
{
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t s1 = r1 * 5u, s2 = r2 * 5u, s3 = r3 * 5u, s4 = r4 * 5u;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];

    while (bytes >= 16u) {
        h0 += (ss_rd32le(m + 0))       & 0x3ffffffu;
        h1 += (ss_rd32le(m + 3) >> 2)  & 0x3ffffffu;
        h2 += (ss_rd32le(m + 6) >> 4)  & 0x3ffffffu;
        h3 += (ss_rd32le(m + 9) >> 6)  & 0x3ffffffu;
        h4 += (ss_rd32le(m + 12) >> 8) | hibit;

        uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 +
                      (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 +
                      (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 +
                      (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 +
                      (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 +
                      (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

        uint32_t c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu;
        d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu;
        d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu;
        d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu;
        d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu;
        h0 += c * 5u; c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

        m     += 16u;
        bytes -= 16u;
    }
    st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static void ss_poly1305_update(ss_poly1305_t *st, const uint8_t *m, uint32_t bytes)
{
    if (st->leftover > 0u) {
        uint32_t want = 16u - st->leftover;
        if (want > bytes) want = bytes;
        ss_memcpy(st->buf + st->leftover, m, want);
        st->leftover += want;
        m            += want;
        bytes        -= want;
        if (st->leftover < 16u) return;
        ss_poly1305_blocks(st, st->buf, 16u, 1u << 24);
        st->leftover = 0u;
    }
    if (bytes >= 16u) {
        uint32_t full = bytes & ~15u;
        ss_poly1305_blocks(st, m, full, 1u << 24);
        m     += full;
        bytes -= full;
    }
    if (bytes > 0u) {
        ss_memcpy(st->buf, m, bytes);
        st->leftover = bytes;
    }
}

static void ss_poly1305_final(ss_poly1305_t *st, uint8_t mac[16])
{
    if (st->leftover > 0u) {
        uint32_t i = st->leftover;
        st->buf[i++] = 1u;
        while (i < 16u) st->buf[i++] = 0u;
        ss_poly1305_blocks(st, st->buf, 16u, 0u);
    }

    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t c;
    c = h1 >> 26; h1 &= 0x3ffffffu; h2 += c;
    c = h2 >> 26; h2 &= 0x3ffffffu; h3 += c;
    c = h3 >> 26; h3 &= 0x3ffffffu; h4 += c;
    c = h4 >> 26; h4 &= 0x3ffffffu; h0 += c * 5u;
    c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

    uint32_t g0 = h0 + 5u; c = g0 >> 26; g0 &= 0x3ffffffu;
    uint32_t g1 = h1 + c;  c = g1 >> 26; g1 &= 0x3ffffffu;
    uint32_t g2 = h2 + c;  c = g2 >> 26; g2 &= 0x3ffffffu;
    uint32_t g3 = h3 + c;  c = g3 >> 26; g3 &= 0x3ffffffu;
    uint32_t g4 = h4 + c - (1u << 26);

    uint32_t mask = (g4 >> 31) - 1u;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2; h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;

    uint32_t f0 = ((h0)       | (h1 << 26)) & 0xffffffffu;
    uint32_t f1 = ((h1 >> 6)  | (h2 << 20)) & 0xffffffffu;
    uint32_t f2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffu;
    uint32_t f3 = ((h3 >> 18) | (h4 << 8))  & 0xffffffffu;

    uint64_t f;
    f = (uint64_t)f0 + st->pad[0]; f0 = (uint32_t)f;
    f = (uint64_t)f1 + st->pad[1] + (f >> 32); f1 = (uint32_t)f;
    f = (uint64_t)f2 + st->pad[2] + (f >> 32); f2 = (uint32_t)f;
    f = (uint64_t)f3 + st->pad[3] + (f >> 32); f3 = (uint32_t)f;

    ss_wr32le(mac + 0, f0);
    ss_wr32le(mac + 4, f1);
    ss_wr32le(mac + 8, f2);
    ss_wr32le(mac + 12, f3);
}

static void ss_aead_mac(const uint8_t key[32], const uint8_t nonce[12],
                        const uint8_t *aad, uint32_t aad_len,
                        const uint8_t *ct, uint32_t ct_len,
                        uint8_t tag_out[16])
{
    static const uint8_t zeros[16] = {0};
    uint8_t blk0[64], lens[16];
    ss_chacha20_block(key, 0u, nonce, blk0);

    ss_poly1305_t p;
    ss_poly1305_init(&p, blk0);
    if (aad_len > 0u) {
        ss_poly1305_update(&p, aad, aad_len);
        uint32_t pad = (16u - (aad_len & 15u)) & 15u;
        if (pad) ss_poly1305_update(&p, zeros, pad);
    }
    if (ct_len > 0u) {
        ss_poly1305_update(&p, ct, ct_len);
        uint32_t pad = (16u - (ct_len & 15u)) & 15u;
        if (pad) ss_poly1305_update(&p, zeros, pad);
    }
    ss_wr32le(lens + 0, aad_len); ss_wr32le(lens + 4, 0u);
    ss_wr32le(lens + 8, ct_len);  ss_wr32le(lens + 12, 0u);
    ss_poly1305_update(&p, lens, 16u);
    ss_poly1305_final(&p, tag_out);
}

static void ss_aead_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                            const uint8_t *aad, uint32_t aad_len,
                            const uint8_t *pt, uint32_t pt_len,
                            uint8_t *ct_out)
{
    if (pt_len > 0u)
        ss_chacha20_xor(key, 1u, nonce, pt, ct_out, pt_len);
    ss_aead_mac(key, nonce, aad, aad_len, ct_out, pt_len, ct_out + pt_len);
}

static int ss_aead_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                           const uint8_t *aad, uint32_t aad_len,
                           const uint8_t *ct, uint32_t ct_len,
                           uint8_t *pt_out)
{
    if (ct_len < 16u)
        return -1;
    uint32_t pay_len = ct_len - 16u;
    uint8_t exp_tag[16];
    ss_aead_mac(key, nonce, aad, aad_len, ct, pay_len, exp_tag);
    if (!ss_ct_eq(exp_tag, ct + pay_len, 16u))
        return -1;
    if (pay_len > 0u)
        ss_chacha20_xor(key, 1u, nonce, ct, pt_out, pay_len);
    return 0;
}

static void ss_noise_nonce(uint64_t n, uint8_t nonce[12])
{
    nonce[0] = 0u; nonce[1] = 0u; nonce[2] = 0u; nonce[3] = 0u;
    ss_wr32le(nonce + 4, (uint32_t)(n & 0xFFFFFFFFu));
    ss_wr32le(nonce + 8, (uint32_t)(n >> 32));
}

// -----------------------------------------------------------------------------
// X25519 Scalar Multiplication (RFC 7748) — 16 x int32_t Radix-16 Field
// -----------------------------------------------------------------------------
typedef int32_t ss_gf[16];

static void ss_gf_set(ss_gf r, const ss_gf a)
{
    for (int i = 0; i < 16; i++) r[i] = a[i];
}

static void ss_gf_add(ss_gf o, const ss_gf a, const ss_gf b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] + b[i];
}

static void ss_gf_sub(ss_gf o, const ss_gf a, const ss_gf b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] - b[i];
}

static void ss_gf_car25519(ss_gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += 65536;
        int32_t c = o[i] >> 16;
        o[(i + 1) & 15] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

static void ss_gf_sel(ss_gf p, ss_gf q, int b)
{
    int32_t c = ~(b - 1);
    for (int i = 0; i < 16; i++) {
        int32_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void ss_gf_mul(ss_gf o, const ss_gf a, const ss_gf b)
{
    int64_t c[16];
    for (int k = 0; k < 15; k++) {
        int64_t lo = 0, hi = 0;
        for (int i = 0; i <= k; i++)
            lo += (int64_t)a[i] * (int64_t)b[k - i];
        for (int i = k + 1; i < 16; i++)
            hi += (int64_t)a[i] * (int64_t)b[k + 16 - i];
        c[k] = lo + 38 * hi;
    }
    int64_t last = 0;
    for (int i = 0; i < 16; i++)
        last += (int64_t)a[i] * (int64_t)b[15 - i];
    c[15] = last;

    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 16; i++) {
            c[i] += 65536LL;
            int64_t cr = c[i] >> 16;
            c[(i + 1) & 15] += cr - 1 + 37 * (cr - 1) * (i == 15);
            c[i] -= cr * 65536LL;
        }
    }
    for (int i = 0; i < 16; i++) o[i] = (int32_t)c[i];
}

static void ss_gf_sq(ss_gf o, const ss_gf a)
{
    int64_t c[16];
    for (int k = 0; k < 15; k++) {
        int64_t lo = 0, hi = 0;
        for (int i = 0; 2 * i < k; i++)
            lo += (int64_t)a[i] * (int64_t)a[k - i];
        lo *= 2LL;
        if ((k & 1) == 0) {
            int64_t m = a[k >> 1];
            lo += m * m;
        }
        int end = k + 16;
        for (int i = k + 1; 2 * i < end; i++)
            hi += (int64_t)a[i] * (int64_t)a[end - i];
        hi *= 2LL;
        if ((end & 1) == 0) {
            int64_t m = a[end >> 1];
            hi += m * m;
        }
        c[k] = lo + 38 * hi;
    }
    int64_t last = 0;
    for (int i = 0; i < 8; i++)
        last += (int64_t)a[i] * (int64_t)a[15 - i];
    c[15] = last * 2LL;

    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 16; i++) {
            c[i] += 65536LL;
            int64_t cr = c[i] >> 16;
            c[(i + 1) & 15] += cr - 1 + 37 * (cr - 1) * (i == 15);
            c[i] -= cr * 65536LL;
        }
    }
    for (int i = 0; i < 16; i++) o[i] = (int32_t)c[i];
}

static void ss_gf_mul_121665(ss_gf o, const ss_gf a)
{
    int64_t c[16];
    c[0] = 0xDB41LL * (int64_t)a[0] + 38LL * (int64_t)a[15];
    for (int k = 1; k < 16; k++)
        c[k] = 0xDB41LL * (int64_t)a[k] + (int64_t)a[k - 1];
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 16; i++) {
            c[i] += 65536LL;
            int64_t cr = c[i] >> 16;
            c[(i + 1) & 15] += cr - 1 + 37 * (cr - 1) * (i == 15);
            c[i] -= cr * 65536LL;
        }
    }
    for (int i = 0; i < 16; i++) o[i] = (int32_t)c[i];
}

static void ss_gf_inv(ss_gf o, const ss_gf i)
{
    ss_gf c;
    ss_gf_set(c, i);
    for (int a = 253; a >= 0; a--) {
        ss_gf_sq(c, c);
        if (a != 2 && a != 4)
            ss_gf_mul(c, c, i);
    }
    ss_gf_set(o, c);
}

static void ss_gf_unpack(ss_gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; i++)
        o[i] = (int32_t)n[2 * i] + ((int32_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void ss_gf_pack(uint8_t o[32], const ss_gf n)
{
    ss_gf m, t;
    ss_gf_set(t, n);
    ss_gf_car25519(t);
    ss_gf_car25519(t);
    ss_gf_car25519(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        ss_gf_sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i]     = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void ss_x25519(uint8_t q[32], const uint8_t n[32], const uint8_t p[32])
{
    uint8_t z[32];
    for (int i = 0; i < 32; i++) z[i] = n[i];
    z[0]  &= 248u;
    z[31] &= 127u;
    z[31] |= 64u;

    ss_gf x, a, b, c, d, e, f;
    ss_gf_unpack(x, p);
    for (int i = 0; i < 16; i++) {
        a[i] = 0; b[i] = x[i]; c[i] = 0; d[i] = 0;
    }
    a[0] = 1;
    d[0] = 1;
    for (int i = 254; i >= 0; i--) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        ss_gf_sel(a, b, r);
        ss_gf_sel(c, d, r);
        ss_gf_add(e, a, c);
        ss_gf_sub(a, a, c);
        ss_gf_add(c, b, d);
        ss_gf_sub(b, b, d);
        ss_gf_sq(d, e);
        ss_gf_sq(f, a);
        ss_gf_mul(a, c, a);
        ss_gf_mul(c, b, e);
        ss_gf_add(e, a, c);
        ss_gf_sub(a, a, c);
        ss_gf_sq(b, a);
        ss_gf_sub(c, d, f);
        ss_gf_mul_121665(a, c);
        ss_gf_add(a, a, d);
        ss_gf_mul(c, c, a);
        ss_gf_mul(a, d, f);
        ss_gf_mul(d, b, x);
        ss_gf_sq(b, e);
        ss_gf_sel(a, b, r);
        ss_gf_sel(c, d, r);
    }
    ss_gf_inv(c, c);
    ss_gf_mul(a, a, c);
    ss_gf_pack(q, a);
}

static void ss_x25519_base(uint8_t q[32], const uint8_t n[32])
{
    static const uint8_t basepoint[32] = {9u};
    ss_x25519(q, n, basepoint);
}

// -----------------------------------------------------------------------------
// Noise_KKpsk2_25519_ChaChaPoly_SHA256 State Machine
// -----------------------------------------------------------------------------
typedef struct {
    int      initiator;
    int      hs_done;
    int      has_key;
    uint8_t  h[32];
    uint8_t  ck[32];
    uint8_t  k[32];
    uint64_t n;
    uint8_t  s_priv[32];
    uint8_t  s_pub[32];
    uint8_t  rs_pub[32];
    uint8_t  e_priv[32];
    uint8_t  e_pub[32];
    uint8_t  re_pub[32];
    uint8_t  psk[32];
    uint8_t  tx_key[32];
    uint8_t  rx_key[32];
    uint64_t tx_nonce;
    uint64_t rx_nonce;
} ss_noise_state_t;

static void ss_noise_mix_hash(ss_noise_state_t *st, const uint8_t *data, uint32_t len)
{
    ss_sha256_ctx_t ctx;
    ss_sha256_init(&ctx);
    ss_sha256_update(&ctx, st->h, 32u);
    if (len > 0u)
        ss_sha256_update(&ctx, data, len);
    ss_sha256_final(&ctx, st->h);
}

static void ss_noise_mix_key(ss_noise_state_t *st, const uint8_t *ikm, uint32_t len)
{
    uint8_t new_ck[32];
    ss_hkdf2(st->ck, ikm, len, new_ck, st->k);
    ss_memcpy(st->ck, new_ck, 32u);
    st->n       = 0u;
    st->has_key = 1;
}

static void ss_noise_mix_key_and_hash(ss_noise_state_t *st, const uint8_t *ikm, uint32_t len)
{
    uint8_t new_ck[32], temp_h[32];
    ss_hkdf3(st->ck, ikm, len, new_ck, temp_h, st->k);
    ss_memcpy(st->ck, new_ck, 32u);
    ss_noise_mix_hash(st, temp_h, 32u);
    st->n       = 0u;
    st->has_key = 1;
}

static void ss_noise_encrypt_and_hash(ss_noise_state_t *st, const uint8_t *pt, uint32_t pt_len,
                                      uint8_t *ct_out, uint32_t *ct_len_out)
{
    if (st->has_key) {
        uint8_t nonce[12];
        ss_noise_nonce(st->n++, nonce);
        ss_aead_encrypt(st->k, nonce, st->h, 32u, pt, pt_len, ct_out);
        *ct_len_out = pt_len + 16u;
    } else {
        if (pt_len > 0u)
            ss_memcpy(ct_out, pt, pt_len);
        *ct_len_out = pt_len;
    }
    ss_noise_mix_hash(st, ct_out, *ct_len_out);
}

static int ss_noise_decrypt_and_hash(ss_noise_state_t *st, const uint8_t *ct, uint32_t ct_len,
                                     uint8_t *pt_out, uint32_t *pt_len_out)
{
    if (st->has_key) {
        if (ct_len < 16u)
            return -1;
        uint8_t nonce[12];
        ss_noise_nonce(st->n++, nonce);
        if (ss_aead_decrypt(st->k, nonce, st->h, 32u, ct, ct_len, pt_out) != 0)
            return -1;
        *pt_len_out = ct_len - 16u;
    } else {
        if (ct_len > 0u)
            ss_memcpy(pt_out, ct, ct_len);
        *pt_len_out = ct_len;
    }
    ss_noise_mix_hash(st, ct, ct_len);
    return 0;
}

static void ss_noise_split(ss_noise_state_t *st)
{
    uint8_t c1[32], c2[32];
    ss_hkdf2(st->ck, 0, 0u, c1, c2);
    if (st->initiator) {
        ss_memcpy(st->tx_key, c1, 32u);
        ss_memcpy(st->rx_key, c2, 32u);
    } else {
        ss_memcpy(st->tx_key, c2, 32u);
        ss_memcpy(st->rx_key, c1, 32u);
    }
    st->tx_nonce = 0u;
    st->rx_nonce = 0u;
    st->hs_done  = 1;
}

static void ss_noise_init(ss_noise_state_t *st, int initiator,
                          const uint8_t *prologue, uint32_t prologue_len,
                          const uint8_t s_priv[32], const uint8_t rs_pub[32],
                          const uint8_t psk[32])
{
    static const char proto_name[] = "Noise_KKpsk2_25519_ChaChaPoly_SHA256";
    ss_memzero(st, sizeof(*st));
    st->initiator = initiator ? 1 : 0;
    ss_sha256(proto_name, 36u, st->h);
    ss_memcpy(st->ck, st->h, 32u);

    ss_memcpy(st->s_priv, s_priv, 32u);
    ss_x25519_base(st->s_pub, s_priv);
    ss_memcpy(st->rs_pub, rs_pub, 32u);
    ss_memcpy(st->psk, psk, 32u);

    ss_noise_mix_hash(st, prologue, prologue_len);
    if (st->initiator) {
        ss_noise_mix_hash(st, st->s_pub, 32u);
        ss_noise_mix_hash(st, st->rs_pub, 32u);
    } else {
        ss_noise_mix_hash(st, st->rs_pub, 32u);
        ss_noise_mix_hash(st, st->s_pub, 32u);
    }
}

/* Message 1 (-> e, es, ss): initiator writes; responder reads */
static inline void ss_noise_write_msg1(ss_noise_state_t *st, const uint8_t e_priv[32],
                                       const uint8_t *pay, uint32_t pay_len,
                                       uint8_t *out, uint32_t *out_len)
{
    uint8_t dh[32];
    ss_memcpy(st->e_priv, e_priv, 32u);
    ss_x25519_base(st->e_pub, e_priv);
    ss_memcpy(out, st->e_pub, 32u);
    ss_noise_mix_hash(st, st->e_pub, 32u);
    ss_noise_mix_key(st, st->e_pub, 32u); /* psk modifier rule on 'e' */

    ss_x25519(dh, st->e_priv, st->rs_pub); /* es */
    ss_noise_mix_key(st, dh, 32u);

    ss_x25519(dh, st->s_priv, st->rs_pub); /* ss */
    ss_noise_mix_key(st, dh, 32u);

    uint32_t clen = 0u;
    ss_noise_encrypt_and_hash(st, pay, pay_len, out + 32u, &clen);
    *out_len = 32u + clen;
}

static int ss_noise_read_msg1(ss_noise_state_t *st, const uint8_t *msg, uint32_t msg_len,
                              uint8_t *pay_out, uint32_t *pay_len_out)
{
    if (msg_len < 48u)
        return -1;
    uint8_t dh[32];
    ss_memcpy(st->re_pub, msg, 32u);
    ss_noise_mix_hash(st, st->re_pub, 32u);
    ss_noise_mix_key(st, st->re_pub, 32u); /* psk modifier rule on 'e' */

    ss_x25519(dh, st->s_priv, st->re_pub); /* es */
    ss_noise_mix_key(st, dh, 32u);

    ss_x25519(dh, st->s_priv, st->rs_pub); /* ss */
    ss_noise_mix_key(st, dh, 32u);

    return ss_noise_decrypt_and_hash(st, msg + 32u, msg_len - 32u, pay_out, pay_len_out);
}

/* Message 2 (<- e, ee, se, psk): responder writes; initiator reads -> Split() */
static void ss_noise_write_msg2(ss_noise_state_t *st, const uint8_t e_priv[32],
                                const uint8_t *pay, uint32_t pay_len,
                                uint8_t *out, uint32_t *out_len)
{
    uint8_t dh[32];
    ss_memcpy(st->e_priv, e_priv, 32u);
    ss_x25519_base(st->e_pub, e_priv);
    ss_memcpy(out, st->e_pub, 32u);
    ss_noise_mix_hash(st, st->e_pub, 32u);
    ss_noise_mix_key(st, st->e_pub, 32u); /* psk modifier rule on 'e' */

    ss_x25519(dh, st->e_priv, st->re_pub); /* ee */
    ss_noise_mix_key(st, dh, 32u);

    ss_x25519(dh, st->e_priv, st->rs_pub); /* se */
    ss_noise_mix_key(st, dh, 32u);

    ss_noise_mix_key_and_hash(st, st->psk, 32u); /* psk */

    uint32_t clen = 0u;
    ss_noise_encrypt_and_hash(st, pay, pay_len, out + 32u, &clen);
    *out_len = 32u + clen;
    ss_noise_split(st);
}

static inline int ss_noise_read_msg2(ss_noise_state_t *st, const uint8_t *msg, uint32_t msg_len,
                                     uint8_t *pay_out, uint32_t *pay_len_out)
{
    if (msg_len < 48u)
        return -1;
    uint8_t dh[32];
    ss_memcpy(st->re_pub, msg, 32u);
    ss_noise_mix_hash(st, st->re_pub, 32u);
    ss_noise_mix_key(st, st->re_pub, 32u); /* psk modifier rule on 'e' */

    ss_x25519(dh, st->e_priv, st->re_pub); /* ee */
    ss_noise_mix_key(st, dh, 32u);

    ss_x25519(dh, st->s_priv, st->re_pub); /* se */
    ss_noise_mix_key(st, dh, 32u);

    ss_noise_mix_key_and_hash(st, st->psk, 32u); /* psk */

    if (ss_noise_decrypt_and_hash(st, msg + 32u, msg_len - 32u, pay_out, pay_len_out) != 0)
        return -1;
    ss_noise_split(st);
    return 0;
}

static int ss_noise_encrypt(ss_noise_state_t *st, const uint8_t *pt, uint32_t pt_len,
                            uint8_t *ct_out, uint32_t *ct_len_out)
{
    if (!st->hs_done)
        return -1;
    uint8_t nonce[12];
    ss_noise_nonce(st->tx_nonce++, nonce);
    ss_aead_encrypt(st->tx_key, nonce, 0, 0u, pt, pt_len, ct_out);
    *ct_len_out = pt_len + 16u;
    return 0;
}

static int ss_noise_decrypt(ss_noise_state_t *st, const uint8_t *ct, uint32_t ct_len,
                            uint8_t *pt_out, uint32_t *pt_len_out)
{
    if (!st->hs_done || ct_len < 16u)
        return -1;
    uint8_t nonce[12];
    ss_noise_nonce(st->rx_nonce++, nonce);
    if (ss_aead_decrypt(st->rx_key, nonce, 0, 0u, ct, ct_len, pt_out) != 0)
        return -1;
    *pt_len_out = ct_len - 16u;
    return 0;
}

static void ss_derive_unit_key(const uint8_t mac[6], uint8_t priv_out[32], uint8_t pub_out[32])
{
    uint8_t seed[26];
    static const char pfx[] = "panotune-sendspin-v1";
    ss_memcpy(seed, pfx, 20u);
    ss_memcpy(seed + 20u, mac, 6u);
    ss_sha256(seed, 26u, priv_out);
    priv_out[0]  &= 248u;
    priv_out[31] &= 127u;
    priv_out[31] |= 64u;
    ss_x25519_base(pub_out, priv_out);
}

#endif
