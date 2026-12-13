// SPDX-License-Identifier: GPL-3.0-or-later
// Loadable Clean-Room Fixed-Point RFC 9639 FLAC Codec Plugin (flac.pmod, M12a / REQ-AUD-006)

#define PANOTUNE_PMOD 1

#include "pmod_loader.h"
#include "codec_flac.c"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN flac_pmod_init
#define PMOD_EXIT_FN flac_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

static const pmod_kernel_api_t *g_api = 0;
static flac_dec_t *g_flac = 0;
#ifdef PMOD_HOST_TEST
static flac_dec_t g_flac_fallback;
#endif

static int      g_hdr_st    = 0; /* 0 = expect fLaC/sync, 1 = expect metadata blocks, 2 = decode frames */
static int      g_got_info  = 0;
static uint32_t g_meta_skip = 0u;
static uint32_t g_sr_hint   = 48000u;
static uint8_t  g_bits_hint = 16u;
static uint8_t  g_ch_hint   = 2u;

static void flac_memzero(void *dst, uint32_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    for (uint32_t i = 0u; i < n; i++)
        d[i] = 0u;
}

static int flac_cb_probe(const uint8_t *hdr, uint32_t len)
{
    if (!hdr || len < 4u)
        return 0;
    return (hdr[0] == 'f' && hdr[1] == 'L' && hdr[2] == 'a' && hdr[3] == 'C') ? 1 : 0;
}

static void flac_cb_reset(void)
{
    g_hdr_st    = 0;
    g_got_info  = 0;
    g_meta_skip = 0u;
}

static int flac_cb_init(uint32_t sample_rate_hint, uint8_t bits_hint, uint8_t ch_hint)
{
    if (!g_flac)
        return -1;
    flac_cb_reset();
    flac_memzero(g_flac, (uint32_t)sizeof(*g_flac));
    g_sr_hint   = sample_rate_hint ? sample_rate_hint : 48000u;
    g_bits_hint = bits_hint ? bits_hint : 16u;
    g_ch_hint   = (ch_hint == 1u) ? 1u : 2u;
    g_flac->sample_rate     = g_sr_hint;
    g_flac->channels        = g_ch_hint;
    g_flac->bits_per_sample = g_bits_hint;
    g_flac->max_blocksize   = FLAC_MAX_BLOCKSIZE;
    flac_set_yield_cb((g_api && g_api->net_poll_rx) ? g_api->net_poll_rx : 0);
    return 0;
}

static int flac_cb_decode(const uint8_t *in, uint32_t in_len, int eos,
                            uint32_t *out_lr, uint32_t max_frames,
                            pmod_codec_info_t *info_out)
{
    if (!g_flac || !out_lr || !info_out)
        return -1;

    uint32_t pos = 0u;

    if (g_meta_skip > 0u) {
        uint32_t avail = in_len - pos;
        uint32_t sk = (avail < g_meta_skip) ? avail : g_meta_skip;
        pos += sk;
        g_meta_skip -= sk;
        if (g_meta_skip > 0u) {
            info_out->consumed = pos;
            if (eos && pos == in_len)
                info_out->is_eof = 1u;
            return 0;
        }
    }

    if (g_hdr_st == 0) {
        /* Skip any leading ID3v2 container tags if present */
        while ((in_len - pos) >= 10u) {
            const uint8_t *p = in + pos;
            if (p[0] != 'I' || p[1] != 'D' || p[2] != '3')
                break;
            if (p[3] == 0xFFu || p[4] == 0xFFu || ((p[6] | p[7] | p[8] | p[9]) & 0x80u) != 0u)
                break;
            uint32_t sz = ((uint32_t)(p[6] & 0x7Fu) << 21) | ((uint32_t)(p[7] & 0x7Fu) << 14) |
                          ((uint32_t)(p[8] & 0x7Fu) << 7)  |  (uint32_t)(p[9] & 0x7Fu);
            uint32_t footer = (p[5] & 0x10u) ? 10u : 0u;
            uint32_t tot = 10u + sz + footer;
            uint32_t avail = in_len - pos;
            if (tot <= avail) {
                pos += tot;
            } else {
                pos = in_len;
                g_meta_skip = tot - avail;
                info_out->consumed = pos;
                if (eos)
                    info_out->is_eof = 1u;
                return 0;
            }
        }

        uint32_t avail = in_len - pos;
        if (avail < 2u) {
            info_out->consumed = pos;
            if (eos)
                info_out->is_eof = 1u;
            return 0;
        }

        const uint8_t *p = in + pos;
        if (avail >= 4u && p[0] == 'f' && p[1] == 'L' && p[2] == 'a' && p[3] == 'C') {
            pos += 4u;
            g_hdr_st   = 1;
            g_got_info = 0;
        } else if (p[0] == 0xFFu && (p[1] & 0xFEu) == 0xF8u) {
            g_flac->sample_rate     = g_sr_hint;
            g_flac->channels        = g_ch_hint;
            g_flac->bits_per_sample = g_bits_hint;
            g_flac->max_blocksize   = FLAC_MAX_BLOCKSIZE;
            g_hdr_st = 2;
        } else if (avail >= 4096u || eos) {
            int found = 0;
            for (uint32_t si = 1u; si + 2u <= avail; si++) {
                if ((si + 4u <= avail && p[si] == 'f' && p[si + 1u] == 'L' && p[si + 2u] == 'a' && p[si + 3u] == 'C') ||
                    (p[si] == 0xFFu && (p[si + 1u] & 0xFEu) == 0xF8u)) {
                    pos += si;
                    found = 1;
                    break;
                }
            }
            if (!found) {
                if (eos) {
                    info_out->consumed = in_len;
                    info_out->is_eof = 1u;
                } else {
                    info_out->consumed = (in_len > 3u) ? (in_len - 3u) : 0u;
                }
                return 0;
            }
            const uint8_t *q = in + pos;
            if ((in_len - pos) >= 4u && q[0] == 'f' && q[1] == 'L' && q[2] == 'a' && q[3] == 'C') {
                pos += 4u;
                g_hdr_st   = 1;
                g_got_info = 0;
            } else {
                g_flac->sample_rate     = g_sr_hint;
                g_flac->channels        = g_ch_hint;
                g_flac->bits_per_sample = g_bits_hint;
                g_flac->max_blocksize   = FLAC_MAX_BLOCKSIZE;
                g_hdr_st = 2;
            }
        } else {
            info_out->consumed = pos;
            return 0;
        }
    }

    while (g_hdr_st == 1) {
        uint32_t avail = in_len - pos;
        if (avail < 4u) {
            info_out->consumed = pos;
            if (eos)
                info_out->is_eof = 1u;
            return 0;
        }
        const uint8_t *p = in + pos;
        uint8_t  hdr   = p[0];
        uint32_t blen  = ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
        uint8_t  btype = hdr & 0x7Fu;
        int      last  = (hdr & 0x80u) ? 1 : 0;

        if (btype == 0u && blen >= 34u && blen <= 1024u) {
            if (avail < 4u + blen) {
                info_out->consumed = pos;
                if (eos)
                    info_out->is_eof = 1u;
                return 0;
            }
            const uint8_t *si = p + 4u;
            uint32_t min_bs = ((uint32_t)si[0] << 8) | si[1];
            uint32_t max_bs = ((uint32_t)si[2] << 8) | si[3];
            uint32_t sr     = ((uint32_t)si[10] << 12) | ((uint32_t)si[11] << 4) | (si[12] >> 4);
            uint8_t  ch     = (uint8_t)(((si[12] >> 1) & 7u) + 1u);
            uint8_t  bps    = (uint8_t)((((si[12] & 1u) << 4) | (si[13] >> 4)) + 1u);
            if ((ch != 1u && ch != 2u) || max_bs == 0u || max_bs > FLAC_MAX_BLOCKSIZE || sr == 0u) {
                info_out->consumed = pos + 4u;
                g_meta_skip = blen;
                return 0;
            }
            g_flac->min_blocksize   = min_bs;
            g_flac->max_blocksize   = max_bs;
            g_flac->sample_rate     = sr;
            g_flac->channels        = ch;
            g_flac->bits_per_sample = bps;
            g_flac->total_samples   = ((uint64_t)(si[13] & 0x0Fu) << 32) |
                                      ((uint64_t)si[14] << 24) | ((uint64_t)si[15] << 16) |
                                      ((uint64_t)si[16] << 8)  | (uint64_t)si[17];
            g_got_info = 1;
            pos += 4u + blen;
            if (last) {
                g_hdr_st = 2;
                break;
            }
        } else {
            pos += 4u;
            uint32_t rem = in_len - pos;
            if (blen <= rem) {
                pos += blen;
            } else {
                pos = in_len;
                g_meta_skip = blen - rem;
            }
            if (last && g_got_info)
                g_hdr_st = 2;
            if (g_meta_skip > 0u) {
                info_out->consumed = pos;
                if (eos)
                    info_out->is_eof = 1u;
                return 0;
            }
        }
    }

    /* Decode one FLAC frame (g_hdr_st == 2) */
    uint32_t rem = in_len - pos;
    if (rem == 0u) {
        info_out->consumed = pos;
        if (eos)
            info_out->is_eof = 1u;
        return 0;
    }
    if (rem < 256u && !eos) {
        info_out->consumed = pos;
        return 0;
    }

    const uint8_t *cur = in + pos;
    g_flac->buf = cur;
    g_flac->len = rem;
    g_flac->pos = 0u;
    int mono = (g_api &&
                g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_get_mono_mode) +
                                              sizeof(g_api->stream_get_mono_mode)) &&
                g_api->stream_get_mono_mode) ? g_api->stream_get_mono_mode() : 0;
    g_flac->mono_downmix = (uint8_t)(mono ? 1u : 0u);
    uint32_t cap = (max_frames < FLAC_MAX_BLOCKSIZE) ? max_frames : FLAC_MAX_BLOCKSIZE;
    int n = flac_decode_frame_16b(g_flac, out_lr, cap);
    if (n > 0) {
        info_out->consumed       = pos + g_flac->pos;
        info_out->sample_rate    = g_flac->sample_rate;
        info_out->channels       = g_flac->channels;
        info_out->bits           = g_flac->bits_per_sample;
        info_out->max_blk_frames = g_flac->max_blocksize;
        info_out->is_mono_out    = (uint8_t)(mono ? 1u : 0u);
        return n;
    }

    if (n == -2 || n == -9 || n == -14 || eos || rem >= 49152u) {
        for (uint32_t si = 1u; si + 1u < rem; si++) {
            if (cur[si] == 0xFFu && (cur[si + 1u] & 0xFEu) == 0xF8u) {
                info_out->consumed = pos + si;
                return 0;
            }
        }
        if (eos) {
            info_out->consumed = in_len;
            info_out->is_eof   = 1u;
        } else {
            info_out->consumed = pos + ((rem > 1u) ? (rem - 1u) : rem);
        }
        return 0;
    }

    info_out->consumed = pos;
    return 0;
}

static const pmod_codec_ops_t g_flac_codec = {
    .name      = "FLAC",
    .probe     = flac_cb_probe,
    .ops_size  = (uint32_t)sizeof(pmod_codec_ops_t),
    .flags     = PMOD_CODEC_F_STREAMING | PMOD_CODEC_F_MONO_OPT,
    .exts      = "flac,flc,fla",
    .fourccs   = "fLaC,flac,flc",
    .min_probe = 4u,
    .init      = flac_cb_init,
    .decode    = flac_cb_decode,
    .reset     = flac_cb_reset
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER || !api->register_codec)
        return -1;
    g_api = api;

    uint32_t min_api = (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, codec_scratch_size) +
                                  sizeof(api->codec_scratch_size));
    if (api->api_size >= min_api && api->codec_scratch && api->codec_scratch_size >= sizeof(flac_dec_t)) {
        g_flac = (flac_dec_t *)api->codec_scratch;
    } else {
#ifdef PMOD_HOST_TEST
        g_flac = &g_flac_fallback;
#else
        return -2;
#endif
    }

    flac_memzero(g_flac, (uint32_t)sizeof(*g_flac));
    flac_cb_reset();
    flac_set_yield_cb(api->net_poll_rx);

    if (api->register_codec(&g_flac_codec) != 0)
        return -3;
    if (api->log_puts)
        api->log_puts("FLAC_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    flac_set_yield_cb(0);
    flac_cb_reset();
    g_flac = 0;
    g_api  = 0;
}
