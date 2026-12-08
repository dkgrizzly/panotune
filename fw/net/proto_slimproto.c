// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Clean-Room SlimProto / Lyrion Music Server (LMS) Protocol Client

#include "proto_slimproto.h"

#ifndef NET_HOST_TEST
#include "net_stack.h"
#include "stream_engine.h"
#include "wm8750.h"
#endif

static inline uint16_t rd16be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void wr16be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline void wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

#ifndef NET_HOST_TEST
static int tag_eq(const uint8_t *a, const char *b)
{
    return a[0] == (uint8_t)b[0] && a[1] == (uint8_t)b[1] &&
           a[2] == (uint8_t)b[2] && a[3] == (uint8_t)b[3];
}
#endif

void proto_slim_build_helo(const uint8_t mac[6], uint8_t *out_pkt, uint32_t *out_len)
{
    static const char caps[] = "Model=panotune,ModelName=PanoTune,MaxSampleRate=96000,pcm,flc,mp3";
    uint32_t clen = (uint32_t)(sizeof(caps) - 1u);
    uint32_t plen = 36u + clen;
    for (uint32_t i = 0u; i < 8u + plen; i++)
        out_pkt[i] = 0u;

    out_pkt[0] = 'H'; out_pkt[1] = 'E'; out_pkt[2] = 'L'; out_pkt[3] = 'O';
    wr32be(out_pkt + 4u, plen);

    uint8_t *p = out_pkt + 8u;
    p[0] = 12u; // Squeezelite device ID
    p[1] = 1u;  // Revision
    for (int i = 0; i < 6; i++)
        p[2 + i] = mac[i];
    for (int i = 0; i < 16; i++)
        p[8 + i] = (uint8_t)(mac[i % 6] ^ (uint8_t)(0xA0u + (uint8_t)i));
    p[34] = 'E'; p[35] = 'N';
    for (uint32_t i = 0u; i < clen; i++)
        p[36u + i] = (uint8_t)caps[i];
    *out_len = 8u + plen;
}

void proto_slim_build_stat(const char ev[4], uint32_t buf_sz, uint32_t buf_full,
                           uint64_t bytes_rx, uint32_t now_ms,
                           uint32_t out_sz, uint32_t out_full,
                           uint32_t elapsed_ms, uint32_t srv_ts,
                           uint8_t *out_pkt, uint32_t *out_len)
{
    const uint32_t plen = 53u;
    for (uint32_t i = 0u; i < 8u + plen; i++)
        out_pkt[i] = 0u;

    out_pkt[0] = 'S'; out_pkt[1] = 'T'; out_pkt[2] = 'A'; out_pkt[3] = 'T';
    wr32be(out_pkt + 4u, plen);

    uint8_t *p = out_pkt + 8u;
    p[0] = (uint8_t)ev[0]; p[1] = (uint8_t)ev[1]; p[2] = (uint8_t)ev[2]; p[3] = (uint8_t)ev[3];
    wr32be(p + 7u,  buf_sz);
    wr32be(p + 11u, buf_full);
    wr32be(p + 15u, (uint32_t)(bytes_rx >> 32));
    wr32be(p + 19u, (uint32_t)(bytes_rx & 0xFFFFFFFFu));
    wr16be(p + 23u, 0xFFFFu);
    wr32be(p + 25u, now_ms);
    wr32be(p + 29u, out_sz);
    wr32be(p + 33u, out_full);
    wr32be(p + 37u, elapsed_ms / 1000u);
    wr32be(p + 43u, elapsed_ms);
    wr32be(p + 47u, srv_ts);
    *out_len = 8u + plen;
}

uint8_t proto_slim_audg_to_vol(uint32_t gain_q16_l, uint32_t gain_q16_r)
{
    uint32_t g = (gain_q16_l > gain_q16_r) ? gain_q16_l : gain_q16_r;
    if (g >= 65536u)
        return 100u;
    uint32_t pct = (g * 100u + 32768u) >> 16;
    return (uint8_t)((pct > 100u) ? 100u : pct);
}

#ifndef NET_HOST_TEST

typedef enum {
    SLIM_IDLE = 0,
    SLIM_CTRL_CONNECTING,
    SLIM_CTRL_READY
} slim_state_t;

typedef enum {
    SSTR_NONE = 0,
    SSTR_CONNECTING,
    SSTR_HDR,
    SSTR_BODY
} sstr_state_t;

static slim_state_t g_sstate    = SLIM_IDLE;
static int          g_ctrl_sock = -1;
static uint32_t     g_ctrl_ip   = 0u;
static uint16_t     g_ctrl_port = 3483u;
static uint8_t      g_rx_buf[2048];
static uint32_t     g_rx_len    = 0u;
static uint32_t     g_next_stmt = 0u;

static sstr_state_t g_str_state = SSTR_NONE;
static int          g_str_sock  = -1;
static char         g_str_req[384];
static uint32_t     g_str_rlen  = 0u;
static char         g_shdr[2048];
static uint32_t     g_shdr_len  = 0u;
static int          g_sent_stms = 0;

static void send_stat(const char ev[4], uint32_t srv_ts)
{
    if (g_ctrl_sock < 0 || net_tcp_state(g_ctrl_sock) != TCP_ESTABLISHED)
        return;
    uint8_t pkt[80];
    uint32_t len = 0u;
    uint32_t sr = stream_get_rate();
    uint32_t sr100 = (sr >= 100u) ? (sr / 100u) : 480u;
    uint32_t elapsed_ms = (stream_get_frames_decoded() / sr100) * 10u;
    proto_slim_build_stat(ev, 256u * 1024u, stream_in_avail(),
                          (uint64_t)stream_get_bytes_in(), net_now_ms(),
                          stream_get_dma_size(), stream_get_dma_fill(),
                          elapsed_ms, srv_ts, pkt, &len);
    (void)net_tcp_send(g_ctrl_sock, pkt, len);
}

static uint32_t map_pcm_sr(uint8_t code)
{
    switch (code) {
        case '0': return 11025u;
        case '1': return 22050u;
        case '2': return 32000u;
        case '3': return 44100u;
        case '4': return 48000u;
        case '5': return 8000u;
        case '6': return 12000u;
        case '7': return 16000u;
        case '8': return 24000u;
        case '9': return 96000u;
        case ':': return 88200u;
        default:  return 44100u;
    }
}

static void handle_strm(const uint8_t *p, uint32_t len)
{
    if (len < 24u)
        return;
    uint8_t cmd = p[0];
    if (cmd == 't') {
        send_stat("STMt", rd32be(p + 14u));
        return;
    }
    if (cmd == 'q') {
        if (g_str_sock >= 0) {
            net_tcp_close(g_str_sock);
            g_str_sock = -1;
        }
        g_str_state = SSTR_NONE;
        stream_stop();
        send_stat("STMf", 0u);
        return;
    }
    if (cmd == 'p') {
        stream_pause(1);
        send_stat("STMp", 0u);
        return;
    }
    if (cmd == 'u') {
        stream_pause(0);
        send_stat("STMr", 0u);
        return;
    }
    if (cmd == 'f') {
        stream_reset("slimproto", "flush");
        send_stat("STMf", 0u);
        return;
    }
    if (cmd == 's') {
        if (g_str_sock >= 0) {
            net_tcp_close(g_str_sock);
            g_str_sock = -1;
        }
        stream_reset("slimproto", "LMS Stream");
        stream_set_title("SlimProto LMS");
        g_sent_stms = 0;

        uint8_t fmt = p[2];
        if (fmt == 'p') {
            if (p[3] == '?' || p[4] == '?') {
                stream_set_hint(STREAM_CODEC_AUTO, 0u, 16u, 2u, 0u);
            } else {
                uint8_t bits = (p[3] == '3') ? 24u : 16u;
                uint32_t sr  = map_pcm_sr(p[4]);
                uint8_t ch   = (p[5] == '1') ? 1u : 2u;
                uint8_t be   = (p[6] == '0') ? 1u : 0u;
                stream_set_hint(STREAM_CODEC_PCM, sr, bits, ch, be);
            }
        } else if (fmt == 'f') {
            stream_set_hint(STREAM_CODEC_FLAC, 0u, 16u, 2u, 0u);
        } else if (fmt == 'm') {
            stream_set_hint(STREAM_CODEC_MP3, 0u, 16u, 2u, 0u);
        }

        uint16_t sport = rd16be(p + 18u);
        if (sport == 0u) sport = 9000u;
        uint32_t sip   = rd32be(p + 20u);
        if (sip == 0u) sip = g_ctrl_ip;

        g_str_rlen = len - 24u;
        if (g_str_rlen > sizeof(g_str_req) - 1u)
            g_str_rlen = sizeof(g_str_req) - 1u;
        if (g_str_rlen > 0u) {
            for (uint32_t i = 0u; i < g_str_rlen; i++)
                g_str_req[i] = (char)p[24u + i];
        } else {
            static const char def_get[] = "GET /stream HTTP/1.0\r\n\r\n";
            g_str_rlen = (uint32_t)(sizeof(def_get) - 1u);
            for (uint32_t i = 0u; i < g_str_rlen; i++)
                g_str_req[i] = def_get[i];
        }
        g_shdr_len  = 0u;
        g_str_sock  = net_tcp_connect(sip, sport);
        g_str_state = (g_str_sock >= 0) ? SSTR_CONNECTING : SSTR_NONE;
        send_stat("STMc", 0u);
    }
}

static void handle_ctrl_frame(const uint8_t *tag, const uint8_t *pay, uint32_t plen)
{
    if (tag_eq(tag, "strm")) {
        handle_strm(pay, plen);
    } else if (tag_eq(tag, "audg") && plen >= 18u) {
        uint32_t gl  = rd32be(pay + 10u);
        uint32_t gr  = rd32be(pay + 14u);
        uint8_t  vol = proto_slim_audg_to_vol(gl, gr);
        (void)wm8750_set_volume(vol);
        (void)wm8750_set_mute(vol == 0u);
    } else if (tag_eq(tag, "setd") && plen >= 1u && pay[0] == 0u && plen == 1u) {
        static const char pname[] = "PanoTune";
        uint8_t pkt[24];
        pkt[0] = 'S'; pkt[1] = 'E'; pkt[2] = 'T'; pkt[3] = 'D';
        wr32be(pkt + 4u, 1u + (uint32_t)sizeof(pname));
        pkt[8] = 0u;
        for (uint32_t i = 0u; i < (uint32_t)sizeof(pname); i++)
            pkt[9u + i] = (uint8_t)pname[i];
        (void)net_tcp_send(g_ctrl_sock, pkt, 9u + (uint32_t)sizeof(pname));
    }
}

int proto_slim_connect(const char *host, uint16_t port)
{
    proto_slim_stop();
    uint32_t ip = 0u;
    if (net_dns_resolve(host, &ip, 2500u) != 0)
        return -1;
    g_ctrl_ip   = ip;
    g_ctrl_port = port ? port : 3483u;
    g_rx_len    = 0u;
    g_ctrl_sock = net_tcp_connect(ip, g_ctrl_port);
    if (g_ctrl_sock < 0)
        return -1;
    g_sstate = SLIM_CTRL_CONNECTING;
    return 0;
}

void proto_slim_stop(void)
{
    if (g_str_sock >= 0) {
        net_tcp_close(g_str_sock);
        g_str_sock = -1;
    }
    if (g_ctrl_sock >= 0) {
        net_tcp_close(g_ctrl_sock);
        g_ctrl_sock = -1;
    }
    g_sstate    = SLIM_IDLE;
    g_str_state = SSTR_NONE;
}

int proto_slim_is_connected(void)
{
    return g_sstate == SLIM_CTRL_READY;
}

static void poll_stream_sock(void)
{
    if (g_str_state == SSTR_NONE || g_str_sock < 0)
        return;
    tcp_state_t ts = net_tcp_state(g_str_sock);
    if (ts == TCP_CLOSED) {
        stream_set_eos();
        g_str_state = SSTR_NONE;
        g_str_sock  = -1;
        send_stat("STMu", 0u);
        return;
    }
    if (g_str_state == SSTR_CONNECTING) {
        if (ts == TCP_ESTABLISHED || ts == TCP_CLOSE_WAIT) {
            (void)net_tcp_send(g_str_sock, g_str_req, g_str_rlen);
            g_str_state = SSTR_HDR;
        }
        return;
    }
    if (g_str_state == SSTR_HDR) {
        while (g_shdr_len + 1u < sizeof(g_shdr) && net_tcp_avail(g_str_sock) > 0u) {
            int n = net_tcp_recv(g_str_sock, g_shdr + g_shdr_len, sizeof(g_shdr) - 1u - g_shdr_len);
            if (n <= 0) break;
            g_shdr_len += (uint32_t)n;
            g_shdr[g_shdr_len] = 0;
        }
        uint32_t end = 0u;
        for (uint32_t i = 0u; i + 3u < g_shdr_len; i++) {
            if (g_shdr[i] == '\r' && g_shdr[i + 1u] == '\n' &&
                g_shdr[i + 2u] == '\r' && g_shdr[i + 3u] == '\n') {
                end = i + 4u;
                break;
            }
        }
        if (end > 0u) {
            g_str_state = SSTR_BODY;
            send_stat("STMh", 0u);
            if (g_shdr_len > end)
                (void)stream_push_bytes((const uint8_t *)(g_shdr + end), g_shdr_len - end);
        }
        return;
    }
    if (g_str_state == SSTR_BODY) {
        uint8_t buf[2048];
        while (stream_in_free() > 4096u && net_tcp_avail(g_str_sock) > 0u) {
            uint32_t sp   = stream_in_free();
            uint32_t want = (sp < sizeof(buf)) ? sp : sizeof(buf);
            int n = net_tcp_recv(g_str_sock, buf, want);
            if (n <= 0) break;
            (void)stream_push_bytes(buf, (uint32_t)n);
        }
        stream_pump();
        if (!g_sent_stms && (stream_get_state() == STREAM_PLAYING || ts == TCP_CLOSE_WAIT)) {
            g_sent_stms = 1;
            send_stat("STMs", 0u);
        }
        if (ts == TCP_CLOSE_WAIT && net_tcp_avail(g_str_sock) == 0u) {
            stream_set_eos();
            send_stat("STMd", 0u);
            net_tcp_close(g_str_sock);
            g_str_sock  = -1;
            g_str_state = SSTR_NONE;
        }
    }
}

void proto_slim_poll(void)
{
    if (g_sstate == SLIM_IDLE || g_ctrl_sock < 0)
        return;
    tcp_state_t ts = net_tcp_state(g_ctrl_sock);
    if (ts == TCP_CLOSED || ts == TCP_CLOSE_WAIT) {
        proto_slim_stop();
        return;
    }
    if (g_sstate == SLIM_CTRL_CONNECTING) {
        if (ts == TCP_ESTABLISHED) {
            uint8_t mac[6], helo[160];
            uint32_t hlen = 0u;
            net_get_mac(mac);
            proto_slim_build_helo(mac, helo, &hlen);
            (void)net_tcp_send(g_ctrl_sock, helo, hlen);
            g_sstate    = SLIM_CTRL_READY;
            g_next_stmt = net_now_ms() + 1000u;
        }
        return;
    }

    while (g_rx_len < sizeof(g_rx_buf) && net_tcp_avail(g_ctrl_sock) > 0u) {
        int n = net_tcp_recv(g_ctrl_sock, g_rx_buf + g_rx_len, sizeof(g_rx_buf) - g_rx_len);
        if (n <= 0) break;
        g_rx_len += (uint32_t)n;
    }

    uint32_t pos = 0u;
    while (pos + 6u <= g_rx_len) {
        uint16_t flen = rd16be(g_rx_buf + pos);
        if (flen < 4u || flen > sizeof(g_rx_buf) - 2u) {
            pos = g_rx_len;
            break;
        }
        if (pos + 2u + flen > g_rx_len)
            break;
        handle_ctrl_frame(g_rx_buf + pos + 2u, g_rx_buf + pos + 6u, flen - 4u);
        pos += 2u + flen;
    }
    if (pos > 0u) {
        uint32_t rem = g_rx_len - pos;
        for (uint32_t i = 0u; i < rem; i++)
            g_rx_buf[i] = g_rx_buf[pos + i];
        g_rx_len = rem;
    }

    poll_stream_sock();

    uint32_t now = net_now_ms();
    if ((int32_t)(now - g_next_stmt) >= 0) {
        g_next_stmt = now + 1000u;
        send_stat("STMt", 0u);
    }
}
#endif
