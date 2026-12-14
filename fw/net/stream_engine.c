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
#define STREAM_IN_MASK        (STREAM_IN_SIZE - 1u)
#define STREAM_IN_WRAP_BYTES  32768u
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
static uint32_t       g_in_head = 0u;
static uint32_t       g_in_len  = 0u;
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
static int                     g_mono_mode       = 0;
static int                     g_cur_is_mono_out = 0;
static int                     g_start_hold      = 0;
static int                     g_hold_used       = 0;
static uint32_t                g_sync_drop_frames = 0u;
static uint32_t                g_last_push_ms    = 0u;
static uint32_t                g_dry_since_ms    = 0u;
static uint32_t                g_frames_per_kb   = 400u;

#define STREAM_HW_PIPE_FRAMES 20u
#define STREAM_TS_TAG_CAP     128u
#define STREAM_TS_TAG_MASK    (STREAM_TS_TAG_CAP - 1u)

typedef struct {
    uint64_t byte_pos;
    int64_t  ts_us;
} stream_ts_tag_t;

static uint32_t           g_hw_prepared_sr    = 0u;
static uint32_t           g_sync_pad_frames   = 0u;
static uint64_t           g_bytes_in64        = 0ULL;
static uint64_t           g_bytes_consumed64  = 0ULL;
static stream_ts_tag_t    g_ts_tags[STREAM_TS_TAG_CAP];
static uint32_t           g_ts_head           = 0u;
static uint32_t           g_ts_tail           = 0u;
static uint32_t           g_ts_count          = 0u;
static int                g_anchor_valid      = 0;
static int64_t            g_anchor_srv_ts     = 0;
static uint64_t           g_anchor_play_loc_us = 0ULL;
static stream_sync_diag_t g_sync_diag;

static uint64_t se_time_us64(void)
{
    uint32_t lo = REG_TIME_US_LO;
    uint32_t hi = REG_TIME_US_HI;
    return ((uint64_t)hi << 32) | lo;
}

static uint64_t se_div_u64(uint64_t num, uint64_t den)
{
    if (den == 0u)
        return 0u;
    uint64_t q = 0u;
    uint64_t r = 0u;
    for (int i = 0; i < 64; i++) {
        uint64_t bit = (num >> 63) & 1u;
        num <<= 1;
        r = (r << 1) | bit;
        q <<= 1;
        if (r >= den) {
            r -= den;
            q |= 1u;
        }
    }
    return q;
}

static uint64_t se_frames_to_us(uint32_t frames, uint32_t sr)
{
    if (sr == 0u || frames == 0u)
        return 0ULL;
    return se_div_u64((uint64_t)frames * 1000000ULL, (uint64_t)sr);
}

static void stream_sync_hw_mono(void)
{
    audio_dma_set_hw_mono(g_mono_mode && !g_cur_is_mono_out && g_pcm_ch != 1u);
}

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

static int is_speaker_proto(const char *p)
{
    if (!p || !p[0])
        return 0;
    return se_str_eq_ci(p, "sendspin") || se_str_eq_ci(p, "snapcast") ||
           se_str_eq_ci(p, "slimproto") || se_str_eq_ci(p, "mpd") ||
           se_str_eq_ci(p, "rtp_udp") || se_str_eq_ci(p, "rtp") ||
           se_str_eq_ci(p, "udp");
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

static void se_copy_fast(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    if (n >= 16u) {
        while (((uintptr_t)dst & 3u) != 0u) {
            *dst++ = *src++;
            n--;
        }
        u32_alias_t *dw = (u32_alias_t *)dst;
        uint32_t s_off = (uint32_t)((uintptr_t)src & 3u);
        if (s_off == 0u) {
            const u32_alias_t *sw = (const u32_alias_t *)src;
            while (n >= 4u) {
                *dw++ = *sw++;
                n -= 4u;
            }
            src = (const uint8_t *)sw;
        } else {
            uint32_t lead = 4u - s_off;
            uint32_t w0 = 0u;
            for (uint32_t k = 0u; k < lead; k++)
                w0 |= ((uint32_t)src[k]) << ((s_off + k) * 8u);
            const u32_alias_t *sw = (const u32_alias_t *)(src + lead);
            uint32_t sbits = s_off * 8u;
            uint32_t lbits = 32u - sbits;
            while (n >= 8u) {
                uint32_t w1 = *sw++;
                *dw++ = (w0 >> sbits) | (w1 << lbits);
                w0 = w1;
                src += 4u;
                n -= 4u;
            }
        }
        dst = (uint8_t *)dw;
    }
    while (n > 0u) {
        *dst++ = *src++;
        n--;
    }
}

static inline uint8_t in_peek(uint32_t off)
{
    return g_in_buf[(g_in_head + off) & STREAM_IN_MASK];
}

static void in_consume(uint32_t n)
{
    if (n >= g_in_len) {
        g_bytes_consumed64 += g_in_len;
        g_in_head = 0u;
        g_in_len  = 0u;
        return;
    }
    g_bytes_consumed64 += n;
    g_in_head = (g_in_head + n) & STREAM_IN_MASK;
    g_in_len -= n;
}

static const uint8_t *in_linear_view(uint32_t max_bytes, uint32_t *avail_out)
{
    uint32_t av = g_in_len;
    if (av == 0u) {
        *avail_out = 0u;
        return g_in_buf;
    }
    uint32_t contig = STREAM_IN_SIZE - g_in_head;
    if (av <= contig) {
        *avail_out = av;
        return g_in_buf + g_in_head;
    }
    if (max_bytes > STREAM_IN_WRAP_BYTES)
        max_bytes = STREAM_IN_WRAP_BYTES;
    if (contig >= max_bytes) {
        *avail_out = contig;
        return g_in_buf + g_in_head;
    }
    uint32_t want   = (av < max_bytes) ? av : max_bytes;
    uint32_t mirror = want - contig;
    se_copy_fast(g_in_buf + STREAM_IN_SIZE, g_in_buf, mirror);
    *avail_out = want;
    return g_in_buf + g_in_head;
}

static void consume_or_skip(uint32_t n)
{
    if (n <= g_in_len) {
        in_consume(n);
    } else {
        g_bytes_consumed64 += g_in_len;
        g_skip_bytes += (n - g_in_len);
        g_in_head     = 0u;
        g_in_len      = 0u;
    }
}

static void skip_id3v2_tags(void)
{
    while (g_in_len >= 10u) {
        if (in_peek(0u) != 'I' || in_peek(1u) != 'D' || in_peek(2u) != '3')
            break;
        uint8_t p3 = in_peek(3u), p4 = in_peek(4u), p5 = in_peek(5u);
        uint8_t p6 = in_peek(6u), p7 = in_peek(7u), p8 = in_peek(8u), p9 = in_peek(9u);
        if (p3 == 0xFFu || p4 == 0xFFu || ((p6 | p7 | p8 | p9) & 0x80u) != 0u)
            break;
        uint32_t sz = ((uint32_t)(p6 & 0x7Fu) << 21) | ((uint32_t)(p7 & 0x7Fu) << 14) |
                      ((uint32_t)(p8 & 0x7Fu) << 7)  |  (uint32_t)(p9 & 0x7Fu);
        uint32_t footer = (p5 & 0x10u) ? 10u : 0u;
        consume_or_skip(10u + sz + footer);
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

void stream_prepare_audio(uint32_t sr)
{
    if (sr != 44100u && sr != 48000u && sr != 88200u && sr != 96000u)
        sr = 48000u;
    g_sr = sr;
    int is_44k = (sr == 44100u || sr == 88200u);
    (void)idt_set_rate_family(is_44k);
    (void)wm8750_set_rate(sr, 0);
    g_hw_prepared_sr = sr;
}

static void start_audio_hw(uint32_t sr)
{
    if (sr != 44100u && sr != 48000u && sr != 88200u && sr != 96000u)
        sr = 48000u;
    if (g_hw_prepared_sr != sr)
        stream_prepare_audio(sr);
    else
        g_sr = sr;
    (void)wm8750_set_mute(0);
    (void)audio_dma_start(STREAM_DMA_PHYS, STREAM_DMA_BYTES, g_sr, 0);
    g_dma_last_rd = 0u;
    if (g_dma_queued > STREAM_DMA_BYTES)
        g_dma_queued = STREAM_DMA_BYTES;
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
    g_dyn_codec       = 0;
    g_dyn_eof         = 0;
    g_dyn_max_blk     = 2048u;
    g_cur_is_mono_out = 0;
    stream_sync_hw_mono();

    audio_dma_stop();
    for (uint32_t i = 0u; i < STREAM_DMA_FRAMES; i++)
        STREAM_DMA_UNCACHED[i] = 0u;

    g_in_head       = 0u;
    g_in_len        = 0u;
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
    g_eos              = 0;
    g_tail_zeroed      = 0u;
    g_start_hold       = 0;
    g_hold_used        = 0;
    g_sync_drop_frames = 0u;
    g_last_push_ms     = net_now_ms();
    g_dry_since_ms     = 0u;
    g_frames_per_kb    = 400u;
    g_hw_prepared_sr   = 0u;
    g_sync_pad_frames  = 0u;
    g_bytes_in64       = 0ULL;
    g_bytes_consumed64 = 0ULL;
    g_ts_head          = 0u;
    g_ts_tail          = 0u;
    g_ts_count         = 0u;
    g_anchor_valid     = 0;
    g_anchor_srv_ts    = 0;
    g_anchor_play_loc_us = 0ULL;
    {
        uint8_t *dp = (uint8_t *)&g_sync_diag;
        for (uint32_t di = 0u; di < sizeof(g_sync_diag); di++)
            dp[di] = 0u;
    }
    if (proto_name && proto_name[0] && !(proto_name[0] == 'i' && proto_name[1] == 'd'))
        g_state = is_speaker_proto(proto_name) ? STREAM_STANDBY : STREAM_BUFFERING;
    else
        g_state = STREAM_IDLE;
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
    stream_sync_hw_mono();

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
    return (STREAM_IN_SIZE > g_in_len) ? (STREAM_IN_SIZE - g_in_len) : 0u;
}

uint32_t stream_in_avail(void)
{
    return g_in_len;
}

uint32_t stream_push_bytes(const uint8_t *data, uint32_t len)
{
    if (!data || len == 0u)
        return 0u;
    uint32_t pushed = 0u;
    g_last_push_ms  = net_now_ms();
    g_dry_since_ms  = 0u;
    if (g_skip_bytes > 0u) {
        uint32_t sk = (len < g_skip_bytes) ? len : g_skip_bytes;
        data         += sk;
        len          -= sk;
        g_skip_bytes -= sk;
        g_bytes_in   += sk;
        g_bytes_in64 += sk;
        g_bytes_consumed64 += sk;
        pushed       += sk;
        if (g_state == STREAM_IDLE || g_state == STREAM_STANDBY)
            g_state = STREAM_BUFFERING;
        if (len == 0u)
            return pushed;
    }

    uint32_t sp     = stream_in_free();
    uint32_t take   = (len < sp) ? len : sp;
    uint32_t wr_pos = (g_in_head + g_in_len) & STREAM_IN_MASK;
    uint32_t first  = STREAM_IN_SIZE - wr_pos;
    if (first > take)
        first = take;
    se_copy_fast(g_in_buf + wr_pos, data, first);
    if (take > first)
        se_copy_fast(g_in_buf, data + first, take - first);
    g_in_len     += take;
    g_bytes_in   += take;
    g_bytes_in64 += take;
    if (take > 0u && (g_state == STREAM_IDLE || g_state == STREAM_STANDBY))
        g_state = STREAM_BUFFERING;
    return pushed + take;
}

static int try_probe_codec(void)
{
    skip_id3v2_tags();
    uint32_t av = g_in_len;
    if (av < 4u)
        return 0;
    uint32_t view_av = 0u;
    const uint8_t *p = in_linear_view(16384u, &view_av);

    if (p[0] == 'R' && p[1] == 'I' && p[2] == 'F' && p[3] == 'F') {
        if (view_av < 44u && !g_eos)
            return 0;
        wav_dec_t wd;
        if (wav_init(&wd, p, view_av) == 0) {
            g_codec    = STREAM_CODEC_PCM;
            g_sr       = wd.sample_rate;
            g_pcm_bits = (uint8_t)wd.bits_per_sample;
            g_pcm_ch   = (uint8_t)wd.channels;
            g_pcm_be   = 0u;
            stream_sync_hw_mono();
            in_consume(wd.data_pos);
            return 1;
        }
    }

    if (g_pmod_mgr) {
        const pmod_codec_ops_t *ext_hint = pmod_codec_find_by_ext(g_pmod_mgr, g_url);
        if (ext_hint && av < ext_hint->min_probe && !g_eos)
            return 0;
        int pass_eos = (g_eos && view_av == av) ? 1 : 0;
        const pmod_codec_ops_t *dyn = pmod_codec_probe(g_pmod_mgr, p, view_av, pass_eos);
        if (dyn) {
            g_codec       = STREAM_CODEC_DYNAMIC;
            g_dyn_codec   = dyn;
            g_dec_inited  = 0;
            g_dyn_eof     = 0;
            g_dyn_max_blk = 2048u;
            return 1;
        }
    }

    if (view_av >= 8192u && !g_eos)
        in_consume(view_av - 3u);
    return 0;
}

static uint32_t pcm_pack_sample(const uint8_t *s)
{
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
    return ((uint32_t)(uint16_t)r << 16) | (uint16_t)l;
}

static uint32_t decode_pcm_chunk(uint32_t max_frames)
{
    uint32_t bps = (g_pcm_bits == 24u) ? 3u : 2u;
    uint32_t bpf = bps * (g_pcm_ch ? g_pcm_ch : 2u);
    if (g_in_len < bpf)
        return 0u;

    uint32_t contig = STREAM_IN_SIZE - g_in_head;
    uint32_t c_av   = (g_in_len < contig) ? g_in_len : contig;
    uint32_t n      = c_av / bpf;
    if (n > 0u) {
        if (n > max_frames) n = max_frames;
        const uint8_t *s = g_in_buf + g_in_head;
        if (g_pcm_bits == 16u && g_pcm_ch == 2u && !g_pcm_be) {
            se_copy_fast((uint8_t *)g_pcm_tmp, s, n * 4u);
        } else {
            for (uint32_t i = 0u; i < n; i++) {
                g_pcm_tmp[i] = pcm_pack_sample(s);
                s += bpf;
            }
        }
        in_consume(n * bpf);
        return n;
    }

    /* Single PCM frame straddles end-of-ring seam */
    uint8_t wrap_samp[8];
    for (uint32_t k = 0u; k < bpf; k++)
        wrap_samp[k] = in_peek(k);
    g_pcm_tmp[0] = pcm_pack_sample(wrap_samp);
    in_consume(bpf);
    return 1u;
}

void stream_pump(void)
{
    if (g_state == STREAM_IDLE || g_state == STREAM_PAUSED || g_state == STREAM_STANDBY || g_start_hold)
        return;

    /* Run at highest priority until DMA output ring is full or more input data is needed */
    for (uint32_t iter = 0u; iter < 64u; iter++) {
        uint32_t q = dma_sync_queued();
        if (g_sync_pad_frames > 0u) {
            uint32_t free_f = (STREAM_DMA_BYTES > q) ? ((STREAM_DMA_BYTES - q) >> 2) : 0u;
            if (free_f == 0u)
                break;
            uint32_t pf = (g_sync_pad_frames < free_f) ? g_sync_pad_frames : free_f;
            if (pf > 1024u)
                pf = 1024u;
            uint32_t wr_idx = g_dma_wr_off >> 2;
            for (uint32_t k = 0u; k < pf; k++) {
                STREAM_DMA_UNCACHED[wr_idx] = 0u;
                wr_idx = (wr_idx + 1u) & (STREAM_DMA_FRAMES - 1u);
            }
            g_dma_wr_off       = wr_idx << 2;
            g_dma_queued      += pf << 2;
            if (g_dma_queued > STREAM_DMA_BYTES)
                g_dma_queued = STREAM_DMA_BYTES;
            g_sync_pad_frames -= pf;
            uint32_t start_thresh = g_hold_used ? 8192u : STREAM_PREBUF_BYTES;
            if (!g_dma_started && !g_start_hold && dma_sync_queued() >= start_thresh)
                start_audio_hw(g_sr);
            net_poll_rx();
            continue;
        }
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

        uint64_t blk_start_byte = g_bytes_consumed64;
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
            if (g_sync_drop_frames == 0u && g_dec_inited &&
                g_dyn_max_blk > 0u && g_dyn_max_blk <= 4096u && contig >= g_dyn_max_blk) {
                direct_dma = 1;
                out_buf    = (uint32_t *)(uintptr_t)(0x61000000u + g_dma_wr_off);
                out_cap    = contig;
            }
            uint32_t view_av = 0u;
            const uint8_t *cur = av ? in_linear_view(STREAM_IN_WRAP_BYTES, &view_av) : 0;
            int pass_eos = (g_eos && view_av == av) ? 1 : 0;
            int n = g_dyn_codec->decode(cur, view_av, pass_eos, out_buf, out_cap, &cinfo);
            uint32_t cons = cinfo.consumed;
            if (cons > view_av)
                cons = view_av;
            dyn_cons = cons;
            if (cons > 0u)
                in_consume(cons);
            if (cinfo.sample_rate)    g_sr          = cinfo.sample_rate;
            if (cinfo.channels)       g_pcm_ch      = cinfo.channels;
            if (cinfo.bits)           g_pcm_bits    = cinfo.bits;
            if (cinfo.max_blk_frames) g_dyn_max_blk = cinfo.max_blk_frames;
            if (cinfo.title[0])       stream_set_title(cinfo.title);
            if (n < 0 || cinfo.is_eof)
                g_dyn_eof = 1;
            if (n > 0) {
                produced = (uint32_t)n;
                g_cur_is_mono_out = cinfo.is_mono_out ? 1 : 0;
                stream_sync_hw_mono();
                if (dyn_cons > 0u) {
                    uint32_t inst = (produced * 1024u) / dyn_cons;
                    if (inst < 50u)   inst = 50u;
                    if (inst > 8000u) inst = 8000u;
                    g_frames_per_kb = (g_frames_per_kb * 3u + inst) >> 2;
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
        {
            uint32_t off = 0u;
            if (!direct_dma && g_sync_drop_frames > 0u) {
                uint32_t drop = (g_sync_drop_frames < produced) ? g_sync_drop_frames : produced;
                g_sync_drop_frames -= drop;
                off       = drop;
                produced -= drop;
            }
            if (g_dma_started && g_ts_count > 0u && g_sr > 0u) {
                uint64_t blk_end_byte = g_bytes_consumed64;
                uint64_t now_after_us = se_time_us64();
                uint32_t q_after_f    = (dma_sync_queued() >> 2) + audio_dma_fifo_level() + STREAM_HW_PIPE_FRAMES;
                while (g_ts_count > 0u && g_ts_tags[g_ts_head].byte_pos < blk_start_byte) {
                    g_ts_head = (g_ts_head + 1u) & STREAM_TS_TAG_MASK;
                    g_ts_count--;
                }
                if (g_ts_count > 0u && g_ts_tags[g_ts_head].byte_pos < blk_end_byte) {
                    stream_ts_tag_t tag = g_ts_tags[g_ts_head];
                    g_ts_head = (g_ts_head + 1u) & STREAM_TS_TAG_MASK;
                    g_ts_count--;
                    uint32_t fi = 0u;
                    if (g_codec == STREAM_CODEC_PCM) {
                        uint32_t bps = (g_pcm_bits == 24u) ? 3u : 2u;
                        uint32_t bpf = bps * (g_pcm_ch ? g_pcm_ch : 2u);
                        if (bpf > 0u)
                            fi = (uint32_t)(tag.byte_pos - blk_start_byte) / bpf;
                    }
                    if (off <= fi) {
                        uint32_t q_f = q_after_f + (fi - off);
                        g_anchor_srv_ts      = tag.ts_us;
                        g_anchor_play_loc_us = now_after_us + se_frames_to_us(q_f, g_sr);
                        g_anchor_valid       = 1;
                    } else if (produced > 0u) {
                        g_anchor_srv_ts      = tag.ts_us + (int64_t)se_frames_to_us(off - fi, g_sr);
                        g_anchor_play_loc_us = now_after_us + se_frames_to_us(q_after_f, g_sr);
                        g_anchor_valid       = 1;
                    }
                }
            }
            if (direct_dma) {
                g_dma_wr_off  = ((wr_idx + produced) & (STREAM_DMA_FRAMES - 1u)) << 2;
                g_frames_dec += produced;
                g_dma_queued += produced << 2;
                if (g_dma_queued > STREAM_DMA_BYTES)
                    g_dma_queued = STREAM_DMA_BYTES;
            } else if (produced > 0u) {
                write_dma_frames(g_pcm_tmp + off, produced);
            }
        }
        uint32_t start_thresh = g_hold_used ? 8192u : STREAM_PREBUF_BYTES;
        if (!g_dma_started && !g_start_hold && dma_sync_queued() >= start_thresh)
            start_audio_hw(g_sr);
        net_poll_rx();
    }

    if (g_eos && stream_in_avail() == 0u && g_skip_bytes > 0u)
        g_skip_bytes = 0u;

    if (!g_dma_started) {
        uint32_t q = dma_sync_queued();
        uint32_t start_thresh = g_hold_used ? 8192u : STREAM_PREBUF_BYTES;
        if (!g_start_hold && (q >= start_thresh || (g_eos && q >= 32u))) {
            start_audio_hw(g_sr);
        } else if (g_eos && q < 32u &&
                 (stream_in_avail() == 0u || g_codec == STREAM_CODEC_AUTO ||
                  g_codec == STREAM_CODEC_WAV ||
                  (g_codec == STREAM_CODEC_DYNAMIC && g_dyn_eof))) {
            g_state = STREAM_IDLE;
        }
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

    /* Speaker protocols without new data for > 500 ms after draining enter STREAM_STANDBY */
    if (!g_eos && !g_start_hold && is_speaker_proto(g_proto) &&
        (g_state == STREAM_PLAYING || g_state == STREAM_BUFFERING)) {
        uint32_t q_now  = dma_sync_queued();
        uint32_t now_ms = net_now_ms();
        int is_dry = (stream_in_avail() == 0u && g_skip_bytes == 0u &&
                      (!g_dma_started ? (q_now == 0u) : (q_now <= 4096u)));
        if (is_dry && (uint32_t)(now_ms - g_last_push_ms) > 500u) {
            if (g_dry_since_ms == 0u) {
                g_dry_since_ms = now_ms;
            } else if ((uint32_t)(now_ms - g_dry_since_ms) >= 500u) {
                audio_dma_stop();
                for (uint32_t i = 0u; i < 2048u; i++)
                    STREAM_DMA_UNCACHED[i] = 0u;
                g_dma_started  = 0;
                g_dma_queued   = 0u;
                g_dma_wr_off   = 0u;
                g_dry_since_ms = 0u;
                g_state        = STREAM_STANDBY;
            }
        } else {
            g_dry_since_ms = 0u;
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
        if (audio_dma_get_hw_mono()) ctrl |= AUD_CTRL_MONO_EN;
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

void stream_set_start_hold(int hold)
{
    int prev = g_start_hold;
    g_start_hold = hold ? 1 : 0;
    if (g_start_hold) {
        g_hold_used = 1;
        if (g_sr != 0u && g_hw_prepared_sr != g_sr)
            stream_prepare_audio(g_sr);
    }
    if (prev && !g_start_hold && !g_dma_started &&
        (g_state == STREAM_BUFFERING || g_state == STREAM_STANDBY)) {
        g_state = STREAM_BUFFERING;
        if (stream_in_avail() > 0u || g_sync_pad_frames > 0u)
            stream_pump();
        if (!g_dma_started && dma_sync_queued() >= 32u)
            start_audio_hw(g_sr);
    }
}

void stream_sync_adjust(int32_t delta_frames)
{
    if (delta_frames > 0) {
        uint32_t pad = (uint32_t)delta_frames;
        if (g_sync_drop_frames > 0u) {
            uint32_t cancel = (pad < g_sync_drop_frames) ? pad : g_sync_drop_frames;
            g_sync_drop_frames -= cancel;
            pad -= cancel;
        }
        if (pad > 0u) {
            uint32_t q      = dma_sync_queued();
            uint32_t free_f = (STREAM_DMA_BYTES > q) ? ((STREAM_DMA_BYTES - q) >> 2) : 0u;
            uint32_t now_pad = (pad < free_f) ? pad : free_f;
            if (now_pad > 0u) {
                uint32_t wr_idx = g_dma_wr_off >> 2;
                for (uint32_t i = 0u; i < now_pad; i++) {
                    STREAM_DMA_UNCACHED[wr_idx] = 0u;
                    wr_idx = (wr_idx + 1u) & (STREAM_DMA_FRAMES - 1u);
                }
                g_dma_wr_off  = wr_idx << 2;
                g_dma_queued += now_pad << 2;
                if (g_dma_queued > STREAM_DMA_BYTES)
                    g_dma_queued = STREAM_DMA_BYTES;
                pad -= now_pad;
            }
            if (pad > 0u)
                g_sync_pad_frames += pad;
        }
    } else if (delta_frames < 0) {
        uint32_t drop = (uint32_t)(-delta_frames);
        if (g_sync_pad_frames > 0u) {
            uint32_t c_pad = (drop < g_sync_pad_frames) ? drop : g_sync_pad_frames;
            g_sync_pad_frames -= c_pad;
            drop -= c_pad;
        }
        if (!g_dma_started && g_dma_queued > 0u && drop > 0u) {
            uint32_t qf   = g_dma_queued >> 2;
            uint32_t take = (drop < qf) ? drop : qf;
            g_dma_queued -= take << 2;
            g_dma_wr_off  = (g_dma_wr_off - (take << 2)) & (STREAM_DMA_BYTES - 1u);
            drop         -= take;
        }
        if (drop > 0u)
            g_sync_drop_frames += drop;
    }
    g_anchor_valid = 0;
}

uint32_t stream_get_in_frames(void)
{
    if (g_codec == STREAM_CODEC_PCM) {
        uint32_t bps = (g_pcm_bits == 24u) ? 3u : 2u;
        uint32_t bpf = bps * (g_pcm_ch ? g_pcm_ch : 2u);
        return (bpf > 0u) ? (g_in_len / bpf) : 0u;
    }
    if (g_codec == STREAM_CODEC_DYNAMIC) {
        return (g_in_len >> 10) * g_frames_per_kb +
               (((g_in_len & 1023u) * g_frames_per_kb) >> 10);
    }
    return g_in_len >> 2;
}

uint32_t stream_get_pad_frames(void)     { return g_sync_pad_frames; }
uint32_t stream_get_drop_frames(void)    { return g_sync_drop_frames; }
uint32_t stream_get_hw_pipe_frames(void) { return g_dma_started ? STREAM_HW_PIPE_FRAMES : 0u; }

uint32_t stream_get_pipeline_frames(void)
{
    uint32_t dma_frames = dma_sync_queued() >> 2;
    uint32_t cdc_frames = g_dma_started ? audio_dma_fifo_level() : 0u;
    uint32_t hw_frames  = g_dma_started ? STREAM_HW_PIPE_FRAMES : 0u;
    uint32_t in_frames  = stream_get_in_frames();
    int64_t tot = (int64_t)dma_frames + (int64_t)cdc_frames + (int64_t)hw_frames +
                  (int64_t)g_sync_pad_frames + (int64_t)in_frames - (int64_t)g_sync_drop_frames;
    return (tot > 0) ? (uint32_t)tot : 0u;
}

void stream_tag_timestamp(int64_t ts_us)
{
    uint64_t pos = g_bytes_in64;
    if (g_ts_count > 0u) {
        uint32_t last = (g_ts_tail - 1u) & STREAM_TS_TAG_MASK;
        if (g_ts_tags[last].byte_pos == pos) {
            g_ts_tags[last].ts_us = ts_us;
            return;
        }
    }
    if (g_ts_count == STREAM_TS_TAG_CAP) {
        g_ts_head = (g_ts_head + 1u) & STREAM_TS_TAG_MASK;
        g_ts_count--;
    }
    g_ts_tags[g_ts_tail].byte_pos = pos;
    g_ts_tags[g_ts_tail].ts_us    = ts_us;
    g_ts_tail = (g_ts_tail + 1u) & STREAM_TS_TAG_MASK;
    g_ts_count++;
}

int stream_get_sync_anchor(int64_t *srv_ts_out, uint64_t *play_loc_us_out)
{
    if (!g_anchor_valid)
        return 0;
    if (srv_ts_out)      *srv_ts_out      = g_anchor_srv_ts;
    if (play_loc_us_out) *play_loc_us_out = g_anchor_play_loc_us;
    g_anchor_valid = 0;
    return 1;
}

void stream_report_sync_diag(int32_t kalman_cnt, int64_t offset_us,
                             int32_t drift_ppm_x10, int32_t min_rtt_us,
                             int32_t phase_err_us, int32_t sync_state,
                             uint32_t resyncs, uint32_t buf_cap)
{
    g_sync_diag.kalman_cnt    = kalman_cnt;
    g_sync_diag.offset_us     = offset_us;
    g_sync_diag.drift_ppm_x10 = drift_ppm_x10;
    g_sync_diag.min_rtt_us    = min_rtt_us;
    g_sync_diag.phase_err_us  = phase_err_us;
    g_sync_diag.sync_state    = sync_state;
    g_sync_diag.resyncs       = resyncs;
    g_sync_diag.buf_cap       = buf_cap;
}

void stream_get_sync_diag(stream_sync_diag_t *out)
{
    if (out)
        *out = g_sync_diag;
}

void stream_set_mono_mode(int mono_en)
{
    g_mono_mode = mono_en ? 1 : 0;
    stream_sync_hw_mono();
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
        case STREAM_STANDBY:   return "standby";
        default:               return "idle";
    }
}
