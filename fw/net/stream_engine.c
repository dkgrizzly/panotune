// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Shared Streaming Codec + Circular LPDDR I2S DMA Engine

#include "stream_engine.h"
#include "net_stack.h"
#include "panotune_regs.h"
#include "idt_ics307.h"
#include "wm8750.h"
#include "audio_dma.h"
#include "codec_wav.h"
#include "codec_flac.h"
#include "codec_mp3.h"

#define STREAM_IN_ADDR      0x40400000u
#define STREAM_IN_SIZE      (256u * 1024u)
#define STREAM_DMA_PHYS     0x41000000u
#define STREAM_DMA_UNCACHED ((volatile uint32_t *)0x61000000u)
#define STREAM_DMA_BYTES    65536u
#define STREAM_DMA_FRAMES   (STREAM_DMA_BYTES / 4u)

#ifdef SIM_M5B_SELFTEST
#define STREAM_PREBUF_BYTES (1024u * 4u)
#else
#define STREAM_PREBUF_BYTES (4096u * 4u)
#endif

typedef uint32_t __attribute__((may_alias)) u32_alias_t;

static uint8_t *const g_in_buf = (uint8_t *)STREAM_IN_ADDR;
static uint32_t       g_in_fill = 0u;
static uint32_t       g_in_pos  = 0u;
static uint32_t       g_skip_bytes = 0u;

static flac_dec_t     g_flac;
static mp3_dec_t      g_mp3;
static uint32_t       g_pcm_tmp[FLAC_MAX_BLOCKSIZE];

static stream_state_t g_state   = STREAM_IDLE;
static stream_codec_t g_codec   = STREAM_CODEC_AUTO;
static uint32_t       g_sr      = 48000u;
static uint8_t        g_pcm_bits = 16u;
static uint8_t        g_pcm_ch   = 2u;
static uint8_t        g_pcm_be   = 0u;
static uint32_t       g_bytes_in = 0u;
static uint32_t       g_frames_dec = 0u;
static uint32_t       g_dma_wr_off = 0u;
static uint32_t       g_dma_last_rd = 0u;
static uint32_t       g_dma_queued  = 0u;
static uint32_t       g_dma_last_us = 0u;
static int            g_dma_started = 0;
static int            g_dec_inited  = 0;
static int            g_flac_hdr_st = 0;   /* 0=expect fLaC/sync, 1=expect meta block */
static int            g_flac_got_info = 0;
static int            g_eos         = 0;
static uint32_t       g_tail_zeroed = 0u;
static pmod_mgr_t             *g_pmod_mgr   = 0;
static const pmod_codec_ops_t *g_dyn_codec  = 0;
static int                     g_dyn_eof    = 0;
static uint32_t                g_dyn_max_blk = 2048u;

static char g_proto[24];
static char g_url[160];
static char g_title[128];

static int se_str_eq_ci(const char *a, const char *b)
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

static void str_copy_safe(char *dst, uint32_t max_len, const char *src)
{
    uint32_t i = 0u;
    if (!src) src = "";
    while (src[i] && i + 1u < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void compact_in_buf(void)
{
    if (g_in_pos == 0u)
        return;
    if (g_in_pos >= g_in_fill) {
        g_in_fill = 0u;
        g_in_pos  = 0u;
        return;
    }
    uint32_t rem = g_in_fill - g_in_pos;
    uint32_t pos = g_in_pos;
    uint32_t off = 0u;

    if ((pos & 3u) == 0u) {
        u32_alias_t *dw       = (u32_alias_t *)g_in_buf;
        const u32_alias_t *sw = (const u32_alias_t *)(g_in_buf + pos);
        uint32_t nw = rem >> 2;
        for (uint32_t k = 0u; k < nw; k++)
            dw[k] = sw[k];
        off = nw << 2;
    } else if (rem >= 16u) {
        uint32_t sbits = (pos & 3u) * 8u;
        u32_alias_t *dw       = (u32_alias_t *)g_in_buf;
        const u32_alias_t *sw = (const u32_alias_t *)(g_in_buf + (pos & ~3u));
        uint32_t nw = (rem - 4u) >> 2;
        uint32_t w0 = sw[0];
        for (uint32_t k = 0u; k < nw; k++) {
            uint32_t w1 = sw[k + 1u];
            dw[k] = (w0 >> sbits) | (w1 << (32u - sbits));
            w0 = w1;
        }
        off = nw << 2;
    }

    for (uint32_t i = off; i < rem; i++)
        g_in_buf[i] = g_in_buf[pos + i];

    g_in_fill = rem;
    g_in_pos  = 0u;
}

static void consume_or_skip(uint32_t n)
{
    uint32_t av = (g_in_fill > g_in_pos) ? (g_in_fill - g_in_pos) : 0u;
    if (n <= av) {
        g_in_pos += n;
    } else {
        g_in_pos      = 0u;
        g_in_fill     = 0u;
        g_skip_bytes += (n - av);
    }
    if (g_in_pos >= g_in_fill) {
        g_in_pos  = 0u;
        g_in_fill = 0u;
    }
}

static void skip_id3v2_tags(void)
{
    while ((g_in_fill - g_in_pos) >= 10u) {
        const uint8_t *p = g_in_buf + g_in_pos;
        if (p[0] != 'I' || p[1] != 'D' || p[2] != '3')
            break;
        if (p[3] == 0xFFu || p[4] == 0xFFu || ((p[6] | p[7] | p[8] | p[9]) & 0x80u) != 0u)
            break;
        uint32_t sz = ((uint32_t)(p[6] & 0x7Fu) << 21) | ((uint32_t)(p[7] & 0x7Fu) << 14) |
                      ((uint32_t)(p[8] & 0x7Fu) << 7)  |  (uint32_t)(p[9] & 0x7Fu);
        uint32_t footer = (p[5] & 0x10u) ? 10u : 0u;
        consume_or_skip(10u + sz + footer);
        if (g_in_pos >= g_in_fill)
            break;
    }
}

static uint32_t dma_sync_queued(void)
{
    if (!g_dma_started)
        return g_dma_queued;
    uint32_t rd     = audio_dma_get_rd_off() & (STREAM_DMA_BYTES - 1u);
    uint32_t now_us = REG_TIME_US_LO;
    uint32_t step   = (rd - g_dma_last_rd) & (STREAM_DMA_BYTES - 1u);
    uint32_t dt_us  = now_us - g_dma_last_us;
    g_dma_last_rd   = rd;
    g_dma_last_us   = now_us;

    if (dt_us > 300000u || step >= g_dma_queued) {
        if (!g_eos || stream_in_avail() > 0u || g_skip_bytes > 0u) {
            uint32_t idx = rd >> 2;
            for (uint32_t i = 0u; i < 1024u; i++) {
                STREAM_DMA_UNCACHED[idx] = 0u;
                idx = (idx + 1u) & (STREAM_DMA_FRAMES - 1u);
            }
            g_dma_wr_off = idx << 2;
            g_dma_queued = 4096u;
        } else {
            g_dma_queued = 0u;
        }
    } else {
        g_dma_queued -= step;
    }
    return g_dma_queued;
}

static void write_dma_frames(const uint32_t *lr, uint32_t n_frames)
{
    uint32_t wr_idx = g_dma_wr_off >> 2;
    for (uint32_t i = 0u; i < n_frames; i++) {
        STREAM_DMA_UNCACHED[wr_idx] = lr[i];
        wr_idx = (wr_idx + 1u) & (STREAM_DMA_FRAMES - 1u);
        if ((i & 1023u) == 1023u)
            net_poll_rx();
    }
    g_dma_wr_off  = wr_idx << 2;
    g_frames_dec += n_frames;
    g_dma_queued += n_frames << 2;
    if (g_dma_queued > STREAM_DMA_BYTES)
        g_dma_queued = STREAM_DMA_BYTES;
}

static void start_audio_hw(uint32_t sr)
{
    if (sr != 44100u && sr != 48000u && sr != 88200u && sr != 96000u)
        sr = 48000u;
    g_sr = sr;
    int is_44k = (sr == 44100u || sr == 88200u);
    (void)idt_set_rate_family(is_44k);
    (void)idt_wait_lock(is_44k ? 11289u : 12288u, 300u);
    (void)wm8750_set_rate(sr, 0);
    (void)wm8750_set_mute(0);
    (void)audio_dma_start(STREAM_DMA_PHYS, STREAM_DMA_BYTES, sr, 0);
    g_dma_last_rd = 0u;
    g_dma_queued  = g_dma_wr_off;
    g_dma_last_us = REG_TIME_US_LO;
    g_dma_started = 1;
    g_state       = STREAM_PLAYING;
}

void stream_init(void)
{
    flac_set_yield_cb(net_poll_rx);
    stream_reset("idle", "");
}

void stream_on_codec_unload(const pmod_codec_ops_t *ops)
{
    if (ops && g_codec == STREAM_CODEC_DYNAMIC && g_dyn_codec == ops) {
        g_dyn_codec = 0;
        stream_reset("idle", "");
    }
}

void stream_bind_pmod(pmod_mgr_t *mgr)
{
    g_pmod_mgr = mgr;
    if (mgr)
        pmod_mgr_set_codec_unload_cb(mgr, stream_on_codec_unload);
}

void stream_reset(const char *proto_name, const char *url)
{
    if (g_codec == STREAM_CODEC_DYNAMIC && g_dyn_codec && g_dyn_codec->reset)
        g_dyn_codec->reset();
    g_dyn_codec   = 0;
    g_dyn_eof     = 0;
    g_dyn_max_blk = 2048u;

    audio_dma_stop();
    for (uint32_t i = 0u; i < STREAM_DMA_FRAMES; i++)
        STREAM_DMA_UNCACHED[i] = 0u;

    g_in_fill       = 0u;
    g_in_pos        = 0u;
    g_skip_bytes    = 0u;
    g_codec         = STREAM_CODEC_AUTO;
    g_sr            = 48000u;
    g_pcm_bits      = 16u;
    g_pcm_ch        = 2u;
    g_pcm_be        = 0u;
    g_bytes_in      = 0u;
    g_frames_dec    = 0u;
    g_dma_wr_off    = 0u;
    g_dma_last_rd   = 0u;
    g_dma_queued    = 0u;
    g_dma_last_us   = 0u;
    g_dma_started   = 0;
    g_dec_inited    = 0;
    g_flac_hdr_st   = 0;
    g_flac_got_info = 0;
    g_eos           = 0;
    g_tail_zeroed   = 0u;
    g_state         = (proto_name && proto_name[0] &&
                       !(proto_name[0] == 'i' && proto_name[1] == 'd'))
                      ? STREAM_BUFFERING : STREAM_IDLE;
    str_copy_safe(g_proto, sizeof(g_proto), proto_name);
    str_copy_safe(g_url, sizeof(g_url), url);
    str_copy_safe(g_title, sizeof(g_title), url && *url ? url : "Idle");
}

void stream_set_title(const char *title)
{
    str_copy_safe(g_title, sizeof(g_title), title);
}

void stream_set_eos(void)
{
    g_eos = 1;
}

void stream_set_hint(stream_codec_t codec, uint32_t sample_rate,
                     uint8_t bits, uint8_t channels, uint8_t big_endian)
{
    if (g_dyn_codec && g_dyn_codec->reset)
        g_dyn_codec->reset();
    g_dyn_codec     = 0;
    g_dyn_eof       = 0;
    g_dyn_max_blk   = 2048u;
    g_codec         = codec;
    g_dec_inited    = 0;
    g_flac_hdr_st   = 0;
    g_flac_got_info = 0;
    if (sample_rate) g_sr = sample_rate;
    if (bits)        g_pcm_bits = bits;
    if (channels)    g_pcm_ch   = channels;
    g_pcm_be   = big_endian;

    if (g_pmod_mgr && (codec == STREAM_CODEC_FLAC || codec == STREAM_CODEC_MP3)) {
        const char *tag = (codec == STREAM_CODEC_FLAC) ? "flac" : "mp3";
        const pmod_codec_ops_t *dyn = pmod_codec_find_by_fourcc(g_pmod_mgr, tag);
        if (dyn) {
            g_codec     = STREAM_CODEC_DYNAMIC;
            g_dyn_codec = dyn;
        }
    }
}

void stream_set_hint_name(const char *codec_or_fourcc, uint32_t sample_rate,
                          uint8_t bits, uint8_t channels, uint8_t big_endian)
{
    if (!codec_or_fourcc || !codec_or_fourcc[0]) {
        stream_set_hint(STREAM_CODEC_AUTO, sample_rate, bits, channels, big_endian);
        return;
    }
    if (se_str_eq_ci(codec_or_fourcc, "pcm") || se_str_eq_ci(codec_or_fourcc, "lpcm")) {
        stream_set_hint(STREAM_CODEC_PCM, sample_rate, bits, channels, big_endian);
        return;
    }
    if (se_str_eq_ci(codec_or_fourcc, "wav")) {
        stream_set_hint(STREAM_CODEC_WAV, sample_rate, bits, channels, big_endian);
        return;
    }
    if (g_pmod_mgr) {
        const pmod_codec_ops_t *dyn = pmod_codec_find_by_fourcc(g_pmod_mgr, codec_or_fourcc);
        if (!dyn)
            dyn = pmod_codec_find_by_ext(g_pmod_mgr, codec_or_fourcc);
        if (dyn) {
            stream_set_hint(STREAM_CODEC_DYNAMIC, sample_rate, bits, channels, big_endian);
            g_dyn_codec = dyn;
            return;
        }
    }
    if (se_str_eq_ci(codec_or_fourcc, "flac") || se_str_eq_ci(codec_or_fourcc, "flc")) {
        stream_set_hint(STREAM_CODEC_FLAC, sample_rate, bits, channels, big_endian);
        return;
    }
    if (se_str_eq_ci(codec_or_fourcc, "mp3") || se_str_eq_ci(codec_or_fourcc, "mpeg")) {
        stream_set_hint(STREAM_CODEC_MP3, sample_rate, bits, channels, big_endian);
        return;
    }
    stream_set_hint(STREAM_CODEC_AUTO, sample_rate, bits, channels, big_endian);
}

uint32_t stream_in_free(void)
{
    if (g_in_pos >= g_in_fill) {
        g_in_pos  = 0u;
        g_in_fill = 0u;
    } else if (g_in_pos >= ((STREAM_IN_SIZE * 3u) / 4u)) {
        compact_in_buf();
    }
    return (STREAM_IN_SIZE > g_in_fill) ? (STREAM_IN_SIZE - g_in_fill) : 0u;
}

uint32_t stream_in_avail(void)
{
    return (g_in_fill > g_in_pos) ? (g_in_fill - g_in_pos) : 0u;
}

uint32_t stream_push_bytes(const uint8_t *data, uint32_t len)
{
    if (!data || len == 0u)
        return 0u;
    uint32_t pushed = 0u;
    if (g_skip_bytes > 0u) {
        uint32_t sk = (len < g_skip_bytes) ? len : g_skip_bytes;
        data         += sk;
        len          -= sk;
        g_skip_bytes -= sk;
        g_bytes_in   += sk;
        pushed       += sk;
        if (g_state == STREAM_IDLE)
            g_state = STREAM_BUFFERING;
        if (len == 0u)
            return pushed;
    }

    uint32_t sp = stream_in_free();
    if (sp < len && g_in_pos > 0u) {
        compact_in_buf();
        sp = (STREAM_IN_SIZE > g_in_fill) ? (STREAM_IN_SIZE - g_in_fill) : 0u;
    }
    uint32_t take = (len < sp) ? len : sp;
    uint8_t *dst = g_in_buf + g_in_fill;
    for (uint32_t i = 0u; i < take; i++)
        dst[i] = data[i];
    g_in_fill  += take;
    g_bytes_in += take;
    if (g_state == STREAM_IDLE)
        g_state = STREAM_BUFFERING;
    return pushed + take;
}

static int try_probe_codec(void)
{
    skip_id3v2_tags();
    uint32_t av = stream_in_avail();
    if (av < 4u)
        return 0;
    const uint8_t *p = g_in_buf + g_in_pos;

    if (p[0] == 'R' && p[1] == 'I' && p[2] == 'F' && p[3] == 'F') {
        if (av < 44u && !g_eos)
            return 0;
        wav_dec_t wd;
        if (wav_init(&wd, p, av) == 0) {
            g_codec    = STREAM_CODEC_PCM;
            g_sr       = wd.sample_rate;
            g_pcm_bits = (uint8_t)wd.bits_per_sample;
            g_pcm_ch   = (uint8_t)wd.channels;
            g_pcm_be   = 0u;
            g_in_pos  += wd.data_pos;
            if (g_in_pos >= g_in_fill)
                g_in_pos = g_in_fill = 0u;
            return 1;
        }
    }

    if (g_pmod_mgr) {
        const pmod_codec_ops_t *ext_hint = pmod_codec_find_by_ext(g_pmod_mgr, g_url);
        if (ext_hint && av < ext_hint->min_probe && !g_eos)
            return 0;
        const pmod_codec_ops_t *dyn = pmod_codec_probe(g_pmod_mgr, p, av, g_eos);
        if (dyn) {
            g_codec       = STREAM_CODEC_DYNAMIC;
            g_dyn_codec   = dyn;
            g_dec_inited  = 0;
            g_dyn_eof     = 0;
            g_dyn_max_blk = 2048u;
            return 1;
        }
    }

    if (p[0] == 'f' && p[1] == 'L' && p[2] == 'a' && p[3] == 'C') {
        g_codec         = STREAM_CODEC_FLAC;
        g_dec_inited    = 0;
        g_flac_hdr_st   = 0;
        g_flac_got_info = 0;
        return 1;
    }

    if (av < 2048u && !g_eos)
        return 0;
    if (mp3_init(&g_mp3, p, av) == 0) {
        g_codec      = STREAM_CODEC_MP3;
        g_sr         = g_mp3.sample_rate;
        g_in_pos    += g_mp3.pos;
        if (g_in_pos >= g_in_fill)
            g_in_pos = g_in_fill = 0u;
        g_dec_inited = 1;
        return 1;
    }
    if (av >= 8192u && !g_eos) {
        g_in_pos += av - 3u;
        if (g_in_pos >= g_in_fill)
            g_in_pos = g_in_fill = 0u;
    }
    return 0;
}

static int pump_flac_header(void)
{
    if (g_flac_hdr_st == 0) {
        skip_id3v2_tags();
        uint32_t av = stream_in_avail();
        if (av < 2u)
            return 0;
        const uint8_t *p = g_in_buf + g_in_pos;
        if (av >= 4u && p[0] == 'f' && p[1] == 'L' && p[2] == 'a' && p[3] == 'C') {
            g_in_pos       += 4u;
            g_flac_hdr_st   = 1;
            g_flac_got_info = 0;
        } else if (p[0] == 0xFFu && (p[1] & 0xFEu) == 0xF8u) {
            g_flac.sample_rate     = g_sr ? g_sr : 48000u;
            g_flac.channels        = g_pcm_ch ? g_pcm_ch : 2u;
            g_flac.bits_per_sample = g_pcm_bits ? g_pcm_bits : 16u;
            g_flac.max_blocksize   = FLAC_MAX_BLOCKSIZE;
            g_dec_inited           = 1;
            return 1;
        } else {
            if (av >= 4096u) {
                for (uint32_t si = 1u; si + 4u <= av; si++) {
                    if ((p[si] == 'f' && p[si + 1u] == 'L' && p[si + 2u] == 'a' && p[si + 3u] == 'C') ||
                        (p[si] == 0xFFu && (p[si + 1u] & 0xFEu) == 0xF8u)) {
                        g_in_pos += si;
                        return pump_flac_header();
                    }
                }
                g_in_pos += av - 3u;
            }
            return 0;
        }
    }

    while (!g_dec_inited) {
        uint32_t av = stream_in_avail();
        if (av < 4u)
            return 0;
        const uint8_t *p = g_in_buf + g_in_pos;
        uint8_t  hdr   = p[0];
        uint32_t blen  = ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
        uint8_t  btype = hdr & 0x7Fu;
        int      last  = (hdr & 0x80u) ? 1 : 0;

        if (btype == 0u && blen >= 34u && blen <= 1024u) {
            if (av < 4u + blen)
                return 0;
            const uint8_t *si = p + 4u;
            uint32_t min_bs = ((uint32_t)si[0] << 8) | si[1];
            uint32_t max_bs = ((uint32_t)si[2] << 8) | si[3];
            uint32_t sr     = ((uint32_t)si[10] << 12) | ((uint32_t)si[11] << 4) | (si[12] >> 4);
            uint8_t  ch     = (uint8_t)(((si[12] >> 1) & 7u) + 1u);
            uint8_t  bps    = (uint8_t)((((si[12] & 1u) << 4) | (si[13] >> 4)) + 1u);
            if ((ch != 1u && ch != 2u) || max_bs == 0u || max_bs > FLAC_MAX_BLOCKSIZE || sr == 0u) {
                g_in_pos += 4u;
                consume_or_skip(blen);
                return 0;
            }
            g_flac.min_blocksize   = min_bs;
            g_flac.max_blocksize   = max_bs;
            g_flac.sample_rate     = sr;
            g_flac.channels        = ch;
            g_flac.bits_per_sample = bps;
            g_flac.total_samples   = ((uint64_t)(si[13] & 0x0Fu) << 32) |
                                     ((uint64_t)si[14] << 24) | ((uint64_t)si[15] << 16) |
                                     ((uint64_t)si[16] << 8)  | (uint64_t)si[17];
            g_sr                   = sr;
            g_pcm_bits             = bps;
            g_pcm_ch               = ch;
            g_flac_got_info        = 1;
            consume_or_skip(4u + blen);
            if (last) {
                g_dec_inited = 1;
                return 1;
            }
        } else {
            g_in_pos += 4u;
            consume_or_skip(blen);
            if (last && g_flac_got_info) {
                g_dec_inited = 1;
                return 1;
            }
            if (g_in_pos >= g_in_fill)
                return 0;
        }
    }
    return g_dec_inited;
}

static uint32_t decode_pcm_chunk(uint32_t max_frames)
{
    uint32_t bps = (g_pcm_bits == 24u) ? 3u : 2u;
    uint32_t bpf = bps * (g_pcm_ch ? g_pcm_ch : 2u);
    uint32_t av  = stream_in_avail();
    uint32_t n   = av / bpf;
    if (n > max_frames) n = max_frames;
    if (n == 0u)
        return 0u;

    const uint8_t *s = g_in_buf + g_in_pos;
    for (uint32_t i = 0u; i < n; i++) {
        int16_t l = 0, r = 0;
        if (g_pcm_bits == 16u && !g_pcm_be) {
            l = (int16_t)((uint16_t)s[0] | ((uint16_t)s[1] << 8));
            r = (g_pcm_ch >= 2u) ? (int16_t)((uint16_t)s[2] | ((uint16_t)s[3] << 8)) : l;
        } else if (g_pcm_bits == 16u && g_pcm_be) {
            l = (int16_t)(((uint16_t)s[0] << 8) | s[1]);
            r = (g_pcm_ch >= 2u) ? (int16_t)(((uint16_t)s[2] << 8) | s[3]) : l;
        } else if (g_pcm_bits == 24u && !g_pcm_be) {
            l = (int16_t)((uint16_t)s[1] | ((uint16_t)s[2] << 8));
            r = (g_pcm_ch >= 2u) ? (int16_t)((uint16_t)s[4] | ((uint16_t)s[5] << 8)) : l;
        } else if (g_pcm_bits == 24u && g_pcm_be) {
            l = (int16_t)(((uint16_t)s[0] << 8) | s[1]);
            r = (g_pcm_ch >= 2u) ? (int16_t)(((uint16_t)s[3] << 8) | s[4]) : l;
        }
        g_pcm_tmp[i] = ((uint32_t)(uint16_t)r << 16) | (uint16_t)l;
        s += bpf;
    }
    g_in_pos += n * bpf;
    if (g_in_pos >= g_in_fill) {
        g_in_pos  = 0u;
        g_in_fill = 0u;
    }
    return n;
}

void stream_pump(void)
{
    if (g_state == STREAM_IDLE || g_state == STREAM_PAUSED)
        return;

    // Decode into circular DMA ring, yielding between FLAC/MP3 frames for net_poll()
    for (int iter = 0; iter < 4; iter++) {
        uint32_t q = dma_sync_queued();
        uint32_t max_blk_bytes = 8192u;
        if (g_codec == STREAM_CODEC_FLAC) {
            uint32_t mbs = g_flac.max_blocksize;
            if (mbs < 256u || mbs > FLAC_MAX_BLOCKSIZE)
                mbs = FLAC_MAX_BLOCKSIZE;
            max_blk_bytes = mbs * 4u;
            if (max_blk_bytes > 32768u)
                max_blk_bytes = 32768u;
        } else if (g_codec == STREAM_CODEC_DYNAMIC) {
            uint32_t mb = g_dyn_max_blk ? g_dyn_max_blk : 1024u;
            if (mb > FLAC_MAX_BLOCKSIZE)
                mb = FLAC_MAX_BLOCKSIZE;
            max_blk_bytes = mb * 4u;
            if (max_blk_bytes < 4096u)  max_blk_bytes = 4096u;
            if (max_blk_bytes > 32768u) max_blk_bytes = 32768u;
        } else if (g_codec == STREAM_CODEC_AUTO || g_codec == STREAM_CODEC_WAV) {
            max_blk_bytes = 32768u;
        }
        if (q > (STREAM_DMA_BYTES - max_blk_bytes))
            break;

        if (g_codec == STREAM_CODEC_AUTO || g_codec == STREAM_CODEC_WAV) {
            if (!try_probe_codec())
                break;
        }

        uint32_t av = stream_in_avail();
        if (av == 0u && (g_codec != STREAM_CODEC_DYNAMIC || !g_eos || g_dyn_eof))
            break;

        uint32_t produced = 0u;
        if (g_codec == STREAM_CODEC_DYNAMIC) {
            if (!g_dyn_codec || !g_dyn_codec->decode || g_dyn_eof)
                break;
            if (!g_dec_inited) {
                if (g_dyn_codec->init &&
                    g_dyn_codec->init(g_sr, g_pcm_bits, g_pcm_ch) != 0) {
                    g_dyn_eof = 1;
                    break;
                }
                g_dec_inited = 1;
            }
            pmod_codec_info_t cinfo;
            uint8_t *cp = (uint8_t *)&cinfo;
            for (uint32_t ci = 0u; ci < sizeof(cinfo); ci++)
                cp[ci] = 0u;
            const uint8_t *cur = av ? (g_in_buf + g_in_pos) : 0;
            int n = g_dyn_codec->decode(cur, av, g_eos, g_pcm_tmp, FLAC_MAX_BLOCKSIZE, &cinfo);
            uint32_t cons = cinfo.consumed;
            if (cons > av)
                cons = av;
            if (cons > 0u) {
                g_in_pos += cons;
                if (g_in_pos >= g_in_fill) {
                    g_in_pos  = 0u;
                    g_in_fill = 0u;
                }
            }
            if (cinfo.sample_rate)    g_sr          = cinfo.sample_rate;
            if (cinfo.channels)       g_pcm_ch      = cinfo.channels;
            if (cinfo.bits)           g_pcm_bits    = cinfo.bits;
            if (cinfo.max_blk_frames) g_dyn_max_blk = cinfo.max_blk_frames;
            if (cinfo.title[0])       stream_set_title(cinfo.title);
            if (n < 0 || cinfo.is_eof)
                g_dyn_eof = 1;
            if (n > 0)
                produced = (uint32_t)n;
        } else if (g_codec == STREAM_CODEC_PCM) {
            produced = decode_pcm_chunk(1024u);
        } else if (g_codec == STREAM_CODEC_FLAC) {
            if (!g_dec_inited && !pump_flac_header())
                break;
            av = stream_in_avail();
            if (av < 256u && !g_eos)
                break;
            if (av == 0u)
                break;
            const uint8_t *cur = g_in_buf + g_in_pos;
            g_flac.buf = cur;
            g_flac.len = av;
            g_flac.pos = 0u;
            int n = flac_decode_frame_16b(&g_flac, g_pcm_tmp, FLAC_MAX_BLOCKSIZE);
            if (n > 0) {
                g_sr = g_flac.sample_rate;
                g_in_pos += g_flac.pos;
                if (g_in_pos >= g_in_fill) {
                    g_in_pos  = 0u;
                    g_in_fill = 0u;
                }
                produced = (uint32_t)n;
            } else if (n == -2 || n == -9 || n == -14 || g_eos || av >= 49152u) {
                uint32_t sync_pos = 0u;
                for (uint32_t si = 1u; si + 1u < av; si++) {
                    if (cur[si] == 0xFFu && (cur[si + 1u] & 0xFEu) == 0xF8u) {
                        sync_pos = si;
                        break;
                    }
                }
                if (sync_pos > 0u) {
                    g_in_pos += sync_pos;
                    continue;
                }
                if (g_eos) {
                    g_in_pos  = 0u;
                    g_in_fill = 0u;
                    break;
                }
                g_in_pos += (av > 1u) ? (av - 1u) : av;
                if (g_in_pos >= g_in_fill) {
                    g_in_pos  = 0u;
                    g_in_fill = 0u;
                }
                break;
            } else {
                break;
            }
        } else if (g_codec == STREAM_CODEC_MP3) {
            if (!g_dec_inited) {
                skip_id3v2_tags();
                av = stream_in_avail();
                if (av < 2048u && !g_eos)
                    break;
                if (av == 0u)
                    break;
                if (mp3_init(&g_mp3, g_in_buf + g_in_pos, av) != 0) {
                    if (g_eos) {
                        g_in_pos  = 0u;
                        g_in_fill = 0u;
                    } else if (av >= 8192u) {
                        g_in_pos += av - 3u;
                    }
                    break;
                }
                g_sr         = g_mp3.sample_rate;
                g_in_pos    += g_mp3.pos;
                if (g_in_pos >= g_in_fill) {
                    g_in_pos  = 0u;
                    g_in_fill = 0u;
                }
                g_dec_inited = 1;
            }
            skip_id3v2_tags();
            av = stream_in_avail();
            if (av < 1536u && !g_eos)
                break;
            if (av == 0u)
                break;
            g_mp3.buf = g_in_buf + g_in_pos;
            g_mp3.len = av;
            g_mp3.pos = 0u;
            int n = mp3_decode_frame(&g_mp3, g_pcm_tmp);
            if (g_mp3.pos > 0u)
                g_in_pos += g_mp3.pos;
            if (g_in_pos >= g_in_fill) {
                g_in_pos  = 0u;
                g_in_fill = 0u;
            }
            if (n > 0) {
                g_sr     = g_mp3.sample_rate;
                produced = (uint32_t)n;
            } else {
                if (g_eos) {
                    g_in_pos  = 0u;
                    g_in_fill = 0u;
                    break;
                }
                if (g_mp3.pos == 0u && av >= 4096u) {
                    g_in_pos++;
                    if (g_in_pos >= g_in_fill) {
                        g_in_pos  = 0u;
                        g_in_fill = 0u;
                    }
                    continue;
                }
                break;
            }
        }

        if (produced == 0u)
            break;
        if (produced >= 2048u)
            net_poll_rx();
        write_dma_frames(g_pcm_tmp, produced);
        if (g_codec == STREAM_CODEC_FLAC || g_codec == STREAM_CODEC_MP3 ||
            g_codec == STREAM_CODEC_DYNAMIC)
            break;
    }

    if (g_eos && stream_in_avail() == 0u && g_skip_bytes > 0u)
        g_skip_bytes = 0u;

    if (!g_dma_started) {
        uint32_t q = dma_sync_queued();
        if (q >= STREAM_PREBUF_BYTES || (g_eos && q >= 32u))
            start_audio_hw(g_sr);
    } else if (g_eos && stream_in_avail() == 0u && g_skip_bytes == 0u &&
               (g_codec != STREAM_CODEC_DYNAMIC || g_dyn_eof)) {
        // Zero upcoming silence ahead of rd_off cleanly once EOS drains
        uint32_t q = dma_sync_queued();
        if (q < 1024u) {
            if (g_tail_zeroed < 2048u) {
                uint32_t wr_idx = g_dma_wr_off >> 2;
                for (uint32_t k = 0u; k < 256u; k++) {
                    STREAM_DMA_UNCACHED[wr_idx] = 0u;
                    wr_idx = (wr_idx + 1u) & (STREAM_DMA_FRAMES - 1u);
                }
                g_dma_wr_off   = wr_idx << 2;
                g_dma_queued  += 1024u;
                if (g_dma_queued > STREAM_DMA_BYTES)
                    g_dma_queued = STREAM_DMA_BYTES;
                g_tail_zeroed += 256u;
            } else {
                audio_dma_stop();
                g_dma_started = 0;
                g_dma_queued  = 0u;
                g_state       = STREAM_IDLE;
            }
        }
    }
}

void stream_pause(int pause_on)
{
    if (g_state == STREAM_IDLE)
        return;
    if (pause_on) {
        (void)wm8750_set_mute(1);
        REG_AUD_CTRL = AUD_CTRL_MUTE;
        g_state      = STREAM_PAUSED;
    } else {
        uint32_t ctrl = AUD_CTRL_TX_EN | AUD_CTRL_DMA_EN;
        if (g_sr >= 80000u) ctrl |= AUD_CTRL_RATE_2X;
        REG_AUD_CTRL  = ctrl;
        g_dma_last_rd = audio_dma_get_rd_off() & (STREAM_DMA_BYTES - 1u);
        g_dma_last_us = REG_TIME_US_LO;
        (void)wm8750_set_mute(0);
        g_state = g_dma_started ? STREAM_PLAYING : STREAM_BUFFERING;
    }
}

void stream_stop(void)
{
    stream_reset("idle", "");
}

int stream_play_clip(const char *name)
{
    (void)name;
    // Generate a clean 48 kHz dual-tone built-in verification clip into the stream buffer
    stream_reset("local", "builtin-48k");
    stream_set_title("Built-in 48kHz Reference");
    stream_set_hint(STREAM_CODEC_PCM, 48000u, 16u, 2u, 0u);
    static const int16_t lut[8] = {0, 10426, 14745, 10426, 0, -10426, -14745, -10426};
    uint8_t blk[1024];
    for (uint32_t b = 0u; b < 4u; b++) {
        for (uint32_t i = 0u; i < 256u; i++) {
            int16_t l = lut[i & 7u];
            int16_t r = lut[(i * 2u) & 7u];
            blk[i * 4u + 0u] = (uint8_t)(l & 0xFF);
            blk[i * 4u + 1u] = (uint8_t)((l >> 8) & 0xFF);
            blk[i * 4u + 2u] = (uint8_t)(r & 0xFF);
            blk[i * 4u + 3u] = (uint8_t)((r >> 8) & 0xFF);
        }
        (void)stream_push_bytes(blk, sizeof(blk));
    }
    stream_set_eos();
    stream_pump();
    return 0;
}

stream_state_t stream_get_state(void)          { return g_state; }
stream_codec_t stream_get_codec(void)          { return g_codec; }
const char    *stream_get_proto(void)          { return g_proto; }
const char    *stream_get_url(void)            { return g_url; }
const char    *stream_get_title(void)          { return g_title; }
uint32_t       stream_get_rate(void)           { return g_sr; }
uint32_t       stream_get_bytes_in(void)       { return g_bytes_in; }
uint32_t       stream_get_frames_decoded(void) { return g_frames_dec; }
uint32_t       stream_get_dma_fill(void)       { return dma_sync_queued(); }
uint32_t       stream_get_dma_size(void)       { return STREAM_DMA_BYTES; }

const char *stream_codec_name(void)
{
    switch (g_codec) {
        case STREAM_CODEC_PCM:     return "PCM";
        case STREAM_CODEC_WAV:     return "WAV";
        case STREAM_CODEC_FLAC:    return "FLAC";
        case STREAM_CODEC_MP3:     return "MP3";
        case STREAM_CODEC_DYNAMIC: return (g_dyn_codec && g_dyn_codec->name) ? g_dyn_codec->name : "MOD";
        default:                   return "AUTO";
    }
}

const char *stream_state_name(void)
{
    switch (g_state) {
        case STREAM_BUFFERING: return "buffering";
        case STREAM_PLAYING:   return "playing";
        case STREAM_PAUSED:    return "paused";
        default:               return "idle";
    }
}
