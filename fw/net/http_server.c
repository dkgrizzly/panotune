// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune HTTP/1.0 REST + Server-Sent Events (SSE) & Gzipped Web UI Server

#include "http_server.h"
#include "net_stack.h"

typedef enum {
    HCONN_FREE = 0,
    HCONN_RECV_HDR,
    HCONN_RECV_BODY,
    HCONN_SSE,
    HCONN_WS,
    HCONN_SEND_RAW
} hconn_state_t;

typedef struct {
    hconn_state_t  state;
    int            sock;
    uint8_t        hdr[HTTP_HDR_BUF_SIZE];
    uint32_t       hdr_len;
    uint32_t       hdr_end;
    uint32_t       content_len;
    uint32_t       body_got;
    char           method[8];
    char           path[64];
    char           query[128];
    char           ws_key[40];
    uint32_t       next_sse_ms;
    uint32_t       start_ms;
    const uint8_t *tx_ptr;
    uint32_t       tx_len;
    uint32_t       tx_off;
} http_conn_t;

#define HTTP_WS_RX_SIZE 8192u
#define HTTP_WS_RX_MASK (HTTP_WS_RX_SIZE - 1u)

static http_app_ops_t g_ops;
static http_conn_t    g_conns[HTTP_MAX_CONNS];
static int            g_body_owner = -1;
static uint8_t       *g_body_buf   = 0;
static char           g_http_json[12288];
static char           g_http_sse[1536];
static uint8_t        g_ws_rx[HTTP_WS_RX_SIZE];
static uint32_t       g_ws_rx_head = 0u;
static uint32_t       g_ws_rx_len  = 0u;
static uint8_t        g_ws_frame[4098];
static int            g_ws_owner   = -1;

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
    int was_ws = (g_conns[idx].state == HCONN_WS);
    if (g_body_owner == idx)
        g_body_owner = -1;
    if (g_ws_owner == idx) {
        g_ws_owner   = -1;
        g_ws_rx_head = 0u;
        g_ws_rx_len  = 0u;
    }
    if (g_conns[idx].sock >= 0)
        net_tcp_close(g_conns[idx].sock);
    g_conns[idx].state  = HCONN_FREE;
    g_conns[idx].sock   = -1;
    g_conns[idx].tx_ptr = 0;
    g_conns[idx].tx_len = 0u;
    g_conns[idx].tx_off = 0u;
    if (was_ws && g_ops.ws_on_close)
        g_ops.ws_on_close(idx, g_ops.ctx);
}

static inline uint32_t rol32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static void sha1_calc(const uint8_t *msg, uint32_t len, uint8_t out[20])
{
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    uint8_t blk[128];
    for (uint32_t i = 0u; i < sizeof(blk); i++) blk[i] = 0u;
    uint32_t rem = len;
    if (rem > 119u) rem = 119u;
    for (uint32_t i = 0u; i < rem; i++) blk[i] = msg[i];
    blk[rem] = 0x80u;
    uint32_t nblks = (rem + 9u <= 64u) ? 1u : 2u;
    uint32_t bitlen_hi = 0u, bitlen_lo = len * 8u;
    uint32_t lp = nblks * 64u - 8u;
    blk[lp + 0u] = (uint8_t)(bitlen_hi >> 24); blk[lp + 1u] = (uint8_t)(bitlen_hi >> 16);
    blk[lp + 2u] = (uint8_t)(bitlen_hi >> 8);  blk[lp + 3u] = (uint8_t)bitlen_hi;
    blk[lp + 4u] = (uint8_t)(bitlen_lo >> 24); blk[lp + 5u] = (uint8_t)(bitlen_lo >> 16);
    blk[lp + 6u] = (uint8_t)(bitlen_lo >> 8);  blk[lp + 7u] = (uint8_t)bitlen_lo;

    for (uint32_t bi = 0u; bi < nblks; bi++) {
        uint32_t w[80];
        const uint8_t *bp = blk + bi * 64u;
        for (int i = 0; i < 16; i++) {
            w[i] = ((uint32_t)bp[i * 4] << 24) | ((uint32_t)bp[i * 4 + 1] << 16) |
                   ((uint32_t)bp[i * 4 + 2] << 8) | bp[i * 4 + 3];
        }
        for (int i = 16; i < 80; i++)
            w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | ((~b) & d);           k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d;                      k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d);    k = 0x8F1BBCDCu; }
            else             { f = b ^ c ^ d;                      k = 0xCA62C1D6u; }
            uint32_t t = rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30); b = a; a = t;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    uint32_t hs[5] = { h0, h1, h2, h3, h4 };
    for (int i = 0; i < 5; i++) {
        out[i * 4 + 0] = (uint8_t)(hs[i] >> 24); out[i * 4 + 1] = (uint8_t)(hs[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(hs[i] >> 8);  out[i * 4 + 3] = (uint8_t)hs[i];
    }
}

void http_ws_compute_accept(const char *sec_key, char out[32])
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    static const char b64[]  = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t in[80];
    uint32_t n = 0u;
    if (sec_key) {
        while (sec_key[n] && n < 40u) {
            in[n] = (uint8_t)sec_key[n];
            n++;
        }
    }
    for (uint32_t i = 0u; guid[i] && n < sizeof(in); i++)
        in[n++] = (uint8_t)guid[i];

    uint8_t digest[20];
    sha1_calc(in, n, digest);

    uint32_t o = 0u;
    for (uint32_t i = 0u; i < 20u; i += 3u) {
        uint32_t v = ((uint32_t)digest[i] << 16) |
                     ((i + 1u < 20u) ? ((uint32_t)digest[i + 1u] << 8) : 0u) |
                     ((i + 2u < 20u) ? (uint32_t)digest[i + 2u] : 0u);
        out[o++] = b64[(v >> 18) & 0x3Fu];
        out[o++] = b64[(v >> 12) & 0x3Fu];
        out[o++] = (i + 1u < 20u) ? b64[(v >> 6) & 0x3Fu] : '=';
        out[o++] = (i + 2u < 20u) ? b64[v & 0x3Fu] : '=';
    }
    out[o] = 0;
}

static void send_ws_frame(int sock, uint8_t opcode, const void *data, uint32_t len)
{
    uint8_t hdr[4];
    uint32_t hlen = 2u;
    hdr[0] = (uint8_t)(0x80u | (opcode & 0x0Fu));
    if (len < 126u) {
        hdr[1] = (uint8_t)len;
    } else {
        hdr[1] = 126u;
        hdr[2] = (uint8_t)(len >> 8);
        hdr[3] = (uint8_t)len;
        hlen   = 4u;
    }
    if (len <= 508u) {
        uint8_t pkt[512];
        for (uint32_t i = 0u; i < hlen; i++) pkt[i] = hdr[i];
        const uint8_t *src = (const uint8_t *)data;
        for (uint32_t i = 0u; i < len; i++) pkt[hlen + i] = src[i];
        (void)net_tcp_send(sock, pkt, hlen + len);
        return;
    }
    (void)net_tcp_send(sock, hdr, hlen);
    if (len > 0u && data)
        (void)net_tcp_send(sock, data, len);
}

int http_ws_send_text(int conn_id, const char *text, uint32_t len)
{
    if (conn_id < 0 || conn_id >= (int)HTTP_MAX_CONNS || g_conns[conn_id].state != HCONN_WS)
        return -1;
    if (len > 65535u)
        return -1;
    send_ws_frame(g_conns[conn_id].sock, 0x01u, text, len);
    return 0;
}

void http_ws_close(int conn_id)
{
    if (conn_id < 0 || conn_id >= (int)HTTP_MAX_CONNS || g_conns[conn_id].state != HCONN_WS)
        return;
    send_ws_frame(g_conns[conn_id].sock, 0x08u, 0, 0u);
    conn_close(conn_id);
}

static void send_http_header(int sock, int code, const char *ctype,
                             const char *cenc, int no_store, uint32_t blen)
{
    char hdr[288];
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
    if (no_store)
        p = append_str(hdr, p, sizeof(hdr), "\r\nCache-Control: no-store");
    p = append_str(hdr, p, sizeof(hdr), "\r\nContent-Length: ");
    p = append_u32(hdr, p, sizeof(hdr), blen);
    p = append_str(hdr, p, sizeof(hdr), "\r\nConnection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n");

    (void)net_tcp_send(sock, hdr, p);
}

static void send_http_reply(int sock, int code, const char *ctype,
                            const char *cenc, const void *body, uint32_t blen)
{
    send_http_header(sock, code, ctype, cenc, 0, blen);
    if (blen > 0u && body)
        (void)net_tcp_send(sock, body, blen);
}

static void start_http_raw_reply(int idx, int code, const char *ctype, const char *cenc,
                                 int no_store, const uint8_t *body, uint32_t blen)
{
    http_conn_t *c = &g_conns[idx];
    send_http_header(c->sock, code, ctype, cenc, no_store, blen);
    if (blen == 0u || !body) {
        conn_close(idx);
        return;
    }
    uint32_t avail = net_tcp_tx_free(c->sock);
    uint32_t take  = blen;
    if (take > 4096u) take = 4096u;
    if (take > avail) take = avail;
    int sent = (take > 0u) ? net_tcp_send(c->sock, body, take) : 0;
    if (sent < 0) {
        conn_close(idx);
        return;
    }
    if ((uint32_t)sent < blen) {
        c->state    = HCONN_SEND_RAW;
        c->tx_ptr   = body;
        c->tx_len   = blen;
        c->tx_off   = (uint32_t)sent;
        c->start_ms = net_now_ms();
    } else {
        conn_close(idx);
    }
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
            g_conns[i].ws_key[0]   = 0;
            g_conns[i].start_ms    = net_now_ms();
            g_conns[i].tx_ptr      = 0;
            g_conns[i].tx_len      = 0u;
            g_conns[i].tx_off      = 0u;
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
            } else if (mem_ci_starts(line, "Sec-WebSocket-Key:")) {
                const char *v = line + 18;
                while (*v == ' ' || *v == '\t') v++;
                uint32_t k = 0u;
                while (*v && *v != '\r' && *v != '\n' && *v != ' ' && k + 1u < sizeof(c->ws_key))
                    c->ws_key[k++] = *v++;
                c->ws_key[k] = 0;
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
    if (s_eq(c->method, "GET") && c->ws_key[0] != 0 && g_ops.ws_on_open) {
        if (g_ws_owner < 0 && g_ops.ws_on_open(idx, c->path, c->query, g_ops.ctx) == 0) {
            char acc[32], rsp[192];
            http_ws_compute_accept(c->ws_key, acc);
            uint32_t p = append_str(rsp, 0u, sizeof(rsp),
                "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                "Connection: Upgrade\r\nSec-WebSocket-Accept: ");
            p = append_str(rsp, p, sizeof(rsp), acc);
            p = append_str(rsp, p, sizeof(rsp), "\r\n\r\n");
            (void)net_tcp_send(c->sock, rsp, p);
            c->state     = HCONN_WS;
            g_ws_owner   = idx;
            g_ws_rx_head = 0u;
            g_ws_rx_len  = 0u;
            return;
        }
        send_http_reply(c->sock, 503, "application/json", 0, "{\"error\":\"ws_busy\"}", 19u);
        conn_close(idx);
        return;
    }

    if (s_eq(c->method, "GET") &&
        (s_eq(c->path, "/") || s_eq(c->path, "/index.html") ||
         s_eq(c->path, "/files") || s_eq(c->path, "/playlists") ||
         s_eq(c->path, "/configuration") || s_eq(c->path, "/factory") ||
         s_eq(c->path, "/diag") || s_eq(c->path, "/lightshow"))) {
        if (g_ops.index_gz && g_ops.index_gz_len > 0u) {
            start_http_raw_reply(idx, 200, "text/html; charset=utf-8", "gzip", 0,
                                 g_ops.index_gz, g_ops.index_gz_len);
        } else {
            send_http_reply(c->sock, 404, "text/plain", 0, "missing ui", 10u);
            conn_close(idx);
        }
        return;
    }

    if (s_eq(c->method, "GET") && s_eq(c->path, "/api/events")) {
        int sse_cnt = 0;
        int oldest_sse = -1;
        for (int k = 0; k < (int)HTTP_MAX_CONNS; k++) {
            if (k != idx && g_conns[k].state == HCONN_SSE) {
                sse_cnt++;
                if (oldest_sse < 0 ||
                    (int32_t)(g_conns[k].start_ms - g_conns[oldest_sse].start_ms) < 0)
                    oldest_sse = k;
            }
        }
        if (sse_cnt >= 2 && oldest_sse >= 0)
            conn_close(oldest_sse);
        static const char sse_hdr[] =
            "HTTP/1.0 200 OK\r\nContent-Type: text/event-stream\r\n"
            "Cache-Control: no-cache\r\nAccess-Control-Allow-Origin: *\r\n\r\n";
        (void)net_tcp_send(c->sock, sse_hdr, (uint32_t)(sizeof(sse_hdr) - 1u));
        if (g_ops.get_status_json) {
            uint32_t p = append_str(g_http_sse, 0u, sizeof(g_http_sse), "data: ");
            int jl = g_ops.get_status_json(g_http_sse + p, (uint32_t)(sizeof(g_http_sse) - p - 4u), g_ops.ctx);
            if (jl > 0) {
                p += (uint32_t)jl;
                p = append_str(g_http_sse, p, sizeof(g_http_sse), "\n\n");
                (void)net_tcp_send(c->sock, g_http_sse, p);
            }
        }
        c->state       = HCONN_SSE;
        c->next_sse_ms = net_now_ms() + 200u;
        return;
    }

    if (s_eq(c->method, "GET") && g_ops.get_raw) {
        const uint8_t *raw_data = 0;
        uint32_t raw_len = 0u;
        const char *raw_ctype = "application/octet-stream";
        if (g_ops.get_raw(c->path, c->query, &raw_data, &raw_len, &raw_ctype, g_ops.ctx) > 0) {
            start_http_raw_reply(idx, 200, raw_ctype ? raw_ctype : "application/octet-stream",
                                 0, 1, raw_data, raw_len);
            return;
        }
    }

    int status = 404;
    int jlen = 0;
    if (g_ops.handle_api) {
        jlen = g_ops.handle_api(c->method, c->path, c->query, body, body_len,
                                &status, g_http_json, sizeof(g_http_json), g_ops.ctx);
    }
    if (jlen <= 0) {
        status = 404;
        jlen = (int)append_str(g_http_json, 0u, sizeof(g_http_json), "{\"error\":\"not_found\"}");
    }
    send_http_reply(c->sock, status, "application/json", 0, g_http_json, (uint32_t)jlen);
    conn_close(idx);
}

void http_server_init(const http_app_ops_t *ops)
{
    g_ops        = *ops;
    g_body_owner = -1;
    g_ws_owner   = -1;
    g_ws_rx_head = 0u;
    g_ws_rx_len  = 0u;
#ifdef NET_HOST_TEST
    g_body_buf = g_host_http_body;
#else
    g_body_buf = (uint8_t *)HTTP_STAGING_ADDR;
#endif
    for (uint32_t i = 0u; i < HTTP_MAX_CONNS; i++) {
        g_conns[i].state  = HCONN_FREE;
        g_conns[i].sock   = -1;
        g_conns[i].tx_ptr = 0;
        g_conns[i].tx_len = 0u;
        g_conns[i].tx_off = 0u;
    }
    (void)net_tcp_listen(80u, on_http_accept, 0);
}

int http_server_poll(void)
{
    int did_work = 0;
    uint32_t now = net_now_ms();
    for (int i = 0; i < (int)HTTP_MAX_CONNS; i++) {
        http_conn_t *c = &g_conns[i];
        if (c->state == HCONN_FREE)
            continue;
        tcp_state_t ts = net_tcp_state(c->sock);
        if (ts == TCP_CLOSED) {
            did_work = 1;
            int was_ws = (c->state == HCONN_WS);
            if (g_body_owner == i) g_body_owner = -1;
            if (g_ws_owner == i) {
                g_ws_owner   = -1;
                g_ws_rx_head = 0u;
                g_ws_rx_len  = 0u;
            }
            c->state  = HCONN_FREE;
            c->sock   = -1;
            c->tx_ptr = 0;
            c->tx_len = 0u;
            c->tx_off = 0u;
            if (was_ws && g_ops.ws_on_close)
                g_ops.ws_on_close(i, g_ops.ctx);
            continue;
        }
        if (c->state == HCONN_SEND_RAW) {
            if (ts == TCP_CLOSE_WAIT || (int32_t)(now - c->start_ms) > 15000) {
                did_work = 1;
                conn_close(i);
                continue;
            }
            uint32_t avail = net_tcp_tx_free(c->sock);
            if (avail > 0u && c->tx_off < c->tx_len) {
                did_work = 1;
                uint32_t rem  = c->tx_len - c->tx_off;
                uint32_t take = rem;
                if (take > 4096u) take = 4096u;
                if (take > avail) take = avail;
                int n = net_tcp_send(c->sock, c->tx_ptr + c->tx_off, take);
                if (n < 0) {
                    conn_close(i);
                    continue;
                }
                c->tx_off += (uint32_t)n;
            }
            if (c->tx_off >= c->tx_len) {
                did_work = 1;
                conn_close(i);
            }
            continue;
        }
        if (c->state == HCONN_WS) {
            while (g_ws_rx_len < HTTP_WS_RX_SIZE && net_tcp_avail(c->sock) > 0u) {
                uint32_t wr_pos  = (g_ws_rx_head + g_ws_rx_len) & HTTP_WS_RX_MASK;
                uint32_t free_sp = HTTP_WS_RX_SIZE - g_ws_rx_len;
                uint32_t contig  = HTTP_WS_RX_SIZE - wr_pos;
                uint32_t want    = (free_sp < contig) ? free_sp : contig;
                int n = net_tcp_recv(c->sock, g_ws_rx + wr_pos, want);
                if (n <= 0) break;
                did_work = 1;
                g_ws_rx_len += (uint32_t)n;
            }
            while (c->state == HCONN_WS && g_ws_rx_len >= 2u) {
                did_work = 1;
                uint8_t  b0     = g_ws_rx[g_ws_rx_head];
                uint8_t  b1     = g_ws_rx[(g_ws_rx_head + 1u) & HTTP_WS_RX_MASK];
                uint8_t  op     = b0 & 0x0Fu;
                int      masked = (b1 & 0x80u) != 0u;
                uint32_t plen   = b1 & 0x7Fu;
                uint32_t hdr    = 2u;
                if (plen == 126u) {
                    if (g_ws_rx_len < 4u) break;
                    plen = ((uint32_t)g_ws_rx[(g_ws_rx_head + 2u) & HTTP_WS_RX_MASK] << 8) |
                           g_ws_rx[(g_ws_rx_head + 3u) & HTTP_WS_RX_MASK];
                    hdr  = 4u;
                } else if (plen == 127u) {
                    http_ws_close(i);
                    break;
                }
                if (masked) hdr += 4u;
                if (plen > 4096u || hdr + plen > HTTP_WS_RX_SIZE) {
                    http_ws_close(i);
                    break;
                }
                if (g_ws_rx_len < hdr + plen)
                    break;
                uint8_t mk[4] = {0u, 0u, 0u, 0u};
                if (masked) {
                    for (uint32_t k = 0u; k < 4u; k++)
                        mk[k] = g_ws_rx[(g_ws_rx_head + hdr - 4u + k) & HTTP_WS_RX_MASK];
                }
                uint32_t fsz     = hdr + plen;
                uint32_t pay_off = (g_ws_rx_head + hdr) & HTTP_WS_RX_MASK;
                uint8_t *pay     = 0;
                uint8_t  saved   = 0u;
                if (pay_off + plen < HTTP_WS_RX_SIZE) {
                    pay = g_ws_rx + pay_off;
                    if (masked) {
                        for (uint32_t k = 0u; k < plen; k++)
                            pay[k] ^= mk[k & 3u];
                    }
                    saved = pay[plen];
                    pay[plen] = 0u;
                } else {
                    uint32_t first = HTTP_WS_RX_SIZE - pay_off;
                    if (first > plen) first = plen;
                    for (uint32_t k = 0u; k < first; k++)
                        g_ws_frame[k] = g_ws_rx[pay_off + k];
                    for (uint32_t k = first; k < plen; k++)
                        g_ws_frame[k] = g_ws_rx[k - first];
                    if (masked) {
                        for (uint32_t k = 0u; k < plen; k++)
                            g_ws_frame[k] ^= mk[k & 3u];
                    }
                    g_ws_frame[plen] = 0u;
                    pay = g_ws_frame;
                }
                if (op == 0x08u) {
                    if (pay != g_ws_frame) pay[plen] = saved;
                    http_ws_close(i);
                    break;
                } else if (op == 0x09u) {
                    if (plen <= 125u)
                        send_ws_frame(c->sock, 0x0Au, pay, plen);
                } else if (op == 0x01u || op == 0x02u || op == 0x00u) {
                    if (g_ops.ws_on_frame)
                        g_ops.ws_on_frame(i, op, pay, plen, g_ops.ctx);
                }
                if (pay != g_ws_frame)
                    pay[plen] = saved;
                if (c->state != HCONN_WS)
                    break;
                g_ws_rx_head = (g_ws_rx_head + fsz) & HTTP_WS_RX_MASK;
                g_ws_rx_len -= fsz;
                if (g_ws_rx_len == 0u)
                    g_ws_rx_head = 0u;
            }
            if (c->state == HCONN_WS && ts == TCP_CLOSE_WAIT) {
                did_work = 1;
                conn_close(i);
            }
            continue;
        }
        if (c->state == HCONN_SSE) {
            if (ts == TCP_CLOSE_WAIT) {
                did_work = 1;
                conn_close(i);
                continue;
            }
            if ((int32_t)(now - c->next_sse_ms) >= 0) {
                did_work = 1;
                c->next_sse_ms = now + 200u;
                if (g_ops.get_status_json && net_tcp_tx_free(c->sock) > 1024u) {
                    uint32_t p = append_str(g_http_sse, 0u, sizeof(g_http_sse), "data: ");
                    int jl = g_ops.get_status_json(g_http_sse + p, (uint32_t)(sizeof(g_http_sse) - p - 4u), g_ops.ctx);
                    if (jl > 0) {
                        p += (uint32_t)jl;
                        p = append_str(g_http_sse, p, sizeof(g_http_sse), "\n\n");
                        (void)net_tcp_send(c->sock, g_http_sse, p);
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
                    did_work = 1;
                    c->hdr_len += (uint32_t)n;
                    c->hdr[c->hdr_len] = 0;
                }
            }
            int parsed = parse_headers(c);
            if (parsed > 0) {
                did_work = 1;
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
                did_work = 1;
                send_http_reply(c->sock, 400, "application/json", 0, "{\"error\":\"bad_hdr\"}", 19u);
                conn_close(i);
            } else if ((int32_t)(now - c->start_ms) > 5000) {
                did_work = 1;
                conn_close(i);
            }
        } else if (c->state == HCONN_RECV_BODY) {
            while (c->body_got < c->content_len && net_tcp_avail(c->sock) > 0u) {
                int n = net_tcp_recv(c->sock, g_body_buf + c->body_got, c->content_len - c->body_got);
                if (n <= 0) break;
                did_work = 1;
                c->body_got += (uint32_t)n;
            }
            if (c->body_got >= c->content_len) {
                did_work = 1;
                if (c->content_len < HTTP_STAGING_LIMIT)
                    g_body_buf[c->content_len] = 0;
                dispatch_request(i, g_body_buf, c->content_len);
            } else if (ts == TCP_CLOSE_WAIT || (int32_t)(now - c->start_ms) > 15000) {
                did_work = 1;
                send_http_reply(c->sock, 400, "application/json", 0, "{\"error\":\"eof\"}", 15u);
                conn_close(i);
            }
        }
    }
    return did_work;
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

int http_json_get_bool(const char *json, const char *key, int *out)
{
    const char *v = find_json_key(json, key);
    if (!v || !out)
        return -1;
    if (v[0] == 't' && v[1] == 'r' && v[2] == 'u' && v[3] == 'e') {
        *out = 1;
        return 0;
    }
    if (v[0] == 'f' && v[1] == 'a' && v[2] == 'l' && v[3] == 's' && v[4] == 'e') {
        *out = 0;
        return 0;
    }
    int32_t iv = 0;
    if (http_json_get_int(json, key, &iv) == 0) {
        *out = (iv != 0) ? 1 : 0;
        return 0;
    }
    return -1;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(10 + c - 'a');
    if (c >= 'A' && c <= 'F') return (int)(10 + c - 'A');
    return -1;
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
            while (*v && *v != '&' && o + 1u < max_out) {
                char ch = *v++;
                if (ch == '+') {
                    ch = ' ';
                } else if (ch == '%' && v[0] && v[1]) {
                    int h1 = hex_nibble(v[0]);
                    int h2 = hex_nibble(v[1]);
                    if (h1 >= 0 && h2 >= 0) {
                        ch = (char)((h1 << 4) | h2);
                        v += 2;
                    }
                }
                out[o++] = ch;
            }
            out[o] = 0;
            return (int)o;
        }
        while (*p && *p != '&') p++;
        if (*p == '&') p++;
    }
    return -1;
}
