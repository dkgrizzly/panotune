// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune HTTP / Icecast / Shoutcast / M3U / PLS Streaming Client

#include "proto_http_stream.h"

#ifndef NET_HOST_TEST
#include "net_stack.h"
#include "stream_engine.h"
#endif

static char lowc(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int ci_starts(const char *s, const char *pfx)
{
    while (*pfx) {
        if (lowc(*s++) != lowc(*pfx++))
            return 0;
    }
    return 1;
}

static int ci_contains(const char *hay, const char *ndl)
{
    if (!*ndl) return 1;
    for (; *hay; hay++) {
        if (ci_starts(hay, ndl))
            return 1;
    }
    return 0;
}

static void scopy(char *dst, uint32_t max_len, const char *src)
{
    uint32_t i = 0u;
    while (src[i] && i + 1u < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

int proto_http_parse_url(const char *url, http_url_t *out)
{
    if (!url || !out || !ci_starts(url, "http://"))
        return -1;
    const char *p = url + 7;
    uint32_t h = 0u;
    while (*p && *p != ':' && *p != '/' && h + 1u < sizeof(out->host))
        out->host[h++] = *p++;
    out->host[h] = 0;
    if (h == 0u)
        return -1;

    out->port = 80u;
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
        scopy(out->path, sizeof(out->path), p);
    } else {
        out->path[0] = '/';
        out->path[1] = 0;
    }
    return 0;
}

int proto_http_extract_playlist_url(const char *text, uint32_t len, char *url_out, uint32_t max_out)
{
    if (!text || !url_out || max_out == 0u)
        return -1;
    uint32_t i = 0u;
    while (i < len) {
        // Read one line
        uint32_t start = i;
        while (i < len && text[i] != '\n' && text[i] != '\r') i++;
        uint32_t end = i;
        while (i < len && (text[i] == '\n' || text[i] == '\r')) i++;
        while (start < end && (text[start] == ' ' || text[start] == '\t')) start++;
        while (end > start && (text[end - 1u] == ' ' || text[end - 1u] == '\t')) end--;
        if (start >= end || text[start] == '#')
            continue;

        const char *line = text + start;
        uint32_t llen    = end - start;
        if (llen > 7u && ci_starts(line, "File") && ci_contains(line, "http://")) {
            // PLS File1=http://...
            uint32_t eq = 0u;
            while (eq < llen && line[eq] != '=') eq++;
            if (eq + 8u < llen && ci_starts(line + eq + 1u, "http://")) {
                uint32_t cpy = llen - (eq + 1u);
                if (cpy >= max_out) cpy = max_out - 1u;
                for (uint32_t k = 0u; k < cpy; k++) url_out[k] = line[eq + 1u + k];
                url_out[cpy] = 0;
                return 0;
            }
        } else if (llen > 7u && ci_starts(line, "http://")) {
            uint32_t cpy = (llen < max_out) ? llen : (max_out - 1u);
            for (uint32_t k = 0u; k < cpy; k++) url_out[k] = line[k];
            url_out[cpy] = 0;
            return 0;
        }
    }
    return -1;
}

#ifndef NET_HOST_TEST

typedef enum {
    HSTR_IDLE = 0,
    HSTR_CONNECTING,
    HSTR_RECV_HDR,
    HSTR_PLAYLIST,
    HSTR_STREAMING
} hstr_state_t;

static hstr_state_t g_hs      = HSTR_IDLE;
static int          g_sock    = -1;
static http_url_t   g_url_cur;
static char         g_url_str[192];
static uint8_t      g_hops    = 0u;
static char         g_hdr[2048];
static uint32_t     g_hdr_len = 0u;
static uint32_t     g_metaint = 0u;
static uint32_t     g_icy_cnt = 0u;
static int          g_in_meta = 0;
static uint16_t     g_meta_rem = 0u;
static char         g_meta_buf[4096];
static uint32_t     g_meta_pos = 0u;
static int          g_is_plist = 0;
static char         g_pl_buf[2048];
static uint32_t     g_pl_len   = 0u;
static uint32_t     g_start_ms = 0u;

static void parse_icy_metadata(const char *meta, uint32_t len)
{
    for (uint32_t i = 0u; i + 13u <= len; i++) {
        if (ci_starts(meta + i, "StreamTitle='")) {
            uint32_t s = i + 13u;
            char title[128];
            uint32_t o = 0u;
            while (s < len && o + 1u < sizeof(title)) {
                if (meta[s] == '\'' && (s + 1u >= len || meta[s + 1u] == ';'))
                    break;
                title[o++] = meta[s++];
            }
            title[o] = 0;
            if (o > 0u)
                stream_set_title(title);
            return;
        }
    }
}

static void feed_audio_with_icy(const uint8_t *buf, uint32_t len)
{
    if (g_metaint == 0u) {
        (void)stream_push_bytes(buf, len);
        return;
    }
    uint32_t i = 0u;
    while (i < len) {
        if (!g_in_meta) {
            uint32_t until_meta = g_metaint - g_icy_cnt;
            uint32_t take = (len - i < until_meta) ? (len - i) : until_meta;
            if (take > 0u) {
                (void)stream_push_bytes(buf + i, take);
                g_icy_cnt += take;
                i += take;
            }
            if (g_icy_cnt >= g_metaint && i < len) {
                g_in_meta  = 1;
                g_meta_rem = (uint8_t)(buf[i++] * 16u);
                g_meta_pos = 0u;
                g_icy_cnt  = 0u;
                if (g_meta_rem == 0u)
                    g_in_meta = 0;
            }
        } else {
            while (i < len && g_meta_rem > 0u) {
                if (g_meta_pos + 1u < sizeof(g_meta_buf))
                    g_meta_buf[g_meta_pos++] = (char)buf[i];
                i++;
                g_meta_rem--;
            }
            if (g_meta_rem == 0u) {
                g_meta_buf[g_meta_pos] = 0;
                parse_icy_metadata(g_meta_buf, g_meta_pos);
                g_in_meta = 0;
            }
        }
    }
}

static int start_url_internal(const char *url, uint8_t hops)
{
    if (g_sock >= 0) {
        net_tcp_close(g_sock);
        g_sock = -1;
    }
    if (hops > 3u || proto_http_parse_url(url, &g_url_cur) != 0)
        return -1;

    uint32_t ip = 0u;
    if (net_dns_resolve(g_url_cur.host, &ip, 2500u) != 0)
        return -1;

    scopy(g_url_str, sizeof(g_url_str), url);
    g_hops     = hops;
    g_hdr_len  = 0u;
    g_metaint  = 0u;
    g_icy_cnt  = 0u;
    g_in_meta  = 0;
    g_meta_rem = 0u;
    g_is_plist = ci_contains(g_url_cur.path, ".m3u") || ci_contains(g_url_cur.path, ".pls");
    g_pl_len   = 0u;
    g_start_ms = net_now_ms();

    if (hops == 0u)
        stream_reset("http", url);

    g_sock = net_tcp_connect(ip, g_url_cur.port);
    if (g_sock < 0)
        return -1;
    g_hs = HSTR_CONNECTING;
    return 0;
}

int proto_http_start(const char *url)
{
    return start_url_internal(url, 0u);
}

void proto_http_stop(void)
{
    if (g_sock >= 0) {
        net_tcp_close(g_sock);
        g_sock = -1;
    }
    g_hs = HSTR_IDLE;
}

int proto_http_is_active(void)
{
    return g_hs != HSTR_IDLE;
}

static void send_http_get(void)
{
    char req[384];
    uint32_t p = 0u;
    const char *a = "GET ";
    while (*a) req[p++] = *a++;
    a = g_url_cur.path;
    while (*a && p + 64u < sizeof(req)) req[p++] = *a++;
    a = " HTTP/1.0\r\nHost: ";
    while (*a) req[p++] = *a++;
    a = g_url_cur.host;
    while (*a && p + 64u < sizeof(req)) req[p++] = *a++;
    if (g_url_cur.port != 80u && p + 8u < sizeof(req)) {
        req[p++] = ':';
        char pt[8];
        int pn = 0;
        uint16_t pv = g_url_cur.port;
        while (pv > 0u) {
            pt[pn++] = (char)('0' + (pv % 10u));
            pv /= 10u;
        }
        while (pn > 0) req[p++] = pt[--pn];
    }
    a = "\r\nUser-Agent: PanoTune/1.0\r\nIcy-MetaData: 1\r\nConnection: close\r\n\r\n";
    while (*a && p < sizeof(req)) req[p++] = *a++;
    (void)net_tcp_send(g_sock, req, p);
}

static uint32_t parse_dec_u32(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    uint32_t v = 0u;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        s++;
    }
    return v;
}

void proto_http_poll(void)
{
    if (g_hs == HSTR_IDLE || g_sock < 0)
        return;
    tcp_state_t ts = net_tcp_state(g_sock);
    if (ts == TCP_CLOSED) {
        if (g_hs == HSTR_PLAYLIST && g_pl_len > 0u) {
            char next_u[192];
            if (proto_http_extract_playlist_url(g_pl_buf, g_pl_len, next_u, sizeof(next_u)) == 0) {
                if (start_url_internal(next_u, (uint8_t)(g_hops + 1u)) == 0)
                    return;
            }
        }
        stream_set_eos();
        g_hs   = HSTR_IDLE;
        g_sock = -1;
        return;
    }

    if (g_hs == HSTR_CONNECTING) {
        if (ts == TCP_ESTABLISHED || ts == TCP_CLOSE_WAIT) {
            send_http_get();
            g_hs = HSTR_RECV_HDR;
        }
        return;
    }

    if (g_hs == HSTR_RECV_HDR) {
        while (g_hdr_len + 1u < sizeof(g_hdr) && net_tcp_avail(g_sock) > 0u) {
            int n = net_tcp_recv(g_sock, g_hdr + g_hdr_len, sizeof(g_hdr) - 1u - g_hdr_len);
            if (n <= 0) break;
            g_hdr_len += (uint32_t)n;
            g_hdr[g_hdr_len] = 0;
        }
        uint32_t end = 0u;
        for (uint32_t i = 0u; i + 3u < g_hdr_len; i++) {
            if (g_hdr[i] == '\r' && g_hdr[i + 1u] == '\n' &&
                g_hdr[i + 2u] == '\r' && g_hdr[i + 3u] == '\n') {
                end = i + 4u;
                break;
            }
        }
        if (end == 0u) {
            if (ts == TCP_CLOSE_WAIT)
                proto_http_stop();
            return;
        }

        // Parse status code & Icecast / Location / Content-Type headers
        int is_redir = 0;
        char loc[192];
        loc[0] = 0;
        const char *p = g_hdr;
        while (*p && *p != ' ') p++;
        uint32_t status = parse_dec_u32(p);
        if (status == 301u || status == 302u || status == 303u || status == 307u)
            is_redir = 1;

        for (uint32_t i = 0u; i < end; i++) {
            if (g_hdr[i] == '\n') {
                const char *ln = &g_hdr[i + 1u];
                if (ci_starts(ln, "icy-metaint:")) {
                    g_metaint = parse_dec_u32(ln + 12);
                } else if (ci_starts(ln, "icy-name:")) {
                    const char *v = ln + 9;
                    while (*v == ' ') v++;
                    char name[128];
                    uint32_t k = 0u;
                    while (v[k] && v[k] != '\r' && v[k] != '\n' && k + 1u < sizeof(name)) {
                        name[k] = v[k];
                        k++;
                    }
                    name[k] = 0;
                    if (k > 0u) stream_set_title(name);
                } else if (ci_starts(ln, "content-type:")) {
                    if (ci_contains(ln, "mpegurl") || ci_contains(ln, "scpls"))
                        g_is_plist = 1;
                } else if (ci_starts(ln, "location:")) {
                    const char *v = ln + 9;
                    while (*v == ' ') v++;
                    uint32_t k = 0u;
                    while (v[k] && v[k] != '\r' && v[k] != '\n' && k + 1u < sizeof(loc)) {
                        loc[k] = v[k];
                        k++;
                    }
                    loc[k] = 0;
                }
            }
        }

        if (is_redir && loc[0]) {
            (void)start_url_internal(loc, (uint8_t)(g_hops + 1u));
            return;
        }

        uint32_t rem = g_hdr_len - end;
        if (g_is_plist) {
            g_hs = HSTR_PLAYLIST;
            if (rem > 0u) {
                uint32_t cpy = (rem < sizeof(g_pl_buf) - 1u) ? rem : (sizeof(g_pl_buf) - 1u);
                for (uint32_t k = 0u; k < cpy; k++) g_pl_buf[k] = g_hdr[end + k];
                g_pl_len = cpy;
                g_pl_buf[g_pl_len] = 0;
            }
        } else {
            g_hs = HSTR_STREAMING;
            if (rem > 0u)
                feed_audio_with_icy((const uint8_t *)(g_hdr + end), rem);
        }
        return;
    }

    if (g_hs == HSTR_PLAYLIST) {
        while (g_pl_len + 1u < sizeof(g_pl_buf) && net_tcp_avail(g_sock) > 0u) {
            int n = net_tcp_recv(g_sock, g_pl_buf + g_pl_len, sizeof(g_pl_buf) - 1u - g_pl_len);
            if (n <= 0) break;
            g_pl_len += (uint32_t)n;
            g_pl_buf[g_pl_len] = 0;
        }
        char next_u[192];
        if (proto_http_extract_playlist_url(g_pl_buf, g_pl_len, next_u, sizeof(next_u)) == 0) {
            (void)start_url_internal(next_u, (uint8_t)(g_hops + 1u));
            return;
        }
        if (ts == TCP_CLOSE_WAIT)
            proto_http_stop();
        return;
    }

    if (g_hs == HSTR_STREAMING) {
        uint8_t chunk[2048];
        while (stream_in_free() > 4096u && net_tcp_avail(g_sock) > 0u) {
            uint32_t sp   = stream_in_free();
            uint32_t want = (sp < sizeof(chunk)) ? sp : sizeof(chunk);
            int n = net_tcp_recv(g_sock, chunk, want);
            if (n <= 0) break;
            feed_audio_with_icy(chunk, (uint32_t)n);
        }
        if (ts == TCP_CLOSE_WAIT && net_tcp_avail(g_sock) == 0u) {
            stream_set_eos();
            net_tcp_close(g_sock);
            g_sock = -1;
            g_hs   = HSTR_IDLE;
        }
    }
}
#endif
