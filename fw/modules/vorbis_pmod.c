// SPDX-License-Identifier: GPL-3.0-or-later
// Loadable Fixed-Point Ogg Vorbis Codec Plugin (vorbis.pmod, M13 / REQ-AUD-007)
// Wraps BSD-3-Clause Xiph Tremor (lowmem) decoder-only subset in fw/third_party/tremor/.

#define PANOTUNE_PMOD 1

#include <stddef.h>
#include <stdint.h>

#include "pmod_loader.h"
#include "ivorbiscodec.h"
#include "codec_internal.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN vorbis_pmod_init
#define PMOD_EXIT_FN vorbis_pmod_exit
#include <string.h>
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

/* Partition within 8 MB codec_scratch arena (all aligned 16 B) */
#define VORBIS_HEAP_ARENA_SIZE   (1024u * 1024u)
#define VORBIS_PAGE_BUF_CAP      65536u
#define VORBIS_PKT_BUF_CAP       32768u
#define VORBIS_MAX_PCM_FRAMES    4096u
#define VORBIS_PCM_BUF_BYTES     (VORBIS_MAX_PCM_FRAMES * 2u * 2u)

#ifndef PMOD_HOST_TEST
typedef uint32_t __attribute__((may_alias)) vorbis_u32_alias_t;

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u) {
        vorbis_u32_alias_t *dw = (vorbis_u32_alias_t *)(void *)d;
        const vorbis_u32_alias_t *sw = (const vorbis_u32_alias_t *)(const void *)s;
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
            vorbis_u32_alias_t *dw = (vorbis_u32_alias_t *)(void *)d;
            const vorbis_u32_alias_t *sw = (const vorbis_u32_alias_t *)(const void *)s;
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
            vorbis_u32_alias_t *dw = (vorbis_u32_alias_t *)(void *)(d + tail);
            const vorbis_u32_alias_t *sw = (const vorbis_u32_alias_t *)(const void *)(s + tail);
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
        vorbis_u32_alias_t *dw = (vorbis_u32_alias_t *)(void *)d;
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

size_t strlen(const char *s)
{
    size_t n = 0u;
    while (s && s[n])
        n++;
    return n;
}

char *strcpy(char *dst, const char *src)
{
    size_t i = 0u;
    while (src && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
    return dst;
}

char *strcat(char *dst, const char *src)
{
    size_t d = strlen(dst);
    size_t i = 0u;
    while (src && src[i]) {
        dst[d + i] = src[i];
        i++;
    }
    dst[d + i] = 0;
    return dst;
}
#endif

typedef struct vb_blk {
    uint32_t size; /* payload size in bytes (multiple of 8) */
    uint8_t  used;
    uint8_t  magic;
    uint16_t pad;
} vb_blk_t;

#define VB_BLK_MAGIC 0x56u

static const pmod_kernel_api_t *g_api = 0;

static uint8_t     *g_heap_buf      = 0;
static uint8_t     *g_page_buf      = 0;
static uint8_t     *g_pkt_buf       = 0;
static int16_t     *g_pcm_buf       = 0;

static vorbis_info      g_vi;
static vorbis_comment   g_vc;
static vorbis_dsp_state *g_vd       = 0;
static int              g_dec_inited = 0;

static uint32_t     g_page_nseg     = 0u;
static uint32_t     g_page_seg      = 0u;
static uint32_t     g_page_body_off = 0u;
static int          g_page_have     = 0;
static int          g_page_eos      = 0;
static int          g_page_bos      = 0;

static uint32_t     g_pkt_len       = 0u;
static int          g_pkt_skipping  = 0;
static int          g_pkt_too_big   = 0;
static uint32_t     g_pkt_seq       = 0u;

static int          g_ogg_stage     = 0; /* 0=ident, 1=comment, 2=setup, 3=audio */
static uint8_t      g_ch            = 2u;
static uint32_t     g_sr            = 44100u;
static uint32_t     g_pcm_pend_off  = 0u;
static uint32_t     g_pcm_pend_len  = 0u;
static char         g_title[64];

static uint32_t     g_dec_us        = 0u;
static uint32_t     g_dec_frames    = 0u;
static uint32_t     g_frames_seen   = 0u;
static int          g_cpu_logged    = 0;

static void vb_heap_reset(void)
{
    if (!g_heap_buf)
        return;
    vb_blk_t *hdr = (vb_blk_t *)(void *)g_heap_buf;
    hdr->size  = VORBIS_HEAP_ARENA_SIZE - (uint32_t)sizeof(vb_blk_t);
    hdr->used  = 0u;
    hdr->magic = VB_BLK_MAGIC;
    hdr->pad   = 0u;
}

void *vorbis_pmod_malloc(size_t size)
{
    if (!g_heap_buf)
        return 0;
    if (size == 0u)
        size = 8u;
    uint32_t need = (uint32_t)((size + 7u) & ~7u);
    uint8_t *cur = g_heap_buf;
    uint8_t *end = g_heap_buf + VORBIS_HEAP_ARENA_SIZE;
    while (cur + sizeof(vb_blk_t) <= end) {
        vb_blk_t *b = (vb_blk_t *)(void *)cur;
        if (b->magic != VB_BLK_MAGIC)
            return 0;
        if (!b->used && b->size >= need) {
            uint32_t rem = b->size - need;
            if (rem >= sizeof(vb_blk_t) + 16u) {
                vb_blk_t *nxt = (vb_blk_t *)(void *)(cur + sizeof(vb_blk_t) + need);
                nxt->size  = rem - (uint32_t)sizeof(vb_blk_t);
                nxt->used  = 0u;
                nxt->magic = VB_BLK_MAGIC;
                nxt->pad   = 0u;
                b->size    = need;
            }
            b->used = 1u;
            return cur + sizeof(vb_blk_t);
        }
        cur += sizeof(vb_blk_t) + b->size;
    }
    return 0;
}

void *vorbis_pmod_calloc(size_t nmemb, size_t size)
{
    size_t tot = nmemb * size;
    void *p = vorbis_pmod_malloc(tot);
    if (p && tot > 0u)
        memset(p, 0, tot);
    return p;
}

void vorbis_pmod_free(void *ptr)
{
    if (!ptr || !g_heap_buf)
        return;
    uint8_t *p = (uint8_t *)ptr;
    if (p < g_heap_buf + sizeof(vb_blk_t) || p >= g_heap_buf + VORBIS_HEAP_ARENA_SIZE)
        return;
    vb_blk_t *b = (vb_blk_t *)(void *)(p - sizeof(vb_blk_t));
    if (b->magic != VB_BLK_MAGIC)
        return;
    b->used = 0u;

    /* Forward & backward coalesce so setup/mergesort temps never fragment heap */
    uint8_t *end = g_heap_buf + VORBIS_HEAP_ARENA_SIZE;
    uint8_t *cur = g_heap_buf;
    while (cur + sizeof(vb_blk_t) <= end) {
        vb_blk_t *c = (vb_blk_t *)(void *)cur;
        if (c->magic != VB_BLK_MAGIC)
            break;
        uint8_t *nxtp = cur + sizeof(vb_blk_t) + c->size;
        if (!c->used && nxtp + sizeof(vb_blk_t) <= end) {
            vb_blk_t *nxt = (vb_blk_t *)(void *)nxtp;
            if (nxt->magic == VB_BLK_MAGIC && !nxt->used) {
                c->size += (uint32_t)sizeof(vb_blk_t) + nxt->size;
                continue;
            }
        }
        cur = nxtp;
    }
}

void *vorbis_pmod_realloc(void *ptr, size_t size)
{
    if (!ptr)
        return vorbis_pmod_malloc(size);
    if (size == 0u) {
        vorbis_pmod_free(ptr);
        return 0;
    }
    vb_blk_t *b = (vb_blk_t *)(void *)((uint8_t *)ptr - sizeof(vb_blk_t));
    if (b->magic != VB_BLK_MAGIC)
        return 0;
    if (b->size >= size)
        return ptr;
    void *np = vorbis_pmod_malloc(size);
    if (!np)
        return 0;
    memcpy(np, ptr, b->size);
    vorbis_pmod_free(ptr);
    return np;
}

static inline uint32_t vb_rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static char vb_up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static int vb_ci_prefix(const uint8_t *s, uint32_t slen, const char *pfx)
{
    uint32_t i = 0u;
    while (pfx[i]) {
        if (i >= slen || vb_up((char)s[i]) != vb_up(pfx[i]))
            return 0;
        i++;
    }
    return 1;
}

static void vb_copy_str(char *dst, uint32_t cap, const char *src)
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

static void vorbis_log_cpu_pct(uint32_t dec_us, uint32_t frames, uint32_t sr)
{
    if (!g_api || !g_api->log_puts || frames == 0u || sr < 1000u)
        return;
    uint32_t cpu_x10 = (dec_us * (sr / 100u)) / (frames * 10u);
    char msg[32];
    uint32_t whole = cpu_x10 / 10u;
    uint32_t frac  = cpu_x10 % 10u;
    uint32_t p = 0u;
    const char *pfx = "VORBIS CPU=";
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

static void parse_vorbis_comments(const uint8_t *pkt, uint32_t plen)
{
    if (plen < 15u || memcmp(pkt, "\x03vorbis", 7u) != 0)
        return;
    uint32_t p = 7u;
    uint32_t vlen = vb_rd32le(pkt + p);
    p += 4u;
    if (vlen > plen - p)
        return;
    p += vlen;
    if (p + 4u > plen)
        return;
    uint32_t cnt = vb_rd32le(pkt + p);
    p += 4u;

    char artist[32];
    char title[36];
    artist[0] = 0;
    title[0]  = 0;

    for (uint32_t c = 0u; c < cnt && p + 4u <= plen; c++) {
        uint32_t clen = vb_rd32le(pkt + p);
        p += 4u;
        if (clen > plen - p)
            break;
        const uint8_t *kv = pkt + p;
        if (vb_ci_prefix(kv, clen, "TITLE=")) {
            uint32_t voff = 6u;
            uint32_t n = clen - voff;
            if (n >= sizeof(title)) n = sizeof(title) - 1u;
            for (uint32_t i = 0u; i < n; i++) title[i] = (char)kv[voff + i];
            title[n] = 0;
        } else if (vb_ci_prefix(kv, clen, "ARTIST=")) {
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
        vb_copy_str(g_title, sizeof(g_title), title);
    }
}

static void vorbis_teardown_stream(void)
{
    if (g_vd) {
        vorbis_dsp_destroy(g_vd);
        g_vd = 0;
    }
    if (g_dec_inited) {
        vorbis_comment_clear(&g_vc);
        vorbis_info_clear(&g_vi);
        g_dec_inited = 0;
    }
    vb_heap_reset();
}

static void vorbis_cb_reset(void)
{
    vorbis_teardown_stream();
    g_page_nseg     = 0u;
    g_page_seg      = 0u;
    g_page_body_off = 0u;
    g_page_have     = 0;
    g_page_eos      = 0;
    g_page_bos      = 0;
    g_pkt_len       = 0u;
    g_pkt_skipping  = 0;
    g_pkt_too_big   = 0;
    g_pkt_seq       = 0u;
    g_ogg_stage     = 0;
    g_ch            = 2u;
    g_sr            = 44100u;
    g_pcm_pend_off  = 0u;
    g_pcm_pend_len  = 0u;
    g_title[0]      = 0;
    g_dec_us        = 0u;
    g_dec_frames    = 0u;
    g_frames_seen   = 0u;
    g_cpu_logged    = 0;
}

static int vorbis_cb_probe(const uint8_t *hdr, uint32_t len)
{
    if (!hdr || len < 35u)
        return 0;
    if (hdr[0] != 'O' || hdr[1] != 'g' || hdr[2] != 'g' || hdr[3] != 'S' || hdr[4] != 0u)
        return 0;
    uint32_t nseg = hdr[26];
    uint32_t pay_off = 27u + nseg;
    if (pay_off + 7u > len)
        return 0;
    return (memcmp(hdr + pay_off, "\x01vorbis", 7u) == 0) ? 2 : 0;
}

static int vorbis_cb_init(uint32_t sample_rate_hint, uint8_t bits_hint, uint8_t ch_hint)
{
    (void)sample_rate_hint;
    (void)bits_hint;
    (void)ch_hint;
    if (!g_api || !g_api->codec_scratch ||
        g_api->codec_scratch_size < (VORBIS_HEAP_ARENA_SIZE + VORBIS_PAGE_BUF_CAP +
                                     VORBIS_PKT_BUF_CAP + VORBIS_PCM_BUF_BYTES + 256u))
        return -1;
    uintptr_t base = ((uintptr_t)g_api->codec_scratch + 15u) & ~(uintptr_t)15u;
    g_heap_buf = (uint8_t *)base; base += VORBIS_HEAP_ARENA_SIZE;
    g_page_buf = (uint8_t *)base; base += VORBIS_PAGE_BUF_CAP;
    g_pkt_buf  = (uint8_t *)base; base += VORBIS_PKT_BUF_CAP;
    g_pcm_buf  = (int16_t *)base;
    g_vd         = 0;
    g_dec_inited = 0;
    vorbis_cb_reset();
    return 0;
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
    } else {
        const uint32_t *src32 = (const uint32_t *)(const void *)(g_pcm_buf + off * 2u);
        for (uint32_t i = 0u; i < emit; i++)
            out_lr[i] = src32[i];
    }
    g_pcm_pend_off = off + emit;
    g_pcm_pend_len = avail - emit;
    return emit;
}

static int vorbis_want_mono(void)
{
    return (g_api &&
            g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_get_mono_mode) +
                                          sizeof(g_api->stream_get_mono_mode)) &&
            g_api->stream_get_mono_mode && g_api->stream_get_mono_mode()) ? 1 : 0;
}

static void fill_codec_info(pmod_codec_info_t *info, uint32_t consumed, int is_eof)
{
    info->consumed       = consumed;
    info->sample_rate    = g_sr;
    info->channels       = g_ch;
    info->bits           = 16u;
    info->max_blk_frames = 2048u;
    info->is_eof         = (uint8_t)(is_eof ? 1u : 0u);
    info->is_mono_out    = (uint8_t)((g_ch == 1u || (g_vd && g_vd->mono_downmix)) ? 1u : 0u);
    if (g_title[0])
        vb_copy_str(info->title, sizeof(info->title), g_title);
}

static __attribute__((noinline, used)) int vorbis_decode_pkt_inner(
    vorbis_dsp_state *vd, ogg_packet *op, int16_t *pcm, int max_cap)
{
    if (vorbis_dsp_synthesis(vd, op, 1) != 0)
        return 0;
    int total = 0;
    int n;
    while (total < max_cap && (n = vorbis_dsp_pcmout(vd, pcm + total * vd->vi->channels, max_cap - total)) > 0) {
        vorbis_dsp_read(vd, n);
        total += n;
    }
    return total;
}

#if defined(__riscv) && !defined(PMOD_HOST_TEST)
static __attribute__((naked)) int vorbis_decode_pkt_bram_sp(
    vorbis_dsp_state *vd __attribute__((unused)),
    ogg_packet *op __attribute__((unused)),
    int16_t *pcm __attribute__((unused)),
    int max_cap __attribute__((unused)))
{
    __asm__ volatile (
        "addi sp, sp, -16\n\t"
        "sw   ra, 12(sp)\n\t"
        "sw   s0, 8(sp)\n\t"
        "mv   s0, sp\n\t"
        "lui  sp, 0x30004\n\t"
        "call vorbis_decode_pkt_inner\n\t"
        "mv   sp, s0\n\t"
        "lw   s0, 8(sp)\n\t"
        "lw   ra, 12(sp)\n\t"
        "addi sp, sp, 16\n\t"
        "ret\n\t"
    );
}
#endif

static int vorbis_handle_header_pkt(uint8_t *pkt, uint32_t plen, int b_o_s)
{
    if (b_o_s && g_ogg_stage == 3) {
        vorbis_teardown_stream();
        g_ogg_stage   = 0;
        g_pkt_seq     = 0u;
        g_frames_seen = 0u;
    }
    if (g_ogg_stage == 0) {
        if (plen < 7u || memcmp(pkt, "\x01vorbis", 7u) != 0)
            return -1;
        vorbis_teardown_stream();
        vorbis_info_init(&g_vi);
        vorbis_comment_init(&g_vc);
        g_dec_inited = 1;
        ogg_buffer    ob  = { pkt, (long)plen, 1, {0} };
        ogg_reference ref = { &ob, 0, (long)plen, 0 };
        ogg_packet    op  = { &ref, (long)plen, 1, 0, 0, 0 };
        if (vorbis_dsp_headerin(&g_vi, &g_vc, &op) != 0)
            return -2;
        if (g_vi.channels < 1 || g_vi.channels > 2 || g_vi.rate < 8000 || g_vi.rate > 96000)
            return -3;
        g_ch  = (uint8_t)g_vi.channels;
        g_sr  = (uint32_t)g_vi.rate;
        g_pkt_seq = 1u;
        g_ogg_stage = 1;
        return 0;
    }
    if (g_ogg_stage == 1) {
        if (plen < 7u || memcmp(pkt, "\x03vorbis", 7u) != 0)
            return -1;
        parse_vorbis_comments(pkt, plen);
        /* Feed minimal canonical comment header so oversized 300 KB art tags never exhaust heap */
        static uint8_t min_vc[16] = {
            0x03u, 'v', 'o', 'r', 'b', 'i', 's',
            0x00u, 0x00u, 0x00u, 0x00u,
            0x00u, 0x00u, 0x00u, 0x00u, 0x01u
        };
        ogg_buffer    ob  = { min_vc, (long)sizeof(min_vc), 1, {0} };
        ogg_reference ref = { &ob, 0, (long)sizeof(min_vc), 0 };
        ogg_packet    op  = { &ref, (long)sizeof(min_vc), 0, 0, 0, 1 };
        if (vorbis_dsp_headerin(&g_vi, &g_vc, &op) != 0)
            return -2;
        g_pkt_seq   = 2u;
        g_ogg_stage = 2;
        return 0;
    }
    if (g_ogg_stage == 2) {
        if (plen < 7u || memcmp(pkt, "\x05vorbis", 7u) != 0)
            return -1;
        ogg_buffer    ob  = { pkt, (long)plen, 1, {0} };
        ogg_reference ref = { &ob, 0, (long)plen, 0 };
        ogg_packet    op  = { &ref, (long)plen, 0, 0, 0, 2 };
        if (vorbis_dsp_headerin(&g_vi, &g_vc, &op) != 0)
            return -2;
        vorbis_comment_clear(&g_vc);
        g_vd = vorbis_dsp_create(&g_vi);
        if (!g_vd)
            return -4;
        g_pkt_seq   = 3u;
        g_ogg_stage = 3;
        return 0;
    }
    return 0;
}

static int vorbis_cb_decode(const uint8_t *in, uint32_t in_len, int eos,
                            uint32_t *out_lr, uint32_t max_frames,
                            pmod_codec_info_t *info_out)
{
    if (!out_lr || !info_out || !g_page_buf || !g_pkt_buf || !g_pcm_buf)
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
            if (page_len > VORBIS_PAGE_BUF_CAP) {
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
            g_page_bos      = (p[5] & 0x02u) ? 1 : 0;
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
                if (g_pkt_len + seg_len <= VORBIS_PKT_BUF_CAP) {
                    if (seg_len > 0u)
                        memcpy(g_pkt_buf + g_pkt_len, seg_ptr, seg_len);
                    g_pkt_len += seg_len;
                } else {
                    /* Preserve partial VorbisComment up to 32 KB when skipping 300 KB embedded cover art */
                    uint32_t room = VORBIS_PKT_BUF_CAP - g_pkt_len;
                    if (room > 0u) {
                        memcpy(g_pkt_buf + g_pkt_len, seg_ptr, room);
                        g_pkt_len += room;
                    }
                    g_pkt_skipping = 1;
                    if (!(g_pkt_len >= 7u && memcmp(g_pkt_buf, "\x03vorbis", 7u) == 0))
                        g_pkt_too_big = 1;
                }
            }

            if (g_page_seg >= g_page_nseg)
                g_page_have = 0;

            if (seg_len == 255u)
                continue;

            uint32_t plen = g_pkt_len;
            int too_big = g_pkt_too_big;
            int is_bos  = g_page_bos;
            g_page_bos     = 0;
            g_pkt_len      = 0u;
            g_pkt_skipping = 0;
            g_pkt_too_big  = 0;

            if (too_big || plen == 0u)
                continue;

            if (g_ogg_stage < 3 || (is_bos && plen >= 7u && memcmp(g_pkt_buf, "\x01vorbis", 7u) == 0)) {
                if (vorbis_handle_header_pkt(g_pkt_buf, plen, is_bos) != 0)
                    continue;
                if (g_api && g_api->net_poll_rx)
                    g_api->net_poll_rx();
                continue;
            }

            if (!g_vd)
                continue;

            int want_mono = (g_ch == 2u && vorbis_want_mono()) ? 1 : 0;
            if (g_vd->mono_downmix && !want_mono) {
                codec_setup_info *ci = (codec_setup_info *)g_vi.codec_setup;
                if (ci && g_vd->mdctright && g_vd->mdctright[1])
                    memset(g_vd->mdctright[1], 0, (size_t)(ci->blocksizes[1] >> 2) * sizeof(ogg_int32_t));
            }
            g_vd->mono_downmix = want_mono;

            ogg_buffer    ob  = { g_pkt_buf, (long)plen, 1, {0} };
            ogg_reference ref = { &ob, 0, (long)plen, 0 };
            ogg_packet    op  = { &ref, (long)plen, 0, 0, -1, (ogg_int64_t)g_pkt_seq++ };

            int direct = 0;
            int16_t *pcm_dst = g_pcm_buf;
            int pcm_cap = (int)VORBIS_MAX_PCM_FRAMES;
            if (g_ch == 2u && !want_mono && max_frames >= 2048u) {
                direct  = 1;
                pcm_dst = (int16_t *)(void *)out_lr;
                pcm_cap = (int)max_frames;
            }

            uint32_t t0 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;
#if defined(__riscv) && !defined(PMOD_HOST_TEST)
            int n = vorbis_decode_pkt_bram_sp(g_vd, &op, pcm_dst, pcm_cap);
#else
            int n = vorbis_decode_pkt_inner(g_vd, &op, pcm_dst, pcm_cap);
#endif
            uint32_t t1 = (g_api && g_api->time_us) ? g_api->time_us() : 0u;

            if (g_api && g_api->net_poll_rx)
                g_api->net_poll_rx();

            if (n <= 0)
                continue;

            if (g_frames_seen > 0u) {
                g_dec_us     += (t1 - t0);
                g_dec_frames += (uint32_t)n;
                if (!g_cpu_logged && g_dec_frames >= (g_sr / 4u)) {
                    g_cpu_logged = 1;
                    vorbis_log_cpu_pct(g_dec_us, g_dec_frames, g_sr);
                }
            }
            g_frames_seen++;

            uint32_t emit = direct ? (uint32_t)n : emit_pcm_frames(out_lr, max_frames, 0u, (uint32_t)n);
            int at_eof = (eos && g_page_eos && !g_page_have && g_pcm_pend_len == 0u && pos == in_len);
            fill_codec_info(info_out, pos, at_eof);
            return (int)emit;
        }

        if (eos && g_page_eos && !g_page_have && pos == in_len) {
            fill_codec_info(info_out, pos, 1);
            return 0;
        }
    }
}

static const pmod_codec_ops_t g_vorbis_codec = {
    .name      = "Vorbis",
    .probe     = vorbis_cb_probe,
    .ops_size  = (uint32_t)sizeof(pmod_codec_ops_t),
    .flags     = PMOD_CODEC_F_STREAMING | PMOD_CODEC_F_MONO_OPT,
    .exts      = "ogg,oga",
    .fourccs   = "vorbis,ogg,oga",
    .min_probe = 64u,
    .init      = vorbis_cb_init,
    .decode    = vorbis_cb_decode,
    .reset     = vorbis_cb_reset
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER || !api->register_codec)
        return -1;
    g_api = api;
    if (vorbis_cb_init(44100u, 16u, 2u) != 0)
        return -2;
    if (api->register_codec(&g_vorbis_codec) != 0)
        return -3;
    if (api->log_puts)
        api->log_puts("VORBIS_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    vorbis_cb_reset();
    g_api = 0;
}
