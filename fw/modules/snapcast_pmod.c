// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 6: Loadable Snapcast Binary Protocol v2 Client (snapcast.pmod)

#include "pmod_loader.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN snapcast_pmod_init
#define PMOD_EXIT_FN snapcast_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define SNAP_DEFAULT_PORT   1704u
#define SNAP_MSG_BASE       1u
#define SNAP_MSG_CODEC_HDR  1u
#define SNAP_MSG_WIRE_CHUNK 2u
#define SNAP_MSG_SETTINGS   3u
#define SNAP_MSG_TIME       4u
#define SNAP_MSG_HELLO      5u
#define SNAP_MSG_STREAMTAGS 6u

#define SNAP_TCP_ESTABLISHED 5

enum {
    RX_HDR = 0,
    RX_BODY,
    RX_WCHUNK_HDR,
    RX_WCHUNK_DATA,
    RX_DRAIN
};

static const pmod_kernel_api_t *g_api = 0;

static int      g_running      = 0;
static int      g_sock         = -1;
static int      g_hello_sent   = 0;
static int      g_rx_state     = RX_HDR;
static uint8_t  g_hdr[26];
static uint32_t g_hdr_pos      = 0u;
static uint16_t g_msg_type     = 0u;
static uint16_t g_msg_id       = 0u;
static uint32_t g_msg_rem      = 0u;
static uint8_t  g_body[2048];
static uint32_t g_body_len     = 0u;
static uint32_t g_body_pos     = 0u;
static uint8_t  g_whdr[12];
static uint32_t g_whdr_pos     = 0u;
static uint32_t g_wchunk_rem   = 0u;
static int      g_in_chdr      = 0;

static uint32_t g_host_ip      = 0u;
static uint16_t g_port         = SNAP_DEFAULT_PORT;
static char     g_host_str[96];

static uint16_t g_next_id      = 1u;
static uint16_t g_last_time_id = 0u;
static uint64_t g_time_tx_us   = 0u;
static uint32_t g_last_time_ms = 0u;
static uint32_t g_last_slip_ms = 0u;
static uint32_t g_reconn_ms    = 0u;
static int32_t  g_offset_us    = 0;
static int32_t  g_buf_ms       = 1000;
static int32_t  g_latency_ms   = 0;
static uint32_t g_chunks_rx    = 0u;
static int      g_last_vol     = -1;
static int      g_last_mute    = -1;
static int      g_have_codec   = 0;

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void wr16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static void z_mem(void *dst, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0u; i < len; i++)
        d[i] = 0u;
}

static uint32_t s_len(const char *s)
{
    uint32_t n = 0u;
    while (s && s[n])
        n++;
    return n;
}

static int s_eq_n(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static uint32_t append_str(char *dst, uint32_t pos, uint32_t max_len, const char *s)
{
    while (s && *s && (pos + 1u) < max_len)
        dst[pos++] = *s++;
    if (pos < max_len)
        dst[pos] = 0;
    return pos;
}

static uint32_t append_hex2(char *dst, uint32_t pos, uint32_t max_len, uint8_t v)
{
    static const char hx[] = "0123456789abcdef";
    if ((pos + 2u) < max_len) {
        dst[pos++] = hx[(v >> 4) & 0x0Fu];
        dst[pos++] = hx[v & 0x0Fu];
        dst[pos] = 0;
    }
    return pos;
}

static int json_find_key(const char *json, uint32_t len, const char *key, uint32_t *val_off)
{
    uint32_t klen = s_len(key);
    for (uint32_t i = 0u; (i + klen + 3u) < len; i++) {
        if (json[i] == '"' && s_eq_n(json + i + 1u, key, klen) && json[i + 1u + klen] == '"') {
            uint32_t j = i + 2u + klen;
            while (j < len && (json[j] == ' ' || json[j] == '\t' || json[j] == ':'))
                j++;
            if (j < len) {
                *val_off = j;
                return 0;
            }
        }
    }
    return -1;
}

static int json_get_int(const char *json, uint32_t len, const char *key, int32_t *out)
{
    uint32_t off = 0u;
    if (json_find_key(json, len, key, &off) != 0)
        return -1;
    int neg = 0;
    if (off < len && json[off] == '-') {
        neg = 1;
        off++;
    }
    if (off >= len || json[off] < '0' || json[off] > '9')
        return -1;
    int32_t val = 0;
    while (off < len && json[off] >= '0' && json[off] <= '9') {
        val = val * 10 + (int32_t)(json[off] - '0');
        off++;
    }
    *out = neg ? -val : val;
    return 0;
}

static int json_get_bool(const char *json, uint32_t len, const char *key, int *out)
{
    uint32_t off = 0u;
    if (json_find_key(json, len, key, &off) != 0)
        return -1;
    if ((off + 4u) <= len && s_eq_n(json + off, "true", 4u)) {
        *out = 1;
        return 0;
    }
    if ((off + 5u) <= len && s_eq_n(json + off, "false", 5u)) {
        *out = 0;
        return 0;
    }
    return -1;
}

static int json_get_str(const char *json, uint32_t len, const char *key, char *out, uint32_t max_out)
{
    uint32_t off = 0u;
    if (json_find_key(json, len, key, &off) != 0 || off >= len || json[off] != '"')
        return -1;
    off++;
    uint32_t p = 0u;
    while (off < len && json[off] != '"' && (p + 1u) < max_out) {
        if (json[off] == '\\' && (off + 1u) < len)
            off++;
        out[p++] = json[off++];
    }
    out[p] = 0;
    return (int)p;
}

static void split_us64(uint64_t us, uint32_t *sec_out, uint32_t *usec_out)
{
    /* Avoid 64-bit div helper in freestanding RV32IMC modules. */
    uint32_t sec = 0u;
    while (us >= 1000000000ULL) {
        us -= 1000000000ULL;
        sec += 1000u;
    }
    while (us >= 1000000ULL) {
        us -= 1000000ULL;
        sec += 1u;
    }
    *sec_out  = sec;
    *usec_out = (uint32_t)us;
}

static void fill_base_hdr(uint8_t *hdr, uint16_t type, uint16_t id, uint16_t refers_to,
                          uint32_t sent_sec, uint32_t sent_usec, uint32_t size)
{
    z_mem(hdr, 26u);
    wr16le(hdr + 0u, type);
    wr16le(hdr + 2u, id);
    wr16le(hdr + 4u, refers_to);
    wr32le(hdr + 6u, sent_sec);
    wr32le(hdr + 10u, sent_usec);
    wr32le(hdr + 22u, size);
}

static uint32_t append_json_esc(char *dst, uint32_t pos, uint32_t max_len, const char *s)
{
    for (uint32_t i = 0u; s && s[i] && pos + 3u < max_len; i++) {
        char ch = s[i];
        if ((uint8_t)ch < 0x20u) continue;
        if (ch == '"' || ch == '\\')
            dst[pos++] = '\\';
        dst[pos++] = ch;
    }
    if (pos < max_len)
        dst[pos] = 0;
    return pos;
}

static int send_hello(void)
{
    if (!g_api || g_sock < 0 || !g_api->net_tcp_send)
        return -1;
    uint8_t mac[6];
    z_mem(mac, sizeof(mac));
    if (g_api->net_get_mac)
        g_api->net_get_mac(mac);

    char mac_s[20];
    uint32_t mp = 0u;
    for (int i = 0; i < 6; i++) {
        if (i > 0)
            mp = append_str(mac_s, mp, sizeof(mac_s), ":");
        mp = append_hex2(mac_s, mp, sizeof(mac_s), mac[i]);
    }

    const char *dname = pmod_api_dev_name(g_api);
    const char *dhost = pmod_api_dev_host(g_api);
    char jbuf[448];
    uint32_t p = 0u;
    p = append_str(jbuf, p, sizeof(jbuf), "{\"Arch\":\"riscv32\",\"ClientName\":\"");
    p = append_json_esc(jbuf, p, sizeof(jbuf), dname);
    p = append_str(jbuf, p, sizeof(jbuf), "\",\"HostName\":\"");
    p = append_json_esc(jbuf, p, sizeof(jbuf), dhost);
    p = append_str(jbuf, p, sizeof(jbuf), "\",\"ID\":\"");
    p = append_str(jbuf, p, sizeof(jbuf), mac_s);
    p = append_str(jbuf, p, sizeof(jbuf), "\",\"Instance\":1,\"MAC\":\"");
    p = append_str(jbuf, p, sizeof(jbuf), mac_s);
    p = append_str(jbuf, p, sizeof(jbuf), "\",\"OS\":\"PanoTune\",\"SnapStreamProtocolVersion\":2,\"Version\":\"0.28.0\"}");

    uint8_t pkt[30 + 448];
    uint64_t now_us = g_api->time_us64 ? g_api->time_us64() : (uint64_t)g_api->time_us();
    uint32_t sec = 0u, usec = 0u;
    split_us64(now_us, &sec, &usec);
    uint16_t id = g_next_id++;
    fill_base_hdr(pkt, SNAP_MSG_HELLO, id, 0u, sec, usec, 4u + p);
    wr32le(pkt + 26u, p);
    for (uint32_t i = 0u; i < p; i++)
        pkt[30u + i] = (uint8_t)jbuf[i];

    int rc = g_api->net_tcp_send(g_sock, pkt, 30u + p);
    return (rc == (int)(30u + p)) ? 0 : -1;
}

static int send_time_req(void)
{
    if (!g_api || g_sock < 0 || !g_api->net_tcp_send)
        return -1;
    uint8_t pkt[26 + 8];
    uint64_t now_us = g_api->time_us64 ? g_api->time_us64() : (uint64_t)g_api->time_us();
    uint32_t sec = 0u, usec = 0u;
    split_us64(now_us, &sec, &usec);
    uint16_t id = g_next_id++;
    g_last_time_id = id;
    g_time_tx_us   = now_us;
    fill_base_hdr(pkt, SNAP_MSG_TIME, id, 0u, sec, usec, 8u);
    z_mem(pkt + 26u, 8u);
    int rc = g_api->net_tcp_send(g_sock, pkt, sizeof(pkt));
    return (rc == (int)sizeof(pkt)) ? 0 : -1;
}

static uint32_t handle_codec_hdr(const uint8_t *buf, uint32_t len)
{
    if (!g_api || len < 8u || !g_api->stream_set_hint)
        return 0u;
    uint32_t clen = rd32le(buf);
    if (clen == 0u || clen > 32u || (8u + clen) > len)
        return 0u;
    const char *cname = (const char *)(buf + 4u);
    uint32_t plen = rd32le(buf + 4u + clen);
    const uint8_t *pay = buf + 8u + clen;
    uint32_t avail_pay = len - (8u + clen);
    uint32_t first_pay = (plen < avail_pay) ? plen : avail_pay;

    if (g_have_codec && g_api->stream_reset)
        g_api->stream_reset("snapcast", g_host_str);
    g_have_codec = 1;

    if (clen == 3u && s_eq_n(cname, "pcm", 3u)) {
        uint32_t rate = 48000u;
        uint8_t ch = 2u, bits = 16u;
        if (first_pay >= 44u && pay[0] == 'R' && pay[1] == 'I' && pay[2] == 'F' && pay[3] == 'F') {
            uint16_t fmt_ch = rd16le(pay + 22u);
            uint32_t fmt_sr = rd32le(pay + 24u);
            uint16_t fmt_bd = rd16le(pay + 34u);
            if (fmt_ch >= 1u && fmt_ch <= 2u) ch = (uint8_t)fmt_ch;
            if (fmt_sr >= 8000u && fmt_sr <= 96000u) rate = fmt_sr;
            if (fmt_bd == 16u || fmt_bd == 24u) bits = (uint8_t)fmt_bd;
        }
        g_api->stream_set_hint(1 /* STREAM_CODEC_PCM */, rate, bits, ch, 0u);
        return 0u;
    } else if (clen == 4u && s_eq_n(cname, "flac", 4u)) {
        uint32_t rate = 48000u;
        uint8_t ch = 2u, bits = 16u;
        if (first_pay >= 22u && pay[0] == 'f' && pay[1] == 'L' && pay[2] == 'a' && pay[3] == 'C') {
            uint32_t sr = ((uint32_t)pay[18] << 12) | ((uint32_t)pay[19] << 4) | (((uint32_t)pay[20] >> 4) & 0x0Fu);
            uint8_t  cn = (uint8_t)(((pay[20] >> 1) & 0x07u) + 1u);
            uint8_t  bp = (uint8_t)((((pay[20] & 1u) << 4) | ((pay[21] >> 4) & 0x0Fu)) + 1u);
            if (sr >= 8000u && sr <= 96000u) rate = sr;
            if (cn >= 1u && cn <= 2u) ch = cn;
            if (bp == 16u || bp == 24u) bits = bp;
        }
        g_api->stream_set_hint(3 /* STREAM_CODEC_FLAC */, rate, bits, ch, 0u);
        if (first_pay > 0u && g_api->stream_push_bytes)
            (void)g_api->stream_push_bytes(pay, first_pay);
        return (plen > first_pay) ? (plen - first_pay) : 0u;
    }
    return 0u;
}

static void handle_settings(const uint8_t *buf, uint32_t len)
{
    if (!g_api || len < 4u)
        return;
    uint32_t jlen = rd32le(buf);
    if (4u + jlen > len)
        jlen = len - 4u;
    const char *jb = (const char *)(buf + 4u);

    int32_t v = 0;
    if (json_get_int(jb, jlen, "volume", &v) == 0 && v >= 0 && v <= 100 &&
        v != g_last_vol && g_api->wm8750_set_volume) {
        g_last_vol = v;
        (void)g_api->wm8750_set_volume((uint8_t)v);
    }
    int m = 0;
    if (json_get_bool(jb, jlen, "muted", &m) == 0 &&
        m != g_last_mute && g_api->wm8750_set_mute) {
        g_last_mute = m;
        (void)g_api->wm8750_set_mute(m);
    }
    if (json_get_int(jb, jlen, "bufferMs", &v) == 0 && v >= 50 && v <= 10000)
        g_buf_ms = v;
    if (json_get_int(jb, jlen, "latency", &v) == 0 && v >= -5000 && v <= 5000)
        g_latency_ms = v;
}

static void handle_stream_tags(const uint8_t *buf, uint32_t len)
{
    if (!g_api || len < 4u || !g_api->stream_set_title)
        return;
    uint32_t jlen = rd32le(buf);
    if (4u + jlen > len)
        jlen = len - 4u;
    const char *jb = (const char *)(buf + 4u);
    char title[96], artist[64], album[128], full[128];
    int ht = json_get_str(jb, jlen, "title", title, sizeof(title));
    int ha = json_get_str(jb, jlen, "artist", artist, sizeof(artist));
    int hal = json_get_str(jb, jlen, "album", album, sizeof(album));
    if (hal >= 0 &&
        g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_set_album) + sizeof(void *)) &&
        g_api->stream_set_album) {
        g_api->stream_set_album(album);
    }
    if (ht > 0 && ha > 0) {
        uint32_t p = append_str(full, 0u, sizeof(full), artist);
        p = append_str(full, p, sizeof(full), " - ");
        (void)append_str(full, p, sizeof(full), title);
        g_api->stream_set_title(full);
    } else if (ht > 0) {
        g_api->stream_set_title(title);
    }
}

static void handle_time_reply(const uint8_t *buf, uint32_t len)
{
    if (!g_api)
        return;
    uint64_t now_us = g_api->time_us64 ? g_api->time_us64() : (uint64_t)g_api->time_us();
    int32_t rtt_us = (int32_t)(now_us - g_time_tx_us);
    int32_t raw_off = 0;
    if (len >= 8u) {
        int32_t l_sec  = (int32_t)rd32le(buf + 0u);
        int32_t l_usec = (int32_t)rd32le(buf + 4u);
        if (l_sec > -2000 && l_sec < 2000)
            raw_off = l_sec * 1000000 + l_usec - (rtt_us >> 1);
    } else {
        int32_t s_sec  = (int32_t)rd32le(g_hdr + 6u);
        int32_t s_usec = (int32_t)rd32le(g_hdr + 10u);
        int32_t r_sec  = (int32_t)rd32le(g_hdr + 14u);
        int32_t r_usec = (int32_t)rd32le(g_hdr + 18u);
        raw_off = (r_sec - s_sec) * 1000000 + (r_usec - s_usec) - (rtt_us >> 1);
    }
    if (g_offset_us == 0)
        g_offset_us = raw_off;
    else
        g_offset_us += (raw_off - g_offset_us) >> 2;
}

static void maybe_micro_slip(void)
{
    if (!g_api || !g_api->audio_dma_slip || !g_api->stream_get_dma_fill || !g_api->stream_get_dma_size)
        return;
    uint32_t now_ms = g_api->net_now_ms ? g_api->net_now_ms() : 0u;
    if (g_last_slip_ms != 0u && (uint32_t)(now_ms - g_last_slip_ms) < 20u)
        return;

    uint32_t sz   = g_api->stream_get_dma_size();
    uint32_t fill = g_api->stream_get_dma_fill();
    if (sz < 4096u || fill == 0u)
        return;

    uint32_t target = sz >> 1;
    uint32_t band   = sz >> 3;
    if (fill > (target + band)) {
        (void)g_api->audio_dma_slip(-1);
        g_last_slip_ms = now_ms;
    } else if (fill < (target - band)) {
        (void)g_api->audio_dma_slip(+1);
        g_last_slip_ms = now_ms;
    }
}

static void reset_rx_parser(void)
{
    g_rx_state   = RX_HDR;
    g_hdr_pos    = 0u;
    g_msg_type   = 0u;
    g_msg_id     = 0u;
    g_msg_rem    = 0u;
    g_body_len   = 0u;
    g_body_pos   = 0u;
    g_whdr_pos   = 0u;
    g_wchunk_rem = 0u;
    g_in_chdr    = 0;
}

static int parse_host_port(const char *arg)
{
    if (!arg || !arg[0])
        return -1;
    uint32_t i = 0u;
    while (arg[i] && arg[i] != ':' && (i + 1u) < sizeof(g_host_str)) {
        g_host_str[i] = arg[i];
        i++;
    }
    g_host_str[i] = 0;
    if (i == 0u)
        return -1;

    uint32_t port = SNAP_DEFAULT_PORT;
    if (arg[i] == ':' && arg[i + 1u] >= '0' && arg[i + 1u] <= '9') {
        port = 0u;
        uint32_t j = i + 1u;
        while (arg[j] >= '0' && arg[j] <= '9') {
            port = port * 10u + (uint32_t)(arg[j] - '0');
            j++;
        }
        if (port == 0u || port > 65535u)
            return -1;
    }
    g_port = (uint16_t)port;

    uint32_t ip = 0u;
    if (g_api->net_parse_ipv4 && g_api->net_parse_ipv4(g_host_str, &ip) == 0) {
        g_host_ip = ip;
        return 0;
    }
    if (g_api->net_dns_resolve && g_api->net_dns_resolve(g_host_str, &ip, 1500u) == 0) {
        g_host_ip = ip;
        return 0;
    }
    return -1;
}

static int snap_start(const char *arg)
{
    if (!g_api || !g_api->net_tcp_connect || !g_api->stream_reset)
        return -1;
    if (g_sock >= 0 && g_api->net_tcp_close) {
        g_api->net_tcp_close(g_sock);
        g_sock = -1;
    }
    if (parse_host_port(arg) != 0)
        return -2;
    int s = g_api->net_tcp_connect(g_host_ip, g_port);
    if (s < 0)
        return -3;

    g_sock         = s;
    g_running      = 1;
    g_hello_sent   = 0;
    g_next_id      = 1u;
    g_last_time_id = 0u;
    g_last_time_ms = 0u;
    g_last_slip_ms = 0u;
    g_reconn_ms    = 0u;
    g_offset_us    = 0;
    g_chunks_rx    = 0u;
    g_last_vol     = -1;
    g_last_mute    = -1;
    g_have_codec   = 0;
    reset_rx_parser();
    g_api->stream_reset("snapcast", arg ? arg : "");
    if (g_api->stream_set_title)
        g_api->stream_set_title(g_host_str);
    return 0;
}

static void snap_stop(void)
{
    g_running    = 0;
    g_hello_sent = 0;
    if (g_api && g_sock >= 0 && g_api->net_tcp_close)
        g_api->net_tcp_close(g_sock);
    g_sock = -1;
    reset_rx_parser();
}

static void snap_poll(void)
{
    if (!g_running || !g_api)
        return;

    uint32_t now_ms = g_api->net_now_ms ? g_api->net_now_ms() : 0u;
    if (g_sock < 0) {
        if (now_ms != 0u && (uint32_t)(now_ms - g_reconn_ms) >= 1500u && g_api->net_tcp_connect) {
            int ns = g_api->net_tcp_connect(g_host_ip, g_port);
            if (ns >= 0) {
                g_sock       = ns;
                g_hello_sent = 0;
                reset_rx_parser();
            }
            g_reconn_ms = now_ms;
        }
        return;
    }

    int st = g_api->net_tcp_state ? g_api->net_tcp_state(g_sock) : 0;
    if (st == 0 || st >= 8) {
        if (g_api->net_tcp_close)
            g_api->net_tcp_close(g_sock);
        g_sock      = -1;
        g_reconn_ms = now_ms;
        return;
    }
    if (st != SNAP_TCP_ESTABLISHED)
        return;

    if (!g_hello_sent) {
        if (send_hello() == 0) {
            g_hello_sent   = 1;
            g_last_time_ms = now_ms;
            (void)send_time_req();
        }
        return;
    }

    if ((uint32_t)(now_ms - g_last_time_ms) >= 1000u) {
        g_last_time_ms = now_ms;
        (void)send_time_req();
    }

    for (int iter = 0; iter < 16; iter++) {
        uint32_t avail = g_api->net_tcp_avail ? g_api->net_tcp_avail(g_sock) : 0u;
        if (avail == 0u)
            break;

        if (g_rx_state == RX_HDR) {
            uint32_t need = 26u - g_hdr_pos;
            int got = g_api->net_tcp_recv(g_sock, g_hdr + g_hdr_pos, need);
            if (got <= 0)
                break;
            g_hdr_pos += (uint32_t)got;
            if (g_hdr_pos == 26u) {
                g_msg_type = rd16le(g_hdr + 0u);
                g_msg_id   = rd16le(g_hdr + 2u);
                g_msg_rem  = rd32le(g_hdr + 22u);
                g_hdr_pos  = 0u;
                if (g_msg_type == SNAP_MSG_WIRE_CHUNK && g_msg_rem >= 12u) {
                    g_whdr_pos = 0u;
                    g_rx_state = RX_WCHUNK_HDR;
                } else if (g_msg_rem == 0u) {
                    if (g_msg_type == SNAP_MSG_TIME)
                        handle_time_reply(g_body, 0u);
                    g_rx_state = RX_HDR;
                } else if (g_msg_type == SNAP_MSG_CODEC_HDR) {
                    g_body_len = (g_msg_rem <= 96u) ? g_msg_rem : 96u;
                    g_body_pos = 0u;
                    g_rx_state = RX_BODY;
                } else {
                    g_body_len = (g_msg_rem <= sizeof(g_body)) ? g_msg_rem : (uint32_t)sizeof(g_body);
                    g_body_pos = 0u;
                    g_rx_state = RX_BODY;
                }
            }
        } else if (g_rx_state == RX_BODY) {
            uint32_t need = g_body_len - g_body_pos;
            int got = g_api->net_tcp_recv(g_sock, g_body + g_body_pos, need);
            if (got <= 0)
                break;
            g_body_pos += (uint32_t)got;
            g_msg_rem  -= (uint32_t)got;
            if (g_body_pos == g_body_len) {
                if (g_msg_type == SNAP_MSG_CODEC_HDR) {
                    uint32_t rem_pay = handle_codec_hdr(g_body, g_body_len);
                    if (rem_pay > 0u && g_msg_rem > 0u) {
                        g_wchunk_rem = (rem_pay <= g_msg_rem) ? rem_pay : g_msg_rem;
                        g_in_chdr    = 1;
                        g_rx_state   = RX_WCHUNK_DATA;
                        continue;
                    }
                } else if (g_msg_type == SNAP_MSG_SETTINGS) {
                    handle_settings(g_body, g_body_len);
                } else if (g_msg_type == SNAP_MSG_TIME) {
                    handle_time_reply(g_body, g_body_len);
                } else if (g_msg_type == SNAP_MSG_STREAMTAGS) {
                    handle_stream_tags(g_body, g_body_len);
                }
                g_rx_state = (g_msg_rem > 0u) ? RX_DRAIN : RX_HDR;
            }
        } else if (g_rx_state == RX_WCHUNK_HDR) {
            uint32_t need = 12u - g_whdr_pos;
            int got = g_api->net_tcp_recv(g_sock, g_whdr + g_whdr_pos, need);
            if (got <= 0)
                break;
            g_whdr_pos += (uint32_t)got;
            g_msg_rem  -= (uint32_t)got;
            if (g_whdr_pos == 12u) {
                uint32_t dlen = rd32le(g_whdr + 8u);
                g_wchunk_rem = (dlen <= g_msg_rem) ? dlen : g_msg_rem;
                g_in_chdr    = 0;
                g_rx_state   = (g_wchunk_rem > 0u) ? RX_WCHUNK_DATA : ((g_msg_rem > 0u) ? RX_DRAIN : RX_HDR);
            }
        } else if (g_rx_state == RX_WCHUNK_DATA) {
            uint32_t sfree = g_api->stream_in_free ? g_api->stream_in_free() : 512u;
            if (sfree == 0u)
                break;
            uint32_t chunk = (g_wchunk_rem < 512u) ? g_wchunk_rem : 512u;
            if (chunk > sfree)
                chunk = sfree;
            uint8_t tmp[512];
            int got = g_api->net_tcp_recv(g_sock, tmp, chunk);
            if (got <= 0)
                break;
            if (g_api->stream_push_bytes)
                (void)g_api->stream_push_bytes(tmp, (uint32_t)got);
            g_wchunk_rem -= (uint32_t)got;
            g_msg_rem    -= (uint32_t)got;
            if (g_wchunk_rem == 0u) {
                if (!g_in_chdr) {
                    g_chunks_rx++;
                    maybe_micro_slip();
                }
                g_in_chdr  = 0;
                g_rx_state = (g_msg_rem > 0u) ? RX_DRAIN : RX_HDR;
            }
        } else {
            uint8_t trash[256];
            uint32_t take = (g_msg_rem < sizeof(trash)) ? g_msg_rem : (uint32_t)sizeof(trash);
            int got = g_api->net_tcp_recv(g_sock, trash, take);
            if (got <= 0)
                break;
            g_msg_rem -= (uint32_t)got;
            if (g_msg_rem == 0u)
                g_rx_state = RX_HDR;
        }
    }
}

static const pmod_proto_ops_t g_snap_proto = {
    .name  = "snapcast",
    .start = snap_start,
    .stop  = snap_stop,
    .poll  = snap_poll
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < sizeof(pmod_kernel_api_t) || !api->net_tcp_connect || !api->stream_push_bytes)
        return -2;
    g_api = api;
    if (api->log_puts)
        api->log_puts("SNAPCAST_PMOD INIT OK\n");
    return api->register_proto(&g_snap_proto);
}

void PMOD_EXIT_FN(void)
{
    snap_stop();
    g_api = 0;
}
