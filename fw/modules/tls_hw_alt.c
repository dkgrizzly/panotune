// SPDX-License-Identifier: GPL-3.0-or-later
// Hardware-Accelerated mbedTLS AES, GCM (GF 2^128), and ChaCha20 Backends (with SW Fallback)

#include "mbedtls/aes.h"
#include "mbedtls/gcm.h"
#include "mbedtls/chacha20.h"
#include "mbedtls/platform_util.h"
#include <string.h>

#ifndef PMOD_HOST_TEST
#include "../boot/panotune_regs.h"
#else
#define CRYPTO_CAP_AES     (1u << 0)
#define CRYPTO_CAP_GHASH   (1u << 1)
#define CRYPTO_CAP_CHACHA  (1u << 2)
#define CRYPTO_CAP_AES_DEC (1u << 3)
#endif

static uint32_t g_hw_caps = 0u;

void tls_hw_alt_set_caps(uint32_t hw_caps)
{
#ifdef PMOD_HOST_TEST
    (void)hw_caps;
    g_hw_caps = 0u;
#else
    g_hw_caps = hw_caps;
#endif
}

static uint32_t alt_get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void alt_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t alt_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void alt_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void alt_zero(void *dst, size_t n)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (size_t i = 0u; i < n; i++)
        p[i] = 0u;
}

// =============================================================================
// Software AES Fallback (FIPS-197: 128/192/256-bit Enc & Dec)
// =============================================================================
static const uint8_t AES_SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t AES_ISBOX[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static uint8_t aes_xt(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x & 0x80u) ? 0x1Bu : 0u));
}

static uint8_t aes_mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0u;
    for (int i = 0; i < 8; i++) {
        if (b & 1u) r ^= a;
        a = aes_xt(a);
        b >>= 1;
    }
    return r;
}

static void sw_aes_expand_enc(mbedtls_aes_context *ctx)
{
    uint32_t nk = ctx->key_bits / 32u;
    uint32_t nr = (uint32_t)ctx->nr;
    uint32_t total = 4u * (nr + 1u);
    static const uint32_t rcon[11] = {
        0x01000000u,0x02000000u,0x04000000u,0x08000000u,0x10000000u,
        0x20000000u,0x40000000u,0x80000000u,0x1b000000u,0x36000000u,0x6c000000u
    };
    for (uint32_t i = 0u; i < nk; i++)
        ctx->sw_rk[i] = ctx->key_words[i];
    for (uint32_t i = nk; i < total; i++) {
        uint32_t t = ctx->sw_rk[i - 1u];
        if ((i % nk) == 0u) {
            t = ((uint32_t)AES_SBOX[(t >> 16) & 0xFFu] << 24) |
                ((uint32_t)AES_SBOX[(t >> 8)  & 0xFFu] << 16) |
                ((uint32_t)AES_SBOX[ t        & 0xFFu] << 8)  |
                ((uint32_t)AES_SBOX[(t >> 24) & 0xFFu]);
            t ^= rcon[(i / nk) - 1u];
        } else if (nk > 6u && (i % nk) == 4u) {
            t = ((uint32_t)AES_SBOX[(t >> 24) & 0xFFu] << 24) |
                ((uint32_t)AES_SBOX[(t >> 16) & 0xFFu] << 16) |
                ((uint32_t)AES_SBOX[(t >> 8)  & 0xFFu] << 8)  |
                ((uint32_t)AES_SBOX[ t        & 0xFFu]);
        }
        ctx->sw_rk[i] = ctx->sw_rk[i - nk] ^ t;
    }
    ctx->sw_ready = 1u;
}

static void sw_add_rk(uint8_t s[16], const uint32_t *rk)
{
    for (int c = 0; c < 4; c++) {
        uint32_t w = rk[c];
        s[c * 4 + 0] ^= (uint8_t)(w >> 24);
        s[c * 4 + 1] ^= (uint8_t)(w >> 16);
        s[c * 4 + 2] ^= (uint8_t)(w >> 8);
        s[c * 4 + 3] ^= (uint8_t)(w & 0xFFu);
    }
}

static void sw_aes_enc_block(mbedtls_aes_context *ctx, const uint8_t in[16], uint8_t out[16])
{
    if (!ctx->sw_ready)
        sw_aes_expand_enc(ctx);
    uint8_t s[16];
    memcpy(s, in, 16);
    sw_add_rk(s, ctx->sw_rk);
    for (int r = 1; r <= ctx->nr; r++) {
        for (int i = 0; i < 16; i++) s[i] = AES_SBOX[s[i]];
        uint8_t t;
        t = s[1]; s[1] = s[5]; s[5] = s[9];  s[9]  = s[13]; s[13] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
        if (r < ctx->nr) {
            for (int c = 0; c < 4; c++) {
                uint8_t *p = &s[c * 4];
                uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
                uint8_t tm = a0 ^ a1 ^ a2 ^ a3;
                p[0] ^= tm ^ aes_xt(a0 ^ a1);
                p[1] ^= tm ^ aes_xt(a1 ^ a2);
                p[2] ^= tm ^ aes_xt(a2 ^ a3);
                p[3] ^= tm ^ aes_xt(a3 ^ a0);
            }
        }
        sw_add_rk(s, ctx->sw_rk + (uint32_t)(r * 4));
    }
    memcpy(out, s, 16);
}

static void sw_aes_dec_block(mbedtls_aes_context *ctx, const uint8_t in[16], uint8_t out[16])
{
    if (!ctx->sw_ready)
        sw_aes_expand_enc(ctx);
    uint8_t s[16];
    memcpy(s, in, 16);
    sw_add_rk(s, ctx->sw_rk + (uint32_t)(ctx->nr * 4));
    for (int r = ctx->nr - 1; r >= 0; r--) {
        uint8_t t;
        t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        for (int i = 0; i < 16; i++) s[i] = AES_ISBOX[s[i]];
        sw_add_rk(s, ctx->sw_rk + (uint32_t)(r * 4));
        if (r > 0) {
            for (int c = 0; c < 4; c++) {
                uint8_t *p = &s[c * 4];
                uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
                p[0] = aes_mul(a0, 14) ^ aes_mul(a1, 11) ^ aes_mul(a2, 13) ^ aes_mul(a3, 9);
                p[1] = aes_mul(a0, 9)  ^ aes_mul(a1, 14) ^ aes_mul(a2, 11) ^ aes_mul(a3, 13);
                p[2] = aes_mul(a0, 13) ^ aes_mul(a1, 9)  ^ aes_mul(a2, 14) ^ aes_mul(a3, 11);
                p[3] = aes_mul(a0, 11) ^ aes_mul(a1, 13) ^ aes_mul(a2, 9)  ^ aes_mul(a3, 14);
            }
        }
    }
    memcpy(out, s, 16);
}

#ifndef PMOD_HOST_TEST
static uint32_t g_hw_aes_key[8];
static uint32_t g_hw_aes_bits = 0u;
static uint8_t  g_hw_aes_init = 0u;
#endif

void mbedtls_aes_init(mbedtls_aes_context *ctx)
{
    if (ctx)
        alt_zero(ctx, sizeof(*ctx));
}

void mbedtls_aes_free(mbedtls_aes_context *ctx)
{
    if (ctx)
        alt_zero(ctx, sizeof(*ctx));
}

static int aes_setkey_common(mbedtls_aes_context *ctx, const unsigned char *key,
                             unsigned int keybits, uint8_t dir)
{
    if (!ctx || !key || (keybits != 128u && keybits != 192u && keybits != 256u))
        return MBEDTLS_ERR_AES_INVALID_KEY_LENGTH;
    alt_zero(ctx, sizeof(*ctx));
    ctx->nr       = (keybits == 128u) ? 10 : ((keybits == 192u) ? 12 : 14);
    ctx->key_bits = keybits;
    ctx->dir      = dir;
    uint32_t nw = keybits / 32u;
    for (uint32_t i = 0u; i < nw; i++)
        ctx->key_words[i] = alt_get_be32(key + i * 4u);
    return 0;
}

int mbedtls_aes_setkey_enc(mbedtls_aes_context *ctx, const unsigned char *key, unsigned int keybits)
{
    return aes_setkey_common(ctx, key, keybits, MBEDTLS_AES_ENCRYPT);
}

int mbedtls_aes_setkey_dec(mbedtls_aes_context *ctx, const unsigned char *key, unsigned int keybits)
{
    return aes_setkey_common(ctx, key, keybits, MBEDTLS_AES_DECRYPT);
}

int mbedtls_aes_crypt_ecb(mbedtls_aes_context *ctx, int mode,
                          const unsigned char input[16], unsigned char output[16])
{
    if (!ctx || !input || !output)
        return MBEDTLS_ERR_AES_BAD_INPUT_DATA;

#ifndef PMOD_HOST_TEST
    int hw_ok = ((g_hw_caps & CRYPTO_CAP_AES) != 0u) && (ctx->key_bits == 128u || ctx->key_bits == 256u) &&
                (mode == MBEDTLS_AES_ENCRYPT || ((g_hw_caps & CRYPTO_CAP_AES_DEC) != 0u));
    if (hw_ok) {
        uint32_t k256 = (ctx->key_bits == 256u) ? CRYPTO_AES_KEY256 : 0u;
        uint32_t encf = (mode == MBEDTLS_AES_ENCRYPT) ? CRYPTO_AES_ENC : 0u;
        int match = g_hw_aes_init && (g_hw_aes_bits == ctx->key_bits);
        if (match) {
            uint32_t nw = ctx->key_bits / 32u;
            for (uint32_t i = 0u; i < nw; i++) {
                if (g_hw_aes_key[i] != ctx->key_words[i]) {
                    match = 0;
                    break;
                }
            }
        }
        if (!match) {
            for (uint32_t i = 0u; i < 8u; i++) {
                REG_CRYPTO_AES_KEY(i) = ctx->key_words[i];
                g_hw_aes_key[i]       = ctx->key_words[i];
            }
            REG_CRYPTO_AES_CTRL = CRYPTO_AES_INIT | encf | k256;
            (void)REG_CRYPTO_AES_STAT;
            while ((REG_CRYPTO_AES_STAT & CRYPTO_STAT_READY) == 0u) {}
            g_hw_aes_bits = ctx->key_bits;
            g_hw_aes_init = 1u;
        }
        for (uint32_t i = 0u; i < 4u; i++)
            REG_CRYPTO_AES_BLK(i) = alt_get_be32(input + i * 4u);
        REG_CRYPTO_AES_CTRL = CRYPTO_AES_NEXT | encf | k256;
        (void)REG_CRYPTO_AES_STAT;
        while ((REG_CRYPTO_AES_STAT & CRYPTO_STAT_READY) == 0u) {}
        for (uint32_t i = 0u; i < 4u; i++)
            alt_put_be32(output + i * 4u, REG_CRYPTO_AES_RES(i));
        return 0;
    }
#endif

    if (mode == MBEDTLS_AES_ENCRYPT)
        sw_aes_enc_block(ctx, input, output);
    else
        sw_aes_dec_block(ctx, input, output);
    return 0;
}

// =============================================================================
// AES-GCM Backend (HW GF(2^128) GHASH + HW AES CTR, with SW Fallback)
// =============================================================================
static const mbedtls_gcm_context *g_ghash_owner = 0;

static void sw_ghash_mul_block(uint32_t y[4], const uint32_t h[4], const uint32_t x[4])
{
    uint32_t p[4] = { y[0] ^ x[0], y[1] ^ x[1], y[2] ^ x[2], y[3] ^ x[3] };
    uint32_t z[4] = { 0u, 0u, 0u, 0u };
    uint32_t v[4] = { h[0], h[1], h[2], h[3] };
    for (int i = 0; i < 128; i++) {
        if (p[0] & 0x80000000u) {
            z[0] ^= v[0]; z[1] ^= v[1]; z[2] ^= v[2]; z[3] ^= v[3];
        }
        uint32_t lsb = v[3] & 1u;
        v[3] = (v[3] >> 1) | (v[2] << 31);
        v[2] = (v[2] >> 1) | (v[1] << 31);
        v[1] = (v[1] >> 1) | (v[0] << 31);
        v[0] = (v[0] >> 1);
        if (lsb)
            v[0] ^= 0xE1000000u;
        p[0] = (p[0] << 1) | (p[1] >> 31);
        p[1] = (p[1] << 1) | (p[2] >> 31);
        p[2] = (p[2] << 1) | (p[3] >> 31);
        p[3] = (p[3] << 1);
    }
    y[0] = z[0]; y[1] = z[1]; y[2] = z[2]; y[3] = z[3];
}

static inline void ghash_load_ctx(mbedtls_gcm_context *ctx)
{
#ifndef PMOD_HOST_TEST
    if ((g_hw_caps & CRYPTO_CAP_GHASH) != 0u) {
        if (g_ghash_owner != ctx) {
            for (uint32_t i = 0u; i < 4u; i++) {
                REG_CRYPTO_GHASH_H(i) = ctx->h_words[i];
                REG_CRYPTO_GHASH_Y(i) = ctx->y_words[i];
            }
            REG_CRYPTO_GHASH_CTRL = CRYPTO_GHASH_LOAD;
            g_ghash_owner = ctx;
        }
        return;
    }
#endif
    (void)ctx;
}

static void ghash_sync_ctx(mbedtls_gcm_context *ctx)
{
#ifndef PMOD_HOST_TEST
    if ((g_hw_caps & CRYPTO_CAP_GHASH) != 0u && g_ghash_owner == ctx) {
        for (uint32_t i = 0u; i < 4u; i++)
            ctx->y_words[i] = REG_CRYPTO_GHASH_Y(i);
        return;
    }
#endif
    (void)ctx;
}

static void ghash_step_bytes(mbedtls_gcm_context *ctx, const uint8_t blk[16])
{
    uint32_t x[4] = {
        alt_get_be32(blk + 0), alt_get_be32(blk + 4),
        alt_get_be32(blk + 8), alt_get_be32(blk + 12)
    };
#ifndef PMOD_HOST_TEST
    if ((g_hw_caps & CRYPTO_CAP_GHASH) != 0u) {
        ghash_load_ctx(ctx);
        for (uint32_t i = 0u; i < 4u; i++)
            REG_CRYPTO_GHASH_X(i) = x[i];
        REG_CRYPTO_GHASH_CTRL = CRYPTO_GHASH_NEXT;
        (void)REG_CRYPTO_GHASH_STAT;
        while ((REG_CRYPTO_GHASH_STAT & CRYPTO_STAT_READY) == 0u) {}
        return;
    }
#endif
    sw_ghash_mul_block(ctx->y_words, ctx->h_words, x);
}

static void gcm_inc32(uint8_t ctr[16])
{
    uint32_t v = alt_get_be32(ctr + 12) + 1u;
    alt_put_be32(ctr + 12, v);
}

void mbedtls_gcm_init(mbedtls_gcm_context *ctx)
{
    if (!ctx) return;
    alt_zero(ctx, sizeof(*ctx));
    mbedtls_aes_init(&ctx->aes);
}

void mbedtls_gcm_free(mbedtls_gcm_context *ctx)
{
    if (!ctx) return;
    if (g_ghash_owner == ctx)
        g_ghash_owner = 0;
    mbedtls_aes_free(&ctx->aes);
    alt_zero(ctx, sizeof(*ctx));
}

int mbedtls_gcm_setkey(mbedtls_gcm_context *ctx, mbedtls_cipher_id_t cipher,
                       const unsigned char *key, unsigned int keybits)
{
    if (!ctx || cipher != MBEDTLS_CIPHER_ID_AES)
        return MBEDTLS_ERR_GCM_BAD_INPUT;
    int rc = mbedtls_aes_setkey_enc(&ctx->aes, key, keybits);
    if (rc != 0)
        return rc;
    uint8_t zero16[16], hbytes[16];
    memset(zero16, 0, sizeof(zero16));
    rc = mbedtls_aes_crypt_ecb(&ctx->aes, MBEDTLS_AES_ENCRYPT, zero16, hbytes);
    if (rc != 0)
        return rc;
    for (uint32_t i = 0u; i < 4u; i++)
        ctx->h_words[i] = alt_get_be32(hbytes + i * 4u);
    alt_zero(hbytes, sizeof(hbytes));
    return 0;
}

int mbedtls_gcm_starts(mbedtls_gcm_context *ctx, int mode,
                       const unsigned char *iv, size_t iv_len)
{
    if (!ctx || !iv || iv_len == 0u)
        return MBEDTLS_ERR_GCM_BAD_INPUT;
    ctx->mode     = (uint8_t)mode;
    ctx->aad_len  = 0u;
    ctx->data_len = 0u;
    ctx->buf_pos  = 0u;
    ctx->aad_done = 0u;
    memset(ctx->y_words, 0, sizeof(ctx->y_words));
    if (g_ghash_owner == ctx)
        g_ghash_owner = 0;

    if (iv_len == 12u) {
        memcpy(ctx->j0, iv, 12u);
        ctx->j0[12] = 0u; ctx->j0[13] = 0u; ctx->j0[14] = 0u; ctx->j0[15] = 1u;
    } else {
        size_t off = 0u;
        uint8_t tmp[16];
        while (off + 16u <= iv_len) {
            ghash_step_bytes(ctx, iv + off);
            off += 16u;
        }
        if (off < iv_len) {
            memset(tmp, 0, 16u);
            memcpy(tmp, iv + off, iv_len - off);
            ghash_step_bytes(ctx, tmp);
        }
        memset(tmp, 0, 8u);
        uint64_t iv_bits = (uint64_t)iv_len * 8u;
        alt_put_be32(tmp + 8,  (uint32_t)((iv_bits >> 32) & 0xFFFFFFFFu));
        alt_put_be32(tmp + 12, (uint32_t)(iv_bits & 0xFFFFFFFFu));
        ghash_step_bytes(ctx, tmp);
        ghash_sync_ctx(ctx);
        for (uint32_t i = 0u; i < 4u; i++) {
            alt_put_be32(ctx->j0 + i * 4u, ctx->y_words[i]);
            ctx->y_words[i] = 0u;
        }
        g_ghash_owner = 0;
    }
    memcpy(ctx->ctr, ctx->j0, 16u);
    gcm_inc32(ctx->ctr);
    return 0;
}

int mbedtls_gcm_update_ad(mbedtls_gcm_context *ctx, const unsigned char *add, size_t add_len)
{
    if (!ctx || (add_len > 0u && !add) || ctx->aad_done)
        return MBEDTLS_ERR_GCM_BAD_INPUT;
    ctx->aad_len += (uint64_t)add_len;
    size_t i = 0u;
    while (i < add_len) {
        size_t take = 16u - ctx->buf_pos;
        if (take > add_len - i)
            take = add_len - i;
        memcpy(ctx->buf + ctx->buf_pos, add + i, take);
        ctx->buf_pos += (uint32_t)take;
        i += take;
        if (ctx->buf_pos == 16u) {
            ghash_step_bytes(ctx, ctx->buf);
            ctx->buf_pos = 0u;
        }
    }
    ghash_sync_ctx(ctx);
    return 0;
}

static void gcm_flush_aad(mbedtls_gcm_context *ctx)
{
    if (!ctx->aad_done) {
        if (ctx->buf_pos > 0u) {
            memset(ctx->buf + ctx->buf_pos, 0, 16u - ctx->buf_pos);
            ghash_step_bytes(ctx, ctx->buf);
            ctx->buf_pos = 0u;
        }
        ctx->aad_done = 1u;
    }
}

int mbedtls_gcm_update(mbedtls_gcm_context *ctx,
                       const unsigned char *input, size_t input_length,
                       unsigned char *output, size_t output_size, size_t *output_length)
{
    if (!ctx || !output_length || (input_length > 0u && (!input || !output)) || output_size < input_length)
        return MBEDTLS_ERR_GCM_BAD_INPUT;
    gcm_flush_aad(ctx);
    ctx->data_len += (uint64_t)input_length;

    size_t i = 0u;
    while (i < input_length) {
        uint8_t ks[16];
        int rc = mbedtls_aes_crypt_ecb(&ctx->aes, MBEDTLS_AES_ENCRYPT, ctx->ctr, ks);
        if (rc != 0)
            return rc;
        gcm_inc32(ctx->ctr);

        size_t rem = input_length - i;
        if (rem >= 16u && ctx->buf_pos == 0u) {
            for (size_t k = 0u; k < 16u; k++) {
                uint8_t pt_or_ct = input[i + k];
                uint8_t out_b    = pt_or_ct ^ ks[k];
                output[i + k]    = out_b;
                ctx->buf[k]      = (ctx->mode == MBEDTLS_GCM_ENCRYPT) ? out_b : pt_or_ct;
            }
            ghash_step_bytes(ctx, ctx->buf);
            i += 16u;
        } else {
            size_t take = (rem < 16u) ? rem : 16u;
            for (size_t k = 0u; k < take; k++) {
                uint8_t pt_or_ct = input[i + k];
                uint8_t out_b    = pt_or_ct ^ ks[k];
                output[i + k]    = out_b;
                ctx->buf[ctx->buf_pos++] = (ctx->mode == MBEDTLS_GCM_ENCRYPT) ? out_b : pt_or_ct;
                if (ctx->buf_pos == 16u) {
                    ghash_step_bytes(ctx, ctx->buf);
                    ctx->buf_pos = 0u;
                }
            }
            i += take;
        }
    }
    ghash_sync_ctx(ctx);
    *output_length = input_length;
    return 0;
}

int mbedtls_gcm_finish(mbedtls_gcm_context *ctx,
                       unsigned char *output, size_t output_size, size_t *output_length,
                       unsigned char *tag, size_t tag_len)
{
    (void)output;
    (void)output_size;
    if (!ctx || !output_length || !tag || tag_len < 4u || tag_len > 16u)
        return MBEDTLS_ERR_GCM_BAD_INPUT;
    *output_length = 0u;
    gcm_flush_aad(ctx);
    if (ctx->buf_pos > 0u) {
        memset(ctx->buf + ctx->buf_pos, 0, 16u - ctx->buf_pos);
        ghash_step_bytes(ctx, ctx->buf);
        ctx->buf_pos = 0u;
    }

    uint8_t len_blk[16];
    uint64_t abits = ctx->aad_len * 8u;
    uint64_t dbits = ctx->data_len * 8u;
    alt_put_be32(len_blk + 0,  (uint32_t)((abits >> 32) & 0xFFFFFFFFu));
    alt_put_be32(len_blk + 4,  (uint32_t)(abits & 0xFFFFFFFFu));
    alt_put_be32(len_blk + 8,  (uint32_t)((dbits >> 32) & 0xFFFFFFFFu));
    alt_put_be32(len_blk + 12, (uint32_t)(dbits & 0xFFFFFFFFu));
    ghash_step_bytes(ctx, len_blk);
    ghash_sync_ctx(ctx);

    uint8_t s0[16];
    int rc = mbedtls_aes_crypt_ecb(&ctx->aes, MBEDTLS_AES_ENCRYPT, ctx->j0, s0);
    if (rc != 0)
        return rc;
    for (size_t i = 0u; i < tag_len; i++) {
        uint8_t ybyte = (uint8_t)(ctx->y_words[i >> 2] >> (24u - 8u * (i & 3u)));
        tag[i] = ybyte ^ s0[i];
    }
    alt_zero(s0, sizeof(s0));
    return 0;
}

int mbedtls_gcm_crypt_and_tag(mbedtls_gcm_context *ctx, int mode, size_t length,
                              const unsigned char *iv, size_t iv_len,
                              const unsigned char *add, size_t add_len,
                              const unsigned char *input, unsigned char *output,
                              size_t tag_len, unsigned char *tag)
{
    size_t olen = 0u;
    int rc = mbedtls_gcm_starts(ctx, mode, iv, iv_len);
    if (rc != 0) return rc;
    if (add_len > 0u) {
        rc = mbedtls_gcm_update_ad(ctx, add, add_len);
        if (rc != 0) return rc;
    }
    if (length > 0u) {
        rc = mbedtls_gcm_update(ctx, input, length, output, length, &olen);
        if (rc != 0) return rc;
    }
    return mbedtls_gcm_finish(ctx, NULL, 0u, &olen, tag, tag_len);
}

int mbedtls_gcm_auth_decrypt(mbedtls_gcm_context *ctx, size_t length,
                             const unsigned char *iv, size_t iv_len,
                             const unsigned char *add, size_t add_len,
                             const unsigned char *tag, size_t tag_len,
                             const unsigned char *input, unsigned char *output)
{
    uint8_t calc[16];
    if (!tag || tag_len < 4u || tag_len > 16u)
        return MBEDTLS_ERR_GCM_BAD_INPUT;
    int rc = mbedtls_gcm_crypt_and_tag(ctx, MBEDTLS_GCM_DECRYPT, length,
                                       iv, iv_len, add, add_len,
                                       input, output, tag_len, calc);
    if (rc != 0)
        return rc;
    uint8_t diff = 0u;
    for (size_t i = 0u; i < tag_len; i++)
        diff |= (uint8_t)(tag[i] ^ calc[i]);
    alt_zero(calc, sizeof(calc));
    if (diff != 0u) {
        if (output && length > 0u)
            alt_zero(output, length);
        return MBEDTLS_ERR_GCM_AUTH_FAILED;
    }
    return 0;
}

// =============================================================================
// ChaCha20 Backend (secworks/chacha RFC 8439 HW + SW Fallback)
// =============================================================================
static const mbedtls_chacha20_context *g_cc_owner = 0;

static uint32_t rotl32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static void sw_cc_qr(uint32_t s[16], int a, int b, int c, int d)
{
    s[a] += s[b]; s[d] ^= s[a]; s[d] = rotl32(s[d], 16);
    s[c] += s[d]; s[b] ^= s[c]; s[b] = rotl32(s[b], 12);
    s[a] += s[b]; s[d] ^= s[a]; s[d] = rotl32(s[d], 8);
    s[c] += s[d]; s[b] ^= s[c]; s[b] = rotl32(s[b], 7);
}

static void chacha20_gen_block(mbedtls_chacha20_context *ctx)
{
#ifndef PMOD_HOST_TEST
    if ((g_hw_caps & CRYPTO_CAP_CHACHA) != 0u) {
        if (g_cc_owner == ctx && ctx->hw_started) {
            REG_CRYPTO_CC_CTRL = CRYPTO_CC_ROUNDS(20u) | CRYPTO_CC_NEXT;
        } else {
            for (uint32_t i = 0u; i < 8u; i++)
                REG_CRYPTO_CC_KEY(i) = ctx->state[4u + i];
            REG_CRYPTO_CC_IV(0) = ctx->state[13];
            REG_CRYPTO_CC_IV(1) = ctx->state[14];
            REG_CRYPTO_CC_IV(2) = ctx->state[15];
            REG_CRYPTO_CC_CTR   = ctx->state[12];
            REG_CRYPTO_CC_CTRL  = CRYPTO_CC_ROUNDS(20u) | CRYPTO_CC_INIT;
            g_cc_owner          = ctx;
            ctx->hw_started     = 1u;
        }
        (void)REG_CRYPTO_CC_STAT;
        while ((REG_CRYPTO_CC_STAT & CRYPTO_STAT_READY) == 0u) {}
        for (uint32_t i = 0u; i < 16u; i++)
            alt_put_le32(ctx->keystream8 + i * 4u, REG_CRYPTO_CC_OUT(i));
        ctx->state[12]++;
        ctx->keystream_bytes_used = 0u;
        return;
    }
#endif

    uint32_t x[16];
    memcpy(x, ctx->state, sizeof(x));
    for (int i = 0; i < 10; i++) {
        sw_cc_qr(x, 0, 4,  8, 12); sw_cc_qr(x, 1, 5,  9, 13);
        sw_cc_qr(x, 2, 6, 10, 14); sw_cc_qr(x, 3, 7, 11, 15);
        sw_cc_qr(x, 0, 5, 10, 15); sw_cc_qr(x, 1, 6, 11, 12);
        sw_cc_qr(x, 2, 7,  8, 13); sw_cc_qr(x, 3, 4,  9, 14);
    }
    for (int i = 0; i < 16; i++)
        alt_put_le32(ctx->keystream8 + (size_t)i * 4u, x[i] + ctx->state[i]);
    ctx->state[12]++;
    ctx->keystream_bytes_used = 0u;
}

void mbedtls_chacha20_init(mbedtls_chacha20_context *ctx)
{
    if (!ctx) return;
    alt_zero(ctx, sizeof(*ctx));
    ctx->keystream_bytes_used = 64u;
}

void mbedtls_chacha20_free(mbedtls_chacha20_context *ctx)
{
    if (!ctx) return;
    if (g_cc_owner == ctx)
        g_cc_owner = 0;
    alt_zero(ctx, sizeof(*ctx));
}

int mbedtls_chacha20_setkey(mbedtls_chacha20_context *ctx, const unsigned char key[32])
{
    if (!ctx || !key)
        return MBEDTLS_ERR_CHACHA20_BAD_INPUT_DATA;
    ctx->state[0] = 0x61707865u;
    ctx->state[1] = 0x3320646eu;
    ctx->state[2] = 0x79622d32u;
    ctx->state[3] = 0x6b206574u;
    for (uint32_t i = 0u; i < 8u; i++)
        ctx->state[4u + i] = alt_get_le32(key + i * 4u);
    ctx->hw_started           = 0u;
    ctx->keystream_bytes_used = 64u;
    return 0;
}

int mbedtls_chacha20_starts(mbedtls_chacha20_context *ctx,
                            const unsigned char nonce[12], uint32_t counter)
{
    if (!ctx || !nonce)
        return MBEDTLS_ERR_CHACHA20_BAD_INPUT_DATA;
    ctx->state[12]            = counter;
    ctx->state[13]            = alt_get_le32(nonce + 0);
    ctx->state[14]            = alt_get_le32(nonce + 4);
    ctx->state[15]            = alt_get_le32(nonce + 8);
    ctx->hw_started           = 0u;
    ctx->keystream_bytes_used = 64u;
    return 0;
}

int mbedtls_chacha20_update(mbedtls_chacha20_context *ctx, size_t size,
                            const unsigned char *input, unsigned char *output)
{
    if (!ctx || (size > 0u && (!input || !output)))
        return MBEDTLS_ERR_CHACHA20_BAD_INPUT_DATA;
    for (size_t i = 0u; i < size; i++) {
        if (ctx->keystream_bytes_used >= 64u)
            chacha20_gen_block(ctx);
        output[i] = (uint8_t)(input[i] ^ ctx->keystream8[ctx->keystream_bytes_used++]);
    }
    return 0;
}

int mbedtls_chacha20_crypt(const unsigned char key[32], const unsigned char nonce[12],
                           uint32_t counter, size_t size,
                           const unsigned char *input, unsigned char *output)
{
    mbedtls_chacha20_context ctx;
    mbedtls_chacha20_init(&ctx);
    int rc = mbedtls_chacha20_setkey(&ctx, key);
    if (rc == 0)
        rc = mbedtls_chacha20_starts(&ctx, nonce, counter);
    if (rc == 0)
        rc = mbedtls_chacha20_update(&ctx, size, input, output);
    mbedtls_chacha20_free(&ctx);
    return rc;
}
