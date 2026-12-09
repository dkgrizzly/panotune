// SPDX-License-Identifier: GPL-3.0-or-later
// Loadable Fixed-Point Ogg Opus Codec Plugin (opus.pmod, RFC 6716 / RFC 7845 / M12c / REQ-AUD-006)
// Wraps BSD-3-Clause Xiph libopus v1.4 decoder-only subset in fw/third_party/opus/.

#define PANOTUNE_PMOD 1

#include <stddef.h>
#include <stdint.h>

#include "pmod_loader.h"
#include "opus.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN opus_pmod_init
#define PMOD_EXIT_FN opus_pmod_exit
#include <string.h>
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define OPUS_DEC_ARENA_SIZE    40960u
#define OPUS_HEAP_ARENA_SIZE   16384u
#define OPUS_STACK_ARENA_SIZE  65536u
#define OPUS_PAGE_BUF_CAP      65536u
#define OPUS_PKT_BUF_CAP       16384u
#define OPUS_MAX_PCM_FRAMES    5760u
#define OPUS_PCM_BUF_BYTES     (OPUS_MAX_PCM_FRAMES * 2u * 2u)

#ifndef PMOD_HOST_TEST
typedef uint32_t __attribute__((may_alias)) opus_u32_alias_t;

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u) {
        opus_u32_alias_t *dw = (opus_u32_alias_t *)(void *)d;
        const opus_u32_alias_t *sw = (const opus_u32_alias_t *)(const void *)s;
        size_t nw = n >> 2;
        for (size_t i = 0u; i < nw; i++)
            dw[i] = sw[i];
        d += nw << 2;
        s += nw << 2;
        n &= 3u;
    }
    for (size_t i = 0u; i < n; i++)
        d[i] = s[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u) {
            opus_u32_alias_t *dw = (opus_u32_alias_t *)(void *)d;
            const opus_u32_alias_t *sw = (const opus_u32_alias_t *)(const void *)s;
            size_t nw = n >> 2;
            for (size_t i = 0u; i < nw; i++)
                dw[i] = sw[i];
            d += nw << 2;
            s += nw << 2;
            n &= 3u;
        }
        for (size_t i = 0u; i < n; i++)
            d[i] = s[i];
    } else if (d > s) {
        if ((((uintptr_t)(d + n) | (uintptr_t)(s + n)) & 3u) == 0u) {
            size_t tail = n & 3u;
            size_t nw = n >> 2;
            opus_u32_alias_t *dw = (opus_u32_alias_t *)(void *)(d + tail);
            const opus_u32_alias_t *sw = (const opus_u32_alias_t *)(const void *)(s + tail);
            for (size_t i = nw; i > 0u; i--)
                dw[i - 1u] = sw[i - 1u];
            n = tail;
        }
        for (size_t i = n; i > 0u; i--)
            d[i - 1u] = s[i - 1u];
    }
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    if (((uintptr_t)d & 3u) == 0u && n >= 4u) {
        uint32_t w = (uint32_t)v | ((uint32_t)v << 8) | ((uint32_t)v << 16) | ((uint32_t)v << 24);
        opus_u32_alias_t *dw = (opus_u32_alias_t *)(void *)d;
        size_t nw = n >> 2;
        for (size_t i = 0u; i < nw; i++)
            dw[i] = w;
        d += nw << 2;
        n &= 3u;
    }
    for (size_t i = 0u; i < n; i++)
        d[i] = v;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0u; i < n; i++) {
        if (pa[i] != pb[i])
            return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

int64_t __ashrdi3(int64_t a, int b)
{
    uint32_t s = (uint32_t)b & 63u;
    if (s == 0u)
        return a;
    uint32_t lo = (uint32_t)(uint64_t)a;
    int32_t  hi = (int32_t)((uint64_t)a >> 32);
    if (s >= 32u) {
        uint32_t res_lo = (uint32_t)(hi >> (s - 32u));
        int32_t  res_hi = hi >> 31;
        return (int64_t)(((uint64_t)(uint32_t)res_hi << 32) | res_lo);
    }
    uint32_t res_lo = (lo >> s) | ((uint32_t)hi << (32u - s));
    int32_t  res_hi = hi >> s;
    return (int64_t)(((uint64_t)(uint32_t)res_hi << 32) | res_lo);
}
#endif

extern char *global_stack;
extern char *scratch_ptr;

static const pmod_kernel_api_t *g_api = 0;

static OpusDecoder *g_dec        = 0;
static uint8_t     *g_heap_buf   = 0;
static uint32_t     g_heap_off   = 0u;
static uint8_t     *g_stack_buf  = 0;
static int          g_stack_given = 0;
static uint8_t     *g_page_buf   = 0;
static uint8_t     *g_pkt_buf    = 0;
static int16_t     *g_pcm_buf    = 0;

static uint32_t     g_page_nseg     = 0u;
static uint32_t     g_page_seg      = 0u;
static uint32_t     g_page_body_off = 0u;
static int          g_page_have     = 0;
static int          g_page_eos      = 0;

static uint32_t     g_pkt_len       = 0u;
static int          g_pkt_skipping  = 0;
static int          g_pkt_too_big   = 0;

static int          g_ogg_stage      = 0; /* 0=need OpusHead, 1=need OpusTags, 2=audio */
static uint8_t      g_ch             = 2u;
static uint16_t     g_pre_skip       = 0u;
static int16_t      g_gain_q8        = 0;
static int          g_prev_celt_only = 0;
static uint32_t     g_pcm_pend_off   = 0u;
static uint32_t     g_pcm_pend_len  = 0u;
static char         g_title[64];

static uint32_t     g_dec_us         = 0u;
static uint32_t     g_dec_frames     = 0u;
static uint32_t     g_frames_seen   = 0u;
static int          g_cpu_logged    = 0;

void *opus_pmod_alloc(size_t size)
{
    if (!g_heap_buf || size == 0u)
        return 0;
    uint32_t align_sz = (uint32_t)((size + 15u) & ~15u);
    if (g_heap_off + align_sz > OPUS_HEAP_ARENA_SIZE)
        return 0;
    void *p = g_heap_buf + g_heap_off;
    g_heap_off += align_sz;
    return p;
}

void *opus_pmod_alloc_scratch(size_t size)
{
    if (!g_stack_buf || size > OPUS_STACK_ARENA_SIZE)
        return 0;
    g_stack_given = 1;
    memset(g_stack_buf, 0xA5, OPUS_STACK_ARENA_SIZE);
    return g_stack_buf;
}

void opus_pmod_free(void *ptr)
{
    (void)ptr;
}

uint32_t opus_pmod_stack_peak(void)
{
    if (!g_stack_buf || !g_stack_given)
        return 0u;
    uint32_t hi = OPUS_STACK_ARENA_SIZE;
    while (hi > 0u && g_stack_buf[hi - 1u] == 0xA5u)
        hi--;
    return hi;
}

static inline uint16_t op_rd16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t op_rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static char op_up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static int op_ci_prefix(const uint8_t *s, uint32_t slen, const char *pfx)
{
    uint32_t i = 0u;
    while (pfx[i]) {
        if (i >= slen || op_up((char)s[i]) != op_up(pfx[i]))
            return 0;
        i++;
    }
    return 1;
}

static void op_copy_str(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0u;
    if (!dst || cap == 0u)
        return;
    while (src && src[i] && i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void opus_log_cpu_pct(uint32_t dec_us, uint32_t frames)
{
    if (!g_api || !g_api->log_puts || frames == 0u)
        return;
    /* Opus decodes at 48,000 Hz: cpu_x10 = (dec_us * 480) / (frames * 10) */
    uint32_t cpu_x10 = (dec_us * 480u) / (frames * 10u);
    char msg[32];
    uint32_t whole = cpu_x10 / 10u;
    uint32_t frac  = cpu_x10 % 10u;
    uint32_t p = 0u;
    const char *pfx = "OPUS CPU=";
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

static int opus_cb_probe(const uint8_t *hdr, uint32_t len)
{
    if (!hdr || len < 36u)
        return 0;
    if (hdr[0] != 'O' || hdr[1] != 'g' || hdr[2] != 'g' || hdr[3] != 'S' || hdr[4] != 0u)
        return 0;
    uint32_t nseg = hdr[26];
    uint32_t pay_off = 27u + nseg;
    if (pay_off + 8u > len)
        return 0;
    return (memcmp(hdr + pay_off, "OpusHead", 8u) == 0) ? 2 : 0;
}

static void opus_cb_reset(void)
{
    g_page_nseg     = 0u;
    g_page_seg      = 0u;
    g_page_body_off = 0u;
    g_page_have     = 0;
    g_page_eos      = 0;
    g_pkt_len       = 0u;
    g_pkt_skipping  = 0;
    g_pkt_too_big   = 0;
    g_ogg_stage      = 0;
    g_ch             = 2u;
    g_pre_skip       = 0u;
    g_gain_q8        = 0;
    g_prev_celt_only = 0;
    g_pcm_pend_off   = 0u;
    g_pcm_pend_len  = 0u;
    g_title[0]      = 0;
    g_dec_us        = 0u;
    g_dec_frames    = 0u;
    g_frames_seen   = 0u;
    g_cpu_logged    = 0;
    if (g_stack_buf && g_stack_given) {
        global_stack = (char *)g_stack_buf;
        scratch_ptr  = (char *)g_stack_buf;
    }
}

static int opus_cb_init(uint32_t sample_rate_hint, uint8_t bits_hint, uint8_t ch_hint)
{
    (void)sample_rate_hint;
    (void)bits_hint;
    (void)ch_hint;
    if (!g_api || !g_api->codec_scratch ||
        g_api->codec_scratch_size < (OPUS_DEC_ARENA_SIZE + OPUS_HEAP_ARENA_SIZE + OPUS_STACK_ARENA_SIZE +
                                     OPUS_PAGE_BUF_CAP + OPUS_PKT_BUF_CAP + OPUS_PCM_BUF_BYTES + 256u))
        return -1;
    uintptr_t base = ((uintptr_t)g_api->codec_scratch + 15u) & ~(uintptr_t)15u;
    g_dec       = (OpusDecoder *)base;                         base += OPUS_DEC_ARENA_SIZE;
    g_heap_buf  = (uint8_t *)base;                             base += OPUS_HEAP_ARENA_SIZE;
    g_stack_buf = (uint8_t *)base;                             base += OPUS_STACK_ARENA_SIZE;
    g_page_buf  = (uint8_t *)base;                             base += OPUS_PAGE_BUF_CAP;
    g_pkt_buf   = (uint8_t *)base;                             base += OPUS_PKT_BUF_CAP;
    g_pcm_buf   = (int16_t *)base;
    g_heap_off  = 0u;
    if ((uint32_t)opus_decoder_get_size(2) > OPUS_DEC_ARENA_SIZE)
        return -2;
    opus_cb_reset();
    return 0;
}

static void parse_opus_tags(const uint8_t *pkt, uint32_t plen)
{
    if (plen < 16u || memcmp(pkt, "OpusTags", 8u) != 0)
        return;
    uint32_t p = 8u;
    uint32_t vlen = op_rd32le(pkt + p);
    p += 4u;
    if (vlen > plen - p)
        return;
    p += vlen;
    if (p + 4u > plen)
        return;
    uint32_t cnt = op_rd32le(pkt + p);
    p += 4u;

    char artist[32];
    char title[36];
    artist[0] = 0;
    title[0]  = 0;

    for (uint32_t c = 0u; c < cnt && p + 4u <= plen; c++) {
        uint32_t clen = op_rd32le(pkt + p);
        p += 4u;
        if (clen > plen - p)
            break;
        const uint8_t *kv = pkt + p;
        if (op_ci_prefix(kv, clen, "TITLE=")) {
            uint32_t voff = 6u;
            uint32_t n = clen - voff;
            if (n >= sizeof(title)) n = sizeof(title) - 1u;
            for (uint32_t i = 0u; i < n; i++) title[i] = (char)kv[voff + i];
            title[n] = 0;
        } else if (op_ci_prefix(kv, clen, "ARTIST=")) {
            uint32_t voff = 7u;
            uint32_t n = clen - voff;
            if (n >= sizeof(artist)) n = sizeof(artist) - 1u;
            for (uint32_t i = 0u; i < n; i++) artist[i] = (char)kv[voff + i];
            artist[n] = 0;
        }
        p += clen;
    }

    if (artist[0] && title[0]) {
        uint32_t o = 0u;
        for (uint32_t i = 0u; artist[i] && o + 4u < sizeof(g_title); i++)
            g_title[o++] = artist[i];
        g_title[o++] = ' '; g_title[o++] = '-'; g_title[o++] = ' ';
        for (uint32_t i = 0u; title[i] && o + 1u < sizeof(g_title); i++)
            g_title[o++] = title[i];
        g_title[o] = 0;
    } else if (title[0]) {
        op_copy_str(g_title, sizeof(g_title), title);
    }
}

static int opus_want_mono(void)
{
    return (g_api &&
            g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_get_mono_mode) +
                                          sizeof(g_api->stream_get_mono_mode)) &&
            g_api->stream_get_mono_mode && g_api->stream_get_mono_mode()) ? 1 : 0;
}

static uint32_t emit_pcm_frames(uint32_t *out_lr, uint32_t max_frames,
                                uint32_t off, uint32_t total_frames)
{
    uint32_t avail = total_frames - off;
    uint32_t emit  = (avail > max_frames) ? max_frames : avail;
    if (g_ch == 1u) {
        const int16_t *src = g_pcm_buf + off;
        for (uint32_t i = 0u; i < emit; i++) {
            uint16_t u = (uint16_t)src[i];
            out_lr[i] = ((uint32_t)u << 16) | (uint32_t)u;
        }
    } else if (opus_want_mono()) {
        const int16_t *src = g_pcm_buf + off * 2u;
        for (uint32_t i = 0u; i < emit; i++) {
            int16_t l = src[i * 2u];
            int16_t r = src[i * 2u + 1u];
            uint16_t u = (uint16_t)(int16_t)(((int32_t)l + (int32_t)r) >> 1);
            out_lr[i] = ((uint32_t)u << 16) | (uint32_t)u;
        }
    } else {
        const uint32_t *src32 = (const uint32_t *)(const void *)(g_pcm_buf + off * 2u);
        for (uint32_t i = 0u; i < emit; i++)
            out_lr[i] = src32[i];
    }
    g_pcm_pend_off = off + emit;
    g_pcm_pend_len = avail - emit;
    return emit;
}

static void fill_codec_info(pmod_codec_info_t *info, uint32_t consumed, int is_eof)
{
    info->consumed       = consumed;
    info->sample_rate    = 48000u;
    info->channels       = g_ch;
    info->bits           = 16u;
    info->max_blk_frames = 2880u;
    info->is_eof         = (uint8_t)(is_eof ? 1u : 0u);
    info->is_mono_out    = (uint8_t)((g_ch == 1u || opus_want_mono()) ? 1u : 0u);
    if (g_title[0])
        op_copy_str(info->title, sizeof(info->title), g_title);
}

#if defined(__riscv) && !defined(PMOD_HOST_TEST)
/* Run steady-state CELT decode with pseudostack (0x3000_0000..0x3000_31FF) and
 * C stack (0x3000_3200..0x3000_4000) in 0-wait BRAM to avoid LPDDR write-through stalls. */
static __attribute__((noinline, used)) int opus_decode_inner(
    OpusDecoder *st, const unsigned char *data, opus_int32 len,
    opus_int16 *pcm, int frame_size, int decode_fec)
{
    return opus_decode(st, data, len, pcm, frame_size, decode_fec);
}

static __attribute__((naked)) int opus_decode_bram_sp(
    OpusDecoder *st __attribute__((unused)),
    const unsigned char *data __attribute__((unused)),
    opus_int32 len __attribute__((unused)),
    opus_int16 *pcm __attribute__((unused)),
    int frame_size __attribute__((unused)),
    int decode_fec __attribute__((unused)))
{
    __asm__ volatile (
        "addi sp, sp, -16\n\t"
        "sw   ra, 12(sp)\n\t"
        "sw   s0, 8(sp)\n\t"
        "mv   s0, sp\n\t"
        "lui  sp, 0x30004\n\t"
        "call opus_decode_inner\n\t"
        "mv   sp, s0\n\t"
        "lw   s0, 8(sp)\n\t"
        "lw   ra, 12(sp)\n\t"
        "addi sp, sp, 16\n\t"
        "ret\n\t"
    );
}
#endif

static int opus_cb_decode(const uint8_t *in, uint32_t in_len, int eos,
                          uint32_t *out_lr, uint32_t max_frames,
                          pmod_codec_info_t *info_out)
{
    if (!out_lr || !info_out || !g_dec || !g_page_buf || !g_pkt_buf || !g_pcm_buf)
        return -1;

    if (g_pcm_pend_len > 0u) {
        uint32_t emit = emit_pcm_frames(out_lr, max_frames, g_pcm_pend_off,
                                        g_pcm_pend_off + g_pcm_pend_len);
        fill_codec_info(info_out, 0u, (eos && g_page_eos && !g_page_have && g_pcm_pend_len == 0u && in_len == 0u));
        return (int)emit;
    }

    uint32_t pos = 0u;
    for (;;) {
        if (!g_page_have) {
            uint32_t rem = in_len - pos;
            uint32_t sync = pos;
            int found = 0;
            while (sync + 5u <= in_len) {
                if (in[sync] == 'O' && in[sync + 1u] == 'g' &&
                    in[sync + 2u] == 'g' && in[sync + 3u] == 'S' &&
                    in[sync + 4u] == 0u) {
                    found = 1;
                    break;
                }
                sync++;
            }
            if (!found) {
                if (eos) {
                    fill_codec_info(info_out, in_len, 1);
                    return 0;
                }
                if (rem > 4u)
                    pos = in_len - 4u;
                fill_codec_info(info_out, pos, 0);
                return 0;
            }
            pos = sync;
            rem = in_len - pos;
            if (rem < 27u) {
                fill_codec_info(info_out, eos ? in_len : pos, eos ? 1 : 0);
                return 0;
            }
            const uint8_t *p = in + pos;
            uint32_t nseg = p[26];
            if (rem < 27u + nseg) {
                fill_codec_info(info_out, eos ? in_len : pos, eos ? 1 : 0);
                return 0;
            }
            uint32_t body_len = 0u;
            for (uint32_t s = 0u; s < nseg; s++)
                body_len += p[27u + s];
            uint32_t page_len = 27u + nseg + body_len;
            if (page_len > OPUS_PAGE_BUF_CAP) {
                pos += 4u;
                continue;
            }
            if (rem < page_len) {
                fill_codec_info(info_out, eos ? in_len : pos, eos ? 1 : 0);
                return 0;
            }
            memcpy(g_page_buf, p, page_len);
            g_page_nseg     = nseg;
            g_page_seg      = 0u;
            g_page_body_off = 27u + nseg;
            g_page_eos      = (p[5] & 0x04u) ? 1 : 0;
            g_page_have     = (nseg > 0u) ? 1 : 0;
            pos += page_len;
            if (!g_page_have) {
                if (g_page_eos && eos && pos == in_len) {
                    fill_codec_info(info_out, in_len, 1);
                    return 0;
                }
                continue;
            }
        }

        while (g_page_have && g_page_seg < g_page_nseg) {
            uint32_t seg_len = g_page_buf[27u + g_page_seg++];
            const uint8_t *seg_ptr = g_page_buf + g_page_body_off;
            g_page_body_off += seg_len;

            if (!g_pkt_skipping) {
                if (g_pkt_len + seg_len <= OPUS_PKT_BUF_CAP) {
                    if (seg_len > 0u)
                        memcpy(g_pkt_buf + g_pkt_len, seg_ptr, seg_len);
                    g_pkt_len += seg_len;
                } else {
                    /* Preserve partial OpusTags up to 16 KB so TITLE/ARTIST are parsed despite 300 KB art */
                    uint32_t room = OPUS_PKT_BUF_CAP - g_pkt_len;
                    if (room > 0u) {
                        memcpy(g_pkt_buf + g_pkt_len, seg_ptr, room);
                        g_pkt_len += room;
                    }
                    g_pkt_skipping = 1;
                    if (!(g_pkt_len >= 8u && memcmp(g_pkt_buf, "OpusTags", 8u) == 0))
                        g_pkt_too_big = 1;
                }
            }

            if (g_page_seg >= g_page_nseg)
                g_page_have = 0;

            if (seg_len == 255u)
                continue;

            uint32_t plen = g_pkt_len;
            int too_big = g_pkt_too_big;
            g_pkt_len = 0u;
            g_pkt_skipping = 0;
            g_pkt_too_big  = 0;

            if (too_big || plen == 0u)
                continue;

            if (plen >= 19u && memcmp(g_pkt_buf, "OpusHead", 8u) == 0) {
                uint8_t ver = g_pkt_buf[8];
                uint8_t ch  = g_pkt_buf[9];
                if ((ver >> 4) != 0u || (ch != 1u && ch != 2u))
                    continue;
                uint16_t pre_skip = op_rd16le(g_pkt_buf + 10);
                int16_t  gain_q8  = (int16_t)op_rd16le(g_pkt_buf + 16);
                g_heap_off = 0u;
                if (opus_decoder_init(g_dec, 48000, (int)ch) != OPUS_OK)
                    return -2;
                (void)opus_decoder_ctl(g_dec, OPUS_SET_GAIN((opus_int32)gain_q8));
                g_ch             = ch;
                g_pre_skip       = pre_skip;
                g_gain_q8        = gain_q8;
                g_prev_celt_only = 0;
                g_ogg_stage      = 1;
                g_frames_seen    = 0u;
                continue;
            }

            if (g_ogg_stage == 1 && plen >= 8u && memcmp(g_pkt_buf, "OpusTags", 8u) == 0) {
                parse_opus_tags(g_pkt_buf, plen);
                g_ogg_stage = 2;
                continue;
            }

            if (g_ogg_stage == 2) {
                int want_mono = opus_want_mono();
                int is_celt_only = (plen >= 1u && (g_pkt_buf[0] >> 3) >= 16u);
                int direct = 0;
                opus_int16 *pcm_dst = g_pcm_buf;
                int pcm_cap = (int)OPUS_MAX_PCM_FRAMES;
                if (g_ch == 2u && !want_mono && g_pre_skip == 0u && g_gain_q8 == 0 && max_frames > 0u) {
                    int pkt_ns = opus_packet_get_nb_samples(g_pkt_buf, (opus_int32)plen, 48000);
                    if (pkt_ns > 0 && (uint32_t)pkt_ns <= max_frames) {
                        direct  = 1;
                        pcm_dst = (opus_int16 *)(void *)out_lr;
                        pcm_cap = (int)max_frames;
                    }
                }

                uint32_t t0 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;
                int n;
#if defined(__riscv) && !defined(PMOD_HOST_TEST)
                if (is_celt_only && g_prev_celt_only) {
                    char *saved_gs = global_stack;
                    char *saved_sp = scratch_ptr;
                    global_stack = (char *)0x30000000u;
                    scratch_ptr  = (char *)0x30000000u;
                    n = opus_decode_bram_sp(g_dec, g_pkt_buf, (opus_int32)plen,
                                            pcm_dst, pcm_cap, 0);
                    global_stack = saved_gs;
                    scratch_ptr  = saved_sp;
                } else {
                    n = opus_decode(g_dec, g_pkt_buf, (opus_int32)plen,
                                    pcm_dst, pcm_cap, 0);
                }
#else
                n = opus_decode(g_dec, g_pkt_buf, (opus_int32)plen,
                                pcm_dst, pcm_cap, 0);
#endif
                uint32_t t1 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;
                g_prev_celt_only = is_celt_only;
                if (n <= 0)
                    continue;

                if (g_frames_seen > 0u) {
                    g_dec_us     += (t1 - t0);
                    g_dec_frames += (uint32_t)n;
                    if (!g_cpu_logged && g_dec_frames >= 9600u) {
                        g_cpu_logged = 1;
                        opus_log_cpu_pct(g_dec_us, g_dec_frames);
                    }
                }
                g_frames_seen++;

                uint32_t emit;
                if (direct) {
                    emit = (uint32_t)n;
                } else {
                    uint32_t off = 0u;
                    uint32_t nf  = (uint32_t)n;
                    if (g_pre_skip > 0u) {
                        if (nf <= (uint32_t)g_pre_skip) {
                            g_pre_skip = (uint16_t)(g_pre_skip - nf);
                            continue;
                        }
                        off        = g_pre_skip;
                        g_pre_skip = 0u;
                    }
                    emit = emit_pcm_frames(out_lr, max_frames, off, nf);
                }
                int at_eof = (eos && g_page_eos && !g_page_have && g_pcm_pend_len == 0u && pos == in_len);
                fill_codec_info(info_out, pos, at_eof);
                return (int)emit;
            }
        }

        if (eos && g_page_eos && !g_page_have && pos == in_len) {
            fill_codec_info(info_out, pos, 1);
            return 0;
        }
    }
}

static const pmod_codec_ops_t g_opus_codec = {
    .name      = "Opus",
    .probe     = opus_cb_probe,
    .ops_size  = (uint32_t)sizeof(pmod_codec_ops_t),
    .flags     = PMOD_CODEC_F_STREAMING | PMOD_CODEC_F_MONO_OPT,
    .exts      = "opus",
    .fourccs   = "OpusHead,opus,Opus",
    .min_probe = 40u,
    .init      = opus_cb_init,
    .decode    = opus_cb_decode,
    .reset     = opus_cb_reset
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER || !api->register_codec)
        return -1;
    g_api = api;
    if (opus_cb_init(48000u, 16u, 2u) != 0)
        return -2;
    if (api->register_codec(&g_opus_codec) != 0)
        return -3;
    if (api->log_puts)
        api->log_puts("OPUS_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    opus_cb_reset();
    g_api = 0;
}
