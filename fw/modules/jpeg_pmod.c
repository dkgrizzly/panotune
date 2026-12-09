// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Loadable Clean-Room Baseline & Progressive JPEG Artwork Decoder (jpeg.pmod)

#include "pmod_loader.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN jpeg_pmod_init
#define PMOD_EXIT_FN jpeg_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define JPEG_MAX_COMP   3u
#define JPEG_MAX_DIM    2048u
#define JPEG_DHT_FAST   9u
#define JPEG_DHT_FSIZE  (1u << JPEG_DHT_FAST)

typedef struct {
    uint16_t maxcode[18];
    int32_t  valptr[17];
    uint8_t  huffval[256];
    uint8_t  bits[17];
    uint16_t fast[JPEG_DHT_FSIZE]; /* bit8=valid, bits7..0=sym, bits15..12=codelen */
} jpeg_huff_t;

typedef struct {
    uint8_t  id;
    uint8_t  h_samp;
    uint8_t  v_samp;
    uint8_t  tq;
    uint8_t  td;
    uint8_t  ta;
    int32_t  dc_pred;
    uint32_t blocks_per_row;
    uint32_t h_blocks;
    uint32_t v_blocks;
} jpeg_comp_t;

typedef struct {
    const uint8_t *buf;
    uint32_t       len;
    uint32_t       pos;
    uint32_t       bitbuf;
    int            bitcnt;
    uint8_t        marker_hit;
    int            eobrun;
} jpeg_bs_t;

#define JPEG_PHASE_PARSE       0u
#define JPEG_PHASE_BASE_ROW    1u
#define JPEG_PHASE_PROG_SCAN   2u
#define JPEG_PHASE_PROG_RENDER 3u
#define JPEG_PHASE_DONE        4u
#define JPEG_STATE_MAGIC       0x4A504547u

typedef struct {
    uint32_t    magic;
    uint16_t    qtable[4][64];
    uint8_t     qvalid[4];
    jpeg_huff_t dht_dc[4];
    jpeg_huff_t dht_ac[4];
    jpeg_comp_t comp[JPEG_MAX_COMP];
    jpeg_bs_t   bs;
    int32_t     idct_ws[64];
    int16_t     blk[64];
    const uint8_t *data;
    uint32_t       len;
    uint16_t      *out_rgb565;
    uint32_t       target_w;
    uint32_t       target_h;
    uint8_t       *dyn;
    uint32_t       dyn_sz;
    uint32_t       pos;
    uint32_t       img_w;
    uint32_t       img_h;
    uint32_t       ncomp;
    uint32_t       dri;
    int            progressive;
    int            prog_alloc_done;
    int16_t       *prog_coefs;
    uint32_t       comp_coef_off[JPEG_MAX_COMP];
    uint32_t       max_h;
    uint32_t       max_v;
    uint32_t       mcu_cols;
    uint32_t       mcu_rows;
    const uint8_t *planes_c[JPEG_MAX_COMP];
    uint8_t       *planes_w[JPEG_MAX_COMP];
    uint16_t      *strip;
    uint32_t       dx0;
    uint32_t       dy0;
    uint32_t       dw;
    uint32_t       dh;
    uint32_t       rst_cnt;
    uint32_t       my;
    uint32_t       by;
    uint32_t       ns;
    uint8_t        scan_idx[JPEG_MAX_COMP];
    int            Ss;
    int            Se;
    int            Ah;
    int            Al;
    uint8_t        phase;
} jpeg_state_t;

static const pmod_kernel_api_t *g_api = 0;

static const uint8_t g_zz[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static void jpeg_poll_net(void)
{
    if (g_api &&
        g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, net_poll_rx) + sizeof(void *)) &&
        g_api->net_poll_rx) {
        g_api->net_poll_rx();
    }
}

static void j_memzero(void *dst, uint32_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    while (n > 0u && (((uintptr_t)d & 3u) != 0u)) {
        *d++ = 0u;
        n--;
    }
    typedef volatile uint32_t __attribute__((may_alias)) j_vu32_t;
    j_vu32_t *dw = (j_vu32_t *)d;
    uint32_t wcnt = 0u;
    while (n >= 4u) {
        *dw++ = 0u;
        n -= 4u;
        if ((++wcnt & 511u) == 0u)
            jpeg_poll_net();
    }
    d = (volatile uint8_t *)dw;
    while (n > 0u) {
        *d++ = 0u;
        n--;
    }
}

static int j_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb)
            return 0;
    }
    return (*a == 0 && *b == 0);
}

static uint16_t rd16be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void huff_build(jpeg_huff_t *h)
{
    uint32_t code = 0u;
    int k = 0;
    for (uint32_t i = 0u; i < JPEG_DHT_FSIZE; i++)
        h->fast[i] = 0u;

    for (int l = 1; l <= 16; l++) {
        if (h->bits[l] == 0u) {
            h->valptr[l]  = -1;
            h->maxcode[l] = 0u;
        } else {
            h->valptr[l] = k;
            uint32_t start_code = code;
            for (int j = 0; j < (int)h->bits[l]; j++) {
                if (l <= (int)JPEG_DHT_FAST && k < 256) {
                    uint32_t shift = JPEG_DHT_FAST - (uint32_t)l;
                    uint32_t base  = code << shift;
                    uint32_t cnt   = 1u << shift;
                    uint16_t entry = (uint16_t)(((uint32_t)l << 12) | 0x0100u | h->huffval[k]);
                    for (uint32_t m = 0u; m < cnt; m++)
                        h->fast[base + m] = entry;
                }
                code++;
                k++;
            }
            h->maxcode[l] = (uint16_t)(code - 1u);
            (void)start_code;
        }
        code <<= 1;
    }
    h->maxcode[17] = 0xFFFFu;
}

static void bs_init(jpeg_bs_t *bs, const uint8_t *buf, uint32_t len, uint32_t pos)
{
    bs->buf        = buf;
    bs->len        = len;
    bs->pos        = pos;
    bs->bitbuf     = 0u;
    bs->bitcnt     = 0;
    bs->marker_hit = 0u;
    bs->eobrun     = 0;
}

static void bs_fill(jpeg_bs_t *bs)
{
    while (bs->bitcnt <= 24) {
        uint8_t b = 0u;
        if (bs->marker_hit || bs->pos >= bs->len) {
            b = 0u;
        } else {
            b = bs->buf[bs->pos++];
            if (b == 0xFFu) {
                if (bs->pos >= bs->len) {
                    bs->marker_hit = 0xD9u;
                    b = 0u;
                } else {
                    uint8_t b2 = bs->buf[bs->pos];
                    if (b2 == 0x00u) {
                        bs->pos++;
                    } else if (b2 == 0xFFu) {
                        while (bs->pos < bs->len && bs->buf[bs->pos] == 0xFFu)
                            bs->pos++;
                        if (bs->pos < bs->len && bs->buf[bs->pos] == 0x00u) {
                            bs->pos++;
                        } else if (bs->pos < bs->len) {
                            bs->marker_hit = bs->buf[bs->pos];
                            bs->pos--;
                            b = 0u;
                        } else {
                            bs->marker_hit = 0xD9u;
                            b = 0u;
                        }
                    } else {
                        bs->marker_hit = b2;
                        bs->pos--;
                        b = 0u;
                    }
                }
            }
        }
        bs->bitbuf |= (uint32_t)b << (24 - bs->bitcnt);
        bs->bitcnt += 8;
    }
}

static inline uint32_t bs_peek(jpeg_bs_t *bs, int n)
{
    if (bs->bitcnt < n)
        bs_fill(bs);
    return bs->bitbuf >> (32 - n);
}

static inline void bs_drop(jpeg_bs_t *bs, int n)
{
    bs->bitbuf <<= n;
    bs->bitcnt  -= n;
}

static inline uint32_t bs_get_bits(jpeg_bs_t *bs, int n)
{
    if (n <= 0)
        return 0u;
    if (bs->bitcnt < n)
        bs_fill(bs);
    uint32_t v = bs->bitbuf >> (32 - n);
    bs->bitbuf <<= n;
    bs->bitcnt  -= n;
    return v;
}

static inline int32_t jpeg_extend(uint32_t v, int n)
{
    if (n <= 0)
        return 0;
    if (v < (1u << (n - 1)))
        return (int32_t)v - (int32_t)((1u << n) - 1u);
    return (int32_t)v;
}

static int huff_decode(jpeg_bs_t *bs, const jpeg_huff_t *h)
{
    uint32_t peek = bs_peek(bs, (int)JPEG_DHT_FAST);
    uint16_t f = h->fast[peek];
    if (f & 0x0100u) {
        int len = (int)(f >> 12);
        bs_drop(bs, len);
        return (int)(f & 0xFFu);
    }

    uint32_t code = peek;
    int l = (int)JPEG_DHT_FAST;
    bs_drop(bs, l);
    while (l <= 16) {
        if (h->valptr[l] >= 0 && code <= h->maxcode[l]) {
            uint32_t base_code = h->maxcode[l] - (uint32_t)(h->bits[l] - 1u);
            uint32_t idx = (uint32_t)h->valptr[l] + (code - base_code);
            if (idx >= 256u)
                return -1;
            return (int)h->huffval[idx];
        }
        code = (code << 1) | bs_get_bits(bs, 1);
        l++;
    }
    return -1;
}

/* Fixed-point separable 8x8 integer IDCT (clean-room AAN / Loeffler, Q12 constants) */
#define IDCT_F2F(c)   ((int32_t)(c))
#define F_0_298631336 1223
#define F_0_390180644 1598
#define F_0_541196100 2217
#define F_0_765366865 3135
#define F_0_899976223 3686
#define F_1_175875602 4816
#define F_1_501321110 6149
#define F_1_847759065 7568
#define F_1_961570560 8035
#define F_2_053119869 8409
#define F_2_562915447 10498
#define F_3_072711026 12586

static void jpeg_idct_1d(const int32_t *in, int step, int32_t *out, int out_step, int shift)
{
    int32_t s0 = in[0 * step];
    int32_t s1 = in[1 * step];
    int32_t s2 = in[2 * step];
    int32_t s3 = in[3 * step];
    int32_t s4 = in[4 * step];
    int32_t s5 = in[5 * step];
    int32_t s6 = in[6 * step];
    int32_t s7 = in[7 * step];

    int32_t t0, t1, t2, t3, p1, p2, p3, p4, p5;
    p2 = s2;
    p3 = s6;
    p1 = (p2 + p3) * F_0_541196100;
    t2 = p1 + p3 * (-F_1_847759065);
    t3 = p1 + p2 * F_0_765366865;
    p2 = s0;
    p3 = s4;
    t0 = (p2 + p3) * 4096;
    t1 = (p2 - p3) * 4096;
    int32_t x0 = t0 + t3;
    int32_t x3 = t0 - t3;
    int32_t x1 = t1 + t2;
    int32_t x2 = t1 - t2;

    t0 = s7;
    t1 = s5;
    t2 = s3;
    t3 = s1;
    p3 = t0 + t2;
    p4 = t1 + t3;
    p1 = t0 + t3;
    p2 = t1 + t2;
    p5 = (p3 + p4) * F_1_175875602;
    t0 *= F_0_298631336;
    t1 *= F_2_053119869;
    t2 *= F_3_072711026;
    t3 *= F_1_501321110;
    p1 = p5 + p1 * (-F_0_899976223);
    p2 = p5 + p2 * (-F_2_562915447);
    p3 *= (-F_1_961570560);
    p4 *= (-F_0_390180644);
    t3 += p1 + p4;
    t2 += p2 + p3;
    t1 += p2 + p4;
    t0 += p1 + p3;

    int32_t rnd = 1 << (shift - 1);
    out[0 * out_step] = (x0 + t3 + rnd) >> shift;
    out[7 * out_step] = (x0 - t3 + rnd) >> shift;
    out[1 * out_step] = (x1 + t2 + rnd) >> shift;
    out[6 * out_step] = (x1 - t2 + rnd) >> shift;
    out[2 * out_step] = (x2 + t1 + rnd) >> shift;
    out[5 * out_step] = (x2 - t1 + rnd) >> shift;
    out[3 * out_step] = (x3 + t0 + rnd) >> shift;
    out[4 * out_step] = (x3 - t0 + rnd) >> shift;
}

static void jpeg_idct_block(const int16_t coef[64], const uint16_t qt[64], int32_t ws[64], uint8_t out[64])
{
    int32_t dqt[64];
    for (int i = 0; i < 64; i++)
        dqt[i] = (int32_t)coef[i] * (int32_t)qt[i];
    for (int r = 0; r < 8; r++)
        jpeg_idct_1d(dqt + r * 8, 1, ws + r * 8, 1, 9);
    for (int c = 0; c < 8; c++)
        jpeg_idct_1d(ws + c, 8, ws + c, 8, 18);
    for (int i = 0; i < 64; i++) {
        int32_t v = ws[i] + 128;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        out[i] = (uint8_t)v;
    }
}

static inline uint16_t ycbcr_to_rgb565(uint8_t y, uint8_t cb, uint8_t cr)
{
    int32_t c  = (int32_t)y;
    int32_t db = (int32_t)cb - 128;
    int32_t dr = (int32_t)cr - 128;
    int32_t r  = c + ((91881 * dr + 32768) >> 16);
    int32_t g  = c - ((22554 * db + 46802 * dr + 32768) >> 16);
    int32_t b  = c + ((116130 * db + 32768) >> 16);
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return (uint16_t)((((uint32_t)r & 0xF8u) << 8) |
                      (((uint32_t)g & 0xFCu) << 3) |
                      ((uint32_t)b >> 3));
}

static int decode_baseline_block(jpeg_state_t *st, const jpeg_comp_t *c, jpeg_comp_t *cmut)
{
    int16_t *blk = st->blk;
    for (int i = 0; i < 64; i++)
        blk[i] = 0;

    int s = huff_decode(&st->bs, &st->dht_dc[c->td]);
    if (s < 0)
        return -1;
    int nbits = s & 0x0F;
    int32_t diff = nbits ? jpeg_extend(bs_get_bits(&st->bs, nbits), nbits) : 0;
    cmut->dc_pred += diff;
    blk[0] = (int16_t)cmut->dc_pred;

    int k = 1;
    const jpeg_huff_t *ac = &st->dht_ac[c->ta];
    while (k < 64) {
        int rs = huff_decode(&st->bs, ac);
        if (rs < 0)
            return -1;
        int r = (rs >> 4) & 0x0F;
        int sz = rs & 0x0F;
        if (sz == 0) {
            if (r == 15) {
                k += 16;
                continue;
            }
            break;
        }
        k += r;
        if (k >= 64)
            break;
        int32_t acv = jpeg_extend(bs_get_bits(&st->bs, sz), sz);
        blk[g_zz[k]] = (int16_t)acv;
        k++;
    }
    return 0;
}

static int decode_prog_block(jpeg_state_t *st, jpeg_comp_t *cmut, int16_t *blk,
                             int Ss, int Se, int Ah, int Al)
{
    if (Ss == 0 && Se == 0) {
        if (Ah == 0) {
            int s = huff_decode(&st->bs, &st->dht_dc[cmut->td]);
            if (s < 0) return -1;
            int nbits = s & 0x0F;
            int32_t diff = nbits ? jpeg_extend(bs_get_bits(&st->bs, nbits), nbits) : 0;
            cmut->dc_pred += diff;
            blk[0] = (int16_t)(cmut->dc_pred * (1 << Al));
        } else {
            if (bs_get_bits(&st->bs, 1))
                blk[0] = (int16_t)((uint16_t)blk[0] | (uint16_t)(1u << Al));
        }
        return 0;
    }

    const jpeg_huff_t *ac = &st->dht_ac[cmut->ta];
    if (Ah == 0) {
        if (st->bs.eobrun > 0) {
            st->bs.eobrun--;
            return 0;
        }
        int k = Ss;
        while (k <= Se) {
            int rs = huff_decode(&st->bs, ac);
            if (rs < 0) return -1;
            int r  = (rs >> 4) & 0x0F;
            int sz = rs & 0x0F;
            if (sz == 0) {
                if (r < 15) {
                    int eob = (1 << r) + (int)bs_get_bits(&st->bs, r);
                    st->bs.eobrun = eob - 1;
                    break;
                }
                k += 16;
                continue;
            }
            k += r;
            if (k > Se)
                break;
            int32_t v = jpeg_extend(bs_get_bits(&st->bs, sz), sz);
            blk[g_zz[k]] = (int16_t)(v * (1 << Al));
            k++;
        }
    } else {
        int bit = 1 << Al;
        int k = Ss;
        if (st->bs.eobrun == 0) {
            for (; k <= Se; k++) {
                int rs = huff_decode(&st->bs, ac);
                if (rs < 0) return -1;
                int r  = (rs >> 4) & 0x0F;
                int sz = rs & 0x0F;
                if (sz == 0) {
                    if (r < 15) {
                        st->bs.eobrun = (1 << r) + (int)bs_get_bits(&st->bs, r) - 1;
                        break;
                    }
                } else if (sz != 1) {
                    return -1;
                }
                int32_t nz = (sz == 1) ? (bs_get_bits(&st->bs, 1) ? bit : -bit) : 0;
                while (k <= Se) {
                    int16_t *p = &blk[g_zz[k]];
                    if (*p != 0) {
                        if (bs_get_bits(&st->bs, 1)) {
                            if ((*p & bit) == 0)
                                *p = (int16_t)(*p + (*p >= 0 ? bit : -bit));
                        }
                    } else {
                        if (r == 0) {
                            *p = (int16_t)nz;
                            break;
                        }
                        r--;
                    }
                    k++;
                }
            }
            if (k > Se)
                return 0;
        } else {
            st->bs.eobrun--;
        }
        for (; k <= Se; k++) {
            int16_t *p = &blk[g_zz[k]];
            if (*p != 0 && bs_get_bits(&st->bs, 1)) {
                if ((*p & bit) == 0)
                    *p = (int16_t)(*p + (*p >= 0 ? bit : -bit));
            }
        }
    }
    return 0;
}

static void scale_blit_strip(uint16_t *out, uint32_t target_w, uint32_t target_h,
                             uint32_t dx0, uint32_t dy0, uint32_t dw, uint32_t dh,
                             uint32_t img_w, uint32_t img_h,
                             const uint16_t *strip, uint32_t strip_y0, uint32_t strip_h)
{
    for (uint32_t y = 0u; y < dh; y++) {
        uint32_t sy = (y * img_h + (dh >> 1)) / dh;
        if (sy >= img_h) sy = img_h - 1u;
        if (sy < strip_y0 || sy >= strip_y0 + strip_h)
            continue;
        const uint16_t *srow = strip + (sy - strip_y0) * img_w;
        uint16_t *drow = out + (dy0 + y) * target_w + dx0;
        if (dw == img_w) {
            for (uint32_t x = 0u; x < dw; x++)
                drow[x] = srow[x];
        } else {
            for (uint32_t x = 0u; x < dw; x++) {
                uint32_t sx = (x * img_w + (dw >> 1)) / dw;
                if (sx >= img_w) sx = img_w - 1u;
                drow[x] = srow[sx];
            }
        }
        jpeg_poll_net();
    }
}

static void render_mcu_row_to_strip(jpeg_state_t *st, uint32_t ncomp,
                                    uint32_t img_w, uint32_t max_h, uint32_t max_v,
                                    const uint8_t *mcu_planes[JPEG_MAX_COMP],
                                    uint32_t mcu_cols, uint16_t *strip)
{
    uint32_t mcu_w = max_h * 8u;
    uint32_t mcu_h = max_v * 8u;

    for (uint32_t mx = 0u; mx < mcu_cols; mx++) {
        if ((mx & 3u) == 0u)
            jpeg_poll_net();
        for (uint32_t py = 0u; py < mcu_h; py++) {
            for (uint32_t px = 0u; px < mcu_w; px++) {
                uint32_t gx = mx * mcu_w + px;
                if (gx >= img_w)
                    continue;
                uint16_t rgb565;
                if (ncomp == 1u) {
                    const uint8_t *yp = mcu_planes[0] + (mx * (st->comp[0].h_samp * st->comp[0].v_samp) +
                                        (py >> 3) * st->comp[0].h_samp + (px >> 3)) * 64u;
                    uint8_t yv = yp[(py & 7u) * 8u + (px & 7u)];
                    rgb565 = (uint16_t)((((uint32_t)yv & 0xF8u) << 8) |
                                        (((uint32_t)yv & 0xFCu) << 3) |
                                        ((uint32_t)yv >> 3));
                } else {
                    uint8_t vals[3];
                    for (uint32_t ci = 0u; ci < 3u; ci++) {
                        uint32_t cx = (px * st->comp[ci].h_samp) / max_h;
                        uint32_t cy = (py * st->comp[ci].v_samp) / max_v;
                        uint32_t bidx = mx * (st->comp[ci].h_samp * st->comp[ci].v_samp) +
                                        (cy >> 3) * st->comp[ci].h_samp + (cx >> 3);
                        vals[ci] = mcu_planes[ci][bidx * 64u + (cy & 7u) * 8u + (cx & 7u)];
                    }
                    rgb565 = ycbcr_to_rgb565(vals[0], vals[1], vals[2]);
                }
                strip[py * img_w + gx] = rgb565;
            }
        }
    }
}

static void calc_fit_rect(uint32_t img_w, uint32_t img_h, uint32_t target_w, uint32_t target_h,
                          uint32_t *dx0, uint32_t *dy0, uint32_t *dw, uint32_t *dh)
{
    if (img_w * target_h >= target_w * img_h) {
        *dw = target_w;
        *dh = (img_h * target_w + (img_w >> 1)) / img_w;
        if (*dh < 1u) *dh = 1u;
        if (*dh > target_h) *dh = target_h;
    } else {
        *dh = target_h;
        *dw = (img_w * target_h + (img_h >> 1)) / img_h;
        if (*dw < 1u) *dw = 1u;
        if (*dw > target_w) *dw = target_w;
    }
    *dx0 = (target_w - *dw) >> 1;
    *dy0 = (target_h - *dh) >> 1;
}

static void skip_restart(jpeg_bs_t *bs, jpeg_comp_t *comps, uint32_t ncomp)
{
    for (uint32_t i = 0u; i < ncomp; i++)
        comps[i].dc_pred = 0;
    bs->eobrun = 0;
    if (bs->marker_hit >= 0xD0u && bs->marker_hit <= 0xD7u) {
        bs->pos += 2u;
    } else {
        while (bs->pos + 1u < bs->len) {
            if (bs->buf[bs->pos] == 0xFFu && bs->buf[bs->pos + 1u] >= 0xD0u &&
                bs->buf[bs->pos + 1u] <= 0xD7u) {
                bs->pos += 2u;
                break;
            }
            if (bs->buf[bs->pos] == 0xFFu && bs->buf[bs->pos + 1u] != 0x00u &&
                bs->buf[bs->pos + 1u] != 0xFFu) {
                break;
            }
            bs->pos++;
        }
    }
    bs->bitbuf     = 0u;
    bs->bitcnt     = 0;
    bs->marker_hit = 0u;
}

static int jpeg_probe(const uint8_t *data, uint32_t len)
{
    return (data && len >= 4u && data[0] == 0xFFu && data[1] == 0xD8u && data[2] == 0xFFu) ? 1 : 0;
}

static int jpeg_parse_until_sos(jpeg_state_t *st)
{
    const uint8_t *data = st->data;
    uint32_t len = st->len;

    while (st->pos + 1u < len) {
        if (data[st->pos] != 0xFFu) {
            st->pos++;
            continue;
        }
        while (st->pos < len && data[st->pos] == 0xFFu)
            st->pos++;
        if (st->pos >= len)
            break;
        uint8_t mk = data[st->pos++];
        if (mk == 0x00u || mk == 0xD8u || (mk >= 0xD0u && mk <= 0xD7u))
            continue;
        if (mk == 0xD9u)
            break;

        if (st->pos + 2u > len)
            return -2;
        uint16_t seg_len = rd16be(data + st->pos);
        if (seg_len < 2u || st->pos + seg_len > len)
            return -2;
        const uint8_t *seg = data + st->pos + 2u;
        uint32_t pay_len = (uint32_t)seg_len - 2u;
        st->pos += seg_len;

        if (mk == 0xDBu) { /* DQT */
            uint32_t p = 0u;
            while (p < pay_len) {
                uint8_t pq_tq = seg[p++];
                uint8_t pq = pq_tq >> 4;
                uint8_t tq = pq_tq & 0x0Fu;
                if (tq >= 4u) return -3;
                uint32_t need = (pq != 0u) ? 128u : 64u;
                if (p + need > pay_len) return -3;
                for (uint32_t i = 0u; i < 64u; i++) {
                    st->qtable[tq][g_zz[i]] = pq ? rd16be(seg + p + i * 2u) : (uint16_t)seg[p + i];
                }
                st->qvalid[tq] = 1u;
                p += need;
            }
        } else if (mk == 0xC4u) { /* DHT */
            uint32_t p = 0u;
            while (p + 17u <= pay_len) {
                uint8_t tc_th = seg[p++];
                uint8_t tc = (tc_th >> 4) & 1u;
                uint8_t th = tc_th & 0x0Fu;
                if (th >= 4u) return -4;
                jpeg_huff_t *ht = tc ? &st->dht_ac[th] : &st->dht_dc[th];
                uint32_t total = 0u;
                for (int i = 1; i <= 16; i++) {
                    ht->bits[i] = seg[p++];
                    total += ht->bits[i];
                }
                if (total > 256u || p + total > pay_len)
                    return -4;
                for (uint32_t i = 0u; i < total; i++)
                    ht->huffval[i] = seg[p++];
                huff_build(ht);
            }
        } else if (mk == 0xDDu) { /* DRI */
            if (pay_len >= 2u)
                st->dri = rd16be(seg);
        } else if (mk == 0xC0u || mk == 0xC2u) { /* SOF0 / SOF2 */
            if (pay_len < 6u) return -5;
            if (seg[0] != 8u) return -5;
            st->img_h = rd16be(seg + 1u);
            st->img_w = rd16be(seg + 3u);
            st->ncomp = seg[5];
            st->progressive = (mk == 0xC2u) ? 1 : 0;
            if (st->img_w == 0u || st->img_h == 0u || st->img_w > JPEG_MAX_DIM || st->img_h > JPEG_MAX_DIM)
                return -5;
            if ((st->ncomp != 1u && st->ncomp != 3u) || pay_len < 6u + st->ncomp * 3u)
                return -5;
            st->max_h = 1u;
            st->max_v = 1u;
            for (uint32_t i = 0u; i < st->ncomp; i++) {
                st->comp[i].id     = seg[6u + i * 3u + 0u];
                uint8_t hv         = seg[6u + i * 3u + 1u];
                st->comp[i].h_samp = (uint8_t)(hv >> 4);
                st->comp[i].v_samp = (uint8_t)(hv & 0x0Fu);
                st->comp[i].tq     = seg[6u + i * 3u + 2u];
                if (st->comp[i].h_samp == 0u || st->comp[i].h_samp > 2u ||
                    st->comp[i].v_samp == 0u || st->comp[i].v_samp > 2u ||
                    st->comp[i].tq >= 4u)
                    return -5;
                if (st->comp[i].h_samp > st->max_h) st->max_h = st->comp[i].h_samp;
                if (st->comp[i].v_samp > st->max_v) st->max_v = st->comp[i].v_samp;
            }
            uint32_t mcu_w = st->max_h * 8u;
            uint32_t mcu_h = st->max_v * 8u;
            st->mcu_cols = (st->img_w + mcu_w - 1u) / mcu_w;
            st->mcu_rows = (st->img_h + mcu_h - 1u) / mcu_h;
            for (uint32_t i = 0u; i < st->ncomp; i++) {
                st->comp[i].h_blocks = (st->img_w * st->comp[i].h_samp + (st->max_h * 8u - 1u)) / (st->max_h * 8u);
                st->comp[i].v_blocks = (st->img_h * st->comp[i].v_samp + (st->max_v * 8u - 1u)) / (st->max_v * 8u);
                st->comp[i].blocks_per_row = st->mcu_cols * st->comp[i].h_samp;
            }
            if (st->progressive && !st->prog_alloc_done) {
                uint32_t total_blks = 0u;
                for (uint32_t i = 0u; i < st->ncomp; i++) {
                    st->comp_coef_off[i] = total_blks * 64u;
                    total_blks += (st->mcu_cols * st->comp[i].h_samp) * (st->mcu_rows * st->comp[i].v_samp);
                }
                if ((uint64_t)total_blks * 128u > st->dyn_sz)
                    return -6;
                st->prog_coefs = (int16_t *)st->dyn;
                j_memzero(st->prog_coefs, total_blks * 128u);
                st->prog_alloc_done = 1;
            }
        } else if (mk == 0xDAu) { /* SOS */
            if (st->progressive < 0 || pay_len < 1u) return -7;
            uint32_t ns = seg[0];
            if (ns == 0u || ns > st->ncomp || pay_len < 1u + ns * 2u + 3u)
                return -7;
            st->ns = ns;
            for (uint32_t i = 0u; i < ns; i++) {
                uint8_t cid = seg[1u + i * 2u];
                uint8_t td_ta = seg[2u + i * 2u];
                int found = -1;
                for (uint32_t c = 0u; c < st->ncomp; c++) {
                    if (st->comp[c].id == cid) {
                        found = (int)c;
                        break;
                    }
                }
                if (found < 0) return -7;
                st->scan_idx[i] = (uint8_t)found;
                st->comp[found].td = td_ta >> 4;
                st->comp[found].ta = td_ta & 0x0Fu;
                if (st->comp[found].td >= 4u || st->comp[found].ta >= 4u)
                    return -7;
                st->comp[found].dc_pred = 0;
            }
            st->Ss = (int)seg[1u + ns * 2u];
            st->Se = (int)seg[2u + ns * 2u];
            uint8_t ah_al = seg[3u + ns * 2u];
            st->Ah = (ah_al >> 4) & 0x0F;
            st->Al = ah_al & 0x0F;
            if (st->Ss > st->Se || st->Se >= 64)
                return -7;

            bs_init(&st->bs, data, len, st->pos);
            st->rst_cnt = 0u;
            st->my      = 0u;
            st->by      = 0u;

            if (!st->progressive) {
                uint32_t mcu_h = st->max_v * 8u;
                uint32_t off = 0u;
                for (uint32_t c = 0u; c < JPEG_MAX_COMP; c++) {
                    st->planes_c[c] = 0;
                    st->planes_w[c] = 0;
                }
                for (uint32_t c = 0u; c < st->ncomp; c++) {
                    uint32_t pb = st->mcu_cols * st->comp[c].h_samp * st->comp[c].v_samp * 64u;
                    if (off + pb > st->dyn_sz)
                        return -8;
                    st->planes_w[c] = st->dyn + off;
                    st->planes_c[c] = st->planes_w[c];
                    off += pb;
                }
                uint32_t strip_sz = st->img_w * mcu_h * 2u;
                if (off + strip_sz > st->dyn_sz)
                    return -8;
                st->strip = (uint16_t *)(st->dyn + off);
                calc_fit_rect(st->img_w, st->img_h, st->target_w, st->target_h,
                              &st->dx0, &st->dy0, &st->dw, &st->dh);
                st->phase = JPEG_PHASE_BASE_ROW;
                return 1;
            } else {
                st->phase = JPEG_PHASE_PROG_SCAN;
                return 1;
            }
        }
    }

    if (st->progressive == 1 && st->prog_alloc_done && st->prog_coefs) {
        uint32_t used_coefs = 0u;
        for (uint32_t c = 0u; c < st->ncomp; c++) {
            uint32_t cnt = st->mcu_cols * st->comp[c].h_samp * st->mcu_rows * st->comp[c].v_samp;
            used_coefs += cnt * 128u;
        }
        uint8_t *rem_dyn = st->dyn + used_coefs;
        uint32_t rem_sz  = (st->dyn_sz > used_coefs) ? (st->dyn_sz - used_coefs) : 0u;
        uint32_t mcu_h = st->max_v * 8u;
        uint32_t off = 0u;
        for (uint32_t c = 0u; c < JPEG_MAX_COMP; c++) {
            st->planes_c[c] = 0;
            st->planes_w[c] = 0;
        }
        for (uint32_t c = 0u; c < st->ncomp; c++) {
            uint32_t pb = st->mcu_cols * st->comp[c].h_samp * st->comp[c].v_samp * 64u;
            if (off + pb > rem_sz)
                return -10;
            st->planes_w[c] = rem_dyn + off;
            st->planes_c[c] = st->planes_w[c];
            off += pb;
        }
        if (off + st->img_w * mcu_h * 2u > rem_sz)
            return -10;
        st->strip = (uint16_t *)(rem_dyn + off);
        calc_fit_rect(st->img_w, st->img_h, st->target_w, st->target_h,
                      &st->dx0, &st->dy0, &st->dw, &st->dh);
        st->my    = 0u;
        st->phase = JPEG_PHASE_PROG_RENDER;
        return 1;
    }

    return -11;
}

static int jpeg_decode_begin(const uint8_t *data, uint32_t len,
                             uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                             void *scratch, uint32_t scratch_size)
{
    if (!jpeg_probe(data, len) || !out_rgb565 || target_w == 0u || target_h == 0u ||
        !scratch || scratch_size < sizeof(jpeg_state_t) + 65536u)
        return -1;

    uintptr_t s_addr    = ((uintptr_t)scratch + 15u) & ~(uintptr_t)15u;
    uint32_t  align_pad = (uint32_t)(s_addr - (uintptr_t)scratch);
    if (align_pad + sizeof(jpeg_state_t) >= scratch_size)
        return -1;
    uint8_t *work    = (uint8_t *)s_addr;
    uint32_t work_sz = scratch_size - align_pad;

    jpeg_state_t *st = (jpeg_state_t *)work;
    j_memzero(st, (uint32_t)sizeof(*st));
    uint32_t st_used = ((uint32_t)sizeof(*st) + 15u) & ~15u;

    st->magic       = JPEG_STATE_MAGIC;
    st->data        = data;
    st->len         = len;
    st->out_rgb565  = out_rgb565;
    st->target_w    = target_w;
    st->target_h    = target_h;
    st->dyn         = work + st_used;
    st->dyn_sz      = work_sz - st_used;
    st->pos         = 2u;
    st->progressive = -1;
    st->max_h       = 1u;
    st->max_v       = 1u;
    st->phase       = JPEG_PHASE_PARSE;

    j_memzero(out_rgb565, target_w * target_h * 2u);

    int rc = jpeg_parse_until_sos(st);
    return (rc < 0) ? rc : 0;
}

static int jpeg_decode_step(void *scratch)
{
    if (!scratch)
        return -1;
    uintptr_t s_addr = ((uintptr_t)scratch + 15u) & ~(uintptr_t)15u;
    jpeg_state_t *st = (jpeg_state_t *)s_addr;
    if (st->magic != JPEG_STATE_MAGIC)
        return -1;

    if (st->phase == JPEG_PHASE_BASE_ROW) {
        if (st->my >= st->mcu_rows) {
            st->phase = JPEG_PHASE_DONE;
            return 0;
        }
        uint32_t mcu_h = st->max_v * 8u;
        for (uint32_t mx = 0u; mx < st->mcu_cols; mx++) {
            if ((mx & 3u) == 0u)
                jpeg_poll_net();
            if (st->dri != 0u && st->rst_cnt == st->dri) {
                skip_restart(&st->bs, st->comp, st->ncomp);
                st->rst_cnt = 0u;
            }
            for (uint32_t si = 0u; si < st->ns; si++) {
                uint32_t ci = st->scan_idx[si];
                jpeg_comp_t *cp = &st->comp[ci];
                uint32_t nb = (uint32_t)cp->h_samp * (uint32_t)cp->v_samp;
                for (uint32_t b = 0u; b < nb; b++) {
                    if (decode_baseline_block(st, cp, cp) != 0)
                        return -9;
                    uint8_t *dst_blk = st->planes_w[ci] + (mx * nb + b) * 64u;
                    jpeg_idct_block(st->blk, st->qtable[cp->tq], st->idct_ws, dst_blk);
                }
            }
            st->rst_cnt++;
        }
        render_mcu_row_to_strip(st, st->ncomp, st->img_w, st->max_h, st->max_v,
                                st->planes_c, st->mcu_cols, st->strip);
        scale_blit_strip(st->out_rgb565, st->target_w, st->target_h,
                         st->dx0, st->dy0, st->dw, st->dh,
                         st->img_w, st->img_h, st->strip, st->my * mcu_h, mcu_h);
        st->my++;
        if (st->my >= st->mcu_rows) {
            st->phase = JPEG_PHASE_DONE;
            return 0;
        }
        return 1;
    }

    if (st->phase == JPEG_PHASE_PROG_SCAN) {
        int scan_done = 0;
        if (st->ns == 1u) {
            uint32_t ci = st->scan_idx[0];
            jpeg_comp_t *cp = &st->comp[ci];
            if (st->by < cp->v_blocks) {
                for (uint32_t bx = 0u; bx < cp->h_blocks; bx++) {
                    if ((bx & 3u) == 0u)
                        jpeg_poll_net();
                    if (st->dri != 0u && st->rst_cnt == st->dri) {
                        skip_restart(&st->bs, st->comp, st->ncomp);
                        st->rst_cnt = 0u;
                    }
                    uint32_t bidx = st->by * cp->blocks_per_row + bx;
                    if (decode_prog_block(st, cp, st->prog_coefs + st->comp_coef_off[ci] + bidx * 64u,
                                          st->Ss, st->Se, st->Ah, st->Al) != 0)
                        return -9;
                    st->rst_cnt++;
                }
                st->by++;
            }
            if (st->by >= cp->v_blocks)
                scan_done = 1;
        } else {
            if (st->my < st->mcu_rows) {
                for (uint32_t mx = 0u; mx < st->mcu_cols; mx++) {
                    if ((mx & 3u) == 0u)
                        jpeg_poll_net();
                    if (st->dri != 0u && st->rst_cnt == st->dri) {
                        skip_restart(&st->bs, st->comp, st->ncomp);
                        st->rst_cnt = 0u;
                    }
                    for (uint32_t si = 0u; si < st->ns; si++) {
                        uint32_t ci = st->scan_idx[si];
                        jpeg_comp_t *cp = &st->comp[ci];
                        for (uint32_t vy = 0u; vy < cp->v_samp; vy++) {
                            for (uint32_t hx = 0u; hx < cp->h_samp; hx++) {
                                uint32_t by = st->my * cp->v_samp + vy;
                                uint32_t bx = mx * cp->h_samp + hx;
                                uint32_t bidx = by * cp->blocks_per_row + bx;
                                if (decode_prog_block(st, cp, st->prog_coefs + st->comp_coef_off[ci] + bidx * 64u,
                                                      st->Ss, st->Se, st->Ah, st->Al) != 0)
                                    return -9;
                            }
                        }
                    }
                    st->rst_cnt++;
                }
                st->my++;
            }
            if (st->my >= st->mcu_rows)
                scan_done = 1;
        }
        if (!scan_done)
            return 1;

        uint32_t pos = st->bs.pos;
        if (st->bs.marker_hit == 0u) {
            while (pos < st->len && !(st->data[pos] == 0xFFu && pos + 1u < st->len &&
                                      st->data[pos + 1u] != 0x00u && st->data[pos + 1u] != 0xFFu))
                pos++;
        }
        st->pos   = pos;
        st->phase = JPEG_PHASE_PARSE;
        int rc    = jpeg_parse_until_sos(st);
        return (rc < 0) ? rc : 1;
    }

    if (st->phase == JPEG_PHASE_PROG_RENDER) {
        if (st->my >= st->mcu_rows) {
            st->phase = JPEG_PHASE_DONE;
            return 0;
        }
        uint32_t mcu_h = st->max_v * 8u;
        for (uint32_t c = 0u; c < st->ncomp; c++) {
            jpeg_comp_t *cp = &st->comp[c];
            uint32_t nb = (uint32_t)cp->h_samp * (uint32_t)cp->v_samp;
            for (uint32_t mx = 0u; mx < st->mcu_cols; mx++) {
                if ((mx & 3u) == 0u)
                    jpeg_poll_net();
                for (uint32_t vy = 0u; vy < cp->v_samp; vy++) {
                    for (uint32_t hx = 0u; hx < cp->h_samp; hx++) {
                        uint32_t bidx = (st->my * cp->v_samp + vy) * cp->blocks_per_row +
                                        (mx * cp->h_samp + hx);
                        uint8_t *dst_blk = st->planes_w[c] + (mx * nb + vy * cp->h_samp + hx) * 64u;
                        jpeg_idct_block(st->prog_coefs + st->comp_coef_off[c] + bidx * 64u,
                                        st->qtable[cp->tq], st->idct_ws, dst_blk);
                    }
                }
            }
        }
        render_mcu_row_to_strip(st, st->ncomp, st->img_w, st->max_h, st->max_v,
                                st->planes_c, st->mcu_cols, st->strip);
        scale_blit_strip(st->out_rgb565, st->target_w, st->target_h,
                         st->dx0, st->dy0, st->dw, st->dh,
                         st->img_w, st->img_h, st->strip, st->my * mcu_h, mcu_h);
        st->my++;
        if (st->my >= st->mcu_rows) {
            st->phase = JPEG_PHASE_DONE;
            return 0;
        }
        return 1;
    }

    return 0;
}

static int jpeg_decode_rgb565(const uint8_t *data, uint32_t len,
                              uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                              void *scratch, uint32_t scratch_size)
{
    int rc = jpeg_decode_begin(data, len, out_rgb565, target_w, target_h, scratch, scratch_size);
    if (rc != 0)
        return rc;
    while ((rc = jpeg_decode_step(scratch)) > 0)
        jpeg_poll_net();
    return rc;
}

static const pmod_image_ops_t g_jpeg_ops = {
    .name          = "jpeg",
    .exts          = "jpg,jpeg",
    .probe         = jpeg_probe,
    .decode_rgb565 = jpeg_decode_rgb565,
    .ops_size      = (uint32_t)sizeof(pmod_image_ops_t),
    .decode_begin  = jpeg_decode_begin,
    .decode_step   = jpeg_decode_step
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    (void)j_eq_ci;
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, register_image) +
                                   sizeof(api->register_image)) ||
        !api->register_image)
        return -2;
    g_api = api;
    if (api->register_image(&g_jpeg_ops) != 0)
        return -3;
    if (api->log_puts)
        api->log_puts("JPEG_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    g_api = 0;
}
