// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Loadable Clean-Room PNG Artwork Decoder (png.pmod)

#include "pmod_loader.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN png_pmod_init
#define PMOD_EXIT_FN png_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define PNG_MAX_DIM     2048u
#define PNG_WIN_SIZE    32768u
#define PNG_WIN_MASK    (PNG_WIN_SIZE - 1u)
#define PNG_HUFF_FAST   9u
#define PNG_HUFF_FSIZE  (1u << PNG_HUFF_FAST)

typedef struct {
    uint16_t counts[16];
    uint16_t first_code[16];
    int16_t  first_sym[16];
    uint16_t syms[288];
    uint16_t fast[PNG_HUFF_FSIZE]; /* bit15=valid, bits14..11=len, bits8..0=sym */
} inf_huff_t;

typedef struct {
    const uint8_t *file;
    uint32_t       file_len;
    uint32_t       chunk_pos;
    uint32_t       idat_pos;
    uint32_t       idat_end;
    uint32_t       bitbuf;
    int            bitcnt;
    uint8_t        eof;
} idat_bs_t;

#define PNG_PHASE_ROWS    0u
#define PNG_PHASE_A7_PASS 1u
#define PNG_PHASE_A7_BLIT 2u
#define PNG_PHASE_DONE    3u
#define PNG_STATE_MAGIC   0x504E4731u

typedef struct {
    uint32_t   magic;
    idat_bs_t  bs;
    inf_huff_t hl;
    inf_huff_t hd;
    inf_huff_t hc;
    uint8_t    win[PNG_WIN_SIZE];
    uint32_t   win_pos;
    uint8_t    inf_buf[512];
    uint32_t   inf_head;
    uint32_t   inf_tail;
    int        bfinal;
    int        btype;
    uint32_t   stored_rem;
    int        in_block;
    uint8_t    plte[256][3];
    uint8_t    trns_a[256];
    uint16_t   trns_r, trns_g, trns_b;
    uint8_t    has_plte;
    uint8_t    has_trns;
    uint16_t   plte_cnt;
    uint16_t   trns_cnt;
    uint8_t    color_type;
    uint8_t    bit_depth;
    uint8_t    interlace;
    uint8_t    bpp;
    uint16_t  *out_rgb565;
    uint32_t   target_w;
    uint32_t   target_h;
    uint32_t   img_w;
    uint32_t   img_h;
    uint32_t   dx0;
    uint32_t   dy0;
    uint32_t   dw;
    uint32_t   dh;
    uint32_t   max_row_bytes;
    uint8_t   *prev_row;
    uint8_t   *cur_row;
    uint16_t  *row565;
    uint16_t  *full565;
    uint32_t   sy;
    uint32_t   next_dy;
    uint32_t   a7_pass;
    uint32_t   a7_py;
    uint32_t   a7_pw;
    uint32_t   a7_ph;
    uint32_t   a7_prb;
    uint32_t   a7_blit_dy;
    uint8_t    phase;
} png_state_t;

static const pmod_kernel_api_t *g_api = 0;

static void png_poll_net(void)
{
    if (g_api &&
        g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, net_poll_rx) + sizeof(void *)) &&
        g_api->net_poll_rx) {
        g_api->net_poll_rx();
    }
}

static void p_memzero(void *dst, uint32_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    while (n > 0u && (((uintptr_t)d & 3u) != 0u)) {
        *d++ = 0u;
        n--;
    }
    typedef volatile uint32_t __attribute__((may_alias)) p_vu32_t;
    p_vu32_t *dw = (p_vu32_t *)d;
    uint32_t wcnt = 0u;
    while (n >= 4u) {
        *dw++ = 0u;
        n -= 4u;
        if ((++wcnt & 511u) == 0u)
            png_poll_net();
    }
    d = (volatile uint8_t *)dw;
    while (n > 0u) {
        *d++ = 0u;
        n--;
    }
}

static uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/* Streaming multi-chunk IDAT reader (LSB-first DEFLATE bit order) */
static int idat_next_byte(idat_bs_t *bs)
{
    while (bs->idat_pos >= bs->idat_end) {
        if (bs->chunk_pos + 12u > bs->file_len) {
            bs->eof = 1u;
            return -1;
        }
        uint32_t clen = rd32be(bs->file + bs->chunk_pos);
        const uint8_t *ctype = bs->file + bs->chunk_pos + 4u;
        uint32_t pay = bs->chunk_pos + 8u;
        if (clen > bs->file_len || pay + clen + 4u > bs->file_len) {
            bs->eof = 1u;
            return -1;
        }
        bs->chunk_pos = pay + clen + 4u;
        if (ctype[0] == 'I' && ctype[1] == 'D' && ctype[2] == 'A' && ctype[3] == 'T') {
            if (clen == 0u)
                continue;
            bs->idat_pos = pay;
            bs->idat_end = pay + clen;
            break;
        }
        if (ctype[0] == 'I' && ctype[1] == 'E' && ctype[2] == 'N' && ctype[3] == 'D') {
            bs->eof = 1u;
            return -1;
        }
    }
    return (int)bs->file[bs->idat_pos++];
}

static void bs_fill(idat_bs_t *bs, int need)
{
    while (bs->bitcnt < need) {
        int b = idat_next_byte(bs);
        if (b < 0)
            return;
        bs->bitbuf |= (uint32_t)(uint8_t)b << bs->bitcnt;
        bs->bitcnt += 8;
    }
}

static uint32_t bs_read_bits(idat_bs_t *bs, int n)
{
    if (n <= 0)
        return 0u;
    bs_fill(bs, n);
    if (bs->bitcnt < n)
        return 0u;
    uint32_t v = bs->bitbuf & ((1u << n) - 1u);
    bs->bitbuf >>= n;
    bs->bitcnt  -= n;
    return v;
}

static void bs_align_byte(idat_bs_t *bs)
{
    int drop = bs->bitcnt & 7;
    bs->bitbuf >>= drop;
    bs->bitcnt  -= drop;
}

static uint8_t bs_read_aligned_byte(idat_bs_t *bs)
{
    if (bs->bitcnt >= 8) {
        uint8_t b = (uint8_t)(bs->bitbuf & 0xFFu);
        bs->bitbuf >>= 8;
        bs->bitcnt  -= 8;
        return b;
    }
    int b = idat_next_byte(bs);
    return (b >= 0) ? (uint8_t)b : 0u;
}

static uint32_t bitrev(uint32_t code, int bits)
{
    uint32_t r = 0u;
    for (int i = 0; i < bits; i++) {
        r = (r << 1) | (code & 1u);
        code >>= 1;
    }
    return r;
}

static int inf_huff_build(inf_huff_t *h, const uint8_t *lens, uint32_t nsyms)
{
    for (int i = 0; i < 16; i++)
        h->counts[i] = 0u;
    for (uint32_t i = 0u; i < PNG_HUFF_FSIZE; i++)
        h->fast[i] = 0u;

    for (uint32_t i = 0u; i < nsyms; i++) {
        if (lens[i] > 15u)
            return -1;
        h->counts[lens[i]]++;
    }
    h->counts[0] = 0u;

    uint32_t code = 0u;
    int sym_off = 0;
    uint16_t offs[16];
    for (int l = 1; l <= 15; l++) {
        code = (code + h->counts[l - 1]) << 1;
        h->first_code[l] = (uint16_t)code;
        h->first_sym[l]  = (int16_t)sym_off;
        offs[l]          = (uint16_t)sym_off;
        sym_off         += (int)h->counts[l];
    }

    for (uint32_t i = 0u; i < nsyms; i++) {
        uint8_t len = lens[i];
        if (len != 0u)
            h->syms[offs[len]++] = (uint16_t)i;
    }

    for (int l = 1; l <= (int)PNG_HUFF_FAST; l++) {
        uint32_t c = h->first_code[l];
        int s = h->first_sym[l];
        for (uint16_t j = 0u; j < h->counts[l]; j++) {
            uint16_t sym = h->syms[s + j];
            uint32_t r = bitrev(c, l);
            uint32_t step = 1u << l;
            uint16_t ent = (uint16_t)(0x8000u | ((uint32_t)l << 11) | (sym & 0x1FFu));
            for (uint32_t k = r; k < PNG_HUFF_FSIZE; k += step)
                h->fast[k] = ent;
            c++;
        }
    }
    return 0;
}

static int inf_huff_decode(idat_bs_t *bs, const inf_huff_t *h)
{
    bs_fill(bs, (int)PNG_HUFF_FAST);
    if (bs->bitcnt > 0) {
        uint16_t f = h->fast[bs->bitbuf & (PNG_HUFF_FSIZE - 1u)];
        if (f & 0x8000u) {
            int l = (int)((f >> 11) & 0x0Fu);
            if (l <= bs->bitcnt) {
                bs->bitbuf >>= l;
                bs->bitcnt  -= l;
                return (int)(f & 0x1FFu);
            }
        }
    }

    uint32_t code = 0u;
    for (int l = 1; l <= 15; l++) {
        bs_fill(bs, 1);
        if (bs->bitcnt < 1)
            return -1;
        code = (code << 1) | (bs->bitbuf & 1u);
        bs->bitbuf >>= 1;
        bs->bitcnt  -= 1;
        if (h->counts[l] > 0u) {
            uint32_t diff = code - h->first_code[l];
            if (diff < h->counts[l])
                return (int)h->syms[h->first_sym[l] + diff];
        }
    }
    return -1;
}

static int inf_start_block(png_state_t *st)
{
    static const uint8_t cl_order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    st->bfinal = (int)bs_read_bits(&st->bs, 1);
    st->btype  = (int)bs_read_bits(&st->bs, 2);
    if (st->bs.eof && st->bs.bitcnt == 0)
        return -1;

    if (st->btype == 0) {
        bs_align_byte(&st->bs);
        uint8_t hdr[4];
        for (int i = 0; i < 4; i++)
            hdr[i] = bs_read_aligned_byte(&st->bs);
        uint16_t len  = rd16le(hdr);
        uint16_t nlen = rd16le(hdr + 2);
        if ((uint16_t)(len ^ nlen) != 0xFFFFu)
            return -2;
        st->stored_rem = len;
        st->in_block   = 1;
        return 0;
    }
    if (st->btype == 1) {
        uint8_t llens[288], dlens[32];
        for (int i = 0; i < 144; i++) llens[i] = 8u;
        for (int i = 144; i < 256; i++) llens[i] = 9u;
        for (int i = 256; i < 280; i++) llens[i] = 7u;
        for (int i = 280; i < 288; i++) llens[i] = 8u;
        for (int i = 0; i < 32; i++) dlens[i] = 5u;
        if (inf_huff_build(&st->hl, llens, 288u) != 0 ||
            inf_huff_build(&st->hd, dlens, 32u) != 0)
            return -3;
        st->in_block = 1;
        return 0;
    }
    if (st->btype == 2) {
        uint32_t hlit  = bs_read_bits(&st->bs, 5) + 257u;
        uint32_t hdist = bs_read_bits(&st->bs, 5) + 1u;
        uint32_t hclen = bs_read_bits(&st->bs, 4) + 4u;
        if (hlit > 286u || hdist > 32u)
            return -4;

        uint8_t clens[19];
        for (uint32_t i = 0u; i < 19u; i++)
            clens[i] = 0u;
        for (uint32_t i = 0u; i < hclen; i++)
            clens[cl_order[i]] = (uint8_t)bs_read_bits(&st->bs, 3);
        if (inf_huff_build(&st->hc, clens, 19u) != 0)
            return -4;

        uint8_t lens[288u + 32u];
        uint32_t total = hlit + hdist;
        uint32_t i = 0u;
        while (i < total) {
            int s = inf_huff_decode(&st->bs, &st->hc);
            if (s < 0) return -4;
            if (s < 16) {
                lens[i++] = (uint8_t)s;
            } else {
                uint8_t val = 0u;
                uint32_t rep = 0u;
                if (s == 16) {
                    if (i == 0u) return -4;
                    val = lens[i - 1u];
                    rep = 3u + bs_read_bits(&st->bs, 2);
                } else if (s == 17) {
                    rep = 3u + bs_read_bits(&st->bs, 3);
                } else {
                    rep = 11u + bs_read_bits(&st->bs, 7);
                }
                if (i + rep > total) return -4;
                for (uint32_t r = 0u; r < rep; r++)
                    lens[i++] = val;
            }
        }
        if (inf_huff_build(&st->hl, lens, hlit) != 0 ||
            inf_huff_build(&st->hd, lens + hlit, hdist) != 0)
            return -4;
        st->in_block = 1;
        return 0;
    }
    return -5;
}

static int inf_stream_fill_byte(png_state_t *st)
{
    if (st->inf_head < st->inf_tail)
        return (int)st->inf_buf[st->inf_head++];

    static const uint16_t len_base[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t len_ebits[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t dist_base[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t dist_ebits[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };

    for (;;) {
        if (!st->in_block) {
            if (st->bfinal)
                return -1;
            if (inf_start_block(st) != 0)
                return -2;
        }
        if (st->btype == 0) {
            if (st->stored_rem == 0u) {
                st->in_block = 0;
                continue;
            }
            uint8_t b = bs_read_aligned_byte(&st->bs);
            st->win[st->win_pos++ & PNG_WIN_MASK] = b;
            st->stored_rem--;
            if (st->stored_rem == 0u)
                st->in_block = 0;
            return (int)b;
        }

        int sym = inf_huff_decode(&st->bs, &st->hl);
        if (sym < 0)
            return -3;
        if (sym < 256) {
            uint8_t b = (uint8_t)sym;
            st->win[st->win_pos++ & PNG_WIN_MASK] = b;
            return (int)b;
        }
        if (sym == 256) {
            st->in_block = 0;
            continue;
        }
        int lidx = sym - 257;
        if (lidx >= 29)
            return -4;
        uint32_t mlen = (uint32_t)len_base[lidx] + bs_read_bits(&st->bs, len_ebits[lidx]);
        int dsym = inf_huff_decode(&st->bs, &st->hd);
        if (dsym < 0 || dsym >= 30)
            return -5;
        uint32_t dist = (uint32_t)dist_base[dsym] + bs_read_bits(&st->bs, dist_ebits[dsym]);
        if (dist == 0u || dist > PNG_WIN_SIZE)
            return -6;
        st->inf_head = 0u;
        st->inf_tail = mlen;
        for (uint32_t m = 0u; m < mlen; m++) {
            uint8_t b = st->win[(st->win_pos - dist) & PNG_WIN_MASK];
            st->win[st->win_pos++ & PNG_WIN_MASK] = b;
            st->inf_buf[m] = b;
        }
        return (int)st->inf_buf[st->inf_head++];
    }
}

static int inf_read_row(png_state_t *st, uint8_t *dst, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        if (st->inf_head < st->inf_tail) {
            dst[i] = st->inf_buf[st->inf_head++];
        } else {
            int b = inf_stream_fill_byte(st);
            if (b < 0)
                return -1;
            dst[i] = (uint8_t)b;
        }
    }
    return 0;
}

static uint8_t paeth_pred(uint8_t a, uint8_t b, uint8_t c)
{
    int pa = (int)b - (int)c;
    int pb = (int)a - (int)c;
    int pc = pa + pb;
    if (pa < 0) pa = -pa;
    if (pb < 0) pb = -pb;
    if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static int png_unfilter_row(uint8_t ftype, uint8_t *cur, const uint8_t *prev,
                            uint32_t row_bytes, uint8_t bpp)
{
    switch (ftype) {
    case 0:
        return 0;
    case 1:
        for (uint32_t i = bpp; i < row_bytes; i++)
            cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
        return 0;
    case 2:
        if (!prev)
            return 0;
        for (uint32_t i = 0u; i < row_bytes; i++)
            cur[i] = (uint8_t)(cur[i] + prev[i]);
        return 0;
    case 3:
        for (uint32_t i = 0u; i < row_bytes; i++) {
            uint8_t a = (i >= bpp) ? cur[i - bpp] : 0u;
            uint8_t b = prev ? prev[i] : 0u;
            cur[i] = (uint8_t)(cur[i] + (((uint32_t)a + (uint32_t)b) >> 1));
        }
        return 0;
    case 4:
        for (uint32_t i = 0u; i < row_bytes; i++) {
            uint8_t a = (i >= bpp) ? cur[i - bpp] : 0u;
            uint8_t b = prev ? prev[i] : 0u;
            uint8_t c = (prev && i >= bpp) ? prev[i - bpp] : 0u;
            cur[i] = (uint8_t)(cur[i] + paeth_pred(a, b, c));
        }
        return 0;
    default:
        return -1;
    }
}

static uint16_t pack_rgb565_alpha(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if (a != 255u) {
        r = (uint8_t)(((uint32_t)r * a + 128u) >> 8);
        g = (uint8_t)(((uint32_t)g * a + 128u) >> 8);
        b = (uint8_t)(((uint32_t)b * a + 128u) >> 8);
    }
    return (uint16_t)((((uint32_t)r & 0xF8u) << 8) |
                      (((uint32_t)g & 0xFCu) << 3) |
                      ((uint32_t)b >> 3));
}

static void unpack_png_row_rgb565(const png_state_t *st, const uint8_t *row,
                                  uint32_t width, uint16_t *dst565)
{
    uint8_t bd = st->bit_depth;
    uint8_t ct = st->color_type;

    for (uint32_t x = 0u; x < width; x++) {
        uint8_t r = 0u, g = 0u, b = 0u, a = 255u;
        if (ct == 2u) { /* RGB */
            if (bd == 16u) {
                const uint8_t *p = row + x * 6u;
                uint16_t r16 = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
                uint16_t g16 = (uint16_t)(((uint16_t)p[2] << 8) | p[3]);
                uint16_t b16 = (uint16_t)(((uint16_t)p[4] << 8) | p[5]);
                r = (uint8_t)(r16 >> 8); g = (uint8_t)(g16 >> 8); b = (uint8_t)(b16 >> 8);
                if (st->has_trns && r16 == st->trns_r && g16 == st->trns_g && b16 == st->trns_b)
                    a = 0u;
            } else {
                const uint8_t *p = row + x * 3u;
                r = p[0]; g = p[1]; b = p[2];
                if (st->has_trns && r == st->trns_r && g == st->trns_g && b == st->trns_b)
                    a = 0u;
            }
        } else if (ct == 6u) { /* RGBA */
            if (bd == 16u) {
                const uint8_t *p = row + x * 8u;
                r = p[0]; g = p[2]; b = p[4]; a = p[6];
            } else {
                const uint8_t *p = row + x * 4u;
                r = p[0]; g = p[1]; b = p[2]; a = p[3];
            }
        } else if (ct == 3u) { /* Indexed */
            uint32_t idx = 0u;
            if (bd == 8u) {
                idx = row[x];
            } else {
                uint32_t ppb = 8u / bd;
                uint32_t sh  = (ppb - 1u - (x & (ppb - 1u))) * bd;
                idx = (row[(x * bd) >> 3] >> sh) & ((1u << bd) - 1u);
            }
            if (idx < st->plte_cnt) {
                r = st->plte[idx][0];
                g = st->plte[idx][1];
                b = st->plte[idx][2];
            }
            if (st->has_trns && idx < st->trns_cnt)
                a = st->trns_a[idx];
        } else if (ct == 0u) { /* Grayscale */
            if (bd == 16u) {
                uint16_t v16 = (uint16_t)(((uint16_t)row[x * 2u] << 8) | row[x * 2u + 1u]);
                r = g = b = (uint8_t)(v16 >> 8);
                if (st->has_trns && v16 == st->trns_r)
                    a = 0u;
            } else if (bd == 8u) {
                uint8_t v = row[x];
                r = g = b = v;
                if (st->has_trns && v == st->trns_r)
                    a = 0u;
            } else {
                uint32_t ppb = 8u / bd;
                uint32_t sh  = (ppb - 1u - (x & (ppb - 1u))) * bd;
                uint32_t v   = (row[(x * bd) >> 3] >> sh) & ((1u << bd) - 1u);
                uint32_t maxv = (1u << bd) - 1u;
                r = g = b = (uint8_t)((v * 255u + (maxv >> 1)) / maxv);
                if (st->has_trns && v == st->trns_r)
                    a = 0u;
            }
        } else if (ct == 4u) { /* Gray + Alpha */
            if (bd == 16u) {
                r = g = b = row[x * 4u];
                a = row[x * 4u + 2u];
            } else {
                r = g = b = row[x * 2u];
                a = row[x * 2u + 1u];
            }
        }
        dst565[x] = pack_rgb565_alpha(r, g, b, a);
    }
}

static uint32_t calc_row_bytes(uint8_t ct, uint8_t bd, uint32_t width)
{
    uint32_t spp = 1u;
    if (ct == 2u) spp = 3u;
    else if (ct == 4u) spp = 2u;
    else if (ct == 6u) spp = 4u;
    uint32_t bits = width * spp * bd;
    return (bits + 7u) >> 3;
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

static int png_probe(const uint8_t *data, uint32_t len)
{
    return (data && len >= 8u &&
            data[0] == 0x89u && data[1] == 0x50u && data[2] == 0x4Eu && data[3] == 0x47u &&
            data[4] == 0x0Du && data[5] == 0x0Au && data[6] == 0x1Au && data[7] == 0x0Au) ? 1 : 0;
}

static const uint8_t g_a7_x0[7] = {0, 4, 0, 2, 0, 1, 0};
static const uint8_t g_a7_y0[7] = {0, 0, 4, 0, 2, 0, 1};
static const uint8_t g_a7_xs[7] = {8, 8, 4, 4, 2, 2, 1};
static const uint8_t g_a7_ys[7] = {8, 8, 8, 4, 4, 2, 2};

static int png_decode_begin(const uint8_t *data, uint32_t len,
                            uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                            void *scratch, uint32_t scratch_size)
{
    if (!png_probe(data, len) || !out_rgb565 || target_w == 0u || target_h == 0u ||
        !scratch || scratch_size < sizeof(png_state_t) + 65536u)
        return -1;

    uintptr_t s_addr    = ((uintptr_t)scratch + 15u) & ~(uintptr_t)15u;
    uint32_t  align_pad = (uint32_t)(s_addr - (uintptr_t)scratch);
    if (align_pad + sizeof(png_state_t) >= scratch_size)
        return -1;
    uint8_t *work    = (uint8_t *)s_addr;
    uint32_t work_sz = scratch_size - align_pad;

    png_state_t *st = (png_state_t *)work;
    p_memzero(st, (uint32_t)sizeof(*st));
    st->magic = PNG_STATE_MAGIC;
    for (uint32_t i = 0u; i < 256u; i++)
        st->trns_a[i] = 255u;

    uint32_t st_used = ((uint32_t)sizeof(*st) + 15u) & ~15u;
    uint8_t *dyn     = work + st_used;
    uint32_t dyn_sz  = work_sz - st_used;

    p_memzero(out_rgb565, target_w * target_h * 2u);

    uint32_t img_w = 0u, img_h = 0u;
    int      have_ihdr = 0;
    uint32_t first_idat_chunk = 0u;
    uint32_t cpos = 8u;

    while (cpos + 12u <= len) {
        uint32_t clen = rd32be(data + cpos);
        const uint8_t *ct = data + cpos + 4u;
        uint32_t pay = cpos + 8u;
        if (clen > len || pay + clen + 4u > len)
            return -2;
        if (ct[0] == 'I' && ct[1] == 'H' && ct[2] == 'D' && ct[3] == 'R') {
            if (clen != 13u) return -3;
            img_w          = rd32be(data + pay);
            img_h          = rd32be(data + pay + 4u);
            st->bit_depth  = data[pay + 8u];
            st->color_type = data[pay + 9u];
            uint8_t comp   = data[pay + 10u];
            uint8_t filt   = data[pay + 11u];
            st->interlace  = data[pay + 12u];
            if (img_w == 0u || img_h == 0u || img_w > PNG_MAX_DIM || img_h > PNG_MAX_DIM ||
                comp != 0u || filt != 0u || st->interlace > 1u)
                return -3;
            uint8_t ct_v = st->color_type, bd_v = st->bit_depth;
            int valid = 0;
            if (ct_v == 0u && (bd_v == 1u || bd_v == 2u || bd_v == 4u || bd_v == 8u || bd_v == 16u)) valid = 1;
            else if (ct_v == 2u && (bd_v == 8u || bd_v == 16u)) valid = 1;
            else if (ct_v == 3u && (bd_v == 1u || bd_v == 2u || bd_v == 4u || bd_v == 8u)) valid = 1;
            else if ((ct_v == 4u || ct_v == 6u) && (bd_v == 8u || bd_v == 16u)) valid = 1;
            if (!valid) return -3;
            have_ihdr = 1;
        } else if (ct[0] == 'P' && ct[1] == 'L' && ct[2] == 'T' && ct[3] == 'E') {
            uint32_t n = clen / 3u;
            if (n > 256u) n = 256u;
            st->has_plte = 1u;
            st->plte_cnt = (uint16_t)n;
            for (uint32_t i = 0u; i < n; i++) {
                st->plte[i][0] = data[pay + i * 3u + 0u];
                st->plte[i][1] = data[pay + i * 3u + 1u];
                st->plte[i][2] = data[pay + i * 3u + 2u];
            }
        } else if (ct[0] == 't' && ct[1] == 'R' && ct[2] == 'N' && ct[3] == 'S') {
            st->has_trns = 1u;
            if (st->color_type == 3u) {
                uint32_t n = (clen > 256u) ? 256u : clen;
                st->trns_cnt = (uint16_t)n;
                for (uint32_t i = 0u; i < n; i++)
                    st->trns_a[i] = data[pay + i];
            } else if (st->color_type == 0u && clen >= 2u) {
                st->trns_r = (uint16_t)(((uint16_t)data[pay] << 8) | data[pay + 1u]);
            } else if (st->color_type == 2u && clen >= 6u) {
                st->trns_r = (uint16_t)(((uint16_t)data[pay + 0u] << 8) | data[pay + 1u]);
                st->trns_g = (uint16_t)(((uint16_t)data[pay + 2u] << 8) | data[pay + 3u]);
                st->trns_b = (uint16_t)(((uint16_t)data[pay + 4u] << 8) | data[pay + 5u]);
            }
        } else if (ct[0] == 'I' && ct[1] == 'D' && ct[2] == 'A' && ct[3] == 'T') {
            first_idat_chunk = cpos;
            break;
        } else if (ct[0] == 'I' && ct[1] == 'E' && ct[2] == 'N' && ct[3] == 'D') {
            break;
        }
        cpos = pay + clen + 4u;
    }

    if (!have_ihdr || first_idat_chunk == 0u)
        return -4;

    uint32_t spp = 1u;
    if (st->color_type == 2u) spp = 3u;
    else if (st->color_type == 4u) spp = 2u;
    else if (st->color_type == 6u) spp = 4u;
    uint32_t bit_pp = spp * st->bit_depth;
    st->bpp = (uint8_t)((bit_pp + 7u) >> 3);

    st->bs.file      = data;
    st->bs.file_len  = len;
    st->bs.chunk_pos = first_idat_chunk;
    st->bs.idat_pos  = 0u;
    st->bs.idat_end  = 0u;
    st->bs.bitbuf    = 0u;
    st->bs.bitcnt    = 0;
    st->bs.eof       = 0u;

    int cmf = idat_next_byte(&st->bs);
    int flg = idat_next_byte(&st->bs);
    if (cmf < 0 || flg < 0 || (cmf & 0x0F) != 8 || (((cmf << 8) | flg) % 31) != 0 || (flg & 0x20) != 0)
        return -5;

    uint32_t max_row_bytes = calc_row_bytes(st->color_type, st->bit_depth, img_w);
    uint32_t row_alloc = (max_row_bytes + 15u) & ~15u;
    uint32_t off = 0u;
    if (off + row_alloc * 2u + img_w * 2u > dyn_sz)
        return -6;
    st->prev_row = dyn + off; off += row_alloc;
    st->cur_row  = dyn + off; off += row_alloc;
    st->row565   = (uint16_t *)(dyn + off); off += ((img_w * 2u + 15u) & ~15u);

    st->out_rgb565    = out_rgb565;
    st->target_w      = target_w;
    st->target_h      = target_h;
    st->img_w         = img_w;
    st->img_h         = img_h;
    st->max_row_bytes = max_row_bytes;
    calc_fit_rect(img_w, img_h, target_w, target_h, &st->dx0, &st->dy0, &st->dw, &st->dh);

    if (st->interlace == 0u) {
        st->sy      = 0u;
        st->next_dy = 0u;
        st->phase   = PNG_PHASE_ROWS;
        return 0;
    }

    if ((uint64_t)img_w * img_h * 2u > (uint64_t)(dyn_sz - off))
        return -9;
    st->full565    = (uint16_t *)(dyn + off);
    st->a7_pass    = 0u;
    st->a7_py      = 0u;
    st->a7_ph      = 0u;
    st->a7_blit_dy = 0u;
    st->phase      = PNG_PHASE_A7_PASS;
    return 0;
}

static int png_decode_step(void *scratch)
{
    if (!scratch)
        return -1;
    uintptr_t s_addr = ((uintptr_t)scratch + 15u) & ~(uintptr_t)15u;
    png_state_t *st  = (png_state_t *)s_addr;
    if (st->magic != PNG_STATE_MAGIC)
        return -1;

    if (st->phase == PNG_PHASE_ROWS) {
        for (int s = 0; s < 2 && st->sy < st->img_h; s++) {
            uint8_t ftype = 0u;
            if (inf_read_row(st, &ftype, 1u) != 0) return -7;
            if (inf_read_row(st, st->cur_row, st->max_row_bytes) != 0) return -7;
            if (png_unfilter_row(ftype, st->cur_row, (st->sy == 0u) ? 0 : st->prev_row,
                                 st->max_row_bytes, st->bpp) != 0)
                return -8;
            png_poll_net();

            uint32_t need_render = 0u;
            uint32_t end_dy = st->next_dy;
            while (end_dy < st->dh) {
                uint32_t map_sy = (end_dy * st->img_h + (st->dh >> 1)) / st->dh;
                if (map_sy >= st->img_h) map_sy = st->img_h - 1u;
                if (map_sy != st->sy)
                    break;
                need_render = 1u;
                end_dy++;
            }
            if (need_render) {
                unpack_png_row_rgb565(st, st->cur_row, st->img_w, st->row565);
                for (uint32_t dy = st->next_dy; dy < end_dy; dy++) {
                    uint16_t *d = st->out_rgb565 + (st->dy0 + dy) * st->target_w + st->dx0;
                    if (st->dw == st->img_w) {
                        for (uint32_t x = 0u; x < st->dw; x++) d[x] = st->row565[x];
                    } else {
                        for (uint32_t x = 0u; x < st->dw; x++) {
                            uint32_t sx = (x * st->img_w + (st->dw >> 1)) / st->dw;
                            if (sx >= st->img_w) sx = st->img_w - 1u;
                            d[x] = st->row565[sx];
                        }
                    }
                    png_poll_net();
                }
                st->next_dy = end_dy;
            }
            uint8_t *tmp = st->prev_row;
            st->prev_row = st->cur_row;
            st->cur_row  = tmp;
            st->sy++;
        }
        if (st->sy >= st->img_h) {
            st->phase = PNG_PHASE_DONE;
            return 0;
        }
        return 1;
    }

    if (st->phase == PNG_PHASE_A7_PASS) {
        int rows_done = 0;
        while (st->a7_pass < 7u && rows_done < 4) {
            if (st->a7_py == 0u && st->a7_ph == 0u) {
                while (st->a7_pass < 7u &&
                       (g_a7_x0[st->a7_pass] >= st->img_w || g_a7_y0[st->a7_pass] >= st->img_h)) {
                    st->a7_pass++;
                }
                if (st->a7_pass >= 7u)
                    break;
                st->a7_pw  = (st->img_w - g_a7_x0[st->a7_pass] + g_a7_xs[st->a7_pass] - 1u) / g_a7_xs[st->a7_pass];
                st->a7_ph  = (st->img_h - g_a7_y0[st->a7_pass] + g_a7_ys[st->a7_pass] - 1u) / g_a7_ys[st->a7_pass];
                st->a7_prb = calc_row_bytes(st->color_type, st->bit_depth, st->a7_pw);
                st->a7_py  = 0u;
            }
            while (st->a7_py < st->a7_ph && rows_done < 4) {
                uint8_t ftype = 0u;
                if (inf_read_row(st, &ftype, 1u) != 0) return -7;
                if (inf_read_row(st, st->cur_row, st->a7_prb) != 0) return -7;
                if (png_unfilter_row(ftype, st->cur_row, (st->a7_py == 0u) ? 0 : st->prev_row,
                                     st->a7_prb, st->bpp) != 0)
                    return -8;
                unpack_png_row_rgb565(st, st->cur_row, st->a7_pw, st->row565);
                uint32_t iy = g_a7_y0[st->a7_pass] + st->a7_py * g_a7_ys[st->a7_pass];
                for (uint32_t px = 0u; px < st->a7_pw; px++) {
                    uint32_t ix = g_a7_x0[st->a7_pass] + px * g_a7_xs[st->a7_pass];
                    st->full565[iy * st->img_w + ix] = st->row565[px];
                }
                uint8_t *tmp = st->prev_row;
                st->prev_row = st->cur_row;
                st->cur_row  = tmp;
                st->a7_py++;
                rows_done++;
                png_poll_net();
            }
            if (st->a7_py >= st->a7_ph) {
                st->a7_pass++;
                st->a7_py = 0u;
                st->a7_ph = 0u;
            }
        }
        if (st->a7_pass >= 7u) {
            st->a7_blit_dy = 0u;
            st->phase      = PNG_PHASE_A7_BLIT;
        }
        return 1;
    }

    if (st->phase == PNG_PHASE_A7_BLIT) {
        uint32_t end = st->a7_blit_dy + 16u;
        if (end > st->dh) end = st->dh;
        for (uint32_t dy = st->a7_blit_dy; dy < end; dy++) {
            uint32_t sy = (dy * st->img_h + (st->dh >> 1)) / st->dh;
            if (sy >= st->img_h) sy = st->img_h - 1u;
            const uint16_t *srow = st->full565 + sy * st->img_w;
            uint16_t *d = st->out_rgb565 + (st->dy0 + dy) * st->target_w + st->dx0;
            for (uint32_t dx = 0u; dx < st->dw; dx++) {
                uint32_t sx = (dx * st->img_w + (st->dw >> 1)) / st->dw;
                if (sx >= st->img_w) sx = st->img_w - 1u;
                d[dx] = srow[sx];
            }
            png_poll_net();
        }
        st->a7_blit_dy = end;
        if (st->a7_blit_dy >= st->dh) {
            st->phase = PNG_PHASE_DONE;
            return 0;
        }
        return 1;
    }

    return 0;
}

static int png_decode_rgb565(const uint8_t *data, uint32_t len,
                             uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                             void *scratch, uint32_t scratch_size)
{
    int rc = png_decode_begin(data, len, out_rgb565, target_w, target_h, scratch, scratch_size);
    if (rc != 0)
        return rc;
    while ((rc = png_decode_step(scratch)) > 0)
        png_poll_net();
    return rc;
}

static const pmod_image_ops_t g_png_ops = {
    .name          = "png",
    .exts          = "png",
    .probe         = png_probe,
    .decode_rgb565 = png_decode_rgb565,
    .ops_size      = (uint32_t)sizeof(pmod_image_ops_t),
    .decode_begin  = png_decode_begin,
    .decode_step   = png_decode_step
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, register_image) +
                                   sizeof(api->register_image)) ||
        !api->register_image)
        return -2;
    g_api = api;
    if (api->register_image(&g_png_ops) != 0)
        return -3;
    if (api->log_puts)
        api->log_puts("PNG_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    g_api = 0;
}
