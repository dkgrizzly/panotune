// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 6 Host Unit Test (snapcast.pmod & rtp_udp.pmod)

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pmod_loader.h"

int  snapcast_pmod_init(const pmod_kernel_api_t *api);
void snapcast_pmod_exit(void);
int  rtp_udp_pmod_init(const pmod_kernel_api_t *api);
void rtp_udp_pmod_exit(void);

static const pmod_proto_ops_t *g_protos[4];
static int g_proto_cnt = 0;

static uint64_t g_now_us    = 1000000ULL;
static uint32_t g_now_ms    = 1000u;
static uint32_t g_bound_ip  = 0u;
static uint16_t g_udp_port  = 0u;
static void (*g_udp_cb)(uint32_t, uint16_t, const uint8_t *, uint32_t, void *) = 0;
static void *g_udp_ctx = 0;

static int      g_tcp_sock    = -1;
static int      g_tcp_st      = 0;
static uint32_t g_tcp_dst_ip  = 0u;
static uint16_t g_tcp_dst_pt  = 0u;
static uint8_t  g_tcp_tx[2048];
static uint32_t g_tcp_tx_len  = 0u;
static uint8_t  g_tcp_rx[8192];
static uint32_t g_tcp_rx_len  = 0u;
static uint32_t g_tcp_rx_off  = 0u;

static char     g_stream_proto[24];
static char     g_stream_title[128];
static int      g_hint_codec = 0;
static uint32_t g_hint_rate  = 0u;
static uint8_t  g_hint_bits  = 0u;
static uint8_t  g_hint_ch    = 0u;
static uint8_t  g_hint_be    = 0u;
static uint8_t  g_pcm_out[16384];
static uint32_t g_pcm_len    = 0u;
static uint32_t g_dma_fill   = 32768u;
static uint32_t g_dma_size   = 65536u;
static int      g_slips_pos  = 0;
static int      g_slips_neg  = 0;
static uint8_t  g_vol        = 0u;
static int      g_mute       = -1;

static void m_log_puts(const char *s) { (void)s; }
static uint32_t m_time_us(void) { return (uint32_t)g_now_us; }
static uint64_t m_time_us64(void) { return g_now_us; }
static uint32_t m_crc32(const void *d, uint32_t l) { (void)d; (void)l; return 0x12345678u; }
static uint32_t m_net_now_ms(void) { return g_now_ms; }
static void m_net_get_mac(uint8_t out[6])
{
    static const uint8_t m[6] = {0x00u, 0x1Cu, 0x02u, 0xBEu, 0xEFu, 0x99u};
    memcpy(out, m, 6u);
}

static int m_parse_ip(const char *s, uint32_t *ip_out)
{
    uint32_t v = 0u, cur = 0u, dots = 0u;
    for (int i = 0; s[i]; i++) {
        if (s[i] == '.') {
            if (dots >= 3u || cur > 255u) return -1;
            v = (v << 8) | cur;
            cur = 0u;
            dots++;
        } else if (s[i] >= '0' && s[i] <= '9') {
            cur = cur * 10u + (uint32_t)(s[i] - '0');
        } else {
            return -1;
        }
    }
    if (dots != 3u || cur > 255u) return -1;
    *ip_out = (v << 8) | cur;
    return 0;
}

static int m_dns_resolve(const char *h, uint32_t *ip_out, uint32_t tmo)
{
    (void)tmo;
    if (strcmp(h, "snap.local") == 0) {
        *ip_out = 0xC0000201u;
        return 0;
    }
    return -1;
}

static int m_udp_bind(uint16_t port, void (*cb)(uint32_t, uint16_t, const uint8_t *, uint32_t, void *), void *ctx)
{
    g_udp_port = port;
    g_udp_cb   = cb;
    g_udp_ctx  = ctx;
    return 0;
}

static void m_udp_unbind(uint16_t port)
{
    if (g_udp_port == port) {
        g_udp_port = 0u;
        g_udp_cb   = 0;
        g_udp_ctx  = 0;
    }
}

static int m_udp_send(uint32_t dip, uint16_t sp, uint16_t dp, const uint8_t *d, uint32_t l)
{
    (void)dip; (void)sp; (void)dp; (void)d;
    return (int)l;
}

static int m_tcp_connect(uint32_t ip, uint16_t port)
{
    g_tcp_dst_ip = ip;
    g_tcp_dst_pt = port;
    g_tcp_sock   = 1;
    g_tcp_st     = 5; /* TCP_ESTABLISHED */
    g_tcp_tx_len = 0u;
    g_tcp_rx_len = 0u;
    g_tcp_rx_off = 0u;
    g_bound_ip   = ip;
    return g_tcp_sock;
}

static int m_tcp_listen(uint16_t p, void (*cb)(int, void *), void *ctx)
{
    (void)p; (void)cb; (void)ctx;
    return 0;
}

static int m_tcp_send(int sid, const void *d, uint32_t len)
{
    if (sid != g_tcp_sock || (g_tcp_tx_len + len) > sizeof(g_tcp_tx)) return -1;
    memcpy(g_tcp_tx + g_tcp_tx_len, d, len);
    g_tcp_tx_len += len;
    return (int)len;
}

static uint32_t m_tcp_avail(int sid)
{
    return (sid == g_tcp_sock && g_tcp_rx_len > g_tcp_rx_off) ? (g_tcp_rx_len - g_tcp_rx_off) : 0u;
}

static int m_tcp_recv(int sid, void *out, uint32_t max_len)
{
    uint32_t av = m_tcp_avail(sid);
    if (av == 0u) return 0;
    uint32_t n = (av < max_len) ? av : max_len;
    memcpy(out, g_tcp_rx + g_tcp_rx_off, n);
    g_tcp_rx_off += n;
    return (int)n;
}

static int m_tcp_peek(int sid, void *out, uint32_t max_len)
{
    uint32_t av = m_tcp_avail(sid);
    uint32_t n = (av < max_len) ? av : max_len;
    if (n) memcpy(out, g_tcp_rx + g_tcp_rx_off, n);
    return (int)n;
}

static uint32_t m_tcp_tx_free(int sid) { (void)sid; return 8192u; }
static int m_tcp_state(int sid) { return (sid == g_tcp_sock) ? g_tcp_st : 0; }
static void m_tcp_close(int sid) { if (sid == g_tcp_sock) { g_tcp_st = 0; g_tcp_sock = -1; } }

static void m_stream_reset(const char *proto, const char *url)
{
    (void)url;
    strncpy(g_stream_proto, proto ? proto : "", sizeof(g_stream_proto) - 1u);
    g_stream_title[0] = 0;
    g_pcm_len = 0u;
}

static void m_stream_title(const char *t)
{
    strncpy(g_stream_title, t ? t : "", sizeof(g_stream_title) - 1u);
}

static void m_stream_hint(int c, uint32_t r, uint8_t b, uint8_t ch, uint8_t be)
{
    g_hint_codec = c; g_hint_rate = r; g_hint_bits = b; g_hint_ch = ch; g_hint_be = be;
}

static uint32_t m_stream_push(const uint8_t *d, uint32_t l)
{
    uint32_t room = (uint32_t)sizeof(g_pcm_out) - g_pcm_len;
    uint32_t take = (l < room) ? l : room;
    memcpy(g_pcm_out + g_pcm_len, d, take);
    g_pcm_len += take;
    return take;
}

static uint32_t m_stream_free(void) { return (uint32_t)sizeof(g_pcm_out) - g_pcm_len; }
static void m_stream_stop(void) {}
static uint32_t m_dma_fill(void) { return g_dma_fill; }
static uint32_t m_dma_size(void) { return g_dma_size; }
static int m_dma_slip(int8_t dir)
{
    if (dir > 0) g_slips_pos++;
    else if (dir < 0) g_slips_neg++;
    return 0;
}
static uint32_t m_dma_frames(void) { return 48000u; }
static int m_set_vol(uint8_t pct) { g_vol = pct; return 0; }
static int m_set_mute(int m) { g_mute = m; return 0; }

static int m_reg_proto(const pmod_proto_ops_t *ops)
{
    assert(g_proto_cnt < 4);
    g_protos[g_proto_cnt++] = ops;
    return 0;
}

static void wr16le(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint16_t rd16le(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void push_snap_msg(uint16_t type, uint16_t id, uint16_t ref, const uint8_t *pay, uint32_t psz)
{
    uint8_t *dst = g_tcp_rx + g_tcp_rx_len;
    memset(dst, 0, 26u);
    wr16le(dst + 0u, type);
    wr16le(dst + 2u, id);
    wr16le(dst + 4u, ref);
    wr32le(dst + 22u, psz);
    if (psz) memcpy(dst + 26u, pay, psz);
    g_tcp_rx_len += 26u + psz;
}

int main(void)
{
    pmod_kernel_api_t api;
    memset(&api, 0, sizeof(api));
    api.abi_ver                = PMOD_ABI_VER;
    api.log_puts               = m_log_puts;
    api.time_us                = m_time_us;
    api.crc32                  = m_crc32;
    api.register_proto         = m_reg_proto;
    api.api_size               = (uint32_t)sizeof(api);
    api.time_us64              = m_time_us64;
    api.net_now_ms             = m_net_now_ms;
    api.net_get_mac            = m_net_get_mac;
    api.net_parse_ipv4         = m_parse_ip;
    api.net_dns_resolve        = m_dns_resolve;
    api.net_udp_bind           = m_udp_bind;
    api.net_udp_unbind         = m_udp_unbind;
    api.net_udp_send           = m_udp_send;
    api.net_tcp_connect        = m_tcp_connect;
    api.net_tcp_listen         = m_tcp_listen;
    api.net_tcp_send           = m_tcp_send;
    api.net_tcp_recv           = m_tcp_recv;
    api.net_tcp_peek           = m_tcp_peek;
    api.net_tcp_avail          = m_tcp_avail;
    api.net_tcp_tx_free        = m_tcp_tx_free;
    api.net_tcp_state          = m_tcp_state;
    api.net_tcp_close          = m_tcp_close;
    api.net_tcp_abort          = m_tcp_close;
    api.stream_reset           = m_stream_reset;
    api.stream_set_title       = m_stream_title;
    api.stream_set_hint        = m_stream_hint;
    api.stream_push_bytes      = m_stream_push;
    api.stream_in_free         = m_stream_free;
    api.stream_stop            = m_stream_stop;
    api.stream_get_dma_fill    = m_dma_fill;
    api.stream_get_dma_size    = m_dma_size;
    api.audio_dma_slip         = m_dma_slip;
    api.audio_dma_frames_played = m_dma_frames;
    api.wm8750_set_volume      = m_set_vol;
    api.wm8750_set_mute        = m_set_mute;

    assert(snapcast_pmod_init(&api) == 0);
    assert(rtp_udp_pmod_init(&api) == 0);
    assert(g_proto_cnt == 2);
    const pmod_proto_ops_t *snap = g_protos[0];
    const pmod_proto_ops_t *rtp  = g_protos[1];
    assert(strcmp(snap->name, "snapcast") == 0);
    assert(strcmp(rtp->name, "rtp_udp") == 0);

    /* 1. Snapcast test */
    assert(snap->start("192.0.2.1:1704") == 0);
    assert(g_bound_ip == 0xC0000201u && g_tcp_dst_pt == 1704u);
    assert(strcmp(g_stream_proto, "snapcast") == 0);

    /* First poll sends Hello + Time */
    snap->poll();
    assert(g_tcp_tx_len > 30u);
    assert(rd16le(g_tcp_tx) == 5u);
    uint32_t hjson_len = rd32le(g_tcp_tx + 26u);
    assert(strstr((const char *)(g_tcp_tx + 30u), "\"ClientName\":\"PanoTune\"") != 0);
    assert(strstr((const char *)(g_tcp_tx + 30u), "\"ID\":\"00:1c:02:be:ef:99\"") != 0);
    assert(strstr((const char *)(g_tcp_tx + 30u), "\"OS\":\"PanoTune\"") != 0);
    assert(strstr((const char *)(g_tcp_tx + 30u), "00:1c:02:be:ef:99") != 0);
    assert(rd32le(g_tcp_tx + 22u) == 4u + hjson_len);

    /* Queue ServerSettings + StreamTags + Time reply + CodecHeader(PCM) + WireChunk */
    const char *sjson = "{\"bufferMs\":800,\"latency\":10,\"muted\":false,\"volume\":82}";
    uint8_t sbuf[128];
    wr32le(sbuf, (uint32_t)strlen(sjson));
    memcpy(sbuf + 4u, sjson, strlen(sjson));
    push_snap_msg(3u, 10u, 0u, sbuf, 4u + (uint32_t)strlen(sjson));

    const char *tjson = "{\"artist\":\"Pano\",\"title\":\"SnapTest\"}";
    wr32le(sbuf, (uint32_t)strlen(tjson));
    memcpy(sbuf + 4u, tjson, strlen(tjson));
    push_snap_msg(6u, 11u, 0u, sbuf, 4u + (uint32_t)strlen(tjson));

    uint8_t tply[8] = {0};
    wr32le(tply + 4u, 500u);
    push_snap_msg(4u, 12u, 2u, tply, 8u);

    uint8_t chdr[64];
    memset(chdr, 0, sizeof(chdr));
    wr32le(chdr + 0u, 3u);
    memcpy(chdr + 4u, "pcm", 3u);
    wr32le(chdr + 7u, 44u);
    uint8_t *wav = chdr + 11u;
    memcpy(wav, "RIFF", 4u);
    wr16le(wav + 22u, 2u);
    wr32le(wav + 24u, 44100u);
    wr16le(wav + 34u, 16u);
    push_snap_msg(1u, 13u, 0u, chdr, 11u + 44u);

    uint8_t wchk[12 + 256];
    wr32le(wchk + 0u, 1u);
    wr32le(wchk + 4u, 0u);
    wr32le(wchk + 8u, 256u);
    for (int i = 0; i < 256; i++)
        wchk[12 + i] = (uint8_t)(i ^ 0x5Au);
    push_snap_msg(2u, 14u, 0u, wchk, sizeof(wchk));

    g_dma_fill = 55000u; /* > 50% -> triggers negative slip (-1) */
    g_now_ms += 50u;
    snap->poll();
    assert(g_vol == 82u && g_mute == 0);
    assert(strcmp(g_stream_title, "Pano - SnapTest") == 0);
    assert(g_hint_codec == 1 && g_hint_rate == 44100u && g_hint_bits == 16u && g_hint_ch == 2u && g_hint_be == 0u);
    assert(g_pcm_len == 256u && g_pcm_out[0] == (0u ^ 0x5Au));
    assert(g_slips_neg == 1);

    /* Large 1400-byte FLAC CodecHeader must be pushed intact without 1 KB truncation */
    uint8_t fhdr[12 + 1400];
    memset(fhdr, 0, sizeof(fhdr));
    wr32le(fhdr + 0u, 4u);
    memcpy(fhdr + 4u, "flac", 4u);
    wr32le(fhdr + 8u, 1400u);
    uint8_t *fpay = fhdr + 12u;
    memcpy(fpay, "fLaC", 4u);
    fpay[4] = 0x00u; fpay[7] = 34u;
    fpay[4 + 4 + 10] = 0xBBu; fpay[4 + 4 + 11] = 0x80u; fpay[4 + 4 + 12] = 0x2Fu; fpay[4 + 4 + 13] = 0x00u;
    fpay[1399] = 0x5Eu;
    g_pcm_len = 0u;
    push_snap_msg(1u, 15u, 0u, fhdr, 12u + 1400u);
    snap->poll();
    assert(g_hint_codec == 3 && g_hint_rate == 48000u && g_hint_bits == 16u && g_hint_ch == 2u);
    assert(g_pcm_len == 1400u && memcmp(g_pcm_out, "fLaC", 4u) == 0 && g_pcm_out[1399] == 0x5Eu);

    snap->stop();
    assert(g_tcp_sock == -1);

    /* 2. RTP / UDP Sink test */
    assert(rtp->start("5004:48000:16") == 0);
    assert(g_udp_port == 5004u && g_udp_cb != 0);
    assert(strcmp(g_stream_proto, "rtp_udp") == 0);
    assert(g_hint_rate == 48000u && g_hint_be == 1u);

    /* Build RFC 3550 RTP v2 packet with CSRC(1)=4B + Ext(1 word)=8B + Padding=4B + 16B PCM */
    uint8_t rtp_pkt[12 + 4 + 8 + 16 + 4];
    memset(rtp_pkt, 0, sizeof(rtp_pkt));
    rtp_pkt[0] = 0xB1u; /* V=2, P=1, X=1, CC=1 */
    rtp_pkt[1] = 96u;   /* PT=96 dynamic L16 @ g_rate */
    rtp_pkt[2] = 0x00u; rtp_pkt[3] = 0x2Au; /* seq=42 */
    rtp_pkt[12 + 4 + 2] = 0x00u; rtp_pkt[12 + 4 + 3] = 0x01u; /* ext words = 1 */
    for (int i = 0; i < 16; i++)
        rtp_pkt[24 + i] = (uint8_t)(0xA0u + i);
    rtp_pkt[43] = 4u; /* 4 bytes padding */

    g_udp_cb(0xC0000201u, 12345u, rtp_pkt, sizeof(rtp_pkt), g_udp_ctx);
    assert(g_pcm_len == 16u && g_pcm_out[0] == 0xA0u && g_pcm_out[15] == 0xAFu);

    /* PT=10 switches hint to 44100 Hz */
    uint8_t rtp_pt10[12 + 8];
    memset(rtp_pt10, 0, sizeof(rtp_pt10));
    rtp_pt10[0] = 0x80u; rtp_pt10[1] = 10u; rtp_pt10[3] = 43u;
    g_udp_cb(0xC0000201u, 12345u, rtp_pt10, sizeof(rtp_pt10), g_udp_ctx);
    assert(g_hint_rate == 44100u && g_hint_ch == 2u && g_hint_be == 1u && g_pcm_len == 24u);

    /* Poll slip upward when DMA fill drops < 3/8 */
    g_dma_fill = 10000u;
    g_now_ms += 50u;
    rtp->poll();
    assert(g_slips_pos == 1);

    rtp->stop();
    assert(g_udp_port == 0u && g_udp_cb == 0);

    /* Raw UDP PCM mode */
    assert(rtp->start("5006:48000:16:raw") == 0);
    assert(g_udp_port == 5006u && g_hint_be == 0u);
    uint8_t raw_pcm[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    g_udp_cb(0xC0000201u, 5000u, raw_pcm, sizeof(raw_pcm), g_udp_ctx);
    assert(g_pcm_len == 8u && g_pcm_out[7] == 8u);

    rtp_udp_pmod_exit();
    snapcast_pmod_exit();
    assert(g_udp_port == 0u);

    printf("ALL M6 HOST UNIT TESTS PASSED (snapcast.pmod & rtp_udp.pmod)\n");
    return 0;
}
