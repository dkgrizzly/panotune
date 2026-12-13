// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Fixed-Point MPEG-1 / MPEG-2 Layer III (MP3) Decoder

#include <stddef.h>
#include "codec_mp3.h"
#include "mp3_tables.h"

#ifdef __riscv
#define MP3_SCRATCH __attribute__((section(".scratch")))
#else
#define MP3_SCRATCH
#endif

// Hot DSP buffers & LUTs placed in 0-wait-state 16 KB scratchpad SRAM on RV32IMC
typedef struct {
    uint16_t part2_3_length;
    uint16_t big_values;
    uint8_t  global_gain;
    uint8_t  scalefac_compress;
    uint8_t  win_switch;
    uint8_t  block_type;
    uint8_t  mixed_block;
    uint8_t  table_select[3];
    uint8_t  subblock_gain[3];
    uint8_t  region0_count;
    uint8_t  region1_count;
    uint8_t  preflag;
    uint8_t  scalefac_scale;
    uint8_t  count1table_select;
    uint8_t  scf[40];
} gr_info_t;

typedef struct {
    int16_t   qx[2][1024];        // 4096 B: doubled Q14 polyphase synthesis FIFO ring
    int16_t   overlap[2][32][18]; // 2304 B: Q12 IMDCT overlap buffer
    int16_t   d_pair[480];        //  960 B: transposed exact Q14 synth window
    int16_t   d_p0[16];           //   32 B: Q14 p=0 window taps
    int16_t   d_p16[8];           //   16 B: Q14 p=16 window taps
    uint8_t   reserv[1024];       // 1024 B: circular bit reservoir
    int32_t   lee_c16[16];        //   64 B: Q27 stage-1 twiddles
    int32_t   lee_c8[8];          //   32 B: Q27 stage-2 twiddles
    int32_t   lee_c4[4];          //   16 B: Q27 stage-3 twiddles
    int32_t   inv_o[9];           //   36 B: Q27 fast IMDCT-36 inv_o
    int32_t   inv_a[9];           //   36 B: Q27 fast IMDCT-36 inv_a
    int32_t   inv_b[9];           //   36 B: Q27 fast IMDCT-36 inv_b
    int32_t   wa0[9];             //   36 B: Q27 fused win0 * inv_a (lo half)
    int32_t   wa1[9];             //   36 B: Q27 fused -win0 * inv_a (hi half)
    int32_t   wb0[9];             //   36 B: Q27 fused win0 * inv_b (lo half)
    int32_t   wb1[9];             //   36 B: Q27 fused win0 * inv_b (hi half)
    int32_t   xr[2][576];         // 4608 B: dequantized & IMDCT spectral samples
    int16_t   scratch_576[576];   // 1152 B: single-granule PCM / Huffman scratch
    gr_info_t gr[2][2];           //  240 B: side-info granule descriptors
} mp3_sram_t;

typedef uint32_t __attribute__((may_alias)) mp3_u32_alias_t;
_Static_assert(sizeof(mp3_sram_t) <= 0x3B00u, "MP3 scratchpad leaves < 1280B for stack");
_Static_assert((offsetof(mp3_dec_t, main_buf) & 3u) == 0u, "main_buf 4B align");

#if defined(__riscv) && defined(PANOTUNE_PMOD)
#define g_mp3_sram (*(mp3_sram_t *)0x30000000u)
#else
static mp3_sram_t g_mp3_sram MP3_SCRATCH;
#endif

static void zero_mem(void *dst, uint32_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0u; i < n; i++)
        p[i] = 0u;
}

static inline int32_t mul_q30(int32_t a, int32_t b)
{
    return (int32_t)(((int64_t)a * (int64_t)b) >> 30);
}

static inline int32_t mul_q31_h(int32_t a, int32_t b_q31)
{
    return (int32_t)((uint32_t)(((int64_t)a * (int64_t)b_q31) >> 32) << 1);
}

static inline int32_t mul_q27_h(int32_t a, int32_t b_q27)
{
    return (int32_t)((uint32_t)(((int64_t)a * (int64_t)b_q27) >> 32) << 5);
}

static inline int16_t sat16(int32_t x)
{
    if (x > 32767) return 32767;
    if (x < -32768) return -32768;
    return (int16_t)x;
}

static inline int16_t sat16_fast(int32_t x)
{
    if (__builtin_expect((uint32_t)(x + 32768) > 65535u, 0))
        return (x > 32767) ? (int16_t)32767 : (int16_t)-32768;
    return (int16_t)x;
}

// -----------------------------------------------------------------------------
// Bitstream Reader (MSB-first, clamped to end_bit)
// -----------------------------------------------------------------------------
typedef struct {
    const uint8_t *buf;
    uint32_t       bit_pos;
    uint32_t       end_bit;
} mp3_bs_t;

static inline uint32_t bs_peek(const mp3_bs_t *bs, int n)
{
    if (n <= 0)
        return 0u;
    uint32_t bp = bs->bit_pos;
    if (bp >= bs->end_bit)
        return 0u;
    uint32_t byte_idx = bp >> 3;
    uint32_t end_bytes = (bs->end_bit + 7u) >> 3;
    const uint8_t *p = bs->buf + byte_idx;
    uint32_t avail = (byte_idx < end_bytes) ? (end_bytes - byte_idx) : 0u;
    uint32_t w = 0u;
    if (avail >= 4u) {
        w = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
            ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
    } else {
        if (avail >= 1u) w |= (uint32_t)p[0] << 24;
        if (avail >= 2u) w |= (uint32_t)p[1] << 16;
        if (avail >= 3u) w |= (uint32_t)p[2] << 8;
    }
    w <<= (bp & 7u);
    uint32_t val = w >> (32 - n);
    uint32_t rem = bs->end_bit - bp;
    if (rem < (uint32_t)n) {
        uint32_t shift = (uint32_t)n - rem;
        val &= ~((1u << shift) - 1u);
    }
    return val;
}

static __attribute__((noinline)) uint32_t bs_get(mp3_bs_t *bs, int n)
{
    uint32_t v = bs_peek(bs, n);
    bs->bit_pos += (uint32_t)n;
    return v;
}

// -----------------------------------------------------------------------------
// Header & Initialization
// -----------------------------------------------------------------------------
typedef struct {
    int      mpeg1;
    int      lsf; // 0 = MPEG-1, 1 = MPEG-2 / 2.5
    int      sr_idx;
    int      br_idx;
    int      padding;
    int      crc_present;
    int      mode;     // 0=stereo, 1=joint, 2=dual, 3=mono
    int      mode_ext; // bit0=I-stereo, bit1=MS-stereo
    uint32_t sample_rate;
    uint16_t bitrate_kbps;
    uint32_t frame_bytes;
    uint32_t hdr_bytes;
    uint32_t side_bytes;
    int      channels;
    int      n_gr;
    int      scf_row;
} mp3_hdr_t;

static int parse_hdr(const uint8_t *h, mp3_hdr_t *out)
{
    if (h[0] != 0xFFu || (h[1] & 0xE0u) != 0xE0u)
        return -1;
    int ver   = (h[1] >> 3) & 3;
    int layer = (h[1] >> 1) & 3;
    int br_ix = (h[2] >> 4) & 15;
    int sr_ix = (h[2] >> 2) & 3;
    if (ver == 1 || layer != 1 || br_ix == 0 || br_ix == 15 || sr_ix == 3)
        return -1;

    static const uint16_t br_m1[16] = {
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
    };
    static const uint16_t br_m2[16] = {
        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
    };
    static const uint32_t sr_base[3] = { 44100u, 48000u, 32000u };

    int mpeg1 = (ver == 3);
    uint32_t sr = sr_base[sr_ix];
    if (ver == 2) sr >>= 1;      // MPEG-2
    else if (ver == 0) sr >>= 2; // MPEG-2.5

    uint16_t br = mpeg1 ? br_m1[br_ix] : br_m2[br_ix];
    int pad = (h[2] >> 1) & 1;
    int crc = !(h[1] & 1);
    int mode = (h[3] >> 6) & 3;
    int nch = (mode == 3) ? 1 : 2;
    uint32_t fbytes = ((mpeg1 ? 144000u : 72000u) * (uint32_t)br) / sr + (uint32_t)pad;

    out->mpeg1        = mpeg1;
    out->lsf          = !mpeg1;
    out->sr_idx       = sr_ix;
    out->br_idx       = br_ix;
    out->padding      = pad;
    out->crc_present  = crc;
    out->mode         = mode;
    out->mode_ext     = (h[3] >> 4) & 3;
    out->sample_rate  = sr;
    out->bitrate_kbps = br;
    out->frame_bytes  = fbytes;
    out->hdr_bytes    = crc ? 6u : 4u;
    out->channels     = nch;
    out->n_gr         = mpeg1 ? 2 : 1;
    out->side_bytes   = mpeg1 ? (nch == 1 ? 17u : 32u) : (nch == 1 ? 9u : 17u);

    switch (sr) {
        case 44100u: out->scf_row = 5; break;
        case 48000u: out->scf_row = 6; break;
        case 32000u: out->scf_row = 2; break;
        case 22050u: out->scf_row = 3; break;
        case 24000u: out->scf_row = 4; break;
        case 16000u: out->scf_row = 0; break;
        case 11025u: out->scf_row = 0; break;
        case 12000u: out->scf_row = 7; break;
        default:     out->scf_row = 1; break;
    }
    return 0;
}

static uint32_t find_first_frame(const uint8_t *buf, uint32_t len, uint32_t start, mp3_hdr_t *hdr)
{
    for (uint32_t p = start; (p + 4u) <= len; p++) {
        if (parse_hdr(buf + p, hdr) == 0) {
            if ((p + hdr->frame_bytes + 4u) <= len) {
                mp3_hdr_t next;
                if (parse_hdr(buf + p + hdr->frame_bytes, &next) == 0)
                    return p;
            } else if ((p + hdr->frame_bytes) <= len) {
                return p;
            }
        }
    }
    return len;
}

int mp3_init(mp3_dec_t *d, const uint8_t *buf, uint32_t len)
{
    if (!d || !buf || len < 32u)
        return -1;
    zero_mem(d, sizeof(*d));
    d->buf = buf;
    d->len = len;

    uint32_t start = 0u;
    if (buf[0] == 'I' && buf[1] == 'D' && buf[2] == '3' && len >= 10u) {
        uint32_t sz = ((uint32_t)(buf[6] & 0x7Fu) << 21) |
                      ((uint32_t)(buf[7] & 0x7Fu) << 14) |
                      ((uint32_t)(buf[8] & 0x7Fu) << 7)  |
                       (uint32_t)(buf[9] & 0x7Fu);
        start = 10u + sz;
        if (start >= len)
            start = 0u;
    }

    mp3_hdr_t hdr;
    uint32_t p = find_first_frame(buf, len, start, &hdr);
    if (p >= len)
        return -2;

    d->pos          = p;
    d->sample_rate  = hdr.sample_rate;
    d->bitrate_kbps = hdr.bitrate_kbps;
    d->channels     = (uint8_t)hdr.channels;

    // Populate 0-wait scratchpad state and hot LUTs once per stream
    zero_mem(g_mp3_sram.qx, sizeof(g_mp3_sram.qx));
    zero_mem(g_mp3_sram.overlap, sizeof(g_mp3_sram.overlap));
    zero_mem(g_mp3_sram.reserv, sizeof(g_mp3_sram.reserv));
    for (int i = 0; i < 480; i++) g_mp3_sram.d_pair[i] = g_mp3_d_pair_q14[i];
    for (int i = 0; i < 16; i++)  g_mp3_sram.d_p0[i] = g_mp3_d_p0_q14[i];
    for (int i = 0; i < 8; i++)   g_mp3_sram.d_p16[i] = g_mp3_d_p16_q14[i];
    for (int i = 0; i < 16; i++)  g_mp3_sram.lee_c16[i] = g_mp3_lee_c16_q27[i];
    for (int i = 0; i < 8; i++)   g_mp3_sram.lee_c8[i] = g_mp3_lee_c8_q27[i];
    for (int i = 0; i < 4; i++)   g_mp3_sram.lee_c4[i] = g_mp3_lee_c4_q27[i];
    for (int i = 0; i < 9; i++) {
        g_mp3_sram.inv_o[i] = g_mp3_imdct_inv_o_q27[i];
        g_mp3_sram.inv_a[i] = g_mp3_imdct_inv_a_q27[i];
        g_mp3_sram.inv_b[i] = g_mp3_imdct_inv_b_q27[i];
        g_mp3_sram.wa0[i]   = g_mp3_imdct_wa0_q27[i];
        g_mp3_sram.wa1[i]   = g_mp3_imdct_wa1_q27[i];
        g_mp3_sram.wb0[i]   = g_mp3_imdct_wb0_q27[i];
        g_mp3_sram.wb1[i]   = g_mp3_imdct_wb1_q27[i];
    }
    return 0;
}

// -----------------------------------------------------------------------------
// Side Information, Scalefactors & Huffman Decoding
// -----------------------------------------------------------------------------
static __attribute__((noinline)) void parse_side_info(const mp3_hdr_t *hdr, const uint8_t *side,
                                                      uint32_t *main_data_begin, uint8_t scfsi[2][4],
                                                      gr_info_t gr[2][2])
{
    mp3_bs_t bs = { side, 0u, hdr->side_bytes * 8u };
    *main_data_begin = bs_get(&bs, hdr->mpeg1 ? 9 : 8);
    (void)bs_get(&bs, hdr->mpeg1 ? (hdr->channels == 1 ? 5 : 3) : (hdr->channels == 1 ? 1 : 2));

    if (hdr->mpeg1) {
        for (int ch = 0; ch < hdr->channels; ch++)
            for (int b = 0; b < 4; b++)
                scfsi[ch][b] = (uint8_t)bs_get(&bs, 1);
    }

    for (int g = 0; g < hdr->n_gr; g++) {
        for (int ch = 0; ch < hdr->channels; ch++) {
            gr_info_t *gi = &gr[g][ch];
            gi->part2_3_length    = (uint16_t)bs_get(&bs, 12);
            gi->big_values        = (uint16_t)bs_get(&bs, 9);
            gi->global_gain       = (uint8_t)bs_get(&bs, 8);
            gi->scalefac_compress = (uint8_t)bs_get(&bs, hdr->mpeg1 ? 4 : 9);
            gi->win_switch        = (uint8_t)bs_get(&bs, 1);
            if (gi->win_switch) {
                gi->block_type  = (uint8_t)bs_get(&bs, 2);
                gi->mixed_block = (uint8_t)bs_get(&bs, 1);
                for (int r = 0; r < 2; r++)
                    gi->table_select[r] = (uint8_t)bs_get(&bs, 5);
                gi->table_select[2] = 0u;
                for (int w = 0; w < 3; w++)
                    gi->subblock_gain[w] = (uint8_t)bs_get(&bs, 3);
                gi->region0_count = (gi->block_type == 2 && !gi->mixed_block) ? 8u : 7u;
                gi->region1_count = 36u;
            } else {
                gi->block_type  = 0u;
                gi->mixed_block = 0u;
                for (int r = 0; r < 3; r++)
                    gi->table_select[r] = (uint8_t)bs_get(&bs, 5);
                for (int w = 0; w < 3; w++)
                    gi->subblock_gain[w] = 0u;
                gi->region0_count = (uint8_t)bs_get(&bs, 4);
                gi->region1_count = (uint8_t)bs_get(&bs, 3);
            }
            gi->preflag            = hdr->mpeg1 ? (uint8_t)bs_get(&bs, 1) : 0u;
            gi->scalefac_scale     = (uint8_t)bs_get(&bs, 1);
            gi->count1table_select = (uint8_t)bs_get(&bs, 1);
        }
    }
}

static __attribute__((noinline)) void decode_scalefactors(const mp3_hdr_t *hdr, mp3_bs_t *bs,
                                                          int g, int ch, const uint8_t scfsi[2][4],
                                                          gr_info_t *gi, const gr_info_t *prev_gi)
{
    static const uint8_t slen1_tab[16] = { 0,0,0,0, 3,1,1,1, 2,2,2,3, 3,3,4,4 };
    static const uint8_t slen2_tab[16] = { 0,1,2,3, 0,1,2,3, 1,2,3,1, 2,3,2,3 };

    if (hdr->mpeg1) {
        static const uint8_t band_start[4] = { 0, 6, 11, 16 };
        static const uint8_t band_end[4]   = { 6, 11, 16, 21 };
        int s1 = slen1_tab[gi->scalefac_compress];
        int s2 = slen2_tab[gi->scalefac_compress];

        if (gi->win_switch && gi->block_type == 2) {
            if (gi->mixed_block) {
                for (int i = 0; i < 8; i++)
                    gi->scf[i] = (uint8_t)bs_get(bs, s1);
                for (int i = 9; i < 18; i++) // bands 3..5 x 3 windows = 9
                    gi->scf[i] = (uint8_t)bs_get(bs, s1);
                for (int i = 18; i < 36; i++)
                    gi->scf[i] = (uint8_t)bs_get(bs, s2);
                gi->scf[36] = gi->scf[37] = gi->scf[38] = 0u;
            } else {
                for (int i = 0; i < 18; i++)
                    gi->scf[i] = (uint8_t)bs_get(bs, s1);
                for (int i = 18; i < 36; i++)
                    gi->scf[i] = (uint8_t)bs_get(bs, s2);
                gi->scf[36] = gi->scf[37] = gi->scf[38] = 0u;
            }
        } else {
            for (int part = 0; part < 4; part++) {
                int len = (part < 2) ? s1 : s2;
                if (g == 1 && scfsi[ch][part]) {
                    for (int b = band_start[part]; b < band_end[part]; b++)
                        gi->scf[b] = prev_gi->scf[b];
                } else {
                    for (int b = band_start[part]; b < band_end[part]; b++)
                        gi->scf[b] = (uint8_t)bs_get(bs, len);
                }
            }
            gi->scf[21] = 0u;
        }
    } else {
        // MPEG-2 / 2.5 compact scalefactor layout
        uint32_t sc = gi->scalefac_compress;
        uint32_t sl[4] = {0, 0, 0, 0};
        int row = 0;
        if (!(hdr->mode_ext & 1) || ch == 0) {
            if (sc < 400u) {
                sl[0] = (sc >> 4) / 5u; sl[1] = (sc >> 4) % 5u;
                sl[2] = (sc & 15u) >> 2; sl[3] = sc & 3u;
                row = 0;
            } else if (sc < 500u) {
                sc -= 400u;
                sl[0] = (sc >> 2) / 5u; sl[1] = (sc >> 2) % 5u;
                sl[2] = sc & 3u;
                row = 1;
            } else {
                sc -= 500u;
                sl[0] = sc / 3u; sl[1] = sc % 3u;
                gi->preflag = 1u;
                row = 2;
            }
        } else {
            sc >>= 1;
            if (sc < 180u) {
                sl[0] = sc / 36u; sl[1] = (sc % 36u) / 6u; sl[2] = sc % 6u;
                row = 3;
            } else if (sc < 244u) {
                sc -= 180u;
                sl[0] = (sc & 63u) >> 4; sl[1] = (sc >> 2) & 3u; sl[2] = sc & 3u;
                row = 4;
            } else {
                sc -= 244u;
                sl[0] = sc / 3u; sl[1] = sc % 3u;
                row = 5;
            }
        }
        int pcol = (gi->block_type == 2) ? (gi->mixed_block ? 2 : 1) : 0;
        int idx = 0;
        for (int k = 0; k < 4; k++) {
            int cnt = g_mp3_scf_part[pcol][row * 4 + k];
            int bits = (int)sl[k];
            for (int j = 0; j < cnt; j++)
                gi->scf[idx++] = (uint8_t)bs_get(bs, bits);
        }
        while (idx < 40)
            gi->scf[idx++] = 0u;
    }
}

static uint64_t pow43_q20_exact(uint32_t q)
{
    if (q < 256u)
        return (uint64_t)g_mp3_pow43_q20[q];
    if (q < 2048u) {
        uint32_t m = q >> 3;
        uint32_t r = q & 7u;
        uint64_t y = (uint64_t)g_mp3_pow43_q20[m];
        if (r == 0u)
            return y << 4;
        uint32_t frac = (r << 20) / (8u * m);
        uint32_t f1 = (frac * 4u) / 3u;
        uint32_t f2 = (((uint32_t)(((uint64_t)frac * (uint64_t)frac) >> 20)) * 2u) / 9u;
        uint64_t corr = (1u << 20) + f1 + f2;
        return (y * corr) >> 16;
    }
    uint32_t m = q >> 6;
    uint32_t r = q & 63u;
    uint64_t y = (uint64_t)g_mp3_pow43_q20[m];
    if (r == 0u)
        return y << 8;
    uint32_t frac = (r << 20) / (64u * m);
    uint32_t f1 = (frac * 4u) / 3u;
    uint32_t f2 = (((uint32_t)(((uint64_t)frac * (uint64_t)frac) >> 20)) * 2u) / 9u;
    uint64_t corr = (1u << 20) + f1 + f2;
    return (y * corr) >> 12;
}

static int32_t requant_sample(int q, int exp4)
{
    if (q == 0)
        return 0;
    int neg = (q < 0);
    uint32_t aq = (uint32_t)(neg ? -q : q);
    if (aq > 8206u) aq = 8206u;

    // Target scale: normalized ISO xr * 2^25 (1.0 full-scale == 2^25 in Q25)
    int rem = exp4 & 3;
    int sh;
    uint64_t prod;
    if (aq < 256u) {
        prod = pow43_q20_exact(aq) * (uint64_t)g_mp3_exp4_q30[rem];
        sh = 25 - (exp4 >> 2);
    } else {
        uint64_t p14 = pow43_q20_exact(aq) >> 6;
        prod = p14 * (uint64_t)g_mp3_exp4_q30[rem];
        sh = 19 - (exp4 >> 2);
    }
    uint64_t mag;
    if (sh >= 63)
        mag = 0u;
    else if (sh >= 0)
        mag = prod >> sh;
    else {
        int lsh = -sh;
        if (lsh > 31) lsh = 31;
        mag = prod << lsh;
    }
    if (mag > 0x3FFFFFFFu)
        mag = 0x3FFFFFFFu;
    int32_t v = (int32_t)mag;
    return neg ? -v : v;
}

static __attribute__((noinline)) void huffman_and_requant(
                                const mp3_hdr_t *hdr, mp3_bs_t *bs, uint32_t part2_3_end,
                                const gr_info_t *gi, int16_t qbuf[576], int32_t xr[576], int *rzero_out)
{
    const uint8_t *scf_long = g_mp3_scf_long[hdr->scf_row];
    int big_cnt = (int)gi->big_values * 2;
    if (big_cnt > 576) big_cnt = 576;

    // Region 0/1/2 boundaries
    int r1 = 0, r2 = 0;
    if (gi->win_switch && gi->block_type == 2) {
        if (gi->mixed_block) {
            r1 = 0;
            for (int i = 0; i <= (int)gi->region0_count && i < 22; i++)
                r1 += scf_long[i];
        } else {
            r1 = 36;
        }
        r2 = 576;
    } else {
        int pos = 0;
        for (int i = 0; i <= (int)gi->region0_count && i < 22; i++)
            pos += scf_long[i];
        r1 = pos;
        for (int i = (int)gi->region0_count + 1;
             i <= (int)gi->region0_count + 1 + (int)gi->region1_count && i < 22; i++)
            pos += scf_long[i];
        r2 = pos;
    }
    if (r1 > big_cnt) r1 = big_cnt;
    if (r2 > big_cnt) r2 = big_cnt;

    // Left-aligned 32-bit MSB-first register bit cache
    uint32_t bit_pos = bs->bit_pos;
    const uint8_t *bptr = bs->buf + (bit_pos >> 3);
    const uint8_t *bend = bs->buf + ((bs->end_bit + 7u) >> 3);
    int rem_bits = (int)part2_3_end - (int)bit_pos;
    uint32_t bits = 0u;
    int nbits = 0;
    if (bit_pos < bs->end_bit && bptr < bend) {
        uint32_t skip = bit_pos & 7u;
        bits = (uint32_t)(*bptr++) << (24u + skip);
        nbits = (int)(8u - skip);
    }

#define BB_REFILL() do { \
    while (nbits <= 24) { \
        uint32_t _b = (bptr < bend) ? (uint32_t)(*bptr++) : 0u; \
        bits |= (_b << (24 - nbits)); \
        nbits += 8; \
    } \
} while (0)
#define BB_PEEK(n) (bits >> (32 - (n)))
#define BB_DROP(n) do { \
    int _n = (int)(n); \
    if (_n > 0) { \
        bits <<= _n; \
        nbits -= _n; \
        rem_bits -= _n; \
    } \
} while (0)
#define BB_GET(n) ({ \
    int _gn = (int)(n); \
    uint32_t _v = (_gn > 0) ? (bits >> (32 - _gn)) : 0u; \
    if (_gn > 0) { bits <<= _gn; nbits -= _gn; rem_bits -= _gn; } \
    _v; \
})

    int i = 0;
    for (int reg = 0; reg < 3 && i < big_cnt && rem_bits > 0; reg++) {
        int reg_end = (reg == 0) ? r1 : (reg == 1) ? r2 : big_cnt;
        int tid = gi->table_select[reg];
        if (tid == 0 || tid == 4 || tid == 14) {
            while (i < reg_end) {
                qbuf[i++] = 0;
                if (i < 576)
                    qbuf[i++] = 0;
            }
            continue;
        }
        const int16_t *htab = g_mp3_huff_tabs + g_mp3_huff_tabindex[tid];
        int lb = g_mp3_linbits[tid];
        while (i < reg_end && rem_bits > 0) {
            BB_REFILL();
            int16_t t = htab[(int)BB_PEEK(5)];
            if (t < 0) {
                BB_DROP(5);
                do {
                    int nb = 16 - ((-t) & 15);
                    int tgt = (((-t) >> 4) + 1) * 2;
                    t = htab[tgt + (int)BB_PEEK(nb)];
                    if (t < 0)
                        BB_DROP(nb);
                } while (t < 0);
            }
            BB_DROP(t >> 8);
            int x = t & 0xF;
            int y = (t >> 4) & 0xF;
            if (x | y) {
                BB_REFILL();
                if (x) {
                    if (x == 15 && lb > 0)
                        x += (int)BB_GET(lb);
                    int neg = ((int32_t)bits < 0);
                    BB_DROP(1);
                    if (neg) x = -x;
                }
                if (y) {
                    BB_REFILL();
                    if (y == 15 && lb > 0)
                        y += (int)BB_GET(lb);
                    int neg = ((int32_t)bits < 0);
                    BB_DROP(1);
                    if (neg) y = -y;
                }
            }
            qbuf[i++] = (int16_t)x;
            if (i < 576)
                qbuf[i++] = (int16_t)y;
        }
    }

    // Count1 quad region (ISO/IEC 11172-3 Table B.7 Tables 32 & 33)
    while ((i + 4) <= 576 && rem_bits > 0) {
        BB_REFILL();
        uint8_t quad = 0u;
        if (gi->count1table_select == 0u) {
            uint8_t entry = g_mp3_huff_tab32[BB_PEEK(4)];
            if ((entry & 0x0Fu) < 8u) {
                int nb = entry & 0x0Fu;
                BB_DROP(4);
                entry = g_mp3_huff_tab32[((entry >> 4) * 2) + (int)BB_PEEK(nb)];
                int clen = (int)(entry & 0x0Fu) - 8;
                BB_DROP(clen - 4);
            } else {
                int clen = (int)(entry & 0x0Fu) - 8;
                BB_DROP(clen);
            }
            quad = entry >> 4;
        } else {
            uint8_t entry = g_mp3_huff_tab33[BB_PEEK(4)];
            BB_DROP(4);
            quad = entry >> 4;
        }
        if (rem_bits < 0)
            break;
        for (int k = 3; k >= 0; k--) {
            int val = (quad >> k) & 1;
            if (val) {
                int neg = ((int32_t)bits < 0);
                BB_DROP(1);
                if (rem_bits < 0) {
                    // Sign bit past part2_3_end reads as 0
                    neg = 0;
                }
                if (neg) val = -val;
            }
            qbuf[i++] = (int16_t)val;
        }
    }

#undef BB_REFILL
#undef BB_PEEK
#undef BB_DROP
#undef BB_GET

    int rzero = i;
    int sc_shift = gi->scalefac_scale ? 2 : 1;

    if (gi->win_switch && gi->block_type == 2) {
        for (int k = 0; k < 576; k++)
            xr[k] = 0;

        if (gi->mixed_block) {
            // Bands 0..7 are long (first 36 lines = subbands 0 & 1)
            const uint8_t *scf_mix = g_mp3_scf_mixed[hdr->scf_row];
            int idx = 0, band = 0;
            while (idx < 36 && idx < rzero) {
                int w = scf_mix[band];
                int exp4 = (int)gi->global_gain - 210 - ((int)gi->scf[band] << sc_shift);
                for (int j = 0; j < w && idx < 36 && idx < rzero; j++, idx++)
                    xr[idx] = requant_sample(qbuf[idx], exp4);
                band++;
            }
            int win_pos = 12; // 36 / 3 = 12
            int scf_idx = 8;
            int sb_max = 2;
            while (idx < rzero && scf_idx < 39) {
                int w = scf_mix[scf_idx];
                int win = (scf_idx - 8) % 3;
                int exp4 = (int)gi->global_gain - 210 - ((int)gi->subblock_gain[win] << 3)
                         - ((int)gi->scf[scf_idx] << sc_shift);
                for (int j = 0; j < w && idx < rzero; j++, idx++) {
                    int p = win_pos + j;
                    int sb = p / 6;
                    if (sb < 32 && qbuf[idx] != 0) {
                        xr[sb * 18 + win * 6 + (p % 6)] = requant_sample(qbuf[idx], exp4);
                        if (sb + 1 > sb_max) sb_max = sb + 1;
                    }
                }
                if (win == 2) win_pos += w;
                scf_idx++;
            }
            *rzero_out = sb_max * 18;
        } else {
            const uint8_t *scf_sh = g_mp3_scf_short[hdr->scf_row];
            int idx = 0, win_pos = 0, scf_idx = 0, sb_max = 0;
            while (idx < rzero && scf_idx < 39) {
                int w = scf_sh[scf_idx];
                int win = scf_idx % 3;
                int exp4 = (int)gi->global_gain - 210 - ((int)gi->subblock_gain[win] << 3)
                         - ((int)gi->scf[scf_idx] << sc_shift);
                for (int j = 0; j < w && idx < rzero; j++, idx++) {
                    int p = win_pos + j;
                    int sb = p / 6;
                    if (sb < 32 && qbuf[idx] != 0) {
                        xr[sb * 18 + win * 6 + (p % 6)] = requant_sample(qbuf[idx], exp4);
                        if (sb + 1 > sb_max) sb_max = sb + 1;
                    }
                }
                if (win == 2) win_pos += w;
                scf_idx++;
            }
            *rzero_out = sb_max * 18;
        }
    } else {
        int idx = 0, band = 0;
        while (idx < rzero && band < 22) {
            int w = scf_long[band];
            int pre = (gi->preflag && band >= 11 && band < 21) ? (int)g_mp3_preamp[band - 11] : 0;
            int scf_val = (band < 21) ? (int)gi->scf[band] : 0;
            int exp4 = (int)gi->global_gain - 210 - ((scf_val + pre) << sc_shift);
            uint64_t gain_q30 = (uint64_t)(uint32_t)g_mp3_exp4_q30[exp4 & 3];
            int sh = 25 - (exp4 >> 2);
            int32_t unit_val = requant_sample(1, exp4);
            for (int j = 0; j < w && idx < rzero; j++, idx++) {
                int q = (int)qbuf[idx];
                if (q == 0) {
                    xr[idx] = 0;
                } else if (q == 1) {
                    xr[idx] = unit_val;
                } else if (q == -1) {
                    xr[idx] = -unit_val;
                } else {
                    int aq = (q < 0) ? -q : q;
                    if (aq < 256) {
                        uint64_t prod = (uint64_t)g_mp3_pow43_q20[aq] * gain_q30;
                        uint32_t mag32;
                        if (sh >= 63) {
                            mag32 = 0u;
                        } else if (sh >= 32) {
                            mag32 = ((uint32_t)(prod >> 32)) >> (sh - 32);
                        } else if (sh >= 0) {
                            uint64_t m = prod >> sh;
                            mag32 = (m > 0x3FFFFFFFu) ? 0x3FFFFFFFu : (uint32_t)m;
                        } else {
                            int lsh = -sh;
                            if (lsh > 31) lsh = 31;
                            uint64_t m = prod << lsh;
                            mag32 = (m > 0x3FFFFFFFu) ? 0x3FFFFFFFu : (uint32_t)m;
                        }
                        int32_t v = (int32_t)mag32;
                        xr[idx] = (q < 0) ? -v : v;
                    } else {
                        xr[idx] = requant_sample(q, exp4);
                    }
                }
            }
            band++;
        }
        while (idx < 576)
            xr[idx++] = 0;
        *rzero_out = rzero;
    }
    bs->bit_pos = part2_3_end;
}

// -----------------------------------------------------------------------------
// Stereo Processing (M/S & Intensity Stereo), Antialias, IMDCT & Polyphase Synth
// -----------------------------------------------------------------------------
static void apply_stereo(const mp3_hdr_t *hdr, const gr_info_t *gi0, const gr_info_t *gi1,
                         int32_t xr[2][576], int rzero[2])
{
    if (hdr->channels != 2 || hdr->mode != 1 || hdr->mode_ext == 0)
        return;

    int is_ms = (hdr->mode_ext & 2) != 0;
    int is_i  = (hdr->mode_ext & 1) != 0;
    int n_end = (rzero[0] > rzero[1]) ? rzero[0] : rzero[1];
    const uint8_t *scf_long = g_mp3_scf_long[hdr->scf_row];

    // M/S stereo across active lines (non-intensity bands corrected below)
    if (is_ms && !is_i) {
        const int32_t inv_sqrt2 = 1518500250; // Q31: 1/sqrt(2)
        for (int k = 0; k < n_end; k++) {
            int32_t m = xr[0][k];
            int32_t s = xr[1][k];
            xr[0][k] = mul_q31_h(m + s, inv_sqrt2);
            xr[1][k] = mul_q31_h(m - s, inv_sqrt2);
        }
        rzero[0] = rzero[1] = n_end;
        return;
    }

    if (is_ms) {
        const int32_t inv_sqrt2 = 1518500250; // Q31
        int ms_end = rzero[1];
        for (int k = 0; k < ms_end; k++) {
            int32_t m = xr[0][k];
            int32_t s = xr[1][k];
            xr[0][k] = mul_q31_h(m + s, inv_sqrt2);
            xr[1][k] = mul_q31_h(m - s, inv_sqrt2);
        }
    }
    if (is_i && !gi0->win_switch) {
        // Intensity stereo on upper bands >= rzero[1]
        int pos = 0;
        for (int b = 0; b < 22 && pos < rzero[0]; b++) {
            int w = scf_long[b];
            if (pos >= rzero[1] && b < 21) {
                uint8_t ipos = gi1->scf[b];
                if (ipos < 7u) {
                    int32_t kl = g_mp3_pan_q31[2 * ipos];
                    int32_t kr = g_mp3_pan_q31[2 * ipos + 1];
                    for (int j = 0; j < w && (pos + j) < 576; j++) {
                        int32_t v = xr[0][pos + j];
                        xr[0][pos + j] = mul_q31_h(v, kl);
                        xr[1][pos + j] = mul_q31_h(v, kr);
                    }
                }
            }
            pos += w;
        }
        rzero[1] = rzero[0];
    }
}

static void apply_antialias(const gr_info_t *gi, int32_t *xr, int rzero)
{
    int n_sb = (gi->win_switch && gi->block_type == 2)
             ? (gi->mixed_block ? 2 : 0)
             : ((rzero + 17) / 18);
    if (n_sb > 32) n_sb = 32;
    for (int sb = 0; sb < n_sb - 1; sb++) {
        int b1 = sb * 18 + 17;
        int b2 = (sb + 1) * 18;
        for (int k = 0; k < 8; k++) {
            int32_t u = xr[b1 - k];
            int32_t d = xr[b2 + k];
            int32_t cs = g_mp3_aa_cs_q31[k];
            int32_t ca = g_mp3_aa_ca_q31[k];
            xr[b1 - k] = mul_q31_h(u, cs) - mul_q31_h(d, ca);
            xr[b2 + k] = mul_q31_h(d, cs) + mul_q31_h(u, ca);
        }
    }
}

static inline void lee9_imdct36(const int32_t *in, int32_t e[9], int32_t o[9])
{
    int32_t t[18];
    int32_t prev = in[0] >> 2; // Q23
    t[0] = prev;
    for (int k = 1; k < 18; k++) {
        int32_t cur = in[k] >> 2;
        t[k] = cur + prev;
        prev = cur;
    }

    int32_t u0 =  t[0],  u1 = -t[2],  u2 =  t[4],  u3 = -t[6],  u4 = t[8];
    int32_t u5 = -t[10], u6 =  t[12], u7 = -t[14], u8 =  t[16];
    int32_t v0 = -t[1],  v1 =  t[3],  v2 = -t[5],  v3 =  t[7],  v4 = -t[9];
    int32_t v5 =  t[11], v6 = -t[13], v7 =  t[15], v8 = -t[17];

    int32_t s1 = v0 + v1, s2 = v1 + v2, s3 = v2 + v3, s4 = v3 + v4;
    int32_t s5 = v4 + v5, s6 = v5 + v6, s7 = v6 + v7, s8 = v7 + v8;

    const int32_t c1 = 2114858546; // cos(1*pi/18) in Q31
    const int32_t c2 = 2017974537; // cos(2*pi/18) in Q31
    const int32_t c3 = 1859775393; // cos(3*pi/18) in Q31
    const int32_t c4 = 1645067915; // cos(4*pi/18) in Q31
    const int32_t c5 = 1380375881; // cos(5*pi/18) in Q31
    const int32_t c7 =  734482665; // cos(7*pi/18) in Q31
    const int32_t c8 =  372906622; // cos(8*pi/18) in Q31

    int32_t u6h = u6 >> 1;
    int32_t u3c = mul_q31_h(u3, c3);
    int32_t ev0 = u0 + u6h + mul_q31_h(u2, c2) + mul_q31_h(u4, c4) + mul_q31_h(u8, c8);
    int32_t od0 = u3c + mul_q31_h(u1, c1) + mul_q31_h(u5, c5) + mul_q31_h(u7, c7);
    int32_t ev1 = u0 - u6 + ((u2 - u4 - u8) >> 1);
    int32_t od1 = mul_q31_h(u1 - u5 - u7, c3);
    int32_t ev2 = u0 + u6h - mul_q31_h(u2, c8) - mul_q31_h(u4, c2) + mul_q31_h(u8, c4);
    int32_t od2 = -u3c + mul_q31_h(u1, c5) - mul_q31_h(u5, c7) + mul_q31_h(u7, c1);
    int32_t ev3 = u0 + u6h - mul_q31_h(u2, c4) + mul_q31_h(u4, c8) - mul_q31_h(u8, c2);
    int32_t od3 = -u3c + mul_q31_h(u1, c7) + mul_q31_h(u5, c1) - mul_q31_h(u7, c5);

    e[0] = ev0 + od0; e[1] = ev1 + od1; e[2] = ev2 + od2; e[3] = ev3 + od3;
    e[4] = u0 - u2 + u4 - u6 + u8;
    e[5] = ev3 - od3; e[6] = ev2 - od2; e[7] = ev1 - od1; e[8] = ev0 - od0;

    int32_t s3h = s3 >> 1;
    int32_t s6c = mul_q31_h(s6, c3);
    int32_t oo0 =  v8 + s3h + mul_q31_h(s1, c8) + mul_q31_h(s5, c4) + mul_q31_h(s7, c2);
    int32_t oe0 =  s6c + mul_q31_h(s2, c7) + mul_q31_h(s4, c5) + mul_q31_h(s8, c1);
    int32_t oo1 = -v8 + s3 + ((s1 + s5 - s7) >> 1);
    int32_t oe1 =  mul_q31_h(s2 + s4 - s8, c3);
    int32_t oo2 =  v8 + s3h + mul_q31_h(s1, c4) - mul_q31_h(s5, c2) - mul_q31_h(s7, c8);
    int32_t oe2 = -s6c + mul_q31_h(s2, c1) - mul_q31_h(s4, c7) + mul_q31_h(s8, c5);
    int32_t oo3 = -v8 - s3h + mul_q31_h(s1, c2) - mul_q31_h(s5, c8) + mul_q31_h(s7, c4);
    int32_t oe3 =  s6c + mul_q31_h(s2, c5) - mul_q31_h(s4, c1) - mul_q31_h(s8, c7);

    const int32_t *io = g_mp3_sram.inv_o;
    o[0] = mul_q27_h(oo0 + oe0, io[0]);
    o[1] = mul_q27_h(oo1 + oe1, io[1]);
    o[2] = mul_q27_h(oo2 + oe2, io[2]);
    o[3] = mul_q27_h(oo3 + oe3, io[3]);
    o[4] = mul_q27_h(s1 - s3 + s5 - s7 + v8, io[4]);
    o[5] = mul_q27_h(oo3 - oe3, io[5]);
    o[6] = mul_q27_h(oo2 - oe2, io[6]);
    o[7] = mul_q27_h(oo1 - oe1, io[7]);
    o[8] = mul_q27_h(oo0 - oe0, io[8]);
}

static void imdct36_subband(const int32_t *in, int k_lim, int32_t *raw36)
{
    if (k_lim == 0) {
        int32_t x0 = (in[0] + (1 << 11)) >> 12; // Q13
        const int16_t *c = g_mp3_imdct36_q14;
        for (int n = 0; n < 9; n++) {
            int32_t v = ((x0 * (int32_t)c[n * 18]) + 2) >> 2;
            raw36[n]      = v;
            raw36[17 - n] = -v;
        }
        for (int i = 0; i < 9; i++) {
            int n = 18 + i;
            int32_t v = ((x0 * (int32_t)c[(9 + i) * 18]) + 2) >> 2;
            raw36[n]      = v;
            raw36[53 - n] = v;
        }
        return;
    }

    int32_t e[9], o[9];
    lee9_imdct36(in, e, o);
    const int32_t *ia = g_mp3_sram.inv_a;
    const int32_t *ib = g_mp3_sram.inv_b;
    for (int i = 0; i < 9; i++) {
        // Q23 * Q27 >> 32 = Q18; << 7 = Q25
        int32_t a = (int32_t)((uint32_t)(((int64_t)(e[i] + o[i]) * (int64_t)ia[i]) >> 32) << 7);
        int32_t b = (int32_t)((uint32_t)(((int64_t)(e[i] - o[i]) * (int64_t)ib[i]) >> 32) << 7);
        raw36[i]      = a;
        raw36[17 - i] = -a;
        raw36[18 + i] = b;
        raw36[35 - i] = b;
    }
}

static void imdct36_win0_subband(int32_t *xr_sb, int16_t *ov_sb, int odd_sb)
{
    int32_t e[9], o[9];
    lee9_imdct36(xr_sb, e, o);
    const int32_t *wa0 = g_mp3_sram.wa0;
    const int32_t *wa1 = g_mp3_sram.wa1;
    const int32_t *wb0 = g_mp3_sram.wb0;
    const int32_t *wb1 = g_mp3_sram.wb1;
    for (int i = 0; i < 9; i++) {
        int32_t sum  = e[i] + o[i];
        int32_t diff = e[i] - o[i];
        int32_t y0 = (int32_t)((uint32_t)(((int64_t)sum * (int64_t)wa0[i]) >> 32) << 7)
                   + (int32_t)((uint32_t)(int32_t)ov_sb[i] << 12);
        int32_t y1 = (int32_t)((uint32_t)(((int64_t)sum * (int64_t)wa1[i]) >> 32) << 7)
                   + (int32_t)((uint32_t)(int32_t)ov_sb[17 - i] << 12);
        if (odd_sb) {
            if (i & 1) y0 = -y0;
            else       y1 = -y1;
        }
        xr_sb[i]      = y0;
        xr_sb[17 - i] = y1;
        ov_sb[i]      = sat16_fast((((int32_t)(((int64_t)diff * (int64_t)wb0[i]) >> 32)) + 16) >> 5);
        ov_sb[17 - i] = sat16_fast((((int32_t)(((int64_t)diff * (int64_t)wb1[i]) >> 32)) + 16) >> 5);
    }
}

static __attribute__((noinline)) int imdct_hybrid(const gr_info_t *gi, int32_t xr[576], int16_t overlap[32][18], uint8_t *prev_active, int rzero)
{
    int active_sb = (rzero + 17) / 18;
    if (active_sb > 32) active_sb = 32;
    int old_active = (int)(*prev_active);
    int max_sb = (active_sb > old_active) ? active_sb : old_active;
    *prev_active = (uint8_t)active_sb;

    for (int sb = 0; sb < 32; sb++) {
        int32_t raw[36];
        int bt = gi->win_switch ? (int)gi->block_type : 0;
        if (gi->win_switch && gi->mixed_block && sb < 2)
            bt = 0;

        if (sb >= active_sb) {
            if (sb >= old_active) {
                for (int i = 0; i < 18; i++)
                    xr[sb * 18 + i] = 0;
            } else {
                for (int i = 0; i < 18; i++) {
                    int32_t v = (int32_t)((uint32_t)(int32_t)overlap[sb][i] << 12);
                    overlap[sb][i] = 0;
                    if ((sb & 1) && (i & 1)) v = -v;
                    xr[sb * 18 + i] = v;
                }
            }
            continue;
        }

        if (bt == 2) {
            for (int i = 0; i < 36; i++)
                raw[i] = 0;
            const int32_t k1 =  280302864; /* sin( 1*pi/24) Q31 */
            const int32_t k2 =  821806414; /* sin( 3*pi/24) Q31 */
            const int32_t k3 = 1307305214; /* sin( 5*pi/24) Q31 */
            const int32_t k4 = 1703713326; /* sin( 7*pi/24) Q31 */
            const int32_t k5 = 1984016188; /* sin( 9*pi/24) Q31 */
            const int32_t k6 = 2129111628; /* sin(11*pi/24) Q31 */
            for (int w = 0; w < 3; w++) {
                const int32_t *in6 = &xr[sb * 18 + w * 6];
                if ((in6[0] | in6[1] | in6[2] | in6[3] | in6[4] | in6[5]) == 0)
                    continue;
                int32_t x0 = in6[0] >> 2, x1 = in6[1] >> 2, x2 = in6[2] >> 2;
                int32_t x3 = in6[3] >> 2, x4 = in6[4] >> 2, x5 = in6[5] >> 2;
                int32_t sa = x0 - x3 - x4;
                int32_t sb_v = -x1 + x2 + x5;
                int32_t a0 = mul_q31_h(x0, k3) - mul_q31_h(x1, k5) - mul_q31_h(x2, k1)
                           + mul_q31_h(x3, k6) - mul_q31_h(x4, k2) - mul_q31_h(x5, k4);
                int32_t a1 = mul_q31_h(sa, k2) + mul_q31_h(sb_v, k5);
                int32_t a2 = mul_q31_h(x0, k1) - mul_q31_h(x1, k2) + mul_q31_h(x2, k3)
                           - mul_q31_h(x3, k4) + mul_q31_h(x4, k5) - mul_q31_h(x5, k6);
                int32_t b0 = -mul_q31_h(x0, k4) + mul_q31_h(x1, k2) + mul_q31_h(x2, k6)
                           +  mul_q31_h(x3, k1) - mul_q31_h(x4, k5) - mul_q31_h(x5, k3);
                int32_t b1 = mul_q31_h(sb_v, k2) - mul_q31_h(sa, k5);
                int32_t b2 = -mul_q31_h(x0, k6) - mul_q31_h(x1, k5) - mul_q31_h(x2, k4)
                           -  mul_q31_h(x3, k3) - mul_q31_h(x4, k2) - mul_q31_h(x5, k1);
                int off = 6 + w * 6;
                raw[off +  0] += (int32_t)((uint32_t)mul_q31_h( a0, k1) << 2);
                raw[off +  1] += (int32_t)((uint32_t)mul_q31_h( a1, k2) << 2);
                raw[off +  2] += (int32_t)((uint32_t)mul_q31_h( a2, k3) << 2);
                raw[off +  3] += (int32_t)((uint32_t)mul_q31_h(-a2, k4) << 2);
                raw[off +  4] += (int32_t)((uint32_t)mul_q31_h(-a1, k5) << 2);
                raw[off +  5] += (int32_t)((uint32_t)mul_q31_h(-a0, k6) << 2);
                raw[off +  6] += (int32_t)((uint32_t)mul_q31_h( b0, k6) << 2);
                raw[off +  7] += (int32_t)((uint32_t)mul_q31_h( b1, k5) << 2);
                raw[off +  8] += (int32_t)((uint32_t)mul_q31_h( b2, k4) << 2);
                raw[off +  9] += (int32_t)((uint32_t)mul_q31_h( b2, k3) << 2);
                raw[off + 10] += (int32_t)((uint32_t)mul_q31_h( b1, k2) << 2);
                raw[off + 11] += (int32_t)((uint32_t)mul_q31_h( b0, k1) << 2);
            }
            for (int i = 0; i < 18; i++) {
                int32_t v = raw[i] + (int32_t)((uint32_t)(int32_t)overlap[sb][i] << 12);
                overlap[sb][i] = sat16((raw[18 + i] + (1 << 11)) >> 12);
                if ((sb & 1) && (i & 1)) v = -v;
                xr[sb * 18 + i] = v;
            }
        } else {
            int32_t *xr_sb = &xr[sb * 18];
            int16_t *ov_sb = overlap[sb];
            int k_lim = 17;
            while (k_lim >= 0 && xr_sb[k_lim] == 0)
                k_lim--;
            if (k_lim < 0) {
                for (int i = 0; i < 18; i++) {
                    int32_t v = (int32_t)((uint32_t)(int32_t)ov_sb[i] << 12);
                    ov_sb[i] = 0;
                    if ((sb & 1) && (i & 1)) v = -v;
                    xr_sb[i] = v;
                }
            } else if (bt == 0 && k_lim >= 1) {
                imdct36_win0_subband(xr_sb, ov_sb, sb & 1);
            } else {
                imdct36_subband(xr_sb, k_lim, raw);
                const int32_t *win = g_mp3_win_q31 + bt * 36;
                for (int i = 0; i < 18; i++) {
                    int32_t v = mul_q31_h(raw[i], win[i]) + (int32_t)((uint32_t)(int32_t)ov_sb[i] << 12);
                    ov_sb[i] = sat16((mul_q31_h(raw[18 + i], win[18 + i]) + (1 << 11)) >> 12);
                    if ((sb & 1) && (i & 1)) v = -v;
                    xr_sb[i] = v;
                }
            }
        }
    }
    return max_sb;
}

// -----------------------------------------------------------------------------
// Fast 32-Band Byeong Gi Lee DCT-II + 512-Tap ISO Table B.3 Synthesis Filter
// -----------------------------------------------------------------------------
static void lee_recombine(const int32_t *src, int32_t *dst, int half)
{
    const int32_t *e = src;
    const int32_t *o = src + half;
    for (int i = 0; i < half - 1; i++) {
        dst[2 * i]     = e[i];
        dst[2 * i + 1] = o[i] + o[i + 1];
    }
    dst[2 * half - 2] = e[half - 1];
    dst[2 * half - 1] = o[half - 1];
}

static void lee_dct32(const int32_t *xr_s, int active_sb, int16_t *dst_lo, int16_t *dst_hi)
{
    int32_t a[32], b[32];
    const int32_t *c16 = g_mp3_sram.lee_c16;
    // Branchless Stage 1 gather (Q25 -> Q20) using 0-wait Q27 twiddles
    if (active_sb <= 16) {
        int i = 0;
        for (; i < active_sb; i++) {
            int32_t x0 = (xr_s[i * 18] + 16) >> 5;
            a[i]      = x0;
            a[16 + i] = mul_q27_h(x0, c16[i]);
        }
        for (; i < 16; i++) {
            a[i]      = 0;
            a[16 + i] = 0;
        }
    } else {
        int lo = 32 - active_sb;
        int i = 0;
        for (; i < lo; i++) {
            int32_t x0 = (xr_s[i * 18] + 16) >> 5;
            a[i]      = x0;
            a[16 + i] = mul_q27_h(x0, c16[i]);
        }
        for (; i < 16; i++) {
            int32_t x0 = (xr_s[i * 18] + 16) >> 5;
            int32_t x1 = (xr_s[(31 - i) * 18] + 16) >> 5;
            a[i]      = x0 + x1;
            a[16 + i] = mul_q27_h(x0 - x1, c16[i]);
        }
    }

    const int32_t *c8 = g_mp3_sram.lee_c8;
    for (int g = 0; g < 2; g++) {
        int32_t *pa = a + g * 16, *pb = b + g * 16;
        for (int i = 0; i < 8; i++) {
            pb[i]     = pa[i] + pa[15 - i];
            pb[8 + i] = mul_q27_h(pa[i] - pa[15 - i], c8[i]);
        }
    }

    const int32_t *c4 = g_mp3_sram.lee_c4;
    const int32_t c4_0 = c4[0], c4_1 = c4[1], c4_2 = c4[2], c4_3 = c4[3];
    for (int g = 0; g < 4; g++) {
        int32_t *pb = b + g * 8, *pa = a + g * 8;
        pa[0] = pb[0] + pb[7]; pa[4] = mul_q27_h(pb[0] - pb[7], c4_0);
        pa[1] = pb[1] + pb[6]; pa[5] = mul_q27_h(pb[1] - pb[6], c4_1);
        pa[2] = pb[2] + pb[5]; pa[6] = mul_q27_h(pb[2] - pb[5], c4_2);
        pa[3] = pb[3] + pb[4]; pa[7] = mul_q27_h(pb[3] - pb[4], c4_3);
    }

    // Fused Stage 4 + Stage 5 + Recombine-1 in registers
    const int32_t c2_0 = g_mp3_lee_c2_q27[0];
    const int32_t c2_1 = g_mp3_lee_c2_q27[1];
    const int32_t c1_0 = g_mp3_lee_c1_q27[0];
    for (int g = 0; g < 8; g++) {
        int32_t *pa = a + g * 4, *pb = b + g * 4;
        int32_t a0 = pa[0], a1 = pa[1], a2 = pa[2], a3 = pa[3];
        int32_t s0 = a0 + a3;
        int32_t s1 = a1 + a2;
        int32_t s2 = mul_q27_h(a0 - a3, c2_0);
        int32_t s3 = mul_q27_h(a1 - a2, c2_1);
        int32_t e0 = s0 + s1;
        int32_t e1 = mul_q27_h(s0 - s1, c1_0);
        int32_t o0 = s2 + s3;
        int32_t o1 = mul_q27_h(s2 - s3, c1_0);
        pb[0] = e0;
        pb[1] = o0 + o1;
        pb[2] = e1;
        pb[3] = o1;
    }

    for (int g = 0; g < 4; g++) {
        const int32_t *sb = b + g * 8;
        int32_t *da = a + g * 8;
        da[0] = sb[0]; da[1] = sb[4] + sb[5];
        da[2] = sb[1]; da[3] = sb[5] + sb[6];
        da[4] = sb[2]; da[5] = sb[6] + sb[7];
        da[6] = sb[3]; da[7] = sb[7];
    }
    for (int g = 0; g < 2; g++)
        lee_recombine(a + g * 16, b + g * 16, 8);

    // Final Recombine-4 packed directly as 32-bit word pairs into doubled ring buffer
    const int32_t *e = b;
    const int32_t *o = b + 16;
    uint32_t *dl32 = (uint32_t *)dst_lo;
    uint32_t *dh32 = (uint32_t *)dst_hi;
    for (int i = 0; i < 15; i++) {
        uint16_t ve = (uint16_t)sat16_fast((e[i] + 32) >> 6);
        uint16_t vo = (uint16_t)sat16_fast((o[i] + o[i + 1] + 32) >> 6);
        uint32_t pair = ((uint32_t)vo << 16) | (uint32_t)ve;
        dl32[i] = pair;
        dh32[i] = pair;
    }
    uint16_t ve15 = (uint16_t)sat16_fast((e[15] + 32) >> 6);
    uint16_t vo15 = (uint16_t)sat16_fast((o[15] + 32) >> 6);
    uint32_t pair15 = ((uint32_t)vo15 << 16) | (uint32_t)ve15;
    dl32[15] = pair15;
    dh32[15] = pair15;
}

static __attribute__((noinline)) void polyphase_synth(
                            int16_t qx[1024], uint32_t *x_off,
                            const int32_t *xr_s, int active_sb,
                            int16_t *pcm_l_row, uint32_t *dst_lr_row, int stereo_out)
{
    uint32_t off = (*x_off - 32u) & 511u;
    *x_off = off;
    lee_dct32(xr_s, active_sb, qx + off, qx + off + 512u);

    const int16_t *ep0 = qx + off + 16u;
    const int16_t *op0 = qx + off + 48u;

    // p = 0 and p = 16 (unrolled 8-tap filter from 0-wait scratchpad LUTs)
    int16_t v0, v16;
    {
        const int16_t *dp0 = g_mp3_sram.d_p0;
        int32_t acc = (int32_t)ep0[0]   * (int32_t)dp0[0]  - (int32_t)op0[0]   * (int32_t)dp0[1]
                    + (int32_t)ep0[64]  * (int32_t)dp0[2]  - (int32_t)op0[64]  * (int32_t)dp0[3]
                    + (int32_t)ep0[128] * (int32_t)dp0[4]  - (int32_t)op0[128] * (int32_t)dp0[5]
                    + (int32_t)ep0[192] * (int32_t)dp0[6]  - (int32_t)op0[192] * (int32_t)dp0[7]
                    + (int32_t)ep0[256] * (int32_t)dp0[8]  - (int32_t)op0[256] * (int32_t)dp0[9]
                    + (int32_t)ep0[320] * (int32_t)dp0[10] - (int32_t)op0[320] * (int32_t)dp0[11]
                    + (int32_t)ep0[384] * (int32_t)dp0[12] - (int32_t)op0[384] * (int32_t)dp0[13]
                    + (int32_t)ep0[448] * (int32_t)dp0[14] - (int32_t)op0[448] * (int32_t)dp0[15];
        v0 = sat16_fast((acc + (1 << 12)) >> 13);
        if (stereo_out)
            dst_lr_row[0] = ((uint32_t)(uint16_t)v0 << 16) | (uint32_t)(uint16_t)pcm_l_row[0];
    }
    {
        const int16_t *op16 = qx + off + 32u;
        const int16_t *dp16 = g_mp3_sram.d_p16;
        int32_t acc = -(int32_t)op16[0]   * (int32_t)dp16[0]
                    -  (int32_t)op16[64]  * (int32_t)dp16[1]
                    -  (int32_t)op16[128] * (int32_t)dp16[2]
                    -  (int32_t)op16[192] * (int32_t)dp16[3]
                    -  (int32_t)op16[256] * (int32_t)dp16[4]
                    -  (int32_t)op16[320] * (int32_t)dp16[5]
                    -  (int32_t)op16[384] * (int32_t)dp16[6]
                    -  (int32_t)op16[448] * (int32_t)dp16[7];
        v16 = sat16_fast((acc + (1 << 12)) >> 13);
        if (stereo_out)
            dst_lr_row[16] = ((uint32_t)(uint16_t)v16 << 16) | (uint32_t)(uint16_t)pcm_l_row[16];
    }

    const int16_t *ep = ep0 + 1;
    const int16_t *op = op0 - 1;
    const int16_t *dp = g_mp3_sram.d_pair;

#define SYN_TAP(m) do { \
    int32_t e = (int32_t)ep[(m) * 64]; \
    int32_t o = (int32_t)op[(m) * 64]; \
    acc_lo += e * (int32_t)dp[(m) * 4 + 0] - o * (int32_t)dp[(m) * 4 + 1]; \
    acc_hi -= e * (int32_t)dp[(m) * 4 + 2] + o * (int32_t)dp[(m) * 4 + 3]; \
} while (0)

    if (!stereo_out) {
        pcm_l_row[0]  = v0;
        pcm_l_row[16] = v16;
        for (int p = 1; p < 16; p++, ep++, op--, dp += 32) {
            int32_t acc_lo = 0;
            int32_t acc_hi = 0;
            SYN_TAP(0); SYN_TAP(1); SYN_TAP(2); SYN_TAP(3);
            SYN_TAP(4); SYN_TAP(5); SYN_TAP(6); SYN_TAP(7);
            pcm_l_row[p]      = sat16_fast((acc_lo + (1 << 12)) >> 13);
            pcm_l_row[32 - p] = sat16_fast((acc_hi + (1 << 12)) >> 13);
        }
    } else {
        uint32_t *dlo = dst_lr_row + 1;
        uint32_t *dhi = dst_lr_row + 31;
        const int16_t *plo = pcm_l_row + 1;
        const int16_t *phi = pcm_l_row + 31;
        uint32_t prev_hi;
        {
            int32_t acc_lo = 0;
            int32_t acc_hi = 0;
            SYN_TAP(0); SYN_TAP(1); SYN_TAP(2); SYN_TAP(3);
            SYN_TAP(4); SYN_TAP(5); SYN_TAP(6); SYN_TAP(7);
            int16_t vlo = sat16_fast((acc_lo + (1 << 12)) >> 13);
            *dlo = ((uint32_t)(uint16_t)vlo << 16) | (uint32_t)(uint16_t)(*plo);
            int16_t vhi = sat16_fast((acc_hi + (1 << 12)) >> 13);
            prev_hi = ((uint32_t)(uint16_t)vhi << 16) | (uint32_t)(uint16_t)(*phi);
            ep++; op--; dp += 32; dlo++; dhi--; plo++; phi--;
        }
        for (int p = 2; p < 16; p++, ep++, op--, dp += 32, dlo++, dhi--, plo++, phi--) {
            int32_t acc_lo = 0;
            int32_t acc_hi = 0;
            SYN_TAP(0); SYN_TAP(1); SYN_TAP(2); SYN_TAP(3);
            dhi[1] = prev_hi;
            SYN_TAP(4); SYN_TAP(5); SYN_TAP(6); SYN_TAP(7);
            int16_t vlo = sat16_fast((acc_lo + (1 << 12)) >> 13);
            *dlo = ((uint32_t)(uint16_t)vlo << 16) | (uint32_t)(uint16_t)(*plo);
            int16_t vhi = sat16_fast((acc_hi + (1 << 12)) >> 13);
            prev_hi = ((uint32_t)(uint16_t)vhi << 16) | (uint32_t)(uint16_t)(*phi);
        }
        dhi[1] = prev_hi;
    }
#undef SYN_TAP
}

static __attribute__((noinline)) void mp3_synth_channel(
                            int16_t qx[1024], uint32_t *x_off,
                            const int32_t xr_ch[576], int active_sb,
                            int16_t *pcm_l, uint32_t *dst_lr, int mode)
{
    uint32_t off = *x_off;
    int stereo_out = (mode == 1);
    for (int s = 0; s < 18; s++) {
        polyphase_synth(qx, &off, xr_ch + s, active_sb,
                        pcm_l + s * 32,
                        dst_lr ? (dst_lr + s * 32) : NULL,
                        stereo_out);
        if (mode == 2) {
            const int16_t *pr = pcm_l + s * 32;
            uint32_t *dw = dst_lr + s * 32;
            for (int p = 0; p < 32; p++) {
                uint16_t u = (uint16_t)pr[p];
                dw[p] = ((uint32_t)u << 16) | (uint32_t)u;
            }
        }
    }
    *x_off = off;
}

static void reserv_append(mp3_dec_t *d, const uint8_t *data, uint32_t len)
{
    const uint32_t cap = (uint32_t)sizeof(g_mp3_sram.reserv);
    if (len >= cap) {
        data += len - cap;
        len = cap;
        d->reserv_len = cap;
    } else {
        uint32_t nl = d->reserv_len + len;
        d->reserv_len = (nl > cap) ? cap : nl;
    }
    uint32_t wr = d->reserv_wr;
    for (uint32_t i = 0u; i < len; i++) {
        g_mp3_sram.reserv[wr & (cap - 1u)] = data[i];
        wr++;
    }
    d->reserv_wr = wr;
}

static __attribute__((noinline, used)) int mp3_decode_frame_inner(mp3_dec_t *d, uint32_t *out_lr16)
{
    if (!d || !out_lr16 || !d->buf)
        return -1;

    mp3_hdr_t hdr;
    int found = 0;
    while (d->pos + 4u <= d->len) {
        if (parse_hdr(d->buf + d->pos, &hdr) == 0) {
            if (d->pos + hdr.frame_bytes > d->len)
                return 0;
            found = 1;
            break;
        }
        d->pos++;
    }
    if (!found)
        return 0;

    d->sample_rate  = hdr.sample_rate;
    d->bitrate_kbps = hdr.bitrate_kbps;
    d->channels     = (uint8_t)hdr.channels;

    const uint8_t *frame = d->buf + d->pos;
    if (d->pos + hdr.hdr_bytes + hdr.side_bytes > d->len)
        return 0;

    uint32_t main_data_begin = 0u;
    uint8_t scfsi[2][4] = {{0}};
    parse_side_info(&hdr, frame + hdr.hdr_bytes, &main_data_begin, scfsi, g_mp3_sram.gr);

    uint32_t payload_off = hdr.hdr_bytes + hdr.side_bytes;
    uint32_t payload_len = (hdr.frame_bytes > payload_off) ? (hdr.frame_bytes - payload_off) : 0u;
    const uint8_t *payload = frame + payload_off;
    int total_samples = hdr.n_gr * 576;

    if (main_data_begin > d->reserv_len || main_data_begin + payload_len > sizeof(d->main_buf)) {
        reserv_append(d, payload, payload_len);
        for (int i = 0; i < total_samples; i++)
            out_lr16[i] = 0u;
        d->pos += hdr.frame_bytes;
        return total_samples;
    }

    const uint8_t *main_ptr;
    uint32_t main_len;
    if (main_data_begin == 0u) {
        main_ptr = payload;
        main_len = payload_len;
    } else {
        uint32_t rd = d->reserv_wr - main_data_begin;
        uint32_t tot = main_data_begin + payload_len;
        mp3_u32_alias_t *dst32 = (mp3_u32_alias_t *)(void *)d->main_buf;
        uint32_t i = 0u;
        for (; i + 4u <= main_data_begin; i += 4u) {
            uint32_t b0 = g_mp3_sram.reserv[(rd + i + 0u) & (sizeof(g_mp3_sram.reserv) - 1u)];
            uint32_t b1 = g_mp3_sram.reserv[(rd + i + 1u) & (sizeof(g_mp3_sram.reserv) - 1u)];
            uint32_t b2 = g_mp3_sram.reserv[(rd + i + 2u) & (sizeof(g_mp3_sram.reserv) - 1u)];
            uint32_t b3 = g_mp3_sram.reserv[(rd + i + 3u) & (sizeof(g_mp3_sram.reserv) - 1u)];
            *dst32++ = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        }
        uint32_t wacc = 0u;
        uint32_t wc = 0u;
        for (; i < main_data_begin; i++) {
            wacc |= (uint32_t)g_mp3_sram.reserv[(rd + i) & (sizeof(g_mp3_sram.reserv) - 1u)] << (wc * 8u);
            wc++;
        }
        uint32_t pi = 0u;
        while (wc > 0u && pi < payload_len) {
            wacc |= (uint32_t)payload[pi++] << (wc * 8u);
            wc++;
            if (wc == 4u) {
                *dst32++ = wacc;
                wacc = 0u;
                wc = 0u;
            }
        }
        for (; pi + 4u <= payload_len; pi += 4u) {
            uint32_t b0 = payload[pi + 0u];
            uint32_t b1 = payload[pi + 1u];
            uint32_t b2 = payload[pi + 2u];
            uint32_t b3 = payload[pi + 3u];
            *dst32++ = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        }
        uint8_t *dst8 = (uint8_t *)dst32;
        if (wc > 0u) {
            for (uint32_t b = 0u; b < wc; b++)
                *dst8++ = (uint8_t)(wacc >> (b * 8u));
        }
        for (; pi < payload_len; pi++)
            *dst8++ = payload[pi];
        main_ptr = d->main_buf;
        main_len = tot;
    }

    // Append current frame payload into circular reservoir
    reserv_append(d, payload, payload_len);

    mp3_bs_t bs = { main_ptr, 0u, main_len * 8u };
    int32_t (*xr)[576] = g_mp3_sram.xr;
    int rzero[2];
    int16_t *scratch_576 = g_mp3_sram.scratch_576;

    if (!d->mono_downmix && d->ch1_dirty) {
        zero_mem(g_mp3_sram.overlap[1], (uint32_t)sizeof(g_mp3_sram.overlap[1]));
        zero_mem(g_mp3_sram.qx[1], (uint32_t)sizeof(g_mp3_sram.qx[1]));
        d->qmf_off[1]        = 0u;
        d->prev_active_sb[1] = 0u;
        d->ch1_dirty         = 0u;
    }

    for (int g = 0; g < hdr.n_gr; g++) {
        for (int ch = 0; ch < hdr.channels; ch++) {
            uint32_t part2_3_start = bs.bit_pos;
            uint32_t part2_3_end = part2_3_start + (uint32_t)g_mp3_sram.gr[g][ch].part2_3_length;
            if (part2_3_end > bs.end_bit)
                part2_3_end = bs.end_bit;
            decode_scalefactors(&hdr, &bs, g, ch, scfsi, &g_mp3_sram.gr[g][ch], &g_mp3_sram.gr[0][ch]);
            huffman_and_requant(&hdr, &bs, part2_3_end, &g_mp3_sram.gr[g][ch], scratch_576, xr[ch], &rzero[ch]);
        }

        if (hdr.channels == 2)
            apply_stereo(&hdr, &g_mp3_sram.gr[g][0], &g_mp3_sram.gr[g][1], xr, rzero);

        uint32_t *dst = out_lr16 + g * 576;
        if (hdr.channels == 2 && d->mono_downmix) {
            const gr_info_t *g0 = &g_mp3_sram.gr[g][0];
            const gr_info_t *g1 = &g_mp3_sram.gr[g][1];
            int same_win = (g0->win_switch == g1->win_switch) &&
                           (!g0->win_switch ||
                            (g0->block_type == g1->block_type && g0->mixed_block == g1->mixed_block));
            if (same_win) {
                int rz = (rzero[0] > rzero[1]) ? rzero[0] : rzero[1];
                if (rz > 576) rz = 576;
                for (int i = 0; i < rz; i++)
                    xr[0][i] = (xr[0][i] >> 1) + (xr[1][i] >> 1);
                rzero[0] = rz;
                apply_antialias(&g_mp3_sram.gr[g][0], xr[0], rzero[0]);
                int max_sb = imdct_hybrid(&g_mp3_sram.gr[g][0], xr[0], g_mp3_sram.overlap[0],
                                          &d->prev_active_sb[0], rzero[0]);
                mp3_synth_channel(g_mp3_sram.qx[0], &d->qmf_off[0], xr[0], max_sb, scratch_576, dst, 2);
                d->ch1_dirty = 1u;
                continue;
            } else if (d->ch1_dirty) {
                zero_mem(g_mp3_sram.overlap[1], (uint32_t)sizeof(g_mp3_sram.overlap[1]));
                zero_mem(g_mp3_sram.qx[1], (uint32_t)sizeof(g_mp3_sram.qx[1]));
                d->qmf_off[1]        = 0u;
                d->prev_active_sb[1] = 0u;
                d->ch1_dirty         = 0u;
            }
        }
        for (int ch = 0; ch < hdr.channels; ch++) {
            apply_antialias(&g_mp3_sram.gr[g][ch], xr[ch], rzero[ch]);
            int max_sb = imdct_hybrid(&g_mp3_sram.gr[g][ch], xr[ch], g_mp3_sram.overlap[ch],
                                      &d->prev_active_sb[ch], rzero[ch]);
            if (hdr.channels == 1) {
                mp3_synth_channel(g_mp3_sram.qx[0], &d->qmf_off[0], xr[0], max_sb, scratch_576, dst, 2);
            } else if (ch == 0) {
                mp3_synth_channel(g_mp3_sram.qx[0], &d->qmf_off[0], xr[0], max_sb, scratch_576, NULL, 0);
            } else {
                mp3_synth_channel(g_mp3_sram.qx[1], &d->qmf_off[1], xr[1], max_sb, scratch_576, dst, 1);
            }
        }
        if (hdr.channels == 2 && d->mono_downmix) {
            for (int i = 0; i < 576; i++) {
                uint32_t w = dst[i];
                int16_t l = (int16_t)(w & 0xFFFFu);
                int16_t r = (int16_t)(w >> 16);
                uint16_t u = (uint16_t)(int16_t)(((int32_t)l + (int32_t)r) >> 1);
                dst[i] = ((uint32_t)u << 16) | (uint32_t)u;
            }
        }
    }

    d->pos += hdr.frame_bytes;
    return total_samples;
}

#ifdef __riscv
/* Temporarily switch sp to the top of 0-wait .scratch BRAM (0x30004000),
 * where >1.8 KB is free above __scratch_end (0x300038dc) and worst-case
 * MP3 decode inner stack is ~736 B. Keeps main firmware stack in LPDDR
 * (>650 KB) while avoiding write-through LPDDR stack stalls in MP3 hot loops. */
__attribute__((naked)) int mp3_decode_frame(mp3_dec_t *d __attribute__((unused)),
                                            uint32_t *out_lr16 __attribute__((unused)))
{
    __asm__ volatile (
        "addi sp, sp, -16\n\t"
        "sw   ra, 12(sp)\n\t"
        "sw   s0, 8(sp)\n\t"
        "mv   s0, sp\n\t"
        "lui  sp, 0x30004\n\t"
        "call mp3_decode_frame_inner\n\t"
        "mv   sp, s0\n\t"
        "lw   s0, 8(sp)\n\t"
        "lw   ra, 12(sp)\n\t"
        "addi sp, sp, 16\n\t"
        "ret\n\t"
    );
}
#else
int mp3_decode_frame(mp3_dec_t *d, uint32_t *out_lr16)
{
    return mp3_decode_frame_inner(d, out_lr16);
}
#endif

