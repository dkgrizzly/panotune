// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Cooperative HTTP/HTTPS Client (M18 / M19 OTA Ready)

#include "https_client.h"
#include "net_stack.h"
#include "http_chunk.h"

typedef struct {
    uint8_t  is_tls;
    char     host[96];
    uint16_t port;
    char     path[1536];
} hc_url_t;

typedef struct {
    uint8_t        *buf;
    uint32_t        cap;
    uint32_t        len;
    uint32_t        total;
    uint32_t        crc;
    https_sink_cb_t cb;
    void           *user;
    int             cb_err;
} hc_sink_ctx_t;

static void hc_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0u; i < n; i++) b[i] = 0u;
}

static void hc_scpy(char *dst, uint32_t cap, const char *src)
{
    if (!dst || cap == 0u) return;
    if (!src) src = "";
    uint32_t i = 0u;
    while (src[i] && i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static uint32_t hc_crc32_step(uint32_t crc, const uint8_t *data, uint32_t len)
{
    uint32_t c = ~crc;
    for (uint32_t i = 0u; i < len; i++) {
        c ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++)
            c = (c >> 1) ^ (0xEDB88320u & -(c & 1u));
    }
    return ~c;
}

static void hc_sink_cb(const uint8_t *data, uint32_t len, void *user)
{
    hc_sink_ctx_t *sc = (hc_sink_ctx_t *)user;
    if (!sc || len == 0u || sc->cb_err != 0)
        return;
    sc->crc = hc_crc32_step(sc->crc, data, len);
    if (sc->cb) {
        if (sc->cb(data, len, sc->user) != 0) {
            sc->cb_err = 1;
            return;
        }
    } else if (sc->buf && sc->len < sc->cap) {
        uint32_t take = sc->cap - sc->len;
        if (take > len)
            take = len;
        for (uint32_t i = 0u; i < take; i++)
            sc->buf[sc->len + i] = data[i];
        sc->len += take;
    }
    sc->total += len;
}

static int hc_parse_url(const char *url, const hc_url_t *base, hc_url_t *out)
{
    if (!url || !url[0] || !out)
        return -1;
    if (url[0] == '/' && base && base->host[0]) {
        *out = *base;
        hc_scpy(out->path, sizeof(out->path), url);
        return 0;
    }
    const char *p = 0;
    if (http_chk_ci_starts(url, "https://")) {
        out->is_tls = 1u;
        out->port   = 443u;
        p = url + 8;
    } else if (http_chk_ci_starts(url, "http://")) {
        out->is_tls = 0u;
        out->port   = 80u;
        p = url + 7;
    } else {
        return -1;
    }
    uint32_t h = 0u;
    while (*p && *p != ':' && *p != '/' && h + 1u < sizeof(out->host))
        out->host[h++] = *p++;
    out->host[h] = 0;
    if (h == 0u || (*p && *p != ':' && *p != '/'))
        return -1;
    if (*p == ':') {
        p++;
        uint32_t port = 0u;
        while (*p >= '0' && *p <= '9') {
            port = port * 10u + (uint32_t)(*p - '0');
            p++;
        }
        if (port == 0u || port > 65535u)
            return -1;
        out->port = (uint16_t)port;
    }
    if (*p == '/') {
        hc_scpy(out->path, sizeof(out->path), p);
    } else {
        out->path[0] = '/';
        out->path[1] = 0;
    }
    return 0;
}

static uint32_t hc_parse_u32(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    uint32_t v = 0u;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        s++;
    }
    return v;
}

static uint32_t hc_append(char *dst, uint32_t p, uint32_t cap, const char *s)
{
    while (*s && p + 1u < cap)
        dst[p++] = *s++;
    dst[p] = 0;
    return p;
}

static int hc_fetch_internal(const pmod_mgr_t *mgr, const char *url,
                             uint8_t *out_buf, uint32_t out_cap,
                             https_sink_cb_t cb, void *user,
                             uint32_t timeout_ms, void (*yield_fn)(void),
                             https_fetch_res_t *res_out)
{
    https_fetch_res_t res;
    hc_zero(&res, sizeof(res));
    if (timeout_ms == 0u)
        timeout_ms = 15000u;

    static hc_url_t cur;
    static hc_url_t parsed;
    static char cur_url[1536];
    static char req[1792];
    static char hdr_line[1600];
    static uint8_t rx_tmp[2048];
    static char loc[1536];

    hc_zero(&cur, sizeof(cur));
    if (hc_parse_url(url, 0, &cur) != 0) {
        res.err_code = -1;
        hc_scpy(res.error, sizeof(res.error), "bad_url");
        if (res_out) *res_out = res;
        return -1;
    }

    hc_scpy(cur_url, sizeof(cur_url), url);

    for (int hop = 0; hop < 6; hop++) {
        uint32_t deadline = net_now_ms() + timeout_ms;
        if (hc_parse_url(cur_url, (hop > 0) ? &cur : 0, &parsed) != 0) {
            res.err_code = -2;
            hc_scpy(res.error, sizeof(res.error), "bad_redirect");
            if (res_out) *res_out = res;
            return -2;
        }
        cur = parsed;

        if (cur.is_tls && !pmod_has_tls(mgr)) {
            res.err_code = -3;
            hc_scpy(res.error, sizeof(res.error), "tls_not_loaded");
            if (res_out) *res_out = res;
            return -3;
        }

        uint32_t ip = 0u;
        if (net_dns_resolve(cur.host, &ip, 3000u) != 0) {
            res.err_code = -4;
            hc_scpy(res.error, sizeof(res.error), "dns_failed");
            if (res_out) *res_out = res;
            return -4;
        }

        int handle = cur.is_tls ? pmod_tls_connect(mgr, ip, cur.port, cur.host)
                                : net_tcp_connect(ip, cur.port);
        if (handle < 0) {
            res.err_code = -5;
            hc_scpy(res.error, sizeof(res.error), "connect_failed");
            if (res_out) *res_out = res;
            return -5;
        }

        res.used_tls = cur.is_tls;
        int ready = 0;
        while ((int32_t)(net_now_ms() - deadline) < 0) {
            net_poll();
            if (yield_fn)
                yield_fn();
            if (cur.is_tls) {
                int hrc = pmod_tls_poll_handshake(mgr, handle);
                if (hrc == 0) {
                    ready = 1;
                    break;
                }
                if (hrc < 0) {
                    res.err_code = hrc;
                    hc_scpy(res.error, sizeof(res.error), "tls_handshake_failed");
                    pmod_tls_close(mgr, handle);
                    if (res_out) *res_out = res;
                    return -6;
                }
            } else {
                tcp_state_t ts = net_tcp_state(handle);
                if (ts == TCP_ESTABLISHED || ts == TCP_CLOSE_WAIT) {
                    ready = 1;
                    break;
                }
                if (ts == TCP_CLOSED) {
                    res.err_code = -7;
                    hc_scpy(res.error, sizeof(res.error), "tcp_closed");
                    if (res_out) *res_out = res;
                    return -7;
                }
            }
        }
        if (!ready) {
            if (cur.is_tls) pmod_tls_close(mgr, handle);
            else            net_tcp_close(handle);
            res.err_code = -8;
            hc_scpy(res.error, sizeof(res.error), "handshake_timeout");
            if (res_out) *res_out = res;
            return -8;
        }

        uint32_t rp = 0u;
        rp = hc_append(req, rp, sizeof(req), "GET ");
        rp = hc_append(req, rp, sizeof(req), cur.path);
        rp = hc_append(req, rp, sizeof(req), " HTTP/1.1\r\nHost: ");
        rp = hc_append(req, rp, sizeof(req), cur.host);
        if ((cur.is_tls && cur.port != 443u) || (!cur.is_tls && cur.port != 80u)) {
            char ps[8];
            int pn = 0;
            uint16_t pv = cur.port;
            while (pv > 0u) {
                ps[pn++] = (char)('0' + (pv % 10u));
                pv /= 10u;
            }
            if (rp + 1u < sizeof(req)) req[rp++] = ':';
            while (pn > 0 && rp + 1u < sizeof(req)) req[rp++] = ps[--pn];
            req[rp] = 0;
        }
        rp = hc_append(req, rp, sizeof(req), "\r\nUser-Agent: PanoTune/1.0\r\nAccept: */*\r\nConnection: close\r\n\r\n");

        uint32_t sent = 0u;
        while (sent < rp && (int32_t)(net_now_ms() - deadline) < 0) {
            int sw = cur.is_tls ? pmod_tls_send(mgr, handle, req + sent, rp - sent)
                                : net_tcp_send(handle, req + sent, rp - sent);
            if (sw > 0)
                sent += (uint32_t)sw;
            else if (sw < 0)
                break;
            net_poll();
            if (yield_fn)
                yield_fn();
        }
        if (sent != rp) {
            if (cur.is_tls) pmod_tls_close(mgr, handle);
            else            net_tcp_close(handle);
            res.err_code = -9;
            hc_scpy(res.error, sizeof(res.error), "send_failed");
            if (res_out) *res_out = res;
            return -9;
        }

        uint32_t line_len = 0u, rem_off = 0u, rem_len = 0u, content_len = 0u;
        int line_trunc = 0, first_line = 1, hdr_done = 0, eof = 0, has_cl = 0, is_chunked = 0;
        res.http_status = 0;
        loc[0] = 0;

        while (!hdr_done && (int32_t)(net_now_ms() - deadline) < 0) {
            net_poll();
            if (yield_fn)
                yield_fn();
            int n = cur.is_tls ? pmod_tls_recv(mgr, handle, rx_tmp, sizeof(rx_tmp))
                               : net_tcp_recv(handle, rx_tmp, sizeof(rx_tmp));
            if (n > 0) {
                deadline = net_now_ms() + timeout_ms;
                for (uint32_t i = 0u; i < (uint32_t)n; i++) {
                    char ch = (char)rx_tmp[i];
                    if (ch == '\r')
                        continue;
                    if (ch == '\n') {
                        hdr_line[line_len] = 0;
                        if (line_len == 0u && !line_trunc) {
                            hdr_done = 1;
                            rem_off = i + 1u;
                            rem_len = (uint32_t)n - rem_off;
                            break;
                        }
                        if (first_line) {
                            const char *sp = hdr_line;
                            while (*sp && *sp != ' ') sp++;
                            res.http_status = (int)hc_parse_u32(sp);
                            first_line = 0;
                        } else if (!line_trunc) {
                            if (http_chk_ci_starts(hdr_line, "content-length:")) {
                                content_len = hc_parse_u32(hdr_line + 15);
                                has_cl = 1;
                            } else if (http_chk_ci_starts(hdr_line, "location:")) {
                                const char *v = hdr_line + 9;
                                while (*v == ' ' || *v == '\t') v++;
                                uint32_t k = 0u;
                                while (v[k] && k + 1u < sizeof(loc)) {
                                    loc[k] = v[k];
                                    k++;
                                }
                                loc[k] = 0;
                            } else if (http_chk_ci_starts(hdr_line, "transfer-encoding:") &&
                                       http_chk_ci_contains(hdr_line + 18, line_len - 18u, "chunked")) {
                                is_chunked = 1;
                            }
                        }
                        line_len = 0u;
                        line_trunc = 0;
                    } else if (line_len + 1u < sizeof(hdr_line)) {
                        hdr_line[line_len++] = ch;
                    } else {
                        line_trunc = 1;
                    }
                }
            } else if (n < 0) {
                eof = 1;
                break;
            } else if (!cur.is_tls && net_tcp_state(handle) == TCP_CLOSE_WAIT && net_tcp_avail(handle) == 0u) {
                eof = 1;
                break;
            } else if (!cur.is_tls && net_tcp_state(handle) == TCP_CLOSED) {
                eof = 1;
                break;
            }
        }
        if (!hdr_done) {
            if (cur.is_tls) pmod_tls_close(mgr, handle);
            else            net_tcp_close(handle);
            res.err_code = eof ? -10 : -11;
            hc_scpy(res.error, sizeof(res.error), eof ? "bad_http_hdr" : "hdr_timeout");
            if (res_out) *res_out = res;
            return res.err_code;
        }

        if ((res.http_status == 301 || res.http_status == 302 || res.http_status == 303 ||
             res.http_status == 307 || res.http_status == 308) && loc[0]) {
            if (cur.is_tls) pmod_tls_close(mgr, handle);
            else            net_tcp_close(handle);
            hc_scpy(cur_url, sizeof(cur_url), loc);
            continue;
        }

        http_chunk_dec_t chk;
        http_chunk_reset(&chk, is_chunked);
        hc_sink_ctx_t sink = {
            .buf = out_buf, .cap = out_cap, .len = 0u, .total = 0u, .crc = 0u,
            .cb = (res.http_status >= 200 && res.http_status < 300) ? cb : 0,
            .user = user, .cb_err = 0
        };
        if (rem_len > 0u)
            http_chunk_feed(&chk, rx_tmp + rem_off, rem_len, hc_sink_cb, &sink);

        while (!chk.done && !sink.cb_err && (!has_cl || sink.total < content_len) &&
               (int32_t)(net_now_ms() - deadline) < 0) {
            net_poll();
            if (yield_fn)
                yield_fn();
            int n = cur.is_tls ? pmod_tls_recv(mgr, handle, rx_tmp, sizeof(rx_tmp))
                               : net_tcp_recv(handle, rx_tmp, sizeof(rx_tmp));
            if (n > 0) {
                http_chunk_feed(&chk, rx_tmp, (uint32_t)n, hc_sink_cb, &sink);
                deadline = net_now_ms() + timeout_ms;
            } else if (n < 0) {
                break;
            } else if (!cur.is_tls && net_tcp_state(handle) == TCP_CLOSE_WAIT && net_tcp_avail(handle) == 0u) {
                break;
            } else if (!cur.is_tls && net_tcp_state(handle) == TCP_CLOSED) {
                break;
            }
        }

        if (cur.is_tls) {
            pmod_tls_stats_t ts;
            pmod_tls_get_stats(mgr, &ts);
            hc_scpy(res.cipher, sizeof(res.cipher), ts.last_cipher);
            pmod_tls_close(mgr, handle);
        } else {
            net_tcp_close(handle);
        }

        res.bytes_received = sink.total;
        res.content_length = has_cl ? content_len : sink.total;
        res.crc32          = sink.crc;
        if (sink.cb_err) {
            res.err_code = -15;
            hc_scpy(res.error, sizeof(res.error), "sink_err");
            if (res_out) *res_out = res;
            return -15;
        }
        if (has_cl && sink.total < content_len) {
            res.err_code = -14;
            hc_scpy(res.error, sizeof(res.error), "truncated");
            if (res_out) *res_out = res;
            return -14;
        }
        res.ok = (res.http_status >= 200 && res.http_status < 300) ? 1 : 0;
        if (!res.ok) {
            res.err_code = -12;
            hc_scpy(res.error, sizeof(res.error), "http_status_err");
        }
        if (res_out) *res_out = res;
        return res.ok ? 0 : -12;
    }

    res.err_code = -13;
    hc_scpy(res.error, sizeof(res.error), "too_many_redirects");
    if (res_out) *res_out = res;
    return -13;
}

int https_fetch_stream(const pmod_mgr_t *mgr, const char *url,
                       https_sink_cb_t cb, void *user,
                       uint32_t timeout_ms, void (*yield_fn)(void),
                       https_fetch_res_t *res_out)
{
    return hc_fetch_internal(mgr, url, 0, 0u, cb, user, timeout_ms, yield_fn, res_out);
}

int https_fetch_url(const pmod_mgr_t *mgr, const char *url,
                    uint8_t *out_buf, uint32_t out_cap,
                    uint32_t timeout_ms, void (*yield_fn)(void),
                    https_fetch_res_t *res_out)
{
    return hc_fetch_internal(mgr, url, out_buf, out_cap, 0, 0, timeout_ms, yield_fn, res_out);
}
