// SPDX-License-Identifier: GPL-3.0-or-later
// Freestanding Platform Shims for mbedTLS 3.6 inside PanoTune tls.pmod

#include "pmod_loader.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include "psa/crypto.h"
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <time.h>

static const pmod_kernel_api_t *g_capi = 0;

// =============================================================================
// 2 MB Coalescing Free-List Heap inside LPDDR tls_scratch
// =============================================================================
#define TLS_HEAP_MAGIC 0x544C5348u

typedef struct tls_hblk {
    uint32_t       magic;
    uint32_t       size; /* payload size excluding header */
    uint8_t        free;
    uint8_t        pad[3];
    struct tls_hblk *next;
} tls_hblk_t;

static tls_hblk_t *g_heap_head = 0;

static void tls_heap_init(void *base, uint32_t total_size)
{
    if (!base || total_size < 4096u) {
        g_heap_head = 0;
        return;
    }
    uintptr_t a = ((uintptr_t)base + 15u) & ~(uintptr_t)15u;
    uint32_t  adj = (uint32_t)(a - (uintptr_t)base);
    if (adj + sizeof(tls_hblk_t) + 64u >= total_size) {
        g_heap_head = 0;
        return;
    }
    tls_hblk_t *h = (tls_hblk_t *)a;
    h->magic = TLS_HEAP_MAGIC;
    h->size  = total_size - adj - (uint32_t)sizeof(tls_hblk_t);
    h->free  = 1u;
    h->next  = 0;
    g_heap_head = h;
}

static void *tls_calloc(size_t n, size_t size)
{
    if (!g_heap_head || n == 0u || size == 0u)
        return 0;
    if (n > ((size_t)0xFFFFFFFFu / size))
        return 0;
    uint32_t req = (uint32_t)(n * size);
    req = (req + 15u) & ~15u;
    if (req == 0u) req = 16u;

    for (tls_hblk_t *b = g_heap_head; b; b = b->next) {
        if (!b->free || b->size < req)
            continue;
        if (b->size >= req + (uint32_t)sizeof(tls_hblk_t) + 32u) {
            tls_hblk_t *nb = (tls_hblk_t *)((uint8_t *)(b + 1) + req);
            nb->magic = TLS_HEAP_MAGIC;
            nb->size  = b->size - req - (uint32_t)sizeof(tls_hblk_t);
            nb->free  = 1u;
            nb->next  = b->next;
            b->size   = req;
            b->next   = nb;
        }
        b->free = 0u;
        uint32_t *pw = (uint32_t *)(b + 1);
        for (uint32_t i = 0u; i < (b->size >> 2); i++)
            pw[i] = 0u;
        return pw;
    }
    return 0;
}

static void tls_free(void *ptr)
{
    if (!ptr || !g_heap_head)
        return;
    tls_hblk_t *b = ((tls_hblk_t *)ptr) - 1;
    if (b->magic != TLS_HEAP_MAGIC)
        return;
    b->free = 1u;
    tls_hblk_t *cur = g_heap_head;
    while (cur && cur->next) {
        if (cur->free && cur->next->free &&
            (uint8_t *)(cur + 1) + cur->size == (uint8_t *)cur->next) {
            cur->size += (uint32_t)sizeof(tls_hblk_t) + cur->next->size;
            cur->next  = cur->next->next;
        } else {
            cur = cur->next;
        }
    }
}

// =============================================================================
// Entropy & PSA External RNG
// =============================================================================
static uint32_t g_rng_seed[8];
static uint32_t g_rng_ctr = 0u;

static void mix_entropy(void)
{
    uint32_t t32 = (g_capi && g_capi->time_us) ? g_capi->time_us() : 0xA5A55A5Au;
    uint64_t t64 = (g_capi && g_capi->time_us64) ? g_capi->time_us64() : (uint64_t)t32;
    uint32_t ms  = (g_capi && g_capi->net_now_ms) ? g_capi->net_now_ms() : 0u;
    uint8_t  mac[6] = {0, 0, 0, 0, 0, 0};
    if (g_capi && g_capi->net_get_mac)
        g_capi->net_get_mac(mac);

    uint32_t blk[16];
    for (int i = 0; i < 8; i++)
        blk[i] = g_rng_seed[i];
    blk[8]  = t32 ^ ++g_rng_ctr;
    blk[9]  = (uint32_t)(t64 & 0xFFFFFFFFu);
    blk[10] = (uint32_t)(t64 >> 32);
    blk[11] = ms;
    blk[12] = ((uint32_t)mac[0] << 24) | ((uint32_t)mac[1] << 16) | ((uint32_t)mac[2] << 8) | mac[3];
    blk[13] = ((uint32_t)mac[4] << 8) | mac[5];
    blk[14] = (uint32_t)(uintptr_t)&t32;
    blk[15] = g_rng_ctr * 0x9E3779B9u;

    uint8_t dig[32];
    if (mbedtls_sha256((const uint8_t *)blk, sizeof(blk), dig, 0) == 0) {
        for (int i = 0; i < 8; i++) {
            int o = i * 4;
            g_rng_seed[i] = ((uint32_t)dig[o] << 24) | ((uint32_t)dig[o + 1] << 16) |
                            ((uint32_t)dig[o + 2] << 8) | dig[o + 3];
        }
    }
}

psa_status_t mbedtls_psa_external_get_random(mbedtls_psa_external_random_context_t *context,
                                             uint8_t *output, size_t output_size,
                                             size_t *output_length)
{
    (void)context;
    if (!output_length || (!output && output_size > 0u))
        return PSA_ERROR_INVALID_ARGUMENT;
    size_t pos = 0u;
    while (pos < output_size) {
        mix_entropy();
        uint8_t tmp[32];
        for (int i = 0; i < 8; i++) {
            uint32_t w = g_rng_seed[i];
            tmp[i * 4 + 0] = (uint8_t)(w >> 24);
            tmp[i * 4 + 1] = (uint8_t)(w >> 16);
            tmp[i * 4 + 2] = (uint8_t)(w >> 8);
            tmp[i * 4 + 3] = (uint8_t)(w & 0xFFu);
        }
        size_t take = output_size - pos;
        if (take > 32u) take = 32u;
        for (size_t i = 0u; i < take; i++)
            output[pos + i] = tmp[i];
        pos += take;
    }
    *output_length = output_size;
    return PSA_SUCCESS;
}

// =============================================================================
// Platform Time, Constant-Shift gmtime_r, Zeroize, Exit, Formatted Output
// =============================================================================
static mbedtls_time_t tls_time_fn(mbedtls_time_t *t)
{
    uint64_t utc = 0ull;
    if (g_capi &&
        g_capi->api_size >= (uint32_t)(offsetof(pmod_kernel_api_t, clock_now_utc) + sizeof(g_capi->clock_now_utc)) &&
        g_capi->clock_now_utc) {
        utc = g_capi->clock_now_utc();
    }
    mbedtls_time_t res = (mbedtls_time_t)utc;
    if (t) *t = res;
    return res;
}

mbedtls_ms_time_t mbedtls_ms_time(void)
{
    if (g_capi && g_capi->net_now_ms)
        return (mbedtls_ms_time_t)g_capi->net_now_ms();
    if (g_capi && g_capi->time_us)
        return (mbedtls_ms_time_t)(g_capi->time_us() / 1000u);
    return 0;
}

static void u64_div_86400(uint64_t n, uint32_t *days_out, uint32_t *rem_out)
{
    uint64_t q = 0ull, r = 0ull;
    for (int i = 0; i < 64; i++) {
        r = (r << 1) | ((n >> 63) & 1ull);
        n <<= 1;
        q <<= 1;
        if (r >= 86400ull) {
            r -= 86400ull;
            q |= 1ull;
        }
    }
    *days_out = (uint32_t)q;
    *rem_out  = (uint32_t)r;
}

struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt, struct tm *tm_buf)
{
    if (!tt || !tm_buf || *tt < 0)
        return 0;
    uint32_t z_u = 0u, rem = 0u;
    u64_div_86400((uint64_t)(*tt), &z_u, &rem);
    uint32_t hr = rem / 3600u; rem %= 3600u;
    uint32_t mn = rem / 60u;
    uint32_t sc = rem % 60u;

    int32_t z   = (int32_t)z_u + 719468;
    int32_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint32_t doe = (uint32_t)(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int32_t  y   = (int32_t)yoe + era * 400;
    uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    uint32_t mp  = (5u * doy + 2u) / 153u;
    uint32_t d   = doy - (153u * mp + 2u) / 5u + 1u;
    uint32_t m   = (mp < 10u) ? (mp + 3u) : (mp - 9u);
    y += (m <= 2u) ? 1 : 0;

    tm_buf->tm_sec   = (int)sc;
    tm_buf->tm_min   = (int)mn;
    tm_buf->tm_hour  = (int)hr;
    tm_buf->tm_mday  = (int)d;
    tm_buf->tm_mon   = (int)(m - 1u);
    tm_buf->tm_year  = (int)(y - 1900);
    tm_buf->tm_wday  = (int)((z_u + 4u) % 7u);
    tm_buf->tm_yday  = (int)doy;
    tm_buf->tm_isdst = 0;
    return tm_buf;
}

void mbedtls_platform_zeroize(void *buf, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)buf;
    if (!p) return;
    while (len--)
        *p++ = 0u;
}

static void tls_exit_fn(int status)
{
    (void)status;
}

static void fmt_putc(char *buf, size_t cap, size_t *pos, char c)
{
    if (buf && *pos + 1u < cap)
        buf[*pos] = c;
    (*pos)++;
}

static void fmt_uint(char *buf, size_t cap, size_t *pos, uint32_t val, uint32_t base,
                     int upper, int width, int zpad)
{
    char tmp[16];
    int n = 0;
    const char *digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        tmp[n++] = digs[val % base];
        val /= base;
    } while (val > 0u && n < (int)sizeof(tmp));
    while (n < width) {
        fmt_putc(buf, cap, pos, zpad ? '0' : ' ');
        width--;
    }
    while (n > 0)
        fmt_putc(buf, cap, pos, tmp[--n]);
}

static int tls_vsnprintf_fn(char *buf, size_t size, const char *fmt, va_list ap)
{
    size_t pos = 0u;
    if (buf && size > 0u)
        buf[0] = 0;
    for (const char *p = fmt; p && *p; p++) {
        if (*p != '%') {
            fmt_putc(buf, size, &pos, *p);
            continue;
        }
        p++;
        int zpad = 0, width = 0, is_long = 0;
        if (*p == '0') { zpad = 1; p++; }
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            p++;
        }
        if (*p == 'l' || *p == 'z') {
            is_long = 1;
            p++;
            if (*p == 'l') p++;
        }
        char sp = *p;
        if (!sp) break;
        if (sp == '%') {
            fmt_putc(buf, size, &pos, '%');
        } else if (sp == 'c') {
            fmt_putc(buf, size, &pos, (char)va_arg(ap, int));
        } else if (sp == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) fmt_putc(buf, size, &pos, *s++);
        } else if (sp == 'd' || sp == 'i') {
            int32_t v = is_long ? (int32_t)va_arg(ap, long) : (int32_t)va_arg(ap, int);
            uint32_t uv = (v < 0) ? (uint32_t)(-v) : (uint32_t)v;
            if (v < 0) {
                fmt_putc(buf, size, &pos, '-');
                if (width > 0) width--;
            }
            fmt_uint(buf, size, &pos, uv, 10u, 0, width, zpad);
        } else if (sp == 'u') {
            uint32_t v = is_long ? (uint32_t)va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
            fmt_uint(buf, size, &pos, v, 10u, 0, width, zpad);
        } else if (sp == 'x' || sp == 'X' || sp == 'p') {
            uint32_t v = (sp == 'p') ? (uint32_t)(uintptr_t)va_arg(ap, void *)
                       : (is_long ? (uint32_t)va_arg(ap, unsigned long) : va_arg(ap, unsigned int));
            fmt_uint(buf, size, &pos, v, 16u, (sp == 'X'), width, zpad);
        } else {
            fmt_putc(buf, size, &pos, sp);
        }
    }
    if (buf && size > 0u)
        buf[(pos < size) ? pos : (size - 1u)] = 0;
    return (int)pos;
}

static int tls_snprintf_fn(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = tls_vsnprintf_fn(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

void tls_compat_init(const pmod_kernel_api_t *api)
{
    g_capi = api;
    void *heap = 0;
    uint32_t heap_sz = 0u;
    if (api &&
        api->api_size >= (uint32_t)(offsetof(pmod_kernel_api_t, tls_scratch_size) + sizeof(api->tls_scratch_size))) {
        heap    = api->tls_scratch;
        heap_sz = api->tls_scratch_size;
    }
    tls_heap_init(heap, heap_sz);
    (void)mbedtls_platform_set_calloc_free(tls_calloc, tls_free);
    (void)mbedtls_platform_set_snprintf(tls_snprintf_fn);
    (void)mbedtls_platform_set_vsnprintf(tls_vsnprintf_fn);
    (void)mbedtls_platform_set_time(tls_time_fn);
    (void)mbedtls_platform_set_exit(tls_exit_fn);
    for (int i = 0; i < 8; i++)
        g_rng_seed[i] = 0x243F6A88u ^ (uint32_t)(i * 0x01010101u);
    mix_entropy();
}

#ifndef PMOD_HOST_TEST
int errno = 0;

size_t strlen(const char *s)
{
    size_t n = 0u;
    while (s && s[n]) n++;
    return n;
}

size_t strnlen(const char *s, size_t maxlen)
{
    size_t n = 0u;
    while (s && n < maxlen && s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        if (a[i] != b[i])
            return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
        if (a[i] == 0)
            return 0;
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    if (!s) return 0;
    char ch = (char)c;
    while (*s) {
        if (*s == ch) return (char *)s;
        s++;
    }
    return (ch == 0) ? (char *)s : 0;
}

char *strstr(const char *hay, const char *ndl)
{
    if (!hay || !ndl) return 0;
    if (!*ndl) return (char *)hay;
    size_t nl = strlen(ndl);
    for (; *hay; hay++) {
        if (strncmp(hay, ndl, nl) == 0)
            return (char *)hay;
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = (const uint8_t *)s;
    uint8_t ch = (uint8_t)c;
    for (size_t i = 0u; i < n; i++) {
        if (p[i] == ch)
            return (void *)(p + i);
    }
    return 0;
}

char *strncpy(char *dst, const char *src, size_t n)
{
    size_t i = 0u;
    for (; i < n && src && src[i]; i++)
        dst[i] = src[i];
    for (; i < n; i++)
        dst[i] = 0;
    return dst;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = tls_vsnprintf_fn(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    return tls_vsnprintf_fn(buf, size, fmt, ap);
}

int __clzsi2(unsigned int x)
{
    if (x == 0u) return 32;
    int n = 0;
    if ((x & 0xFFFF0000u) == 0u) { n += 16; x <<= 16; }
    if ((x & 0xFF000000u) == 0u) { n += 8;  x <<= 8; }
    if ((x & 0xF0000000u) == 0u) { n += 4;  x <<= 4; }
    if ((x & 0xC0000000u) == 0u) { n += 2;  x <<= 2; }
    if ((x & 0x80000000u) == 0u) { n += 1; }
    return n;
}

int __ctzsi2(unsigned int x)
{
    if (x == 0u) return 32;
    int n = 0;
    if ((x & 0x0000FFFFu) == 0u) { n += 16; x >>= 16; }
    if ((x & 0x000000FFu) == 0u) { n += 8;  x >>= 8; }
    if ((x & 0x0000000Fu) == 0u) { n += 4;  x >>= 4; }
    if ((x & 0x00000003u) == 0u) { n += 2;  x >>= 2; }
    if ((x & 0x00000001u) == 0u) { n += 1; }
    return n;
}

uint64_t __udivdi3(uint64_t n, uint64_t d)
{
    if (d == 0ull) return 0ull;
    uint64_t q = 0ull, r = 0ull;
    for (int i = 0; i < 64; i++) {
        r = (r << 1) | ((n >> 63) & 1ull);
        n <<= 1;
        q <<= 1;
        if (r >= d) {
            r -= d;
            q |= 1ull;
        }
    }
    return q;
}
#endif
