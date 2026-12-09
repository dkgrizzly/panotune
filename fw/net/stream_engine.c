// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Shared Streaming Codec + Circular LPDDR I2S DMA Engine

#include "stream_engine.h"
#include "net_stack.h"
#include "panotune_regs.h"
#include "idt_ics307.h"
#include "wm8750.h"
#include "audio_dma.h"
#include "codec_wav.h"

#define STREAM_IN_ADDR        0x40400000u
#define STREAM_IN_SIZE        (256u * 1024u)
#define STREAM_DMA_PHYS       0x41000000u
#define STREAM_DMA_UNCACHED   ((volatile uint32_t *)0x61000000u)
#define STREAM_DMA_BYTES      65536u
#define STREAM_DMA_FRAMES     (STREAM_DMA_BYTES / 4u)
#define STREAM_PCM_TMP_FRAMES 8192u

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

static uint32_t       g_pcm_tmp[STREAM_PCM_TMP_FRAMES];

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
static int            g_eos         = 0;
static uint32_t       g_tail_zeroed = 0u;
static pmod_mgr_t             *g_pmod_mgr   = 0;
static const pmod_codec_ops_t *g_dyn_codec  = 0;
static int                     g_dyn_eof    = 0;
static uint32_t                g_dyn_max_blk = 2048u;
static int                     g_mono_mode  = 0;

static char g_proto[24];
static char g_url[160];
static char g_title[128];
static char g_artist[128];
static char g_album[128];
static int  g_artist_explicit = 0;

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
    g_eos           = 0;
    g_tail_zeroed   = 0u;
    g_state         = (proto_name && proto_name[0] &&
                       !(proto_name[0] == 'i' && proto_name[1] == 'd'))
                      ? STREAM_BUFFERING : STREAM_IDLE;
    str_copy_safe(g_proto, sizeof(g_proto), proto_name);
    str_copy_safe(g_url, sizeof(g_url), url);
    str_copy_safe(g_title, sizeof(g_title), url && *url ? url : "Idle");
    g_artist[0]       = 0;
    g_album[0]        = 0;
    g_artist_explicit = 0;
}

void stream_set_artist(const char *artist)
{
    if (artist && artist[0]) {
        str_copy_safe(g_artist, sizeof(g_artist), artist);
        g_artist_explicit = 1;
    } else {
        g_artist[0]       = 0;
        g_artist_explicit = 0;
    }
}

void stream_set_album(const char *album)
{
    if (album && album[0])
        str_copy_safe(g_album, sizeof(g_album), album);
    else
        g_album[0] = 0;
}

void stream_set_title(const char *title)
{
    if (!title)
        title = "";
    if (!g_artist_explicit) {
        const char *sep = 0;
        for (uint32_t i = 0u; title[i] && title[i + 1u] && title[i + 2u]; i++) {
            if (title[i] == ' ' && title[i + 1u] == '-' && title[i + 2u] == ' ') {
                if (i > 0u && title[i + 3u] != 0)
                    sep = title + i;
                break;
            }
        }
        if (sep) {
            uint32_t alen = (uint32_t)(sep - title);
            if (alen >= sizeof(g_artist))
                alen = sizeof(g_artist) - 1u;
            for (uint32_t i = 0u; i < alen; i++)
                g_artist[i] = title[i];
            g_artist[alen] = 0;
            str_copy_safe(g_title, sizeof(g_title), sep + 3);
            return;
        }
        g_artist[0] = 0;
    }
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

    if (av >= 8192u && !g_eos) {
        g_in_pos += av - 3u;
        if (g_in_pos >= g_in_fill)
            g_in_pos = g_in_fill = 0u;
    }
    return 0;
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
        if (g_mono_mode && g_pcm_ch >= 2u) {
            int16_t m = (int16_t)(((int32_t)l + (int32_t)r) >> 1);
            l = m;
            r = m;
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

    // Decode into circular DMA ring, batching up to 2048 small dynamic frames before yielding
    uint32_t dyn_frames_this_pump = 0u;
    for (int iter = 0; iter < 4; iter++) {
        uint32_t q = dma_sync_queued();
        uint32_t max_blk_bytes = 8192u;
        if (g_codec == STREAM_CODEC_DYNAMIC) {
            uint32_t mb = g_dyn_max_blk ? g_dyn_max_blk : 1024u;
            if (mb > STREAM_PCM_TMP_FRAMES)
                mb = STREAM_PCM_TMP_FRAMES;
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
        uint32_t dyn_cons = 0u;
        int      direct_dma = 0;
        uint32_t wr_idx = g_dma_wr_off >> 2;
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
            uint32_t  contig  = STREAM_DMA_FRAMES - wr_idx;
            uint32_t *out_buf = g_pcm_tmp;
            uint32_t  out_cap = STREAM_PCM_TMP_FRAMES;
            if (g_dec_inited && g_dyn_max_blk > 0u && g_dyn_max_blk <= 4096u && contig >= g_dyn_max_blk &&
                (!g_mono_mode || ((g_dyn_codec->flags & PMOD_CODEC_F_MONO_OPT) != 0u))) {
                direct_dma = 1;
                out_buf    = (uint32_t *)(uintptr_t)(0x61000000u + g_dma_wr_off);
                out_cap    = contig;
            }
            const uint8_t *cur = av ? (g_in_buf + g_in_pos) : 0;
            int n = g_dyn_codec->decode(cur, av, g_eos, out_buf, out_cap, &cinfo);
            uint32_t cons = cinfo.consumed;
            if (cons > av)
                cons = av;
            dyn_cons = cons;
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
            if (n > 0) {
                produced = (uint32_t)n;
                if (g_mono_mode && !cinfo.is_mono_out) {
                    for (uint32_t mi = 0u; mi < produced; mi++) {
                        uint32_t w = out_buf[mi];
                        int16_t l = (int16_t)(w & 0xFFFFu);
                        int16_t r = (int16_t)(w >> 16);
                        int16_t m = (int16_t)(((int32_t)l + (int32_t)r) >> 1);
                        uint16_t u = (uint16_t)m;
                        out_buf[mi] = ((uint32_t)u << 16) | (uint32_t)u;
                    }
                }
            }
        } else if (g_codec == STREAM_CODEC_PCM) {
            produced = decode_pcm_chunk(1024u);
        }

        if (produced == 0u) {
            if (g_codec == STREAM_CODEC_DYNAMIC && !g_dyn_eof && dyn_cons > 0u && stream_in_avail() > 0u)
                continue;
            break;
        }
        if (direct_dma) {
            if (produced >= 2048u)
                net_poll_rx();
            g_dma_wr_off  = ((wr_idx + produced) & (STREAM_DMA_FRAMES - 1u)) << 2;
            g_frames_dec += produced;
            g_dma_queued += produced << 2;
            if (g_dma_queued > STREAM_DMA_BYTES)
                g_dma_queued = STREAM_DMA_BYTES;
        } else {
            if (produced >= 2048u)
                net_poll_rx();
            write_dma_frames(g_pcm_tmp, produced);
        }
        if (g_codec == STREAM_CODEC_DYNAMIC) {
            dyn_frames_this_pump += produced;
            if (dyn_frames_this_pump >= 2048u)
                break;
            net_poll_rx();
        }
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

void stream_set_mono_mode(int mono_en)
{
    g_mono_mode = mono_en ? 1 : 0;
}

int stream_get_mono_mode(void)
{
    return g_mono_mode;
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
const char    *stream_get_artist(void)         { return g_artist; }
const char    *stream_get_album(void)          { return g_album; }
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
