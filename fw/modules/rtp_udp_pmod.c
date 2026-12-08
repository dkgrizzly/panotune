// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 6: Loadable UDP/RTP L16/L24 PCM Sink Module (rtp_udp.pmod)

#include "pmod_loader.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN rtp_udp_pmod_init
#define PMOD_EXIT_FN rtp_udp_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define RTP_DEFAULT_PORT 5004u

static const pmod_kernel_api_t *g_api = 0;

static int      g_running      = 0;
static uint16_t g_port         = RTP_DEFAULT_PORT;
static uint32_t g_rate         = 48000u;
static uint8_t  g_bits         = 16u;
static uint8_t  g_raw_mode     = 0u;
static int8_t   g_last_pt      = -1;
static uint8_t  g_seq_init     = 0u;
static uint16_t g_last_seq     = 0u;
static uint32_t g_rx_pkts      = 0u;
static uint32_t g_lost_pkts    = 0u;
static uint32_t g_last_slip_ms = 0u;

static uint32_t append_s(char *dst, uint32_t pos, uint32_t max_len, const char *s)
{
    while (s && *s && (pos + 1u) < max_len)
        dst[pos++] = *s++;
    if (pos < max_len)
        dst[pos] = 0;
    return pos;
}

static uint32_t append_u32(char *dst, uint32_t pos, uint32_t max_len, uint32_t v)
{
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v && n < 12);
    while (n > 0 && (pos + 1u) < max_len)
        dst[pos++] = tmp[--n];
    if (pos < max_len)
        dst[pos] = 0;
    return pos;
}

static uint32_t parse_dec(const char *s, uint32_t *idx)
{
    uint32_t i = *idx;
    uint32_t v = 0u;
    while (s[i] >= '0' && s[i] <= '9') {
        v = v * 10u + (uint32_t)(s[i] - '0');
        i++;
    }
    *idx = i;
    return v;
}

static int str_eq_raw(const char *s)
{
    return s && s[0] == 'r' && s[1] == 'a' && s[2] == 'w' && (s[3] == 0 || s[3] == ':');
}

static void rtp_udp_rx(uint32_t src_ip, uint16_t src_port,
                       const uint8_t *pkt, uint32_t len, void *ctx)
{
    (void)src_ip;
    (void)src_port;
    (void)ctx;
    if (!g_running || !g_api || !pkt || len == 0u || !g_api->stream_push_bytes)
        return;

    const uint8_t *pay = pkt;
    uint32_t       plen = len;

    if (!g_raw_mode && len >= 12u && (pkt[0] & 0xC0u) == 0x80u) {
        uint32_t cc   = (uint32_t)(pkt[0] & 0x0Fu);
        uint32_t xbit = (uint32_t)((pkt[0] >> 4) & 1u);
        uint32_t pbit = (uint32_t)((pkt[0] >> 5) & 1u);
        uint8_t  pt   = (uint8_t)(pkt[1] & 0x7Fu);
        uint16_t seq  = (uint16_t)(((uint16_t)pkt[2] << 8) | pkt[3]);

        uint32_t off = 12u + cc * 4u;
        if (off > len)
            return;
        if (xbit) {
            if ((off + 4u) > len)
                return;
            uint32_t ext_words = (uint32_t)(((uint16_t)pkt[off + 2u] << 8) | pkt[off + 3u]);
            off += 4u + ext_words * 4u;
            if (off > len)
                return;
        }
        uint32_t end = len;
        if (pbit && end > off) {
            uint32_t pad = pkt[end - 1u];
            if (pad == 0u || pad > (end - off))
                return;
            end -= pad;
        }

        if (!g_seq_init) {
            g_seq_init = 1u;
            g_last_seq = seq;
        } else {
            uint16_t diff = (uint16_t)(seq - g_last_seq);
            if (diff > 1u && diff < 1000u)
                g_lost_pkts += (uint32_t)(diff - 1u);
            g_last_seq = seq;
        }

        if ((int8_t)pt != g_last_pt && g_api->stream_set_hint) {
            if (pt == 10u)
                g_api->stream_set_hint(1 /* PCM */, 44100u, 16u, 2u, 1u);
            else if (pt == 11u)
                g_api->stream_set_hint(1 /* PCM */, 44100u, 16u, 1u, 1u);
            else if (pt >= 96u)
                g_api->stream_set_hint(1 /* PCM */, g_rate, g_bits, 2u, 1u);
            g_last_pt = (int8_t)pt;
        }

        pay  = pkt + off;
        plen = end - off;
    }

    if (plen == 0u)
        return;

    uint32_t sfree = g_api->stream_in_free ? g_api->stream_in_free() : plen;
    uint32_t take  = (plen < sfree) ? plen : sfree;
    uint32_t frame_bytes = ((uint32_t)(g_bits >> 3)) * 2u;
    if (frame_bytes >= 2u)
        take -= (take % frame_bytes);
    if (take > 0u) {
        (void)g_api->stream_push_bytes(pay, take);
        g_rx_pkts++;
    }
}

static int rtp_start(const char *arg)
{
    if (!g_api || !g_api->net_udp_bind || !g_api->stream_reset)
        return -1;
    if (g_running && g_api->net_udp_unbind) {
        g_api->net_udp_unbind(g_port);
        g_running = 0;
    }

    uint32_t port = RTP_DEFAULT_PORT;
    uint32_t rate = 48000u;
    uint32_t bits = 16u;
    uint8_t  raw  = 0u;

    if (arg && arg[0]) {
        uint32_t idx = 0u;
        if (arg[idx] >= '0' && arg[idx] <= '9') {
            uint32_t v = parse_dec(arg, &idx);
            if (v >= 1u && v <= 65535u)
                port = v;
            else
                return -2;
        }
        if (arg[idx] == ':') {
            idx++;
            if (str_eq_raw(arg + idx)) {
                raw = 1u;
            } else if (arg[idx] >= '0' && arg[idx] <= '9') {
                uint32_t r = parse_dec(arg, &idx);
                if (r == 44100u || r == 48000u || r == 88200u || r == 96000u)
                    rate = r;
            }
        }
        if (arg[idx] == ':') {
            idx++;
            if (str_eq_raw(arg + idx)) {
                raw = 1u;
            } else if (arg[idx] >= '0' && arg[idx] <= '9') {
                uint32_t b = parse_dec(arg, &idx);
                if (b == 16u || b == 24u)
                    bits = b;
            }
        }
        if (arg[idx] == ':' && str_eq_raw(arg + idx + 1u))
            raw = 1u;
    }

    g_port         = (uint16_t)port;
    g_rate         = rate;
    g_bits         = (uint8_t)bits;
    g_raw_mode     = raw;
    g_last_pt      = -1;
    g_seq_init     = 0u;
    g_last_seq     = 0u;
    g_rx_pkts      = 0u;
    g_lost_pkts    = 0u;
    g_last_slip_ms = 0u;

    char url[48];
    uint32_t up = append_s(url, 0u, sizeof(url), "udp://0.0.0.0:");
    up = append_u32(url, up, sizeof(url), g_port);

    g_api->stream_reset("rtp_udp", url);
    if (g_api->stream_set_hint)
        g_api->stream_set_hint(1 /* STREAM_CODEC_PCM */, g_rate, g_bits, 2u, g_raw_mode ? 0u : 1u);
    if (g_api->stream_set_title) {
        char ttl[48];
        uint32_t tp = append_s(ttl, 0u, sizeof(ttl), g_raw_mode ? "UDP Raw :" : "RTP Sink :");
        (void)append_u32(ttl, tp, sizeof(ttl), g_port);
        g_api->stream_set_title(ttl);
    }

    if (g_api->net_udp_bind(g_port, rtp_udp_rx, 0) != 0)
        return -3;
    g_running = 1;
    return 0;
}

static void rtp_stop(void)
{
    if (g_running && g_api && g_api->net_udp_unbind)
        g_api->net_udp_unbind(g_port);
    g_running = 0;
}

static void rtp_poll(void)
{
    if (!g_running || !g_api || !g_api->audio_dma_slip ||
        !g_api->stream_get_dma_fill || !g_api->stream_get_dma_size)
        return;

    uint32_t now_ms = g_api->net_now_ms ? g_api->net_now_ms() : 0u;
    if (g_last_slip_ms != 0u && (uint32_t)(now_ms - g_last_slip_ms) < 25u)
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

static const pmod_proto_ops_t g_rtp_proto = {
    .name  = "rtp_udp",
    .start = rtp_start,
    .stop  = rtp_stop,
    .poll  = rtp_poll
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < sizeof(pmod_kernel_api_t) || !api->net_udp_bind || !api->stream_push_bytes)
        return -2;
    g_api = api;
    if (api->log_puts)
        api->log_puts("RTP_UDP_PMOD INIT OK\n");
    return api->register_proto(&g_rtp_proto);
}

void PMOD_EXIT_FN(void)
{
    rtp_stop();
    g_api = 0;
}
