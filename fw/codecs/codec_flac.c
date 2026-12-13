// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Fixed-Point RFC 9639 FLAC Decoder (16/24-bit, Mono/Stereo)

#include "codec_flac.h"

static flac_yield_cb_t g_flac_yield_cb = 0;

void flac_set_yield_cb(flac_yield_cb_t cb)
{
    g_flac_yield_cb = cb;
}

static inline void flac_yield(void)
{
    if (g_flac_yield_cb)
        g_flac_yield_cb();
}

// -----------------------------------------------------------------------------
// Bitstream Reader with Running CRC-16 Support
// -----------------------------------------------------------------------------
typedef struct {
    const uint8_t *buf;
    uint32_t       len;
    uint32_t       byte_pos;
    uint32_t       bit_buf;
    int            bit_cnt;
} bs_t;

static uint8_t crc8_update(uint8_t crc, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80u) ? (uint8_t)((crc << 1) ^ 0x07u) : (uint8_t)(crc << 1);
    }
    return crc;
}

static const uint16_t g_crc16_tab[256] = {
    0x0000u, 0x8005u, 0x800Fu, 0x000Au, 0x801Bu, 0x001Eu, 0x0014u, 0x8011u, 0x8033u, 0x0036u, 0x003Cu, 0x8039u,
    0x0028u, 0x802Du, 0x8027u, 0x0022u, 0x8063u, 0x0066u, 0x006Cu, 0x8069u, 0x0078u, 0x807Du, 0x8077u, 0x0072u,
    0x0050u, 0x8055u, 0x805Fu, 0x005Au, 0x804Bu, 0x004Eu, 0x0044u, 0x8041u, 0x80C3u, 0x00C6u, 0x00CCu, 0x80C9u,
    0x00D8u, 0x80DDu, 0x80D7u, 0x00D2u, 0x00F0u, 0x80F5u, 0x80FFu, 0x00FAu, 0x80EBu, 0x00EEu, 0x00E4u, 0x80E1u,
    0x00A0u, 0x80A5u, 0x80AFu, 0x00AAu, 0x80BBu, 0x00BEu, 0x00B4u, 0x80B1u, 0x8093u, 0x0096u, 0x009Cu, 0x8099u,
    0x0088u, 0x808Du, 0x8087u, 0x0082u, 0x8183u, 0x0186u, 0x018Cu, 0x8189u, 0x0198u, 0x819Du, 0x8197u, 0x0192u,
    0x01B0u, 0x81B5u, 0x81BFu, 0x01BAu, 0x81ABu, 0x01AEu, 0x01A4u, 0x81A1u, 0x01E0u, 0x81E5u, 0x81EFu, 0x01EAu,
    0x81FBu, 0x01FEu, 0x01F4u, 0x81F1u, 0x81D3u, 0x01D6u, 0x01DCu, 0x81D9u, 0x01C8u, 0x81CDu, 0x81C7u, 0x01C2u,
    0x0140u, 0x8145u, 0x814Fu, 0x014Au, 0x815Bu, 0x015Eu, 0x0154u, 0x8151u, 0x8173u, 0x0176u, 0x017Cu, 0x8179u,
    0x0168u, 0x816Du, 0x8167u, 0x0162u, 0x8123u, 0x0126u, 0x012Cu, 0x8129u, 0x0138u, 0x813Du, 0x8137u, 0x0132u,
    0x0110u, 0x8115u, 0x811Fu, 0x011Au, 0x810Bu, 0x010Eu, 0x0104u, 0x8101u, 0x8303u, 0x0306u, 0x030Cu, 0x8309u,
    0x0318u, 0x831Du, 0x8317u, 0x0312u, 0x0330u, 0x8335u, 0x833Fu, 0x033Au, 0x832Bu, 0x032Eu, 0x0324u, 0x8321u,
    0x0360u, 0x8365u, 0x836Fu, 0x036Au, 0x837Bu, 0x037Eu, 0x0374u, 0x8371u, 0x8353u, 0x0356u, 0x035Cu, 0x8359u,
    0x0348u, 0x834Du, 0x8347u, 0x0342u, 0x03C0u, 0x83C5u, 0x83CFu, 0x03CAu, 0x83DBu, 0x03DEu, 0x03D4u, 0x83D1u,
    0x83F3u, 0x03F6u, 0x03FCu, 0x83F9u, 0x03E8u, 0x83EDu, 0x83E7u, 0x03E2u, 0x83A3u, 0x03A6u, 0x03ACu, 0x83A9u,
    0x03B8u, 0x83BDu, 0x83B7u, 0x03B2u, 0x0390u, 0x8395u, 0x839Fu, 0x039Au, 0x838Bu, 0x038Eu, 0x0384u, 0x8381u,
    0x0280u, 0x8285u, 0x828Fu, 0x028Au, 0x829Bu, 0x029Eu, 0x0294u, 0x8291u, 0x82B3u, 0x02B6u, 0x02BCu, 0x82B9u,
    0x02A8u, 0x82ADu, 0x82A7u, 0x02A2u, 0x82E3u, 0x02E6u, 0x02ECu, 0x82E9u, 0x02F8u, 0x82FDu, 0x82F7u, 0x02F2u,
    0x02D0u, 0x82D5u, 0x82DFu, 0x02DAu, 0x82CBu, 0x02CEu, 0x02C4u, 0x82C1u, 0x8243u, 0x0246u, 0x024Cu, 0x8249u,
    0x0258u, 0x825Du, 0x8257u, 0x0252u, 0x0270u, 0x8275u, 0x827Fu, 0x027Au, 0x826Bu, 0x026Eu, 0x0264u, 0x8261u,
    0x0220u, 0x8225u, 0x822Fu, 0x022Au, 0x823Bu, 0x023Eu, 0x0234u, 0x8231u, 0x8213u, 0x0216u, 0x021Cu, 0x8219u,
    0x0208u, 0x820Du, 0x8207u, 0x0202u
};

static const uint8_t g_clz8[256] = {
    8, 7, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4,
    3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static uint16_t crc16_update(uint16_t crc, const uint8_t *p, uint32_t n)
{
    uint32_t i = 0u;
    while (i + 4u <= n) {
        crc = (uint16_t)((crc << 8) ^ g_crc16_tab[((crc >> 8) ^ p[i]) & 0xFFu]);
        crc = (uint16_t)((crc << 8) ^ g_crc16_tab[((crc >> 8) ^ p[i + 1u]) & 0xFFu]);
        crc = (uint16_t)((crc << 8) ^ g_crc16_tab[((crc >> 8) ^ p[i + 2u]) & 0xFFu]);
        crc = (uint16_t)((crc << 8) ^ g_crc16_tab[((crc >> 8) ^ p[i + 3u]) & 0xFFu]);
        i += 4u;
    }
    while (i < n)
        crc = (uint16_t)((crc << 8) ^ g_crc16_tab[((crc >> 8) ^ p[i++]) & 0xFFu]);
    return crc;
}

static void bs_init(bs_t *bs, const uint8_t *buf, uint32_t len, uint32_t pos)
{
    bs->buf      = buf;
    bs->len      = len;
    bs->byte_pos = pos;
    bs->bit_buf  = 0u;
    bs->bit_cnt  = 0;
}

static int bs_fill(bs_t *bs, int need)
{
    while (bs->bit_cnt < need) {
        if (bs->byte_pos >= bs->len)
            return -1;
        bs->bit_buf = (bs->bit_buf << 8) | bs->buf[bs->byte_pos++];
        bs->bit_cnt += 8;
    }
    return 0;
}

static int bs_read_u(bs_t *bs, int n, uint32_t *out)
{
    if (n == 0) {
        *out = 0u;
        return 0;
    }
    if (n <= 24) {
        if (bs_fill(bs, n) < 0)
            return -1;
        bs->bit_cnt -= n;
        *out = (bs->bit_buf >> bs->bit_cnt) & ((1u << n) - 1u);
        return 0;
    }
    uint32_t hi = 0u, lo = 0u;
    int n_hi = n - 16;
    if (bs_read_u(bs, n_hi, &hi) < 0 || bs_read_u(bs, 16, &lo) < 0)
        return -1;
    *out = (hi << 16) | lo;
    return 0;
}

static int bs_read_s(bs_t *bs, int n, int32_t *out)
{
    uint32_t u = 0u;
    if (bs_read_u(bs, n, &u) < 0)
        return -1;
    uint32_t sh = (uint32_t)(32 - n);
    *out = ((int32_t)(u << sh)) >> sh;
    return 0;
}

static int bs_read_unary(bs_t *bs, uint32_t *out)
{
    uint32_t zeros = 0u;
    for (;;) {
        if (bs->bit_cnt == 0) {
            if (bs->byte_pos >= bs->len)
                return -1;
            bs->bit_buf = bs->buf[bs->byte_pos++];
            bs->bit_cnt = 8;
        }
        uint32_t bit = (bs->bit_buf >> (bs->bit_cnt - 1)) & 1u;
        bs->bit_cnt--;
        if (bit) {
            *out = zeros;
            return 0;
        }
        zeros++;
        if (zeros > 0x0FFFFFFFu)
            return -1;
    }
}

static uint32_t bs_align_pos(const bs_t *bs)
{
    return bs->byte_pos - (uint32_t)(bs->bit_cnt >> 3);
}

static int decode_utf8_u64(bs_t *bs, uint64_t *out)
{
    uint32_t b0 = 0u;
    if (bs_read_u(bs, 8, &b0) < 0)
        return -1;
    if ((b0 & 0x80u) == 0u) {
        *out = b0;
        return 0;
    }
    int extra = 0;
    uint32_t mask = 0u;
    if ((b0 & 0xE0u) == 0xC0u)      { extra = 1; mask = 0x1Fu; }
    else if ((b0 & 0xF0u) == 0xE0u) { extra = 2; mask = 0x0Fu; }
    else if ((b0 & 0xF8u) == 0xF0u) { extra = 3; mask = 0x07u; }
    else if ((b0 & 0xFCu) == 0xF8u) { extra = 4; mask = 0x03u; }
    else if ((b0 & 0xFEu) == 0xFCu) { extra = 5; mask = 0x01u; }
    else if (b0 == 0xFEu)           { extra = 6; mask = 0x00u; }
    else return -1;

    uint64_t val = b0 & mask;
    for (int i = 0; i < extra; i++) {
        uint32_t bx = 0u;
        if (bs_read_u(bs, 8, &bx) < 0 || (bx & 0xC0u) != 0x80u)
            return -1;
        val = (val << 6) | (bx & 0x3Fu);
    }
    *out = val;
    return 0;
}

// -----------------------------------------------------------------------------
// Stream Initialization (Parses "fLaC" + STREAMINFO)
// -----------------------------------------------------------------------------
int flac_init(flac_dec_t *d, const uint8_t *buf, uint32_t len)
{
    if (!d || !buf || len < 42u)
        return -1;

    uint32_t pos = 0u;
    if (buf[0] == 'I' && buf[1] == 'D' && buf[2] == '3' && len >= 10u) {
        uint32_t sz = ((uint32_t)(buf[6] & 0x7Fu) << 21) |
                      ((uint32_t)(buf[7] & 0x7Fu) << 14) |
                      ((uint32_t)(buf[8] & 0x7Fu) << 7)  |
                       (uint32_t)(buf[9] & 0x7Fu);
        pos = 10u + sz;
    }
    if ((pos + 42u) > len ||
        buf[pos] != 'f' || buf[pos + 1u] != 'L' || buf[pos + 2u] != 'a' || buf[pos + 3u] != 'C')
        return -2;
    pos += 4u;

    int got_info = 0;
    int got_last = 0;
    while ((pos + 4u) <= len) {
        uint8_t hdr = buf[pos];
        uint32_t blen = ((uint32_t)buf[pos + 1u] << 16) |
                        ((uint32_t)buf[pos + 2u] << 8)  |
                         (uint32_t)buf[pos + 3u];
        pos += 4u;
        if ((pos + blen) > len)
            return -3;

        if ((hdr & 0x7Fu) == 0u && blen >= 34u) { // STREAMINFO
            const uint8_t *si = buf + pos;
            d->min_blocksize   = ((uint32_t)si[0] << 8) | si[1];
            d->max_blocksize   = ((uint32_t)si[2] << 8) | si[3];
            d->sample_rate     = ((uint32_t)si[10] << 12) | ((uint32_t)si[11] << 4) | (si[12] >> 4);
            d->channels        = (uint8_t)(((si[12] >> 1) & 7u) + 1u);
            d->bits_per_sample = (uint8_t)((((si[12] & 1u) << 4) | (si[13] >> 4)) + 1u);
            d->total_samples   = ((uint64_t)(si[13] & 0x0Fu) << 32) |
                                 ((uint64_t)si[14] << 24) | ((uint64_t)si[15] << 16) |
                                 ((uint64_t)si[16] << 8)  | (uint64_t)si[17];
            got_info = 1;
        }
        pos += blen;
        if (hdr & 0x80u) {
            got_last = 1;
            break;
        }
    }

    if (!got_info || !got_last || (d->channels != 1u && d->channels != 2u) ||
        d->max_blocksize > FLAC_MAX_BLOCKSIZE || d->sample_rate == 0u)
        return -4;

    d->buf          = buf;
    d->len          = len;
    d->pos          = pos;
    d->mono_downmix = 0u;
    return 0;
}

// -----------------------------------------------------------------------------
// Residual & Subframe Decoding (RFC 9639)
// -----------------------------------------------------------------------------
static int decode_residual(bs_t *bs, int32_t *out, uint32_t blk_size, uint32_t order)
{
    uint32_t method = 0u, part_order = 0u;
    if (bs_read_u(bs, 2, &method) < 0 || method > 1u)
        return -1;
    if (bs_read_u(bs, 4, &part_order) < 0)
        return -1;

    uint32_t nparts = 1u << part_order;
    if (blk_size < nparts || (blk_size & (nparts - 1u)) != 0u)
        return -2;
    uint32_t base_cnt = blk_size >> part_order;
    if (base_cnt < order)
        return -3;

    int param_bits = (method == 0u) ? 4 : 5;
    uint32_t esc_val = (method == 0u) ? 15u : 31u;
    uint32_t idx = order;

    const uint8_t *buf = bs->buf;
    uint32_t len = bs->len;
    uint32_t byte_pos = bs->byte_pos;
    uint32_t bit_buf = bs->bit_buf;
    int bit_cnt = bs->bit_cnt;
    uint32_t since_yield = 0u;

    for (uint32_t p = 0u; p < nparts; p++) {
        while (bit_cnt < param_bits && byte_pos < len) {
            bit_buf = (bit_buf << 8) | buf[byte_pos++];
            bit_cnt += 8;
        }
        if (bit_cnt < param_bits)
            return -4;
        bit_cnt -= param_bits;
        uint32_t param = (bit_buf >> bit_cnt) & ((1u << param_bits) - 1u);
        uint32_t cnt = (p == 0u) ? (base_cnt - order) : base_cnt;
        if (param == esc_val) {
            bs->byte_pos = byte_pos;
            bs->bit_buf = bit_buf;
            bs->bit_cnt = bit_cnt;
            uint32_t raw_bps = 0u;
            if (bs_read_u(bs, 5, &raw_bps) < 0)
                return -5;
            if (raw_bps == 0u) {
                for (uint32_t i = 0u; i < cnt; i++)
                    out[idx++] = 0;
            } else {
                for (uint32_t i = 0u; i < cnt; i++) {
                    if (bs_read_s(bs, (int)raw_bps, &out[idx++]) < 0)
                        return -6;
                }
            }
            byte_pos = bs->byte_pos;
            bit_buf = bs->bit_buf;
            bit_cnt = bs->bit_cnt;
            since_yield += cnt;
            if (since_yield >= 512u) {
                since_yield = 0u;
                flac_yield();
            }
        } else if (param > 23u) {
            bs->byte_pos = byte_pos;
            bs->bit_buf = bit_buf;
            bs->bit_cnt = bit_cnt;
            for (uint32_t i = 0u; i < cnt; i++) {
                uint32_t q = 0u, rem = 0u;
                if (bs_read_unary(bs, &q) < 0 || bs_read_u(bs, (int)param, &rem) < 0)
                    return -7;
                uint32_t u = (q << param) | rem;
                out[idx++] = (int32_t)((u >> 1) ^ (uint32_t)(-(int32_t)(u & 1u)));
            }
            byte_pos = bs->byte_pos;
            bit_buf = bs->bit_buf;
            bit_cnt = bs->bit_cnt;
            since_yield += cnt;
            if (since_yield >= 512u) {
                since_yield = 0u;
                flac_yield();
            }
        } else {
            uint32_t pmask = (1u << param) - 1u;
            uint32_t rem_cnt = cnt;
            while (rem_cnt > 0u) {
                uint32_t step = (rem_cnt > 512u) ? 512u : rem_cnt;
                for (uint32_t i = 0u; i < step; i++) {
                    uint32_t q = 0u;
                    for (;;) {
                        if (bit_cnt <= 23 && byte_pos < len) {
                            while (bit_cnt <= 23 && byte_pos < len) {
                                bit_buf = (bit_buf << 8) | buf[byte_pos++];
                                bit_cnt += 8;
                            }
                        } else if (bit_cnt == 0) {
                            return -7;
                        }
                        if (bit_cnt >= 8) {
                            uint32_t top8 = (bit_buf >> (bit_cnt - 8)) & 0xFFu;
                            uint32_t lz = g_clz8[top8];
                            if (lz < 8u) {
                                q += lz;
                                bit_cnt -= (int)(lz + 1u);
                                break;
                            }
                            q += 8u;
                            bit_cnt -= 8;
                        } else {
                            uint32_t top8 = (bit_buf << (8 - bit_cnt)) & 0xFFu;
                            uint32_t lz = g_clz8[top8];
                            if (lz < (uint32_t)bit_cnt) {
                                q += lz;
                                bit_cnt -= (int)(lz + 1u);
                                break;
                            }
                            q += (uint32_t)bit_cnt;
                            bit_cnt = 0;
                        }
                        if (q > 0x0FFFFFFFu)
                            return -7;
                    }
                    while (bit_cnt < (int)param && byte_pos < len) {
                        bit_buf = (bit_buf << 8) | buf[byte_pos++];
                        bit_cnt += 8;
                    }
                    if (bit_cnt < (int)param)
                        return -7;
                    bit_cnt -= (int)param;
                    uint32_t rem = (bit_buf >> bit_cnt) & pmask;
                    uint32_t u = (q << param) | rem;
                    out[idx++] = (int32_t)((u >> 1) ^ (uint32_t)(-(int32_t)(u & 1u)));
                }
                rem_cnt -= step;
                since_yield += step;
                if (since_yield >= 512u) {
                    since_yield = 0u;
                    flac_yield();
                }
            }
        }
    }
    bs->byte_pos = byte_pos;
    bs->bit_buf = bit_buf;
    bs->bit_cnt = bit_cnt;
    return 0;
}

static __attribute__((used, noinline)) int decode_subframe(bs_t *bs, int32_t *out, uint32_t blk_size, int bps)
{
    uint32_t hdr = 0u;
    if (bs_read_u(bs, 8, &hdr) < 0 || (hdr & 0x80u) != 0u)
        return -1;

    uint32_t stype = (hdr >> 1) & 0x3Fu;
    uint32_t wasted = 0u;
    if (hdr & 1u) {
        if (bs_read_unary(bs, &wasted) < 0)
            return -2;
        wasted += 1u;
        if ((int)wasted >= bps)
            return -3;
        bps -= (int)wasted;
    }

    if (stype == 0u) { // CONSTANT
        int32_t v = 0;
        if (bs_read_s(bs, bps, &v) < 0)
            return -4;
        for (uint32_t i = 0u; i < blk_size; i++)
            out[i] = v;
    } else if (stype == 1u) { // VERBATIM
        for (uint32_t i = 0u; i < blk_size; i++) {
            if (bs_read_s(bs, bps, &out[i]) < 0)
                return -5;
        }
    } else if (stype >= 8u && stype <= 12u) { // FIXED
        uint32_t order = stype - 8u;
        if (order > blk_size)
            return -6;
        for (uint32_t i = 0u; i < order; i++) {
            if (bs_read_s(bs, bps, &out[i]) < 0)
                return -7;
        }
        if (decode_residual(bs, out, blk_size, order) < 0)
            return -8;
        switch (order) {
            case 0u:
                break;
            case 1u:
                for (uint32_t i = 1u; i < blk_size; i++)
                    out[i] += out[i - 1u];
                break;
            case 2u:
                for (uint32_t i = 2u; i < blk_size; i++)
                    out[i] += 2 * out[i - 1u] - out[i - 2u];
                break;
            case 3u:
                for (uint32_t i = 3u; i < blk_size; i++)
                    out[i] += 3 * (out[i - 1u] - out[i - 2u]) + out[i - 3u];
                break;
            case 4u:
                for (uint32_t i = 4u; i < blk_size; i++)
                    out[i] += 4 * (out[i - 1u] + out[i - 3u]) - 6 * out[i - 2u] - out[i - 4u];
                break;
            default:
                break;
        }
    } else if (stype >= 32u) { // LPC
        uint32_t order = stype - 31u;
        if (order > blk_size || order > 32u)
            return -9;
        for (uint32_t i = 0u; i < order; i++) {
            if (bs_read_s(bs, bps, &out[i]) < 0)
                return -10;
        }
        uint32_t prec_m1 = 0u;
        int32_t  shift = 0;
        if (bs_read_u(bs, 4, &prec_m1) < 0 || prec_m1 == 15u)
            return -11;
        int prec = (int)prec_m1 + 1;
        if (bs_read_s(bs, 5, &shift) < 0 || shift < 0)
            return -12;

        int32_t coef[32];
        for (uint32_t j = 0u; j < order; j++) {
            if (bs_read_s(bs, prec, &coef[j]) < 0)
                return -13;
        }
        if (decode_residual(bs, out, blk_size, order) < 0)
            return -14;

        if ((bps <= 16 && prec <= 12 && order <= 16u) ||
            (bps <= 16 && prec == 13 && order <= 8u) ||
            (bps == 17 && prec <= 12 && order <= 15u)) {
            if (order == 8u) {
                int32_t c0 = coef[0], c1 = coef[1], c2 = coef[2], c3 = coef[3];
                int32_t c4 = coef[4], c5 = coef[5], c6 = coef[6], c7 = coef[7];
                for (uint32_t blk = 8u; blk < blk_size; ) {
                    uint32_t end = blk + 512u;
                    if (end > blk_size) end = blk_size;
                    for (uint32_t i = blk; i < end; i++) {
                        int32_t sum = c0 * out[i - 1u] + c1 * out[i - 2u]
                                    + c2 * out[i - 3u] + c3 * out[i - 4u]
                                    + c4 * out[i - 5u] + c5 * out[i - 6u]
                                    + c6 * out[i - 7u] + c7 * out[i - 8u];
                        out[i] += (sum >> shift);
                    }
                    flac_yield();
                    blk = end;
                }
            } else if (order == 10u) {
                int32_t c0 = coef[0], c1 = coef[1], c2 = coef[2], c3 = coef[3], c4 = coef[4];
                int32_t c5 = coef[5], c6 = coef[6], c7 = coef[7], c8 = coef[8], c9 = coef[9];
                for (uint32_t blk = 10u; blk < blk_size; ) {
                    uint32_t end = blk + 512u;
                    if (end > blk_size) end = blk_size;
                    for (uint32_t i = blk; i < end; i++) {
                        int32_t sum = c0 * out[i - 1u] + c1 * out[i - 2u]
                                    + c2 * out[i - 3u] + c3 * out[i - 4u]
                                    + c4 * out[i - 5u] + c5 * out[i - 6u]
                                    + c6 * out[i - 7u] + c7 * out[i - 8u]
                                    + c8 * out[i - 9u] + c9 * out[i - 10u];
                        out[i] += (sum >> shift);
                    }
                    flac_yield();
                    blk = end;
                }
            } else if (order == 12u) {
                int32_t c0 = coef[0], c1 = coef[1], c2 = coef[2], c3 = coef[3];
                int32_t c4 = coef[4], c5 = coef[5], c6 = coef[6], c7 = coef[7];
                int32_t c8 = coef[8], c9 = coef[9], c10 = coef[10], c11 = coef[11];
                for (uint32_t blk = 12u; blk < blk_size; ) {
                    uint32_t end = blk + 512u;
                    if (end > blk_size) end = blk_size;
                    for (uint32_t i = blk; i < end; i++) {
                        int32_t sum = c0 * out[i - 1u]  + c1 * out[i - 2u]
                                    + c2 * out[i - 3u]  + c3 * out[i - 4u]
                                    + c4 * out[i - 5u]  + c5 * out[i - 6u]
                                    + c6 * out[i - 7u]  + c7 * out[i - 8u]
                                    + c8 * out[i - 9u]  + c9 * out[i - 10u]
                                    + c10 * out[i - 11u] + c11 * out[i - 12u];
                        out[i] += (sum >> shift);
                    }
                    flac_yield();
                    blk = end;
                }
            } else if (order <= 4u) {
                int32_t c0 = coef[0];
                int32_t c1 = (order > 1u) ? coef[1] : 0;
                int32_t c2 = (order > 2u) ? coef[2] : 0;
                int32_t c3 = (order > 3u) ? coef[3] : 0;
                for (uint32_t blk = order; blk < blk_size; ) {
                    uint32_t end = blk + 512u;
                    if (end > blk_size) end = blk_size;
                    for (uint32_t i = blk; i < end; i++) {
                        int32_t sum = c0 * out[i - 1u];
                        if (order > 1u) sum += c1 * out[i - 2u];
                        if (order > 2u) sum += c2 * out[i - 3u];
                        if (order > 3u) sum += c3 * out[i - 4u];
                        out[i] += (sum >> shift);
                    }
                    flac_yield();
                    blk = end;
                }
            } else {
                for (uint32_t blk = order; blk < blk_size; ) {
                    uint32_t end = blk + 512u;
                    if (end > blk_size)
                        end = blk_size;
                    for (uint32_t i = blk; i < end; i++) {
                        int32_t sum = 0;
                        uint32_t j = 0u;
                        while (j + 4u <= order) {
                            sum += coef[j] * out[i - 1u - j]
                                 + coef[j + 1u] * out[i - 2u - j]
                                 + coef[j + 2u] * out[i - 3u - j]
                                 + coef[j + 3u] * out[i - 4u - j];
                            j += 4u;
                        }
                        while (j < order) {
                            sum += coef[j] * out[i - 1u - j];
                            j++;
                        }
                        out[i] += (sum >> shift);
                    }
                    flac_yield();
                    blk = end;
                }
            }
        } else {
            for (uint32_t blk = order; blk < blk_size; ) {
                uint32_t end = blk + 512u;
                if (end > blk_size)
                    end = blk_size;
                for (uint32_t i = blk; i < end; i++) {
                    int64_t sum = 0;
                    for (uint32_t j = 0u; j < order; j++)
                        sum += (int64_t)coef[j] * (int64_t)out[i - 1u - j];
                    out[i] += (int32_t)(sum >> shift);
                }
                flac_yield();
                blk = end;
            }
        }
    } else {
        return -15;
    }

    if (wasted > 0u) {
        for (uint32_t i = 0u; i < blk_size; i++)
            out[i] = (int32_t)((uint32_t)out[i] << wasted);
    }
    return 0;
}

#if defined(__riscv) && defined(PANOTUNE_PMOD)
#define FLAC_BRAM_CH ((int32_t *)0x30000000u)

__attribute__((naked)) static int flac_subframe_bram_stack(
    bs_t *bs __attribute__((unused)), int32_t *out __attribute__((unused)),
    uint32_t blk_size __attribute__((unused)), int bps __attribute__((unused)))
{
    __asm__ volatile (
        "addi sp, sp, -16\n\t"
        "sw   ra, 12(sp)\n\t"
        "sw   s0, 8(sp)\n\t"
        "mv   s0, sp\n\t"
        "lui  sp, 0x30004\n\t"
        "call decode_subframe\n\t"
        "mv   sp, s0\n\t"
        "lw   s0, 8(sp)\n\t"
        "lw   ra, 12(sp)\n\t"
        "addi sp, sp, 16\n\t"
        "ret\n\t"
    );
}
#endif

// -----------------------------------------------------------------------------
// Frame Decode
// -----------------------------------------------------------------------------
static int flac_decode_subframes(flac_dec_t *d, uint32_t max_frames,
                                 uint32_t *ch_assign_out, int *bps_out,
                                 const int32_t **ch0_out, const int32_t **ch1_out)
{
    if (!d)
        return -1;
    if (d->pos >= d->len)
        return 0;

    uint32_t frame_start = d->pos;
    bs_t bs;
    bs_init(&bs, d->buf, d->len, frame_start);

    uint32_t sync_res = 0u;
    if (bs_read_u(&bs, 16, &sync_res) < 0 || (sync_res & 0xFFFEu) != 0xFFF8u)
        return -2;

    uint32_t bs_code = 0u, sr_code = 0u, ch_assign = 0u, bps_code = 0u, pad = 0u;
    if (bs_read_u(&bs, 4, &bs_code) < 0 ||
        bs_read_u(&bs, 4, &sr_code) < 0 ||
        bs_read_u(&bs, 4, &ch_assign) < 0 ||
        bs_read_u(&bs, 3, &bps_code) < 0 ||
        bs_read_u(&bs, 1, &pad) < 0 || pad != 0u)
        return -3;

    uint64_t fnum = 0u;
    if (decode_utf8_u64(&bs, &fnum) < 0)
        return -4;

    uint32_t blk_size = 0u;
    if (bs_code == 1u) blk_size = 192u;
    else if (bs_code >= 2u && bs_code <= 5u) blk_size = 576u << (bs_code - 2u);
    else if (bs_code == 6u) { uint32_t v = 0u; if (bs_read_u(&bs, 8, &v) < 0) return -5; blk_size = v + 1u; }
    else if (bs_code == 7u) { uint32_t v = 0u; if (bs_read_u(&bs, 16, &v) < 0) return -5; blk_size = v + 1u; }
    else if (bs_code >= 8u && bs_code <= 15u) blk_size = 256u << (bs_code - 8u);
    else return -5;

    if (blk_size == 0u || blk_size > FLAC_MAX_BLOCKSIZE || blk_size > max_frames)
        return -6;

    static const uint32_t sr_tab[12] = {
        0u, 88200u, 176400u, 192000u, 8000u, 16000u,
        22050u, 24000u, 32000u, 44100u, 48000u, 96000u
    };
    uint32_t hdr_sr = 0u;
    if (sr_code >= 1u && sr_code <= 11u) {
        hdr_sr = sr_tab[sr_code];
    } else if (sr_code == 12u) {
        uint32_t v = 0u;
        if (bs_read_u(&bs, 8, &v) < 0) return -7;
        hdr_sr = v * 1000u;
    } else if (sr_code == 13u || sr_code == 14u) {
        uint32_t v = 0u;
        if (bs_read_u(&bs, 16, &v) < 0) return -7;
        hdr_sr = (sr_code == 13u) ? v : (v * 10u);
    } else if (sr_code == 15u) {
        return -7;
    }

    uint32_t hdr_crc_end = bs_align_pos(&bs);
    uint32_t hdr_crc = 0u;
    if (bs_read_u(&bs, 8, &hdr_crc) < 0)
        return -8;
    if (crc8_update(0u, d->buf + frame_start, hdr_crc_end - frame_start) != (uint8_t)hdr_crc)
        return -9;
    if (hdr_sr != 0u)
        d->sample_rate = hdr_sr;

    int bps = d->bits_per_sample;
    switch (bps_code) {
        case 1u: bps = 8;  break;
        case 2u: bps = 12; break;
        case 4u: bps = 16; break;
        case 5u: bps = 20; break;
        case 6u: bps = 24; break;
        case 7u: bps = 32; break;
        default: break;
    }

    int ch0_bps = (ch_assign == 9u) ? (bps + 1) : bps;
    int ch1_bps = (ch_assign == 8u || ch_assign == 10u) ? (bps + 1) : bps;
    int is_stereo = (ch_assign == 1u || (ch_assign >= 8u && ch_assign <= 10u)) ? 1 : 0;
    if (!is_stereo && ch_assign != 0u)
        return -12;

#if defined(__riscv) && defined(PANOTUNE_PMOD)
    int32_t *bram_ch = FLAC_BRAM_CH;
    int rc0 = (blk_size <= 3072u)
              ? flac_subframe_bram_stack(&bs, bram_ch, blk_size, ch0_bps)
              : decode_subframe(&bs, bram_ch, blk_size, ch0_bps);
    if (rc0 < 0)
        return -10;
    flac_yield();
    if (is_stereo) {
        for (uint32_t i = 0u; i < blk_size; i++)
            d->ch0[i] = bram_ch[i];
        int rc1 = (blk_size <= 3072u)
                  ? flac_subframe_bram_stack(&bs, bram_ch, blk_size, ch1_bps)
                  : decode_subframe(&bs, bram_ch, blk_size, ch1_bps);
        if (rc1 < 0)
            return -11;
        *ch0_out = d->ch0;
        *ch1_out = bram_ch;
    } else {
        *ch0_out = bram_ch;
        *ch1_out = bram_ch;
    }
#else
    if (decode_subframe(&bs, d->ch0, blk_size, ch0_bps) < 0)
        return -10;
    flac_yield();
    if (is_stereo) {
        if (decode_subframe(&bs, d->ch1, blk_size, ch1_bps) < 0)
            return -11;
    }
    *ch0_out = d->ch0;
    *ch1_out = d->ch1;
#endif

    // Zero-pad to byte boundary and check CRC-16 footer
    if (bs.bit_cnt & 7) {
        uint32_t discard = 0u;
        (void)bs_read_u(&bs, bs.bit_cnt & 7, &discard);
    }
    uint32_t crc16_end = bs_align_pos(&bs);
    uint32_t foot_crc = 0u;
    bs_init(&bs, d->buf, d->len, crc16_end);
    if (bs_read_u(&bs, 16, &foot_crc) < 0)
        return -13;
    uint16_t calc_crc = 0u;
    uint32_t crc_tot  = crc16_end - frame_start;
    for (uint32_t off = 0u; off < crc_tot; off += 4096u) {
        uint32_t chunk = (crc_tot - off > 4096u) ? 4096u : (crc_tot - off);
        calc_crc = crc16_update(calc_crc, d->buf + frame_start + off, chunk);
        flac_yield();
    }
    if (calc_crc != (uint16_t)foot_crc)
        return -14;
    d->pos = crc16_end + 2u;
    *ch_assign_out = ch_assign;
    *bps_out = bps;
    return (int)blk_size;
}

int flac_decode_frame(flac_dec_t *d, int32_t *out_l, int32_t *out_r, uint32_t max_frames)
{
    if (!out_l || !out_r)
        return -1;
    uint32_t ch_assign = 0u;
    int bps = 16;
    const int32_t *c0 = 0, *c1 = 0;
    int r = flac_decode_subframes(d, max_frames, &ch_assign, &bps, &c0, &c1);
    if (r <= 0)
        return r;
    uint32_t blk_size = (uint32_t)r;

    // Channel assignment / decorrelation
    if (ch_assign == 0u) {
        for (uint32_t i = 0u; i < blk_size; i++)
            out_l[i] = out_r[i] = c0[i];
    } else if (ch_assign == 1u) {
        for (uint32_t i = 0u; i < blk_size; i++) {
            out_l[i] = c0[i];
            out_r[i] = c1[i];
        }
    } else if (ch_assign == 8u) {
        for (uint32_t i = 0u; i < blk_size; i++) {
            out_l[i] = c0[i];
            out_r[i] = c0[i] - c1[i];
        }
    } else if (ch_assign == 9u) {
        for (uint32_t i = 0u; i < blk_size; i++) {
            out_l[i] = c0[i] + c1[i];
            out_r[i] = c1[i];
        }
    } else { // 10: Mid-Side
        for (uint32_t i = 0u; i < blk_size; i++) {
            int32_t mid  = c0[i];
            int32_t side = c1[i];
            mid = (int32_t)(((uint32_t)mid << 1) | (uint32_t)(side & 1));
            out_l[i] = (mid + side) >> 1;
            out_r[i] = (mid - side) >> 1;
        }
    }
    return (int)blk_size;
}

int flac_decode_frame_16b(flac_dec_t *d, uint32_t *out_lr16, uint32_t max_frames)
{
    if (!out_lr16)
        return -1;
    uint32_t ch_assign = 0u;
    int bps = 16;
    const int32_t *c0 = 0, *c1 = 0;
    int r = flac_decode_subframes(d, max_frames, &ch_assign, &bps, &c0, &c1);
    if (r <= 0)
        return r;
    uint32_t blk_size = (uint32_t)r;
    int sh = (bps > 16) ? (bps - 16) : 0;

    if (ch_assign == 0u || (d->mono_downmix && ch_assign == 10u)) {
        for (uint32_t i = 0u; i < blk_size; i++) {
            uint16_t s = (uint16_t)(int16_t)(c0[i] >> sh);
            out_lr16[i] = (uint32_t)s | ((uint32_t)s << 16);
        }
    } else if (d->mono_downmix) {
        if (ch_assign == 1u) {
            for (uint32_t i = 0u; i < blk_size; i++) {
                int32_t m = (c0[i] + c1[i]) >> 1;
                uint16_t s = (uint16_t)(int16_t)(m >> sh);
                out_lr16[i] = (uint32_t)s | ((uint32_t)s << 16);
            }
        } else if (ch_assign == 8u) {
            for (uint32_t i = 0u; i < blk_size; i++) {
                int32_t m = c0[i] - (c1[i] >> 1);
                uint16_t s = (uint16_t)(int16_t)(m >> sh);
                out_lr16[i] = (uint32_t)s | ((uint32_t)s << 16);
            }
        } else { /* ch_assign == 9u */
            for (uint32_t i = 0u; i < blk_size; i++) {
                int32_t m = c1[i] + (c0[i] >> 1);
                uint16_t s = (uint16_t)(int16_t)(m >> sh);
                out_lr16[i] = (uint32_t)s | ((uint32_t)s << 16);
            }
        }
    } else if (ch_assign == 1u) {
        for (uint32_t i = 0u; i < blk_size; i++) {
            uint16_t l = (uint16_t)(int16_t)(c0[i] >> sh);
            uint16_t rv = (uint16_t)(int16_t)(c1[i] >> sh);
            out_lr16[i] = (uint32_t)l | ((uint32_t)rv << 16);
        }
    } else if (ch_assign == 8u) {
        for (uint32_t i = 0u; i < blk_size; i++) {
            int32_t s0 = c0[i];
            uint16_t l = (uint16_t)(int16_t)(s0 >> sh);
            uint16_t rv = (uint16_t)(int16_t)((s0 - c1[i]) >> sh);
            out_lr16[i] = (uint32_t)l | ((uint32_t)rv << 16);
        }
    } else if (ch_assign == 9u) {
        for (uint32_t i = 0u; i < blk_size; i++) {
            int32_t s1 = c1[i];
            uint16_t l = (uint16_t)(int16_t)((c0[i] + s1) >> sh);
            uint16_t rv = (uint16_t)(int16_t)(s1 >> sh);
            out_lr16[i] = (uint32_t)l | ((uint32_t)rv << 16);
        }
    } else { // 10: Mid-Side
        for (uint32_t i = 0u; i < blk_size; i++) {
            int32_t mid  = c0[i];
            int32_t side = c1[i];
            mid = (int32_t)(((uint32_t)mid << 1) | (uint32_t)(side & 1));
            uint16_t l = (uint16_t)(int16_t)(((mid + side) >> 1) >> sh);
            uint16_t rv = (uint16_t)(int16_t)(((mid - side) >> 1) >> sh);
            out_lr16[i] = (uint32_t)l | ((uint32_t)rv << 16);
        }
    }
    return (int)blk_size;
}

void flac_pack_16b(const int32_t *l, const int32_t *r, uint32_t n, uint8_t bps, uint32_t *out_lr16)
{
    int sh = (bps > 16u) ? (int)(bps - 16u) : 0;
    for (uint32_t i = 0u; i < n; i++) {
        uint16_t sl = (uint16_t)(int16_t)(l[i] >> sh);
        uint16_t sr = (uint16_t)(int16_t)(r[i] >> sh);
        out_lr16[i] = (uint32_t)sl | ((uint32_t)sr << 16);
    }
}

void flac_pack_24b(const int32_t *l, const int32_t *r, uint32_t n, uint8_t bps, uint32_t *out_lr24)
{
    int sh = (bps < 24u) ? (int)(24u - bps) : 0;
    for (uint32_t i = 0u; i < n; i++) {
        out_lr24[2u * i]      = ((uint32_t)l[i] << sh) & 0xFFFFFFu;
        out_lr24[2u * i + 1u] = ((uint32_t)r[i] << sh) & 0xFFFFFFu;
    }
}
