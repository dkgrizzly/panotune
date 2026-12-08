// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune HTTP/1.0 REST + Server-Sent Events (SSE) & Gzipped Web UI Server

#include "http_server.h"
#include "net_stack.h"

typedef enum {
    HCONN_FREE = 0,
    HCONN_RECV_HDR,
    HCONN_RECV_BODY,
    HCONN_SSE
} hconn_state_t;

typedef struct {
    hconn_state_t state;
    int           sock;
    uint8_t       hdr[HTTP_HDR_BUF_SIZE];
    uint32_t      hdr_len;
    uint32_t      hdr_end;
    uint32_t      content_len;
    uint32_t      body_got;
    char          method[8];
    char          path[64];
    char          query[96];
    uint32_t      next_sse_ms;
    uint32_t      start_ms;
} http_conn_t;

static http_app_ops_t g_ops;
static http_conn_t    g_conns[HTTP_MAX_CONNS];
static int            g_body_owner = -1;
static uint8_t       *g_body_buf   = 0;

#ifdef NET_HOST_TEST
static uint8_t g_host_http_body[65536];
#define HTTP_STAGING_LIMIT 65536u
#else
#define HTTP_STAGING_LIMIT HTTP_MAX_BODY_SIZE
#endif

static uint32_t s_len(const char *s)
{
    uint32_t n = 0u;
    while (s[n]) n++;
    return n;
}

static int s_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) { a++; b++; }
    return (*a == 0 && *b == 0);
}

static char lowc(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int mem_ci_starts(const char *s, const char *pfx)
{
    while (*pfx) {
        if (lowc(*s++) != lowc(*pfx++))
            return 0;
    }
    return 1;
}

static uint32_t append_str(char *dst, uint32_t pos, uint32_t max, const char *s)
{
    while (*s && pos + 1u < max)
        dst[pos++] = *s++;
    dst[pos] = 0;
    return pos;
}

static uint32_t append_u32(char *dst, uint32_t pos, uint32_t max, uint32_t v)
{
    char tmp[12];
    int n = 0;
    if (v == 0u) tmp[n++] = '0';
    while (v > 0u) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0 && pos + 1u < max)
        dst[pos++] = tmp[--n];
    dst[pos] = 0;
    return pos;
}

static void conn_close(int idx)
{
    if (g_body_owner == idx)
        g_body_owner = -1;
    if (g_conns[idx].sock >= 0)
        net_tcp_close(g_conns[idx].sock);
    g_conns[idx].state = HCONN_FREE;
    g_conns[idx].sock  = -1;
}

static void send_http_reply(int sock, int code, const char *ctype,
                            const char *cenc, const void *body, uint32_t blen)
{
    char hdr[256];
    uint32_t p = 0u;
    const char *reason = (code == 200) ? "OK" :
                         (code == 400) ? "Bad Request" :
                         (code == 404) ? "Not Found" :
                         (code == 413) ? "Payload Too Large" : "Error";
    p = append_str(hdr, p, sizeof(hdr), "HTTP/1.0 ");
    p = append_u32(hdr, p, sizeof(hdr), (uint32_t)code);
    p = append_str(hdr, p, sizeof(hdr), " ");
    p = append_str(hdr, p, sizeof(hdr), reason);
    p = append_str(hdr, p, sizeof(hdr), "\r\nContent-Type: ");
    p = append_str(hdr, p, sizeof(hdr), ctype);
    if (cenc && *cenc) {
        p = append_str(hdr, p, sizeof(hdr), "\r\nContent-Encoding: ");
        p = append_str(hdr, p, sizeof(hdr), cenc);
    }
    p = append_str(hdr, p, sizeof(hdr), "\r\nContent-Length: ");
    p = append_u32(hdr, p, sizeof(hdr), blen);
    p = append_str(hdr, p, sizeof(hdr), "\r\nConnection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n");

    (void)net_tcp_send(sock, hdr, p);
    if (blen > 0u && body)
        (void)net_tcp_send(sock, body, blen);
}

static void on_http_accept(int sock_id, void *ctx)
{
    (void)ctx;
    for (int i = 0; i < (int)HTTP_MAX_CONNS; i++) {
        if (g_conns[i].state == HCONN_FREE) {
            g_conns[i].state       = HCONN_RECV_HDR;
            g_conns[i].sock        = sock_id;
            g_conns[i].hdr_len     = 0u;
            g_conns[i].hdr_end     = 0u;
            g_conns[i].content_len = 0u;
            g_conns[i].body_got    = 0u;
            g_conns[i].method[0]   = 0;
            g_conns[i].path[0]     = 0;
            g_conns[i].query[0]    = 0;
            g_conns[i].start_ms    = net_now_ms();
            return;
        }
    }
    net_tcp_close(sock_id);
}

static int parse_headers(http_conn_t *c)
{
    // Find CRLF CRLF
    uint32_t end = 0u;
    for (uint32_t i = 0u; i + 3u < c->hdr_len; i++) {
        if (c->hdr[i] == '\r' && c->hdr[i + 1u] == '\n' &&
            c->hdr[i + 2u] == '\r' && c->hdr[i + 3u] == '\n') {
            end = i + 4u;
            break;
        }
    }
    if (end == 0u)
        return 0; // Need more bytes

    c->hdr_end     = end;
    c->content_len = 0u;

    // Request line: METHOD SP target SP HTTP/...
    uint32_t i = 0u;
    uint32_t m = 0u;
    while (i < end && c->hdr[i] != ' ' && m + 1u < sizeof(c->method))
        c->method[m++] = (char)c->hdr[i++];
    c->method[m] = 0;
    while (i < end && c->hdr[i] == ' ') i++;

    uint32_t p = 0u, q = 0u;
    int in_q = 0;
    while (i < end && c->hdr[i] != ' ' && c->hdr[i] != '\r') {
        char ch = (char)c->hdr[i++];
        if (!in_q && ch == '?') {
            in_q = 1;
            continue;
        }
        if (!in_q && p + 1u < sizeof(c->path))
            c->path[p++] = ch;
        else if (in_q && q + 1u < sizeof(c->query))
            c->query[q++] = ch;
    }
    c->path[p]  = 0;
    c->query[q] = 0;

    // Scan header lines for Content-Length
    while (i < end) {
        if (c->hdr[i] == '\r' && i + 1u < end && c->hdr[i + 1u] == '\n') {
            i += 2u;
            const char *line = (const char *)&c->hdr[i];
            if (mem_ci_starts(line, "Content-Length:")) {
                const char *v = line + 15;
                while (*v == ' ' || *v == '\t') v++;
                uint32_t cl = 0u;
                while (*v >= '0' && *v <= '9') {
                    cl = cl * 10u + (uint32_t)(*v - '0');
                    v++;
                }
                c->content_len = cl;
            }
        } else {
            i++;
        }
    }
    return 1;
}

static void dispatch_request(int idx, const uint8_t *body, uint32_t body_len)
{
    http_conn_t *c = &g_conns[idx];
    if (s_eq(c->method, "GET") && (s_eq(c->path, "/") || s_eq(c->path, "/index.html"))) {
        if (g_ops.index_gz && g_ops.index_gz_len > 0u) {
            send_http_reply(c->sock, 200, "text/html; charset=utf-8", "gzip",
                            g_ops.index_gz, g_ops.index_gz_len);
        } else {
            send_http_reply(c->sock, 404, "text/plain", 0, "missing ui", 10u);
        }
        conn_close(idx);
        return;
    }

    if (s_eq(c->method, "GET") && s_eq(c->path, "/api/events")) {
        static const char sse_hdr[] =
            "HTTP/1.0 200 OK\r\nContent-Type: text/event-stream\r\n"
            "Cache-Control: no-cache\r\nAccess-Control-Allow-Origin: *\r\n\r\n";
        (void)net_tcp_send(c->sock, sse_hdr, (uint32_t)(sizeof(sse_hdr) - 1u));
        if (g_ops.get_status_json) {
            char msg[1100];
            uint32_t p = append_str(msg, 0u, sizeof(msg), "data: ");
            int jl = g_ops.get_status_json(msg + p, (uint32_t)(sizeof(msg) - p - 4u), g_ops.ctx);
            if (jl > 0) {
                p += (uint32_t)jl;
                p = append_str(msg, p, sizeof(msg), "\n\n");
                (void)net_tcp_send(c->sock, msg, p);
            }
        }
        c->state       = HCONN_SSE;
        c->next_sse_ms = net_now_ms() + 200u;
        return;
    }

    char json[1200];
    int status = 404;
    int jlen = 0;
    if (g_ops.handle_api) {
        jlen = g_ops.handle_api(c->method, c->path, c->query, body, body_len,
                                &status, json, sizeof(json), g_ops.ctx);
    }
    if (jlen <= 0) {
        status = 404;
        jlen = (int)append_str(json, 0u, sizeof(json), "{\"error\":\"not_found\"}");
    }
    send_http_reply(c->sock, status, "application/json", 0, json, (uint32_t)jlen);
    conn_close(idx);
}

void http_server_init(const http_app_ops_t *ops)
{
    g_ops        = *ops;
    g_body_owner = -1;
#ifdef NET_HOST_TEST
    g_body_buf = g_host_http_body;
#else
    g_body_buf = (uint8_t *)HTTP_STAGING_ADDR;
#endif
    for (uint32_t i = 0u; i < HTTP_MAX_CONNS; i++) {
        g_conns[i].state = HCONN_FREE;
        g_conns[i].sock  = -1;
    }
    (void)net_tcp_listen(80u, on_http_accept, 0);
}

void http_server_poll(void)
{
    uint32_t now = net_now_ms();
    for (int i = 0; i < (int)HTTP_MAX_CONNS; i++) {
        http_conn_t *c = &g_conns[i];
        if (c->state == HCONN_FREE)
            continue;
        tcp_state_t ts = net_tcp_state(c->sock);
        if (ts == TCP_CLOSED) {
            if (g_body_owner == i) g_body_owner = -1;
            c->state = HCONN_FREE;
            c->sock  = -1;
            continue;
        }
        if (c->state == HCONN_SSE) {
            if (ts == TCP_CLOSE_WAIT) {
                conn_close(i);
                continue;
            }
            if ((int32_t)(now - c->next_sse_ms) >= 0) {
                c->next_sse_ms = now + 200u;
                if (g_ops.get_status_json && net_tcp_tx_free(c->sock) > 1024u) {
                    char msg[1100];
                    uint32_t p = append_str(msg, 0u, sizeof(msg), "data: ");
                    int jl = g_ops.get_status_json(msg + p, (uint32_t)(sizeof(msg) - p - 4u), g_ops.ctx);
                    if (jl > 0) {
                        p += (uint32_t)jl;
                        p = append_str(msg, p, sizeof(msg), "\n\n");
                        (void)net_tcp_send(c->sock, msg, p);
                    }
                }
            }
            continue;
        }

        if (c->state == HCONN_RECV_HDR) {
            uint32_t room = HTTP_HDR_BUF_SIZE - 1u - c->hdr_len;
            if (room > 0u && net_tcp_avail(c->sock) > 0u) {
                int n = net_tcp_recv(c->sock, c->hdr + c->hdr_len, room);
                if (n > 0) {
                    c->hdr_len += (uint32_t)n;
                    c->hdr[c->hdr_len] = 0;
                }
            }
            int parsed = parse_headers(c);
            if (parsed > 0) {
                if (c->content_len == 0u) {
                    dispatch_request(i, (const uint8_t *)"", 0u);
                    continue;
                }
                if (c->content_len > HTTP_STAGING_LIMIT) {
                    send_http_reply(c->sock, 413, "application/json", 0,
                                    "{\"error\":\"too_large\"}", 21u);
                    conn_close(i);
                    continue;
                }
                if (g_body_owner < 0 || g_body_owner == i) {
                    g_body_owner = i;
                    uint32_t leftover = c->hdr_len - c->hdr_end;
                    if (leftover > c->content_len)
                        leftover = c->content_len;
                    for (uint32_t k = 0u; k < leftover; k++)
                        g_body_buf[k] = c->hdr[c->hdr_end + k];
                    c->body_got = leftover;
                    if (c->body_got >= c->content_len) {
                        if (c->content_len < HTTP_STAGING_LIMIT)
                            g_body_buf[c->content_len] = 0;
                        dispatch_request(i, g_body_buf, c->content_len);
                    } else {
                        c->state = HCONN_RECV_BODY;
                    }
                }
            } else if (c->hdr_len >= HTTP_HDR_BUF_SIZE - 1u || ts == TCP_CLOSE_WAIT) {
                send_http_reply(c->sock, 400, "application/json", 0, "{\"error\":\"bad_hdr\"}", 19u);
                conn_close(i);
            }
        } else if (c->state == HCONN_RECV_BODY) {
            while (c->body_got < c->content_len && net_tcp_avail(c->sock) > 0u) {
                int n = net_tcp_recv(c->sock, g_body_buf + c->body_got, c->content_len - c->body_got);
                if (n <= 0) break;
                c->body_got += (uint32_t)n;
            }
            if (c->body_got >= c->content_len) {
                if (c->content_len < HTTP_STAGING_LIMIT)
                    g_body_buf[c->content_len] = 0;
                dispatch_request(i, g_body_buf, c->content_len);
            } else if (ts == TCP_CLOSE_WAIT || (int32_t)(now - c->start_ms) > 15000) {
                send_http_reply(c->sock, 400, "application/json", 0, "{\"error\":\"eof\"}", 15u);
                conn_close(i);
            }
        }
    }
}

static const char *find_json_key(const char *json, const char *key)
{
    if (!json || !key)
        return 0;
    uint32_t kl = s_len(key);
    for (const char *p = json; *p; p++) {
        if (*p == '"') {
            uint32_t k = 0u;
            while (k < kl && p[1u + k] == key[k]) k++;
            if (k == kl && p[1u + kl] == '"') {
                const char *q = p + 2u + kl;
                while (*q == ' ' || *q == '\t') q++;
                if (*q == ':') {
                    q++;
                    while (*q == ' ' || *q == '\t') q++;
                    return q;
                }
            }
        }
    }
    return 0;
}

int http_json_get_str(const char *json, const char *key, char *out, uint32_t max_out)
{
    const char *v = find_json_key(json, key);
    if (!v || *v != '"' || !out || max_out == 0u)
        return -1;
    v++;
    uint32_t o = 0u;
    while (*v && *v != '"') {
        if (*v == '\\' && v[1]) v++;
        if (o + 1u < max_out)
            out[o++] = *v;
        v++;
    }
    out[o] = 0;
    return (int)o;
}

int http_json_get_int(const char *json, const char *key, int32_t *out)
{
    const char *v = find_json_key(json, key);
    if (!v || !out)
        return -1;
    int neg = 0, any = 0;
    int32_t val = 0;
    if (*v == '-') { neg = 1; v++; }
    else if (*v == '+') { v++; }
    while (*v >= '0' && *v <= '9') {
        val = val * 10 + (*v - '0');
        any = 1;
        v++;
    }
    if (!any)
        return -1;
    *out = neg ? -val : val;
    return 0;
}

int http_query_get_param(const char *query, const char *key, char *out, uint32_t max_out)
{
    if (!query || !key || !out || max_out == 0u)
        return -1;
    uint32_t kl = s_len(key);
    const char *p = query;
    while (*p) {
        uint32_t k = 0u;
        while (k < kl && p[k] == key[k]) k++;
        if (k == kl && p[kl] == '=') {
            const char *v = p + kl + 1u;
            uint32_t o = 0u;
            while (*v && *v != '&' && o + 1u < max_out)
                out[o++] = *v++;
            out[o] = 0;
            return (int)o;
        }
        while (*p && *p != '&') p++;
        if (*p == '&') p++;
    }
    return -1;
}
