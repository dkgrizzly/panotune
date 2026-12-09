// SPDX-License-Identifier: GPL-3.0-or-later
// Loadable Clean-Room Fixed-Point MPEG-1 / MPEG-2 Layer III Codec Plugin (mp3.pmod, M12b / REQ-AUD-006)

#define PANOTUNE_PMOD 1

#include "pmod_loader.h"
#include "codec_mp3.c"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN mp3_pmod_init
#define PMOD_EXIT_FN mp3_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

static const pmod_kernel_api_t *g_api = 0;
static mp3_dec_t g_mp3;
static int       g_inited     = 0;
static uint32_t  g_id3_skip   = 0u;
static uint32_t  g_dec_us     = 0u;
static uint32_t  g_dec_frames = 0u;
static uint32_t  g_frames_seen = 0u;
static int       g_cpu_logged = 0;

static void mp3_log_cpu_pct(uint32_t dec_us, uint32_t frames, uint32_t sr)
{
    if (!g_api || !g_api->log_puts || frames == 0u || sr < 1000u)
        return;
    /* cpu_x10 = (dec_us * sr) / (frames * 1000), scaled cleanly in 32-bit unsigned math */
    uint32_t cpu_x10 = (dec_us * (sr / 100u)) / (frames * 10u);
    char msg[28];
    uint32_t whole = cpu_x10 / 10u;
    uint32_t frac  = cpu_x10 % 10u;
    uint32_t p = 0u;
    const char *pfx = "MP3 CPU=";
    while (*pfx) msg[p++] = *pfx++;
    if (whole >= 100u) {
        msg[p++] = (char)('0' + (whole / 100u) % 10u);
        msg[p++] = (char)('0' + (whole / 10u) % 10u);
    } else if (whole >= 10u) {
        msg[p++] = (char)('0' + (whole / 10u));
    }
    msg[p++] = (char)('0' + (whole % 10u));
    msg[p++] = '.';
    msg[p++] = (char)('0' + frac);
    msg[p++] = '%';
    msg[p++] = '\n';
    msg[p]   = 0;
    g_api->log_puts(msg);
}

static int mp3_has_prefix(const uint8_t *h, uint32_t len, const char *tag, uint32_t tlen)
{
    if (len < tlen)
        return 0;
    for (uint32_t i = 0u; i < tlen; i++) {
        if (h[i] != (uint8_t)tag[i])
            return 0;
    }
    return 1;
}

static int mp3_cb_probe(const uint8_t *hdr, uint32_t len)
{
    if (!hdr || len < 4u)
        return 0;
    if (mp3_has_prefix(hdr, len, "fLaC", 4u) ||
        mp3_has_prefix(hdr, len, "OggS", 4u) ||
        mp3_has_prefix(hdr, len, "RIFF", 4u) ||
        mp3_has_prefix(hdr, len, "IMPM", 4u) ||
        mp3_has_prefix(hdr, len, "Extended Module:", 16u))
        return 0;

    uint32_t off = 0u;
    while (off + 10u <= len &&
           hdr[off] == 'I' && hdr[off + 1u] == 'D' && hdr[off + 2u] == '3' &&
           hdr[off + 3u] != 0xFFu && hdr[off + 4u] != 0xFFu &&
           ((hdr[off + 6u] | hdr[off + 7u] | hdr[off + 8u] | hdr[off + 9u]) & 0x80u) == 0u) {
        uint32_t sz = ((uint32_t)(hdr[off + 6u] & 0x7Fu) << 21) |
                      ((uint32_t)(hdr[off + 7u] & 0x7Fu) << 14) |
                      ((uint32_t)(hdr[off + 8u] & 0x7Fu) << 7)  |
                       (uint32_t)(hdr[off + 9u] & 0x7Fu);
        uint32_t footer = (hdr[off + 5u] & 0x10u) ? 10u : 0u;
        uint32_t tot = 10u + sz + footer;
        if (off + tot + 4u > len)
            return 2; /* Valid ID3v2 header ahead of MP3 frames */
        off += tot;
    }

    uint32_t scan_lim = len - 4u;
    if (scan_lim > off + 2048u)
        scan_lim = off + 2048u;
    for (uint32_t i = off; i <= scan_lim; i++) {
        mp3_hdr_t h1;
        if (parse_hdr(hdr + i, &h1) == 0) {
            if (i + h1.frame_bytes + 4u <= len) {
                mp3_hdr_t h2;
                if (parse_hdr(hdr + i + h1.frame_bytes, &h2) == 0 && h1.sample_rate == h2.sample_rate)
                    return (i == off) ? 2 : 1;
            } else if (i == off && len >= h1.frame_bytes) {
                return 1;
            }
        }
    }
    return 0;
}

static void mp3_cb_reset(void)
{
    g_inited      = 0;
    g_id3_skip    = 0u;
    g_dec_us      = 0u;
    g_dec_frames  = 0u;
    g_frames_seen = 0u;
    g_cpu_logged  = 0;
}

static int mp3_cb_init(uint32_t sample_rate_hint, uint8_t bits_hint, uint8_t ch_hint)
{
    (void)sample_rate_hint;
    (void)bits_hint;
    (void)ch_hint;
    mp3_cb_reset();
    zero_mem(&g_mp3, (uint32_t)sizeof(g_mp3));
    return 0;
}

static uint32_t skip_id3_chunks(const uint8_t *in, uint32_t in_len, uint32_t pos)
{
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
        uint32_t rem = in_len - pos;
        if (tot <= rem) {
            pos += tot;
        } else {
            g_id3_skip = tot - rem;
            return in_len;
        }
    }
    return pos;
}

static int mp3_cb_decode(const uint8_t *in, uint32_t in_len, int eos,
                           uint32_t *out_lr, uint32_t max_frames,
                           pmod_codec_info_t *info_out)
{
    if (!out_lr || !info_out || max_frames < MP3_MAX_SAMPLES_PER_FRAME)
        return -1;

    uint32_t pos = 0u;
    if (g_id3_skip > 0u) {
        uint32_t avail = in_len - pos;
        uint32_t sk = (avail < g_id3_skip) ? avail : g_id3_skip;
        pos += sk;
        g_id3_skip -= sk;
        if (g_id3_skip > 0u) {
            info_out->consumed = pos;
            if (eos && pos == in_len)
                info_out->is_eof = 1u;
            return 0;
        }
    }

    pos = skip_id3_chunks(in, in_len, pos);
    if (g_id3_skip > 0u) {
        info_out->consumed = pos;
        if (eos && pos == in_len)
            info_out->is_eof = 1u;
        return 0;
    }

    if (!g_inited) {
        uint32_t rem = in_len - pos;
        if (rem == 0u) {
            info_out->consumed = pos;
            if (eos)
                info_out->is_eof = 1u;
            return 0;
        }
        if (rem < 1536u && !eos) {
            info_out->consumed = pos;
            return 0;
        }
        if (mp3_init(&g_mp3, in + pos, rem) != 0) {
            if (eos) {
                info_out->consumed = in_len;
                info_out->is_eof   = 1u;
            } else if (rem >= 8192u) {
                info_out->consumed = pos + rem - 3u;
            } else {
                info_out->consumed = pos;
            }
            return 0;
        }
        pos += g_mp3.pos;
        g_inited = 1;
    }

    pos = skip_id3_chunks(in, in_len, pos);
    if (g_id3_skip > 0u) {
        info_out->consumed = pos;
        if (eos && pos == in_len)
            info_out->is_eof = 1u;
        return 0;
    }

    uint32_t rem = in_len - pos;
    if (rem == 0u) {
        info_out->consumed = pos;
        if (eos)
            info_out->is_eof = 1u;
        return 0;
    }
    if (rem < 1536u && !eos) {
        info_out->consumed = pos;
        return 0;
    }

    g_mp3.buf = in + pos;
    g_mp3.len = rem;
    g_mp3.pos = 0u;
    int mono = (g_api &&
                g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_get_mono_mode) +
                                              sizeof(g_api->stream_get_mono_mode)) &&
                g_api->stream_get_mono_mode) ? g_api->stream_get_mono_mode() : 0;
    g_mp3.mono_downmix = (uint8_t)(mono ? 1u : 0u);
    uint32_t t0 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;
    int n = mp3_decode_frame(&g_mp3, out_lr);
    uint32_t t1 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;
    pos += g_mp3.pos;

    if (n > 0) {
        if (g_frames_seen > 0u) {
            g_dec_us     += (t1 - t0);
            g_dec_frames += (uint32_t)n;
            if (!g_cpu_logged && g_dec_frames >= 9216u) {
                g_cpu_logged = 1;
                mp3_log_cpu_pct(g_dec_us, g_dec_frames, g_mp3.sample_rate);
            }
        }
        g_frames_seen++;
        info_out->consumed       = pos;
        info_out->sample_rate    = g_mp3.sample_rate;
        info_out->channels       = g_mp3.channels;
        info_out->bits           = 16u;
        info_out->max_blk_frames = MP3_MAX_SAMPLES_PER_FRAME;
        info_out->is_mono_out    = (uint8_t)(mono ? 1u : 0u);
        return n;
    }

    if (eos) {
        info_out->consumed = in_len;
        info_out->is_eof   = 1u;
    } else {
        if (g_mp3.pos == 0u && rem >= 4096u)
            pos += 1u;
        info_out->consumed = pos;
    }
    return 0;
}

static const pmod_codec_ops_t g_mp3_codec = {
    .name      = "MP3",
    .probe     = mp3_cb_probe,
    .ops_size  = (uint32_t)sizeof(pmod_codec_ops_t),
    .flags     = PMOD_CODEC_F_STREAMING | PMOD_CODEC_F_MONO_OPT,
    .exts      = "mp3,mp2,mpeg",
    .fourccs   = "mp3,mpeg,mp3 ",
    .min_probe = 1536u,
    .init      = mp3_cb_init,
    .decode    = mp3_cb_decode,
    .reset     = mp3_cb_reset
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER || !api->register_codec)
        return -1;
    g_api = api;
    mp3_cb_reset();
    zero_mem(&g_mp3, (uint32_t)sizeof(g_mp3));
    if (api->register_codec(&g_mp3_codec) != 0)
        return -2;
    if (api->log_puts)
        api->log_puts("MP3_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    mp3_cb_reset();
    g_api = 0;
}
