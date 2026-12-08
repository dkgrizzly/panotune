// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Streaming HTTP/1.1 Transfer-Encoding: chunked Helper

#ifndef HTTP_CHUNK_H
#define HTTP_CHUNK_H

#include <stdint.h>

typedef void (*http_chunk_sink_fn)(const uint8_t *data, uint32_t len, void *ctx);

typedef struct {
    int      enabled;
    int      state;    /* 0=size, 1=data, 2=post-crlf, 3=done */
    int      ext;
    int      has_hex;
    int      done;
    uint32_t val;
    uint32_t rem;
} http_chunk_dec_t;

static inline char http_chk_lowc(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline int http_chk_ci_starts(const char *s, const char *pfx)
{
    while (*pfx) {
        if (http_chk_lowc(*s++) != http_chk_lowc(*pfx++))
            return 0;
    }
    return 1;
}

static inline int http_chk_ci_contains(const char *hay, uint32_t hay_len, const char *ndl)
{
    if (!*ndl)
        return 1;
    uint32_t nlen = 0u;
    while (ndl[nlen])
        nlen++;
    for (uint32_t i = 0u; i + nlen <= hay_len; i++) {
        if (http_chk_ci_starts(hay + i, ndl))
            return 1;
    }
    return 0;
}

static inline int http_hdr_has_chunked(const char *hdr, uint32_t end)
{
    uint32_t line_start = 0u;
    for (uint32_t i = 0u; i <= end; i++) {
        if (i == end || hdr[i] == '\n') {
            uint32_t line_len = i - line_start;
            if (line_len >= 18u && http_chk_ci_starts(hdr + line_start, "transfer-encoding:") &&
                http_chk_ci_contains(hdr + line_start + 18u, line_len - 18u, "chunked")) {
                return 1;
            }
            line_start = i + 1u;
        }
    }
    return 0;
}

static inline void http_chunk_reset(http_chunk_dec_t *d, int enabled)
{
    d->enabled = enabled ? 1 : 0;
    d->state   = 0;
    d->ext     = 0;
    d->has_hex = 0;
    d->done    = 0;
    d->val     = 0u;
    d->rem     = 0u;
}

static inline void http_chunk_feed(http_chunk_dec_t *d, const uint8_t *buf, uint32_t len,
                                   http_chunk_sink_fn sink, void *ctx)
{
    if (!d->enabled) {
        if (len > 0u)
            sink(buf, len, ctx);
        return;
    }
    uint32_t i = 0u;
    while (i < len && !d->done) {
        if (d->state == 0) {
            uint8_t c = buf[i++];
            if (!d->ext) {
                if (c >= '0' && c <= '9') {
                    d->val = (d->val << 4) | (uint32_t)(c - '0');
                    d->has_hex = 1;
                } else if (c >= 'a' && c <= 'f') {
                    d->val = (d->val << 4) | (uint32_t)(10 + c - 'a');
                    d->has_hex = 1;
                } else if (c >= 'A' && c <= 'F') {
                    d->val = (d->val << 4) | (uint32_t)(10 + c - 'A');
                    d->has_hex = 1;
                } else if (c != '\r') {
                    d->ext = 1;
                }
            }
            if (c == '\n') {
                if (d->has_hex) {
                    if (d->val == 0u) {
                        d->state = 3;
                        d->done  = 1;
                    } else {
                        d->rem   = d->val;
                        d->state = 1;
                    }
                }
                d->val     = 0u;
                d->ext     = 0;
                d->has_hex = 0;
            }
        } else if (d->state == 1) {
            uint32_t take = (len - i < d->rem) ? (len - i) : d->rem;
            if (take > 0u) {
                sink(buf + i, take, ctx);
                i      += take;
                d->rem -= take;
            }
            if (d->rem == 0u)
                d->state = 2;
        } else if (d->state == 2) {
            uint8_t c = buf[i++];
            if (c == '\n') {
                d->state   = 0;
                d->val     = 0u;
                d->ext     = 0;
                d->has_hex = 0;
            }
        } else {
            break;
        }
    }
}

#endif
