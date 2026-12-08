// SPDX-License-Identifier: GPL-3.0-or-later
// Loadable Maxmod Tracker Player Dynamic Codec Module (maxmod.pmod, REQ-AUD-005 / M11)
// Wraps ISC-licensed BlocksDS Maxmod sequencer + bare-metal C99 mmutil converters.

#define PANOTUNE_PMOD     1
#define __HEADLESS__      1

#define MAXMOD_SAMPLE_RATE 44100u
#define MAXMOD_NUM_CH      32u
#define MAXMOD_MIX_CHUNK   512u
#define MAXMOD_RAW_CAP     (2u * 1024u * 1024u)
#define MAXMOD_MAS_CAP     (3u * 1024u * 1024u)
#define MAXMOD_HEAP_CAP    (3u * 1024u * 1024u)

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "pmod_loader.h"

static void *mm_memset(void *dst, int c, size_t n);
static void *mm_memcpy(void *dst, const void *src, size_t n);

static void *mm_memset(void *dst, int c, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    for (size_t i = 0u; i < n; i++)
        d[i] = v;
    return dst;
}

static void *mm_memcpy(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++)
        d[i] = s[i];
    return dst;
}

#ifndef PMOD_HOST_TEST
static void *mm_memmove(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (size_t i = 0u; i < n; i++)
            d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0u; i--)
            d[i - 1u] = s[i - 1u];
    }
    return dst;
}

void *memset(void *dst, int c, size_t n)  { return mm_memset(dst, c, n); }
void *memcpy(void *dst, const void *src, size_t n) { return mm_memcpy(dst, src, n); }
void *memmove(void *dst, const void *src, size_t n) { return mm_memmove(dst, src, n); }
#else
#ifndef memcpy
#define memcpy mm_memcpy
#endif
#ifndef memset
#define memset mm_memset
#endif
#ifndef memmove
#define memmove mm_memmove
#endif
#endif

#include <maxmod_headless.h>
#include <mm_mas.h>
#include <mm_msl.h>

#include "core/channel_types.h"
#include "core/effect.h"
#include "core/mas.h"
#include "core/mixer.h"
#include "core/player_types.h"
#include "headless/main_headless.h"
#include "headless/mixer.h"

/* Globals expected by vendored BlocksDS Maxmod core */
mm_mixer_channel *mm_mix_channels = 0;
mm_word           mm_bpmdv = (MAXMOD_SAMPLE_RATE * 5u) / 2u;

static mm_word mm_ratescale = (15768u * 16384u) / MAXMOD_SAMPLE_RATE;
static mm_word mm_mixch_count = 0u;

static mm_module_channel g_mch[MAXMOD_NUM_CH];
static mm_active_channel g_ach[MAXMOD_NUM_CH];
static mm_mixer_channel  g_mix_ch[MAXMOD_NUM_CH];
static int32_t           g_mix_buf[MAXMOD_MIX_CHUNK * 2u];

static const pmod_kernel_api_t *g_api = 0;

static uint8_t *g_raw_buf  = 0;
static uint8_t *g_mas_buf  = 0;
static uint8_t *g_heap_buf = 0;
static uint32_t g_heap_off = 0u;

static uint32_t g_raw_len   = 0u;
static uint32_t g_io_rd_pos = 0u;
static uint32_t g_io_wr_pos = 0u;
static uint32_t g_io_wr_max = 0u;

static int      g_loaded    = 0;
static int      g_song_done = 0;
static char     g_title[64];
static uint32_t g_mix_us     = 0u;
static uint32_t g_mix_frames = 0u;
static int      g_stat_logged = 0;

/* Headless platform mixer hooks called by core/mas.c & core/effect.c */
void mmMixerSetVolume(int channel, mm_word volume)
{
    mm_mix_channels[channel].vol = (mm_byte)(volume >> 8);
}

void mmMixerSetPan(int channel, mm_byte panning)
{
    mm_mix_channels[channel].pan = panning;
}

void mmMixerMulFreq(int channel, mm_word factor)
{
    mm_word freq = mm_mix_channels[channel].freq;
    mm_mix_channels[channel].freq = (freq * factor) >> 10;
}

void mmMixerStopChannel(int channel)
{
    mm_mix_channels[channel].active = false;
}

void mmMixerSetFreq(int channel, mm_word rate)
{
    mm_mix_channels[channel].freq = rate << 2;
}

void mmMixerInit(mm_headless_system *setup)
{
    mm_mixch_count = setup->mix_channel_count;
    mm_mix_channels = (mm_mixer_channel *)setup->mixing_channels;
    mm_ratescale = (15768u * 16384u) / setup->sample_rate;
    mm_bpmdv = (setup->sample_rate * 5u) / 2u;
    for (mm_word i = 0u; i < mm_mixch_count; i++)
        mm_mix_channels[i].active = false;
}

void mmMixerEnd(void)
{
}

mm_mas_gba_sample *mmGetSampleAddress(mm_word id)
{
    (void)id;
    return 0;
}

mm_word mmGetModuleCount(void) { return 0u; }
mm_word mmGetSampleCount(void) { return 0u; }

uintptr_t mmGetModuleAddress(mm_word id)
{
    (void)id;
    return 0u;
}

/* Vendored BlocksDS Maxmod core engine (ISC) */
#include "core/mas.c"
#include "core/mas_arm.c"
#include "core/effect.c"

/* Scratchpad bump allocator + memory I/O for bare-metal mmutil converters */
#include "mmutil/files.h"

typedef struct {
    u32 size;
    u32 pad;
} mm_alloc_hdr_t;

static void *mm_alloc(size_t sz)
{
    if (!g_heap_buf || sz > (MAXMOD_HEAP_CAP - sizeof(mm_alloc_hdr_t)))
        return 0;
    size_t aligned = (sz + 7u) & ~(size_t)7u;
    uint32_t need = (uint32_t)(sizeof(mm_alloc_hdr_t) + aligned);
    if (g_heap_off > MAXMOD_HEAP_CAP || need > (MAXMOD_HEAP_CAP - g_heap_off))
        return 0;
    mm_alloc_hdr_t *h = (mm_alloc_hdr_t *)(g_heap_buf + g_heap_off);
    h->size = (u32)sz;
    h->pad  = 0u;
    g_heap_off += need;
    return (void *)(h + 1);
}

static void *mm_calloc(size_t n, size_t sz)
{
    if (n != 0u && sz > (MAXMOD_HEAP_CAP / n))
        return 0;
    size_t tot = n * sz;
    if (tot == 0u) tot = 8u;
    void *p = mm_alloc(tot);
    if (p)
        mm_memset(p, 0, tot);
    return p;
}

static void *mm_realloc(void *ptr, size_t new_sz)
{
    if (!ptr)
        return mm_alloc(new_sz);
    mm_alloc_hdr_t *old_h = ((mm_alloc_hdr_t *)ptr) - 1;
    if (new_sz <= old_h->size)
        return ptr;
    void *np = mm_alloc(new_sz);
    if (!np)
        return 0;
    mm_memcpy(np, ptr, old_h->size);
    return np;
}

static void mm_free(void *ptr)
{
    (void)ptr;
}

static u8 mmutil_read8(void)
{
    if (!g_raw_buf || g_io_rd_pos >= g_raw_len)
        return 0u;
    return g_raw_buf[g_io_rd_pos++];
}

static u16 mmutil_read16(void)
{
    u16 b0 = mmutil_read8();
    u16 b1 = mmutil_read8();
    return (u16)(b0 | (b1 << 8));
}

static u32 mmutil_read24(void)
{
    u32 b0 = mmutil_read8();
    u32 b1 = mmutil_read8();
    u32 b2 = mmutil_read8();
    return b0 | (b1 << 8) | (b2 << 16);
}

static u32 mmutil_read32(void)
{
    u32 b0 = mmutil_read8();
    u32 b1 = mmutil_read8();
    u32 b2 = mmutil_read8();
    u32 b3 = mmutil_read8();
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

static void mmutil_write8(u8 v)
{
    if (!g_mas_buf || g_io_wr_pos >= MAXMOD_MAS_CAP)
        return;
    g_mas_buf[g_io_wr_pos++] = v;
    if (g_io_wr_pos > g_io_wr_max)
        g_io_wr_max = g_io_wr_pos;
}

static void mmutil_write16(u16 v)
{
    mmutil_write8((u8)(v & 0xFFu));
    mmutil_write8((u8)(v >> 8));
}

static void mmutil_write24(u32 v)
{
    mmutil_write8((u8)(v & 0xFFu));
    mmutil_write8((u8)((v >> 8) & 0xFFu));
    mmutil_write8((u8)((v >> 16) & 0xFFu));
}

static void mmutil_write32(u32 v)
{
    mmutil_write8((u8)(v & 0xFFu));
    mmutil_write8((u8)((v >> 8) & 0xFFu));
    mmutil_write8((u8)((v >> 16) & 0xFFu));
    mmutil_write8((u8)(v >> 24));
}

static void mmutil_align16(void)
{
    if (g_io_wr_pos & 1u)
        mmutil_write8(0xBAu);
}

static void mmutil_align32(void)
{
    while (g_io_wr_pos & 3u)
        mmutil_write8(0xBAu);
}

static void mmutil_skip8(u32 count)
{
    if (count <= (g_raw_len - g_io_rd_pos))
        g_io_rd_pos += count;
    else
        g_io_rd_pos = g_raw_len;
}

static int mmutil_seek_read(int offset, int mode)
{
    (void)mode;
    if (offset < 0)
        offset = 0;
    uint32_t u = (uint32_t)offset;
    g_io_rd_pos = (u <= g_raw_len) ? u : g_raw_len;
    return 0;
}

static int mmutil_seek_write(int offset, int mode)
{
    (void)mode;
    if (offset < 0)
        offset = 0;
    uint32_t u = (uint32_t)offset;
    g_io_wr_pos = (u <= MAXMOD_MAS_CAP) ? u : MAXMOD_MAS_CAP;
    return 0;
}

static int mmutil_tell_read(void)  { return (int)g_io_rd_pos; }
static int mmutil_tell_write(void) { return (int)g_io_wr_pos; }
static int mmutil_get_byte_count(void) { return (int)g_io_wr_max; }

/* Silence unused-function warnings cleanly while including mmutil modules */
static void *g_unused_io_refs[] __attribute__((unused)) = {
    (void *)mmutil_read24, (void *)mmutil_write24, (void *)mmutil_align16
};

#include "mmutil/simple.c"
#include "mmutil/samples.c"
#include "mmutil/samples_process.c"
#include "mmutil/mas_write.c"
#include "mmutil/mod.c"
#include "mmutil/xm.c"
#include "mmutil/s3m.c"
#include "mmutil/it.c"

/* High-speed 16-bit fixed-point stereo mixer (zero float, zero malloc) */
static void __attribute__((optimize("O2"))) mmMix16_MixChunk(uint32_t *out_lr, uint32_t samples_count)
{
    for (uint32_t i = 0u; i < samples_count * 2u; i++)
        g_mix_buf[i] = 0;

    for (mm_word ch = 0u; ch < mm_mixch_count; ch++) {
        mm_mixer_channel *rchan = &mm_mix_channels[ch];
        if (!rchan->active || rchan->src == 0u)
            continue;

        mm_word rfreq = rchan->freq;
        if (rfreq == 0u)
            continue;
        rfreq = (rfreq * mm_ratescale) >> 14;
        if (rfreq == 0u)
            continue;

        mm_word rvol = rchan->vol;
        if (rvol == 0u)
            continue;

        int32_t volL = (int32_t)(((256u - rchan->pan) * rvol) >> 6);
        int32_t volR = (int32_t)((rchan->pan * rvol) >> 6);

        const mm_mas_gba_sample *sample = (const mm_mas_gba_sample *)(rchan->src - sizeof(mm_mas_gba_sample));
        if (sample->length == 0u) {
            rchan->active = false;
            continue;
        }

        uint32_t len_fp  = sample->length << MP_SAMPFRAC;
        uint32_t loop_fp = (sample->loop_length != 0xFFFFFFFFu && sample->loop_length > 0u)
                         ? (sample->loop_length << MP_SAMPFRAC)
                         : 0u;
        mm_word rread = rchan->read;
        int32_t *pw = g_mix_buf;

        if (sample->format == MM_SFORMAT_16BIT) {
            const int16_t *s16p = (const int16_t *)sample->data;
            for (uint32_t i = 0u; i < samples_count; i++) {
                if (rread >= len_fp) {
                    if (loop_fp == 0u) {
                        rchan->active = false;
                        break;
                    }
                    while (rread >= len_fp)
                        rread -= loop_fp;
                }
                int32_t val = (int32_t)s16p[rread >> MP_SAMPFRAC];
                rread += rfreq;
                pw[0] += val * volL;
                pw[1] += val * volR;
                pw += 2;
            }
        } else {
            const uint8_t *s8p = sample->data;
            for (uint32_t i = 0u; i < samples_count; i++) {
                if (rread >= len_fp) {
                    if (loop_fp == 0u) {
                        rchan->active = false;
                        break;
                    }
                    while (rread >= len_fp)
                        rread -= loop_fp;
                }
                int32_t val = ((int32_t)s8p[rread >> MP_SAMPFRAC] - 128) * 256;
                rread += rfreq;
                pw[0] += val * volL;
                pw[1] += val * volR;
                pw += 2;
            }
        }
        rchan->read = rread;
    }

    for (uint32_t i = 0u; i < samples_count; i++) {
        int32_t sL = g_mix_buf[i * 2u] >> 11;
        int32_t sR = g_mix_buf[i * 2u + 1u] >> 11;
        if (sL > 32767)  sL = 32767;
        if (sL < -32768) sL = -32768;
        if (sR > 32767)  sR = 32767;
        if (sR < -32768) sR = -32768;
        out_lr[i] = ((uint32_t)(uint16_t)sR << 16) | (uint16_t)sL;
    }
}

static void mmMix16(uint32_t *out_lr, uint32_t total_frames)
{
    uint32_t pos = 0u;
    while (pos < total_frames) {
        if (!mmLayerMain.isplaying) {
            mm_memset(out_lr + pos, 0, (total_frames - pos) * sizeof(uint32_t));
            break;
        }
        mm_sword rem = (mm_sword)(total_frames - pos);
        mm_sword next_tick = mmLayerMain.samples_per_tick - mmLayerMain.samples_elapsed;
        if (next_tick <= 0) {
            mppProcessTickMain();
            mmLayerMain.samples_elapsed = 0;
            next_tick = mmLayerMain.samples_per_tick;
            if (!mmLayerMain.isplaying)
                continue;
            if (next_tick <= 0)
                next_tick = 1;
        }
        mm_sword step = (next_tick < rem) ? next_tick : rem;
        mmMix16_MixChunk(out_lr + pos, (uint32_t)step);
        mmLayerMain.samples_elapsed += step;
        pos += (uint32_t)step;
    }
}

static mm_word maxmod_event_cb(mm_word msg, mm_word param)
{
    (void)param;
    if (msg == MMCB_SONGFINISHED)
        g_song_done = 1;
    return 0u;
}

static int is_mod_sig(const uint8_t *p)
{
    static const char *const sigs[] = {
        "M.K.", "M!K!", "FLT4", "FLT8", "CD81", "OCTA",
        "1CHN", "2CHN", "3CHN", "4CHN", "5CHN", "6CHN", "7CHN", "8CHN", "9CHN",
        "TDZ1", "TDZ2", "TDZ3"
    };
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(sigs) / sizeof(sigs[0])); i++) {
        if (p[0] == (uint8_t)sigs[i][0] && p[1] == (uint8_t)sigs[i][1] &&
            p[2] == (uint8_t)sigs[i][2] && p[3] == (uint8_t)sigs[i][3])
            return 1;
    }
    if (p[2] == 'C' && p[3] == 'H' &&
        p[0] >= '1' && p[0] <= '3' && p[1] >= '0' && p[1] <= '9') {
        uint32_t ch = (uint32_t)((p[0] - '0') * 10u + (p[1] - '0'));
        if (ch >= 10u && ch <= 32u)
            return 1;
    }
    return 0;
}

typedef enum {
    MM_FMT_UNK = 0,
    MM_FMT_MOD,
    MM_FMT_XM,
    MM_FMT_S3M,
    MM_FMT_IT,
    MM_FMT_MAS
} mm_fmt_t;

static mm_fmt_t detect_tracker_fmt(const uint8_t *hdr, uint32_t len)
{
    if (!hdr || len < 4u)
        return MM_FMT_UNK;
    if (len >= 17u) {
        static const char xm_hdr[] = "Extended Module: ";
        int ok = 1;
        for (uint32_t i = 0u; i < 17u; i++) {
            if (hdr[i] != (uint8_t)xm_hdr[i]) { ok = 0; break; }
        }
        if (ok)
            return MM_FMT_XM;
    }
    if (hdr[0] == 'I' && hdr[1] == 'M' && hdr[2] == 'P' && hdr[3] == 'M')
        return MM_FMT_IT;
    if (len >= 48u && hdr[44] == 'S' && hdr[45] == 'C' && hdr[46] == 'R' && hdr[47] == 'M')
        return MM_FMT_S3M;
    if (len >= (sizeof(mm_mas_prefix) + sizeof(mm_mas_head))) {
        uint32_t sz = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
                      ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
        if (hdr[4] == MAS_TYPE_SONG && hdr[5] == 0u &&
            sz >= sizeof(mm_mas_head) && sz <= (MAXMOD_MAS_CAP - sizeof(mm_mas_prefix)) &&
            (sz + sizeof(mm_mas_prefix)) <= len) {
            const mm_mas_head *mh = (const mm_mas_head *)(hdr + sizeof(mm_mas_prefix));
            if (mh->order_count > 0u && mh->order_count <= MAS_MAX_PATTERN_ORDERS &&
                mh->initial_speed >= 1u && mh->initial_tempo >= 32u)
                return MM_FMT_MAS;
        }
    }
    if (len >= 1084u && is_mod_sig(hdr + 1080u))
        return MM_FMT_MOD;
    return MM_FMT_UNK;
}

static void extract_title_str(const uint8_t *src, uint32_t max_in, const char *tag)
{
    char raw[32];
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < max_in && i + 1u < sizeof(raw); i++) {
        uint8_t c = src[i];
        if (c == 0u) break;
        raw[n++] = (c >= 0x20u && c < 0x7Fu) ? (char)c : ' ';
    }
    while (n > 0u && raw[n - 1u] == ' ')
        n--;
    raw[n] = 0;

    uint32_t p = 0u;
    for (uint32_t i = 0u; i < n && p + 8u < sizeof(g_title); i++)
        g_title[p++] = raw[i];
    if (p > 0u && tag) {
        g_title[p++] = ' ';
        g_title[p++] = '[';
        while (*tag && p + 2u < sizeof(g_title))
            g_title[p++] = *tag++;
        g_title[p++] = ']';
    }
    g_title[p] = 0;
}

static void extract_tracker_title(mm_fmt_t fmt, const uint8_t *buf, uint32_t len)
{
    g_title[0] = 0;
    if (fmt == MM_FMT_MOD && len >= 20u)
        extract_title_str(buf, 20u, "MOD");
    else if (fmt == MM_FMT_XM && len >= 37u)
        extract_title_str(buf + 17u, 20u, "XM");
    else if (fmt == MM_FMT_S3M && len >= 28u)
        extract_title_str(buf, 28u, "S3M");
    else if (fmt == MM_FMT_IT && len >= 32u)
        extract_title_str(buf + 4u, 26u, "IT");
    else if (fmt == MM_FMT_MAS)
        extract_title_str((const uint8_t *)"Maxmod MAS", 10u, "MAS");
}

static void copy_title(char *dst, uint32_t max_len, const char *src)
{
    uint32_t i = 0u;
    if (!src) { dst[0] = 0; return; }
    while (src[i] && i + 1u < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static int ensure_scratch_ptrs(void)
{
    if (!g_api || !g_api->codec_scratch ||
        g_api->codec_scratch_size < (MAXMOD_RAW_CAP + MAXMOD_MAS_CAP + MAXMOD_HEAP_CAP))
        return -1;
    uint8_t *base = (uint8_t *)g_api->codec_scratch;
    g_raw_buf  = base;
    g_mas_buf  = base + MAXMOD_RAW_CAP;
    g_heap_buf = base + MAXMOD_RAW_CAP + MAXMOD_MAS_CAP;
    return 0;
}

static int maxmod_probe(const uint8_t *hdr, uint32_t len)
{
    mm_fmt_t fmt = detect_tracker_fmt(hdr, len);
    if (fmt == MM_FMT_XM || fmt == MM_FMT_IT || fmt == MM_FMT_S3M)
        return 100;
    if (fmt == MM_FMT_MAS)
        return 95;
    if (fmt == MM_FMT_MOD)
        return 90;
    return 0;
}

static int maxmod_init(uint32_t sample_rate_hint, uint8_t bits_hint, uint8_t ch_hint)
{
    (void)sample_rate_hint;
    (void)bits_hint;
    (void)ch_hint;
    if (ensure_scratch_ptrs() != 0)
        return -1;
    g_raw_len   = 0u;
    g_io_rd_pos = 0u;
    g_io_wr_pos = 0u;
    g_io_wr_max = 0u;
    g_heap_off  = 0u;
    g_loaded    = 0;
    g_song_done = 0;
    g_title[0]  = 0;

    mm_memset(g_mch, 0, sizeof(g_mch));
    mm_memset(g_ach, 0, sizeof(g_ach));
    mm_memset(g_mix_ch, 0, sizeof(g_mix_ch));
    mm_memset(&mmLayerMain, 0, sizeof(mmLayerMain));
    mm_memset(&mmLayerSub, 0, sizeof(mmLayerSub));
    mm_memset(&mpp_vars, 0, sizeof(mpp_vars));
    mmSetEventHandler(maxmod_event_cb);
    return 0;
}

static int start_converted_mas(void)
{
    const mm_mas_prefix *pfx = (const mm_mas_prefix *)g_mas_buf;
    const mm_mas_head *hdr = (const mm_mas_head *)(g_mas_buf + sizeof(mm_mas_prefix));
    if (pfx->type != MAS_TYPE_SONG || pfx->size < sizeof(mm_mas_head) ||
        hdr->order_count == 0u || hdr->sequence[0] == 255u)
        return -1;

    mm_achannels = g_ach;
    mm_pchannels = g_mch;
    mm_num_mch   = MAXMOD_NUM_CH;
    mm_num_ach   = MAXMOD_NUM_CH;
    mm_ch_mask   = 0xFFFFFFFFu;

    mm_headless_system setup;
    mm_memset(&setup, 0, sizeof(setup));
    setup.sample_rate       = MAXMOD_SAMPLE_RATE;
    setup.output_format     = MM_OUTFMT_STEREO_S8;
    setup.mod_channel_count = MAXMOD_NUM_CH;
    setup.mix_channel_count = MAXMOD_NUM_CH;
    setup.module_channels   = g_mch;
    setup.active_channels   = g_ach;
    setup.mixing_channels   = g_mix_ch;
    setup.soundbank         = g_mas_buf;

    mmMixerInit(&setup);
    mmSetModuleVolume(0x400u);
    mmSetJingleVolume(0x400u);
    mmSetEffectsVolume(0x400u);
    mmSetModuleTempo(1024u);
    mmSetModulePitch(1024u);
    mmSetJingleTempo(1024u);
    mmSetJinglePitch(1024u);
    mmResetEffects();
    mmSetEventHandler(maxmod_event_cb);

    g_song_done = 0;
    mmPlayMAS((uintptr_t)g_mas_buf, MM_PLAY_ONCE, MM_MAIN);
    if (!mmActive())
        return -2;
    return 0;
}

static int load_raw_tracker(void)
{
    mm_fmt_t fmt = detect_tracker_fmt(g_raw_buf, g_raw_len);
    if (fmt == MM_FMT_UNK)
        return -1;

    extract_tracker_title(fmt, g_raw_buf, g_raw_len);

    if (fmt == MM_FMT_MAS) {
        if (g_raw_len > MAXMOD_MAS_CAP)
            return -2;
        mm_memcpy(g_mas_buf, g_raw_buf, g_raw_len);
        return start_converted_mas();
    }

    g_io_rd_pos = 0u;
    g_io_wr_pos = 0u;
    g_io_wr_max = 0u;
    g_heap_off  = 0u;

    MAS_Module *mod = (MAS_Module *)mm_calloc(1u, sizeof(MAS_Module));
    if (!mod)
        return -3;

    int rc = ERR_INVALID_MODULE;
    if (fmt == MM_FMT_MOD)      rc = Load_MOD(mod);
    else if (fmt == MM_FMT_XM)  rc = Load_XM(mod);
    else if (fmt == MM_FMT_S3M) rc = Load_S3M(mod);
    else if (fmt == MM_FMT_IT)  rc = Load_IT(mod);

    if (rc != ERR_NONE) {
        Delete_Module(mod);
        mm_free(mod);
        g_heap_off = 0u;
        return -4;
    }

    int mas_sz = Write_MAS(mod, false);
    Delete_Module(mod);
    mm_free(mod);
    g_heap_off = 0u;

    if (mas_sz <= 0 || (uint32_t)mas_sz > (MAXMOD_MAS_CAP - sizeof(mm_mas_prefix)))
        return -5;

    return start_converted_mas();
}

static void log_mix_cpu_stat(uint32_t frames, uint32_t us)
{
    if (!g_api || !g_api->log_puts || frames == 0u)
        return;
    /* pct*10 = (us * 44100 * 1000) / (frames * 1000000) = (us * 441) / (frames * 10) */
    uint32_t pct_x10 = (us * 441u) / (frames * 10u);

    char msg[48];
    static const char pfx[] = "MAXMOD CPU=";
    uint32_t p = 0u;
    for (uint32_t i = 0u; pfx[i]; i++) msg[p++] = pfx[i];
    uint32_t whole = pct_x10 / 10u;
    uint32_t frac  = pct_x10 % 10u;
    char tmp[12];
    int n = 0;
    if (whole == 0u) tmp[n++] = '0';
    while (whole > 0u) { tmp[n++] = (char)('0' + (whole % 10u)); whole /= 10u; }
    while (n > 0) msg[p++] = tmp[--n];
    msg[p++] = '.';
    msg[p++] = (char)('0' + frac);
    msg[p++] = '%';
    msg[p++] = '\n';
    msg[p] = 0;
    g_api->log_puts(msg);
}

static int maxmod_decode(const uint8_t *in, uint32_t in_len, int eos,
                         uint32_t *out_lr, uint32_t max_frames,
                         pmod_codec_info_t *info_out)
{
    if (!info_out || ensure_scratch_ptrs() != 0)
        return -1;
    mm_memset(info_out, 0, sizeof(*info_out));

    if (!g_loaded) {
        if (in && in_len > 0u) {
            uint32_t room = MAXMOD_RAW_CAP - g_raw_len;
            uint32_t take = (in_len < room) ? in_len : room;
            if (take > 0u) {
                mm_memcpy(g_raw_buf + g_raw_len, in, take);
                g_raw_len += take;
            }
            info_out->consumed = in_len;
            if (g_title[0] == 0 && g_raw_len >= 64u) {
                mm_fmt_t f = detect_tracker_fmt(g_raw_buf, g_raw_len);
                if (f != MM_FMT_UNK)
                    extract_tracker_title(f, g_raw_buf, g_raw_len);
            }
        }
        copy_title(info_out->title, sizeof(info_out->title), g_title);
        if (!eos) {
            info_out->sample_rate    = MAXMOD_SAMPLE_RATE;
            info_out->channels       = 2u;
            info_out->bits           = 16u;
            info_out->max_blk_frames = MAXMOD_MIX_CHUNK;
            return 0;
        }
        if (load_raw_tracker() != 0) {
            g_song_done = 1;
            info_out->is_eof = 1u;
            return -1;
        }
        g_loaded = 1;
    } else if (in && in_len > 0u) {
        info_out->consumed = in_len;
    }

    copy_title(info_out->title, sizeof(info_out->title), g_title);
    info_out->sample_rate    = MAXMOD_SAMPLE_RATE;
    info_out->channels       = 2u;
    info_out->bits           = 16u;
    info_out->max_blk_frames = MAXMOD_MIX_CHUNK;

    if (g_song_done || !mmActive()) {
        info_out->is_eof = 1u;
        return 0;
    }

    if (g_api &&
        g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, net_poll_rx) + sizeof(void *)) &&
        g_api->net_poll_rx) {
        g_api->net_poll_rx();
    }

    uint32_t todo = (max_frames < MAXMOD_MIX_CHUNK) ? max_frames : MAXMOD_MIX_CHUNK;
    if (todo == 0u || !out_lr)
        return 0;

    uint32_t t0 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;
    mmMix16(out_lr, todo);
    uint32_t t1 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;
    g_mix_us     += (t1 - t0);
    g_mix_frames += todo;
    if (!g_stat_logged && g_mix_frames >= 2048u) {
        log_mix_cpu_stat(g_mix_frames, g_mix_us);
        g_stat_logged = 1;
    }
    if (g_song_done || !mmActive())
        info_out->is_eof = 1u;
    return (int)todo;
}

static void maxmod_reset(void)
{
    if (mm_pchannels && mm_achannels && mm_mix_channels) {
        mmStop();
        mmMixerEnd();
    }
    mmSetEventHandler(0);
    g_loaded      = 0;
    g_song_done   = 0;
    g_raw_len     = 0u;
    g_heap_off    = 0u;
    g_mix_us      = 0u;
    g_mix_frames  = 0u;
    g_stat_logged = 0;
    g_title[0]    = 0;
}

static const pmod_codec_ops_t g_maxmod_codec = {
    .name      = "maxmod",
    .probe     = maxmod_probe,
    .ops_size  = (uint32_t)sizeof(pmod_codec_ops_t),
    .flags     = PMOD_CODEC_F_WHOLE_FILE,
    .exts      = "mod,xm,s3m,it,mas",
    .fourccs   = "M.K.,M!K!,FLT4,FLT8,4CHN,6CHN,8CHN,EXTM,SCRM,IMPM,MMAS",
    .min_probe = 1084u,
    .init      = maxmod_init,
    .decode    = maxmod_decode,
    .reset     = maxmod_reset
};

#ifdef PMOD_HOST_TEST
int maxmod_pmod_init(const pmod_kernel_api_t *api)
#else
int pmod_init(const pmod_kernel_api_t *api)
#endif
{
    if (!api || api->abi_ver != PMOD_ABI_VER ||
        api->api_size < (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, codec_scratch_size) + sizeof(uint32_t)) ||
        !api->register_codec || !api->codec_scratch ||
        api->codec_scratch_size < (MAXMOD_RAW_CAP + MAXMOD_MAS_CAP + MAXMOD_HEAP_CAP))
        return -1;
    g_api = api;
    if (g_api->log_puts)
        g_api->log_puts("MAXMOD_PMOD INIT OK\n");
    return g_api->register_codec(&g_maxmod_codec);
}

#ifdef PMOD_HOST_TEST
void maxmod_pmod_exit(void)
#else
void pmod_exit(void)
#endif
{
    maxmod_reset();
    g_api = 0;
}
