// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Loadable SlimProto / Lyrion Music Server (LMS) Protocol Module (slimproto.pmod)

#include "pmod_loader.h"
#include "http_chunk.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN slimproto_pmod_init
#define PMOD_EXIT_FN slimproto_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define SLIM_TCP_CLOSED      0
#define SLIM_TCP_ESTABLISHED 5
#define SLIM_TCP_CLOSE_WAIT  8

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

static const pmod_kernel_api_t *g_api = 0;

static slim_state_t     g_sstate    = SLIM_IDLE;
#define SLIM_RX_SIZE 2048u
#define SLIM_RX_MASK (SLIM_RX_SIZE - 1u)

static int              g_ctrl_sock = -1;
static uint32_t         g_ctrl_ip   = 0u;
static uint16_t         g_ctrl_port = 3483u;
static uint8_t          g_rx_buf[SLIM_RX_SIZE];
static uint32_t         g_rx_head   = 0u;
static uint32_t         g_rx_len    = 0u;
static uint32_t         g_next_stmt = 0u;

static sstr_state_t     g_str_state = SSTR_NONE;
static int              g_str_sock  = -1;
static char             g_str_req[384];
static uint32_t         g_str_rlen  = 0u;
static char             g_shdr[2048];
static uint32_t         g_shdr_len  = 0u;
static uint8_t          g_sbuf[2048];
static http_chunk_dec_t g_str_chk;
static int              g_sent_stms = 0;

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

static int tag_eq(const uint8_t *a, const char *b)
{
    return a[0] == (uint8_t)b[0] && a[1] == (uint8_t)b[1] &&
           a[2] == (uint8_t)b[2] && a[3] == (uint8_t)b[3];
}

void slimproto_build_helo(const uint8_t mac[6], uint8_t *out_pkt, uint32_t *out_len)
{
    static const char base_caps[] = "Model=panotune,ModelName=PanoTune,MaxSampleRate=96000,pcm";
    int has_flac = (!g_api || !g_api->codec_has || g_api->codec_has("flac")) ? 1 : 0;
    int has_mp3  = (!g_api || !g_api->codec_has || g_api->codec_has("mp3"))  ? 1 : 0;
    uint32_t blen = (uint32_t)(sizeof(base_caps) - 1u);
    uint32_t clen = blen + (has_flac ? 4u : 0u) + (has_mp3 ? 4u : 0u);
    uint32_t plen = 36u + clen;
    for (uint32_t i = 0u; i < 8u + plen; i++)
        out_pkt[i] = 0u;

    out_pkt[0] = 'H'; out_pkt[1] = 'E'; out_pkt[2] = 'L'; out_pkt[3] = 'O';
    wr32be(out_pkt + 4u, plen);

    uint8_t *p = out_pkt + 8u;
    p[0] = 12u; /* Squeezelite device ID */
    p[1] = 1u;  /* Revision */
    for (int i = 0; i < 6; i++)
        p[2 + i] = mac[i];
    for (int i = 0; i < 16; i++)
        p[8 + i] = (uint8_t)(mac[i % 6] ^ (uint8_t)(0xA0u + (uint8_t)i));
    p[34] = 'E'; p[35] = 'N';
    uint32_t cp = 36u;
    for (uint32_t i = 0u; i < blen; i++)
        p[cp++] = (uint8_t)base_caps[i];
    if (has_flac) {
        p[cp++] = ','; p[cp++] = 'f'; p[cp++] = 'l'; p[cp++] = 'c';
    }
    if (has_mp3) {
        p[cp++] = ','; p[cp++] = 'm'; p[cp++] = 'p'; p[cp++] = '3';
    }
    *out_len = 8u + plen;
}

void slimproto_build_stat(const char ev[4], uint32_t buf_sz, uint32_t buf_full,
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

uint8_t slimproto_audg_to_vol(uint32_t gain_q16_l, uint32_t gain_q16_r)
{
    uint32_t g = (gain_q16_l > gain_q16_r) ? gain_q16_l : gain_q16_r;
    if (g >= 65536u)
        return 100u;
    uint32_t pct = (g * 100u + 32768u) >> 16;
    return (uint8_t)((pct > 100u) ? 100u : pct);
}

static void slim_chunk_sink(const uint8_t *data, uint32_t len, void *ctx)
{
    (void)ctx;
    if (g_api && g_api->stream_push_bytes)
        (void)g_api->stream_push_bytes(data, len);
}

static void send_stat(const char ev[4], uint32_t srv_ts)
{
    if (!g_api || g_ctrl_sock < 0 || !g_api->net_tcp_state ||
        g_api->net_tcp_state(g_ctrl_sock) != SLIM_TCP_ESTABLISHED)
        return;

    pmod_player_info_t info;
    uint32_t sr = 48000u, frames = 0u;
    if (g_api->player_get_info && g_api->player_get_info(&info) == 0) {
        if (info.sample_rate) sr = info.sample_rate;
        frames = info.frames_played;
    }
    uint32_t sr100      = (sr >= 100u) ? (sr / 100u) : 480u;
    uint32_t elapsed_ms = (frames / sr100) * 10u;
    uint32_t buf_full   = g_api->stream_in_avail ? g_api->stream_in_avail() : 0u;
    uint32_t bytes_rx   = g_api->stream_get_bytes_in ? g_api->stream_get_bytes_in() : 0u;
    uint32_t now_ms     = g_api->net_now_ms ? g_api->net_now_ms() : 0u;
    uint32_t out_sz     = g_api->stream_get_dma_size ? g_api->stream_get_dma_size() : 65536u;
    uint32_t out_full   = g_api->stream_get_dma_fill ? g_api->stream_get_dma_fill() : 0u;

    uint8_t pkt[80];
    uint32_t len = 0u;
    slimproto_build_stat(ev, 256u * 1024u, buf_full, (uint64_t)bytes_rx, now_ms,
                         out_sz, out_full, elapsed_ms, srv_ts, pkt, &len);
    (void)g_api->net_tcp_send(g_ctrl_sock, pkt, len);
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
    if (!g_api || len < 24u)
        return;
    uint8_t cmd = p[0];
    if (cmd == 't') {
        send_stat("STMt", rd32be(p + 14u));
        return;
    }
    if (cmd == 'q') {
        if (g_str_sock >= 0 && g_api->net_tcp_close) {
            g_api->net_tcp_close(g_str_sock);
            g_str_sock = -1;
        }
        g_str_state = SSTR_NONE;
        if (g_api->stream_stop)
            g_api->stream_stop();
        send_stat("STMf", 0u);
        return;
    }
    if (cmd == 'p') {
        if (g_api->player_pause)
            g_api->player_pause(1);
        send_stat("STMp", 0u);
        return;
    }
    if (cmd == 'u') {
        if (g_api->player_pause)
            g_api->player_pause(0);
        send_stat("STMr", 0u);
        return;
    }
    if (cmd == 'f') {
        if (g_api->stream_reset)
            g_api->stream_reset("slimproto", "flush");
        send_stat("STMf", 0u);
        return;
    }
    if (cmd == 's') {
        if (g_str_sock >= 0 && g_api->net_tcp_close) {
            g_api->net_tcp_close(g_str_sock);
            g_str_sock = -1;
        }
        if (g_api->stream_reset)
            g_api->stream_reset("slimproto", "LMS Stream");
        if (g_api->stream_set_title)
            g_api->stream_set_title("SlimProto LMS");
        g_sent_stms = 0;

        uint8_t fmt = p[2];
        if (g_api->stream_set_hint) {
            if (fmt == 'p') {
                if (p[3] == '?' || p[4] == '?') {
                    g_api->stream_set_hint(0 /* STREAM_CODEC_AUTO */, 0u, 16u, 2u, 0u);
                } else {
                    uint8_t  bits = (p[3] == '3') ? 24u : 16u;
                    uint32_t sr   = map_pcm_sr(p[4]);
                    uint8_t  ch   = (p[5] == '1') ? 1u : 2u;
                    uint8_t  be   = (p[6] == '0') ? 1u : 0u;
                    g_api->stream_set_hint(1 /* STREAM_CODEC_PCM */, sr, bits, ch, be);
                }
            } else if (fmt == 'f') {
                g_api->stream_set_hint(3 /* STREAM_CODEC_FLAC */, 0u, 16u, 2u, 0u);
            } else if (fmt == 'm') {
                g_api->stream_set_hint(4 /* STREAM_CODEC_MP3 */, 0u, 16u, 2u, 0u);
            }
        }

        uint16_t sport = rd16be(p + 18u);
        if (sport == 0u) sport = 9000u;
        uint32_t sip = rd32be(p + 20u);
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
        g_shdr_len = 0u;
        http_chunk_reset(&g_str_chk, 0);
        g_str_sock  = g_api->net_tcp_connect(sip, sport);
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
        uint8_t  vol = slimproto_audg_to_vol(gl, gr);
        if (g_api->wm8750_set_volume)
            (void)g_api->wm8750_set_volume(vol);
        if (g_api->wm8750_set_mute)
            (void)g_api->wm8750_set_mute(vol == 0u);
    } else if (tag_eq(tag, "setd") && plen == 1u && pay[0] == 0u) {
        const char *pname = pmod_api_dev_name(g_api);
        uint32_t nlen = 0u;
        while (pname[nlen] && nlen < 47u)
            nlen++;
        uint8_t pkt[64];
        pkt[0] = 'S'; pkt[1] = 'E'; pkt[2] = 'T'; pkt[3] = 'D';
        wr32be(pkt + 4u, 1u + nlen + 1u);
        pkt[8] = 0u;
        for (uint32_t i = 0u; i < nlen; i++)
            pkt[9u + i] = (uint8_t)pname[i];
        pkt[9u + nlen] = 0u;
        (void)g_api->net_tcp_send(g_ctrl_sock, pkt, 9u + nlen + 1u);
    }
}

static void slim_stop(void)
{
    if (g_str_sock >= 0 && g_api && g_api->net_tcp_close) {
        g_api->net_tcp_close(g_str_sock);
        g_str_sock = -1;
    }
    if (g_ctrl_sock >= 0 && g_api && g_api->net_tcp_close) {
        g_api->net_tcp_close(g_ctrl_sock);
        g_ctrl_sock = -1;
    }
    g_sstate    = SLIM_IDLE;
    g_str_state = SSTR_NONE;
    g_rx_head   = 0u;
    g_rx_len    = 0u;
}

static int slim_start(const char *arg)
{
    if (!g_api || !g_api->net_dns_resolve || !g_api->net_tcp_connect || !arg || !arg[0])
        return -1;
    slim_stop();

    char host[96];
    uint32_t hi = 0u, p = 0u;
    while (arg[p] && arg[p] != ':' && (hi + 1u) < sizeof(host))
        host[hi++] = arg[p++];
    host[hi] = 0;
    if (hi == 0u)
        return -2;

    uint16_t port = 3483u;
    if (arg[p] == ':') {
        p++;
        uint32_t pv = 0u;
        while (arg[p] >= '0' && arg[p] <= '9') {
            pv = pv * 10u + (uint32_t)(arg[p] - '0');
            p++;
        }
        if (pv > 0u && pv <= 65535u)
            port = (uint16_t)pv;
    }

    uint32_t ip = 0u;
    if (g_api->net_dns_resolve(host, &ip, 2500u) != 0)
        return -3;
    g_ctrl_ip   = ip;
    g_ctrl_port = port;
    g_rx_head   = 0u;
    g_rx_len    = 0u;
    g_ctrl_sock = g_api->net_tcp_connect(ip, g_ctrl_port);
    if (g_ctrl_sock < 0)
        return -4;
    g_sstate = SLIM_CTRL_CONNECTING;
    return 0;
}

static void poll_stream_sock(void)
{
    if (g_str_state == SSTR_NONE || g_str_sock < 0)
        return;
    int ts = g_api->net_tcp_state(g_str_sock);
    if (ts == SLIM_TCP_CLOSED) {
        if (g_api->stream_set_eos)
            g_api->stream_set_eos();
        g_str_state = SSTR_NONE;
        g_str_sock  = -1;
        send_stat("STMu", 0u);
        return;
    }
    if (g_str_state == SSTR_CONNECTING) {
        if (ts == SLIM_TCP_ESTABLISHED || ts == SLIM_TCP_CLOSE_WAIT) {
            (void)g_api->net_tcp_send(g_str_sock, g_str_req, g_str_rlen);
            g_str_state = SSTR_HDR;
        }
        return;
    }
    if (g_str_state == SSTR_HDR) {
        while (g_shdr_len + 1u < sizeof(g_shdr) && g_api->net_tcp_avail(g_str_sock) > 0u) {
            int n = g_api->net_tcp_recv(g_str_sock, g_shdr + g_shdr_len, sizeof(g_shdr) - 1u - g_shdr_len);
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
            http_chunk_reset(&g_str_chk, http_hdr_has_chunked(g_shdr, end));
            send_stat("STMh", 0u);
            if (g_shdr_len > end)
                http_chunk_feed(&g_str_chk, (const uint8_t *)(g_shdr + end), g_shdr_len - end,
                                slim_chunk_sink, 0);
            if (g_str_chk.done && g_api->stream_set_eos)
                g_api->stream_set_eos();
        }
        return;
    }
    if (g_str_state == SSTR_BODY) {
        uint32_t sfree = g_api->stream_in_free ? g_api->stream_in_free() : 0u;
        while (sfree > 4096u && g_api->net_tcp_avail(g_str_sock) > 0u && !g_str_chk.done) {
            uint32_t want = (sfree < sizeof(g_sbuf)) ? sfree : (uint32_t)sizeof(g_sbuf);
            int n = g_api->net_tcp_recv(g_str_sock, g_sbuf, want);
            if (n <= 0) break;
            http_chunk_feed(&g_str_chk, g_sbuf, (uint32_t)n, slim_chunk_sink, 0);
            sfree = g_api->stream_in_free ? g_api->stream_in_free() : 0u;
        }
        if (!g_sent_stms) {
            pmod_player_info_t info;
            int playing = (g_api->player_get_info && g_api->player_get_info(&info) == 0 && info.state == 2);
            if (playing || ts == SLIM_TCP_CLOSE_WAIT || g_str_chk.done) {
                g_sent_stms = 1;
                send_stat("STMs", 0u);
            }
        }
        if ((ts == SLIM_TCP_CLOSE_WAIT && g_api->net_tcp_avail(g_str_sock) == 0u) || g_str_chk.done) {
            if (g_api->stream_set_eos)
                g_api->stream_set_eos();
            send_stat("STMd", 0u);
            g_api->net_tcp_close(g_str_sock);
            g_str_sock  = -1;
            g_str_state = SSTR_NONE;
        }
    }
}

static inline uint8_t slim_rx_peek(uint32_t off)
{
    return g_rx_buf[(g_rx_head + off) & SLIM_RX_MASK];
}

static void slim_rx_consume(uint32_t n)
{
    if (n >= g_rx_len) {
        g_rx_head = 0u;
        g_rx_len  = 0u;
        return;
    }
    g_rx_head = (g_rx_head + n) & SLIM_RX_MASK;
    g_rx_len -= n;
}

static void slim_poll(void)
{
    if (!g_api || g_sstate == SLIM_IDLE || g_ctrl_sock < 0)
        return;
    int ts = g_api->net_tcp_state(g_ctrl_sock);
    if (ts == SLIM_TCP_CLOSED || ts == SLIM_TCP_CLOSE_WAIT) {
        slim_stop();
        return;
    }
    if (g_sstate == SLIM_CTRL_CONNECTING) {
        if (ts == SLIM_TCP_ESTABLISHED) {
            uint8_t mac[6], helo[160];
            uint32_t hlen = 0u;
            for (int i = 0; i < 6; i++) mac[i] = 0u;
            if (g_api->net_get_mac)
                g_api->net_get_mac(mac);
            slimproto_build_helo(mac, helo, &hlen);
            (void)g_api->net_tcp_send(g_ctrl_sock, helo, hlen);
            g_sstate    = SLIM_CTRL_READY;
            g_next_stmt = (g_api->net_now_ms ? g_api->net_now_ms() : 0u) + 1000u;
        }
        return;
    }

    while (g_rx_len < SLIM_RX_SIZE && g_api->net_tcp_avail(g_ctrl_sock) > 0u) {
        uint32_t wr_pos = (g_rx_head + g_rx_len) & SLIM_RX_MASK;
        uint32_t free_sp = SLIM_RX_SIZE - g_rx_len;
        uint32_t contig  = SLIM_RX_SIZE - wr_pos;
        uint32_t want    = (free_sp < contig) ? free_sp : contig;
        int n = g_api->net_tcp_recv(g_ctrl_sock, g_rx_buf + wr_pos, want);
        if (n <= 0) break;
        g_rx_len += (uint32_t)n;
    }

    while (g_rx_len >= 6u) {
        uint16_t flen = ((uint16_t)slim_rx_peek(0u) << 8) | slim_rx_peek(1u);
        if (flen < 4u || flen > SLIM_RX_SIZE - 2u) {
            slim_rx_consume(g_rx_len);
            break;
        }
        if (2u + (uint32_t)flen > g_rx_len)
            break;
        uint32_t f_off = (g_rx_head + 2u) & SLIM_RX_MASK;
        if (f_off + flen <= SLIM_RX_SIZE) {
            handle_ctrl_frame(g_rx_buf + f_off, g_rx_buf + f_off + 4u, (uint32_t)flen - 4u);
        } else {
            uint8_t tmp[SLIM_RX_SIZE];
            uint32_t first = SLIM_RX_SIZE - f_off;
            for (uint32_t i = 0u; i < first; i++)
                tmp[i] = g_rx_buf[f_off + i];
            for (uint32_t i = 0u; i < (uint32_t)flen - first; i++)
                tmp[first + i] = g_rx_buf[i];
            handle_ctrl_frame(tmp, tmp + 4u, (uint32_t)flen - 4u);
        }
        slim_rx_consume(2u + (uint32_t)flen);
    }

    poll_stream_sock();

    if (g_api->net_now_ms) {
        uint32_t now = g_api->net_now_ms();
        if ((int32_t)(now - g_next_stmt) >= 0) {
            g_next_stmt = now + 1000u;
            send_stat("STMt", 0u);
        }
    }
}

static const pmod_proto_ops_t g_slim_proto = {
    .name  = "slimproto",
    .start = slim_start,
    .stop  = slim_stop,
    .poll  = slim_poll
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < sizeof(pmod_kernel_api_t) || !api->net_tcp_connect || !api->stream_push_bytes)
        return -2;
    g_api = api;
    if (api->log_puts)
        api->log_puts("SLIMPROTO_PMOD INIT OK\n");
    return api->register_proto(&g_slim_proto);
}

void PMOD_EXIT_FN(void)
{
    int was_active = (g_sstate != SLIM_IDLE || g_str_state != SSTR_NONE);
    slim_stop();
    if (was_active && g_api && g_api->stream_stop)
        g_api->stream_stop();
    g_api = 0;
}
