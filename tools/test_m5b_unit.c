// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 5b Host Unit Test (TCP/IP, mDNS, APIPA, HTTP/SSE, M3U/PLS, SlimProto)

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panotune_regs.h"
#include "led_fx.h"
#include "net_stack.h"
#include "http_server.h"
#include "http_chunk.h"
#include "pmod_loader.h"
#include "fat32.h"

_Static_assert(offsetof(panotune_cfg_t, mac) == 8u, "mac offset");
_Static_assert(offsetof(panotune_cfg_t, crc32) == 28u, "crc32 v1 offset");
_Static_assert(offsetof(panotune_cfg_t, ext_magic) == 32u, "ext_magic offset");
_Static_assert(offsetof(panotune_cfg_t, ext_crc32) == 88u, "ext_crc32 v2 offset");
_Static_assert(offsetof(panotune_cfg_t, ext3_magic) == 92u, "ext3_magic offset");
_Static_assert(offsetof(panotune_cfg_t, ext3_crc32) == 176u, "ext3_crc32 v3 offset");
_Static_assert(offsetof(panotune_cfg_t, ext4_magic) == 180u, "ext4_magic offset");
_Static_assert(offsetof(panotune_cfg_t, ext4_crc32) == 188u, "ext4_crc32 v4 offset");
_Static_assert(offsetof(panotune_cfg_t, ext5_magic) == 192u, "ext5_magic offset");
_Static_assert(offsetof(panotune_cfg_t, ext5_crc32) == 204u, "ext5_crc32 v5 offset");
_Static_assert(offsetof(panotune_cfg_t, ext6_magic) == 208u, "ext6_magic offset");
_Static_assert(offsetof(panotune_cfg_t, ext6_crc32) == 216u, "ext6_crc32 v6 offset");
_Static_assert(offsetof(panotune_cfg_t, ext7_magic) == 220u, "ext7_magic offset");
_Static_assert(offsetof(panotune_cfg_t, ext7_crc32) == 296u, "ext7_crc32 v7 offset");
_Static_assert(sizeof(panotune_cfg_t) == 480u, "panotune_cfg_t size");

typedef struct {
    char     host[96];
    uint16_t port;
    char     path[256];
    uint8_t  is_tls;
} ice_url_t;

int icecast_parse_url(const char *url, ice_url_t *out);
int icecast_extract_playlist_url(const char *text, uint32_t len, char *url_out, uint32_t max_out);
int icecast_pmod_init(const pmod_kernel_api_t *api);
void icecast_pmod_exit(void);

void slimproto_build_helo(const uint8_t mac[6], uint8_t *out_pkt, uint32_t *out_len);
void slimproto_build_stat(const char ev[4], uint32_t buf_sz, uint32_t buf_full,
                          uint64_t bytes_rx, uint32_t now_ms,
                          uint32_t out_sz, uint32_t out_full,
                          uint32_t elapsed_ms, uint32_t srv_ts,
                          uint8_t *out_pkt, uint32_t *out_len);
uint8_t slimproto_audg_to_vol(uint32_t gain_q16_l, uint32_t gain_q16_r);
int slimproto_pmod_init(const pmod_kernel_api_t *api);
void slimproto_pmod_exit(void);

static uint8_t  g_cap[32][1600];
static uint32_t g_cap_len[32];
static uint32_t g_cap_cnt = 0;

static int      g_ws_mock_conn = -1;
static int      g_ws_closed    = 0;
static uint32_t g_ws_bin_len   = 0;
static uint8_t  g_mock_art[32768];

static int mock_get_raw(const char *path, const char *query,
                        const uint8_t **data_out, uint32_t *len_out,
                        const char **ctype_out, void *ctx)
{
    (void)query; (void)ctx;
    if (strcmp(path, "/api/vga/art") == 0) {
        *data_out  = g_mock_art;
        *len_out   = (uint32_t)sizeof(g_mock_art);
        *ctype_out = "application/octet-stream";
        return 1;
    }
    return 0;
}

static int mock_ws_open(int conn_id, const char *path, const char *query, void *ctx)
{
    (void)query; (void)ctx;
    if (strcmp(path, "/ws/upload") != 0) return -1;
    g_ws_mock_conn = conn_id;
    g_ws_closed    = 0;
    g_ws_bin_len   = 0;
    return 0;
}

static void mock_ws_frame(int conn_id, uint8_t opcode, const uint8_t *pay, uint32_t len, void *ctx)
{
    (void)ctx;
    assert(conn_id == g_ws_mock_conn);
    if (opcode == 0x01u) {
        assert(strstr((const char *)pay, "\"op\":\"start\"") != 0);
        const char *r = "{\"ok\":true,\"op\":\"ready\"}";
        assert(http_ws_send_text(conn_id, r, (uint32_t)strlen(r)) == 0);
    } else if (opcode == 0x02u) {
        g_ws_bin_len += len;
        assert(len == 5u && memcmp(pay, "HELLO", 5) == 0);
        const char *a = "{\"ok\":true,\"op\":\"ack\",\"written\":5}";
        assert(http_ws_send_text(conn_id, a, (uint32_t)strlen(a)) == 0);
    }
}

static void mock_ws_close(int conn_id, void *ctx)
{
    (void)ctx;
    if (conn_id == g_ws_mock_conn)
        g_ws_closed = 1;
}

static int cap_tx(const uint8_t *frame, uint32_t len, void *ctx)
{
    (void)ctx;
    if (g_cap_cnt < 32u && len <= 1600u) {
        memcpy(g_cap[g_cap_cnt], frame, len);
        g_cap_len[g_cap_cnt] = len;
        g_cap_cnt++;
    }
    return 0;
}

static uint16_t rd16be(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static int has_bytes(const uint8_t *hay, uint32_t hlen, const void *needle, uint32_t nlen)
{
    const uint8_t *nd = (const uint8_t *)needle;
    for (uint32_t i = 0u; i + nlen <= hlen; i++) {
        if (memcmp(hay + i, nd, nlen) == 0)
            return 1;
    }
    return 0;
}
static uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void wr16be(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint16_t calc_csum(uint32_t init, const uint8_t *b, uint32_t len)
{
    uint32_t s = init;
    for (uint32_t i = 0; i + 1 < len; i += 2) s += rd16be(b + i);
    if (len & 1u) s += ((uint32_t)b[len - 1] << 8);
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)(~s & 0xFFFFu);
}

static uint32_t build_eth_ip_l4(uint8_t *out, const uint8_t smac[6], const uint8_t dmac[6],
                                uint32_t sip, uint32_t dip, uint8_t proto,
                                const uint8_t *l4, uint32_t l4_len)
{
    memcpy(out + 0, dmac, 6);
    memcpy(out + 6, smac, 6);
    wr16be(out + 12, 0x0800u);
    uint8_t *ip = out + 14;
    memset(ip, 0, 20);
    ip[0] = 0x45u;
    wr16be(ip + 2, (uint16_t)(20u + l4_len));
    ip[8] = 64u;
    ip[9] = proto;
    wr32be(ip + 12, sip);
    wr32be(ip + 16, dip);
    wr16be(ip + 10, calc_csum(0u, ip, 20u));
    memcpy(ip + 20, l4, l4_len);
    return 14u + 20u + l4_len;
}

static void add_l4_csum(uint32_t sip, uint32_t dip, uint8_t proto, uint8_t *seg, uint32_t len, uint32_t off)
{
    uint32_t s = ((sip >> 16) & 0xFFFFu) + (sip & 0xFFFFu) +
                 ((dip >> 16) & 0xFFFFu) + (dip & 0xFFFFu) + proto + len;
    wr16be(seg + off, calc_csum(s, seg, len));
}

static const uint8_t DUT_MAC[6]  = {0x00, 0x1C, 0x02, 0xBE, 0xEF, 0x99};
static const uint8_t HOST_MAC[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
static const char   *TEST_GZ     = "\x1f\x8b\x08\x00hello_gz";

static int mock_status_json(char *out, uint32_t max_len, void *ctx)
{
    (void)ctx;
    return snprintf(out, max_len, "{\"state\":\"playing\",\"vol\":75}");
}

static int mock_handle_api(const char *method, const char *path, const char *query,
                           const uint8_t *body, uint32_t body_len,
                           int *code, char *json_out, uint32_t max_json, void *ctx)
{
    (void)method; (void)query; (void)ctx;
    if (strcmp(path, "/api/audio") == 0) {
        int32_t vol = 0;
        char rt[16] = "";
        assert(body_len > 0);
        assert(http_json_get_int((const char *)body, "volume", &vol) == 0 && vol == 70);
        assert(http_json_get_str((const char *)body, "route", rt, sizeof(rt)) > 0);
        assert(strcmp(rt, "hp") == 0);
        *code = 200;
        return snprintf(json_out, max_json, "{\"ok\":true,\"volume\":%d}", (int)vol);
    }
    return 0;
}

static void test_mdns_icmp_apipa(void)
{
    // 1) APIPA fallback after 4s timeout with no DHCP reply
    net_test_set_hooks(cap_tx, 0);
    net_test_set_time_us(0u);
    net_init(DUT_MAC, 0u, 0u, 0u, 0u);
    assert(g_cap_cnt == 1u); // Initial DHCP DISCOVER
    for (uint32_t t = 1000u; t <= 5000u; t += 1000u) {
        net_test_set_time_us(t * 1000u);
        net_poll();
    }
    assert(net_is_ready());
    uint32_t apipa = net_get_ip();
    assert((apipa >> 16) == 0xA9FEu); // 169.254.x.y

    // 1b) Background DHCP retry while in APIPA mode promotes to DHCP lease
    g_cap_cnt = 0;
    net_test_set_time_us(10000u * 1000u);
    net_poll();
    assert(g_cap_cnt == 1u);
    assert(net_is_ready());
    uint32_t xid = rd32be(g_cap[0] + 42u + 4u);
    uint8_t bcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint32_t srv_ip  = net_ip4(192, 0, 2, 1);
    uint32_t lease_ip = net_ip4(192, 0, 2, 77);
    uint32_t mask_ip = net_ip4(255, 255, 255, 0);
    for (int step = 0; step < 2; step++) {
        uint8_t udp_dhcp[8 + 270];
        memset(udp_dhcp, 0, sizeof(udp_dhcp));
        wr16be(udp_dhcp + 0, 67u);
        wr16be(udp_dhcp + 2, 68u);
        wr16be(udp_dhcp + 4, (uint16_t)sizeof(udp_dhcp));
        uint8_t *bp = udp_dhcp + 8u;
        bp[0] = 2u; bp[1] = 1u; bp[2] = 6u;
        wr32be(bp + 4, xid);
        wr32be(bp + 16, lease_ip);
        memcpy(bp + 28, DUT_MAC, 6);
        wr32be(bp + 236, 0x63825363u);
        uint32_t o = 240u;
        bp[o++] = 53u; bp[o++] = 1u; bp[o++] = (uint8_t)(step == 0 ? 2u : 5u);
        bp[o++] = 54u; bp[o++] = 4u; wr32be(bp + o, srv_ip);  o += 4u;
        bp[o++] = 1u;  bp[o++] = 4u; wr32be(bp + o, mask_ip); o += 4u;
        bp[o++] = 3u;  bp[o++] = 4u; wr32be(bp + o, srv_ip);  o += 4u;
        bp[o++] = 255u;
        add_l4_csum(srv_ip, 0xFFFFFFFFu, 17u, udp_dhcp, (uint32_t)sizeof(udp_dhcp), 6u);
        uint8_t rx_dhcp[350];
        uint32_t dlen = build_eth_ip_l4(rx_dhcp, HOST_MAC, bcast_mac, srv_ip, 0xFFFFFFFFu, 17u,
                                        udp_dhcp, (uint32_t)sizeof(udp_dhcp));
        net_test_inject_rx(rx_dhcp, dlen);
        net_poll();
    }
    assert(net_get_ip() == lease_ip);
    assert(net_is_ready());

    // 2) Static/boot IP + mDNS query for panotune.local + ICMP Echo
    g_cap_cnt = 0;
    uint32_t dip = net_ip4(192, 0, 2, 199);
    uint32_t hip = net_ip4(192, 0, 2, 1);
    net_init(DUT_MAC, dip, net_ip4(255, 255, 255, 0), hip, hip);
    assert(net_is_ready());

    uint8_t udp_mdns[64];
    memset(udp_mdns, 0, sizeof(udp_mdns));
    wr16be(udp_mdns + 0, 5353u);
    wr16be(udp_mdns + 2, 5353u);
    uint32_t dp = 8u;
    wr16be(udp_mdns + dp + 0, 0x1234u); // txid
    wr16be(udp_mdns + dp + 4, 1u);      // QDCOUNT=1
    dp += 12u;
    udp_mdns[dp++] = 8u; memcpy(udp_mdns + dp, "PanoTune", 8); dp += 8u;
    udp_mdns[dp++] = 5u; memcpy(udp_mdns + dp, "LOCAL", 5);    dp += 5u;
    udp_mdns[dp++] = 0u;
    wr16be(udp_mdns + dp, 1u); dp += 2u; // QTYPE A
    wr16be(udp_mdns + dp, 1u); dp += 2u; // QCLASS IN
    wr16be(udp_mdns + 4, (uint16_t)dp);
    add_l4_csum(hip, net_ip4(224, 0, 0, 251), 17u, udp_mdns, dp, 6u);

    uint8_t mdns_mcast[6] = {0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB};
    uint8_t rx[256];
    uint32_t rlen = build_eth_ip_l4(rx, HOST_MAC, mdns_mcast, hip, net_ip4(224, 0, 0, 251), 17u, udp_mdns, dp);
    net_test_inject_rx(rx, rlen);
    net_poll();

    assert(g_cap_cnt == 1u);
    const uint8_t *ans = g_cap[0];
    assert(rd16be(ans + 12) == 0x0800u && ans[23] == 17u);
    assert(rd16be(ans + 34) == 5353u && rd16be(ans + 36) == 5353u);
    assert(rd32be(ans + g_cap_len[0] - 4u) == dip);

    // ICMP ping
    g_cap_cnt = 0;
    uint8_t ping[12] = {8u, 0u, 0u, 0u, 0x11u, 0x22u, 0x00u, 0x01u, 'P', 'T', 'U', 'N'};
    wr16be(ping + 2, calc_csum(0u, ping, sizeof(ping)));
    rlen = build_eth_ip_l4(rx, HOST_MAC, DUT_MAC, hip, dip, 1u, ping, sizeof(ping));
    net_test_inject_rx(rx, rlen);
    net_poll();
    assert(g_cap_cnt == 1u && g_cap[0][23] == 1u && g_cap[0][34] == 0u);
    assert(calc_csum(0u, g_cap[0] + 34, sizeof(ping)) == 0u);

    // Custom mDNS hostname + rich DNS-SD instance name
    net_mdns_register_svc("_sendspin._tcp", 8927u, "path=/sendspin");
    g_cap_cnt = 0;
    net_mdns_set_identity("livingroom", "Living Room");
    assert(g_cap_cnt >= 2u);

    // Query A for livingroom.local -> answer must match dip and carry "livingroom"
    g_cap_cnt = 0;
    uint8_t udp_cust[80];
    memset(udp_cust, 0, sizeof(udp_cust));
    wr16be(udp_cust + 0, 5353u);
    wr16be(udp_cust + 2, 5353u);
    dp = 8u;
    wr16be(udp_cust + dp + 0, 0x5678u);
    wr16be(udp_cust + dp + 4, 1u);
    dp += 12u;
    udp_cust[dp++] = 10u; memcpy(udp_cust + dp, "LivingRoom", 10); dp += 10u;
    udp_cust[dp++] = 5u;  memcpy(udp_cust + dp, "local", 5);       dp += 5u;
    udp_cust[dp++] = 0u;
    wr16be(udp_cust + dp, 1u); dp += 2u;
    wr16be(udp_cust + dp, 1u); dp += 2u;
    wr16be(udp_cust + 4, (uint16_t)dp);
    add_l4_csum(hip, net_ip4(224, 0, 0, 251), 17u, udp_cust, dp, 6u);
    rlen = build_eth_ip_l4(rx, HOST_MAC, mdns_mcast, hip, net_ip4(224, 0, 0, 251), 17u, udp_cust, dp);
    net_test_inject_rx(rx, rlen);
    net_poll();
    assert(g_cap_cnt == 1u);
    assert(rd32be(g_cap[0] + g_cap_len[0] - 4u) == dip);
    assert(has_bytes(g_cap[0] + 42, g_cap_len[0] - 42u, "\x0alivingroom\x05local", 17));

    // Query PTR for _sendspin._tcp.local -> PTR/SRV/TXT/A must use "Living Room" & "livingroom"
    g_cap_cnt = 0;
    memset(udp_cust, 0, sizeof(udp_cust));
    wr16be(udp_cust + 0, 5353u);
    wr16be(udp_cust + 2, 5353u);
    dp = 8u;
    wr16be(udp_cust + dp + 0, 0x9ABCu);
    wr16be(udp_cust + dp + 4, 1u);
    dp += 12u;
    udp_cust[dp++] = 9u; memcpy(udp_cust + dp, "_sendspin", 9); dp += 9u;
    udp_cust[dp++] = 4u; memcpy(udp_cust + dp, "_tcp", 4);      dp += 4u;
    udp_cust[dp++] = 5u; memcpy(udp_cust + dp, "local", 5);     dp += 5u;
    udp_cust[dp++] = 0u;
    wr16be(udp_cust + dp, 12u); dp += 2u; // PTR
    wr16be(udp_cust + dp, 1u);  dp += 2u;
    wr16be(udp_cust + 4, (uint16_t)dp);
    add_l4_csum(hip, net_ip4(224, 0, 0, 251), 17u, udp_cust, dp, 6u);
    rlen = build_eth_ip_l4(rx, HOST_MAC, mdns_mcast, hip, net_ip4(224, 0, 0, 251), 17u, udp_cust, dp);
    net_test_inject_rx(rx, rlen);
    net_poll();
    assert(g_cap_cnt == 1u);
    assert(has_bytes(g_cap[0] + 42, g_cap_len[0] - 42u, "\x0bLiving Room", 12));
    assert(has_bytes(g_cap[0] + 42, g_cap_len[0] - 42u, "\x0alivingroom\x05local", 17));

    net_mdns_register_svc(0, 0u, 0);
    net_mdns_set_identity("panotune", "PanoTune");
}

static void send_host_tcp_ex(uint32_t hip, uint32_t dip, uint16_t sport, uint16_t dport,
                             uint32_t seq, uint32_t ack, uint8_t flags,
                             const void *pay, uint32_t plen, int rx_only)
{
    uint8_t seg[1500];
    wr16be(seg + 0, sport);
    wr16be(seg + 2, dport);
    wr32be(seg + 4, seq);
    wr32be(seg + 8, ack);
    seg[12] = 0x50u;
    seg[13] = flags;
    wr16be(seg + 14, 16384u);
    wr16be(seg + 16, 0u);
    wr16be(seg + 18, 0u);
    if (plen > 0u) memcpy(seg + 20, pay, plen);
    add_l4_csum(hip, dip, 6u, seg, 20u + plen, 16u);
    uint8_t rx[1560];
    uint32_t rlen = build_eth_ip_l4(rx, HOST_MAC, DUT_MAC, hip, dip, 6u, seg, 20u + plen);
    net_test_inject_rx(rx, rlen);
    if (rx_only)
        net_poll_rx();
    else
        net_poll();
}

static void send_host_tcp(uint32_t hip, uint32_t dip, uint16_t sport, uint16_t dport,
                          uint32_t seq, uint32_t ack, uint8_t flags,
                          const void *pay, uint32_t plen)
{
    send_host_tcp_ex(hip, dip, sport, dport, seq, ack, flags, pay, plen, 0);
}

static void test_http_tcp_and_sse(void)
{
    uint32_t dip = net_ip4(192, 0, 2, 199);
    uint32_t hip = net_ip4(192, 0, 2, 1);
    net_init(DUT_MAC, dip, net_ip4(255, 255, 255, 0), hip, hip);
    http_app_ops_t ops = {
        .get_status_json = mock_status_json,
        .handle_api      = mock_handle_api,
        .get_raw         = mock_get_raw,
        .ws_on_open      = mock_ws_open,
        .ws_on_frame     = mock_ws_frame,
        .ws_on_close     = mock_ws_close,
        .index_gz        = (const uint8_t *)TEST_GZ,
        .index_gz_len    = 12u,
        .ctx             = 0
    };
    http_server_init(&ops);

    // Connect -> POST /api/audio
    g_cap_cnt = 0;
    uint32_t hseq = 0x10000u;
    send_host_tcp(hip, dip, 51234u, 80u, hseq++, 0u, 0x02u, 0, 0u); // SYN
    assert(g_cap_cnt == 1u);
    uint32_t dseq = rd32be(g_cap[0] + 38);
    assert((g_cap[0][47] & 0x12u) == 0x12u); // SYN+ACK

    const char *req =
        "POST /api/audio HTTP/1.0\r\nContent-Length: 26\r\n\r\n{\"volume\":70,\"route\":\"hp\"}";
    g_cap_cnt = 0;
    send_host_tcp(hip, dip, 51234u, 80u, hseq, dseq + 1u, 0x10u, 0, 0u); // ACK
    send_host_tcp(hip, dip, 51234u, 80u, hseq, dseq + 1u, 0x18u, req, (uint32_t)strlen(req));
    g_cap_cnt = 0;
    http_server_poll();

    int saw_ok = 0;
    for (uint32_t i = 0; i < g_cap_cnt; i++) {
        uint32_t pay_off = 54u;
        if (g_cap_len[i] > pay_off) {
            char buf[600];
            uint32_t n = g_cap_len[i] - pay_off;
            if (n >= sizeof(buf)) n = sizeof(buf) - 1u;
            memcpy(buf, g_cap[i] + pay_off, n);
            buf[n] = 0;
            if (strstr(buf, "\"volume\":70")) saw_ok = 1;
        }
    }
    assert(saw_ok == 1);

    // Connect -> POST /api/audio with > 1200 bytes of browser-style HTTP/1.1 headers across 2 segments
    g_cap_cnt = 0;
    uint32_t hseq2 = 0x20000u;
    send_host_tcp(hip, dip, 51235u, 80u, hseq2++, 0u, 0x02u, 0, 0u); // SYN
    assert(g_cap_cnt == 1u);
    uint32_t dseq2 = rd32be(g_cap[0] + 38);
    assert((g_cap[0][47] & 0x12u) == 0x12u);

    char big_hdr[1400];
    memset(big_hdr, 'X', sizeof(big_hdr));
    int hpos = snprintf(big_hdr, sizeof(big_hdr),
                        "POST /api/audio HTTP/1.1\r\nHost: 192.0.2.199\r\nUser-Agent: Mozilla/5.0 ");
    memset(big_hdr + hpos, 'A', 1100);
    hpos += 1100;
    hpos += snprintf(big_hdr + hpos, sizeof(big_hdr) - (size_t)hpos, "\r\nContent-Length: 26\r\n\r\n");

    g_cap_cnt = 0;
    send_host_tcp(hip, dip, 51235u, 80u, hseq2, dseq2 + 1u, 0x10u, 0, 0u); // ACK
    send_host_tcp(hip, dip, 51235u, 80u, hseq2, dseq2 + 1u, 0x18u, big_hdr, (uint32_t)hpos);
    hseq2 += (uint32_t)hpos;
    const char *body2 = "{\"volume\":70,\"route\":\"hp\"}";
    send_host_tcp(hip, dip, 51235u, 80u, hseq2, dseq2 + 1u, 0x18u, body2, 26u);
    g_cap_cnt = 0;
    http_server_poll();

    saw_ok = 0;
    for (uint32_t i = 0; i < g_cap_cnt; i++) {
        uint32_t pay_off = 54u;
        if (g_cap_len[i] > pay_off) {
            char buf[600];
            uint32_t n = g_cap_len[i] - pay_off;
            if (n >= sizeof(buf)) n = sizeof(buf) - 1u;
            memcpy(buf, g_cap[i] + pay_off, n);
            buf[n] = 0;
            if (strstr(buf, "\"volume\":70")) saw_ok = 1;
        }
    }
    assert(saw_ok == 1);

    // GET /files, GET /factory, GET /diag, and GET /lightshow must all serve gzipped Web UI (200 OK + Content-Encoding: gzip)
    const char *ui_paths[4] = {"/files", "/factory", "/diag", "/lightshow"};
    for (int up = 0; up < 4; up++) {
        g_cap_cnt = 0;
        uint16_t sp = (uint16_t)(51240u + up);
        uint32_t qs = 0x30000u + (uint32_t)up * 0x1000u;
        send_host_tcp(hip, dip, sp, 80u, qs++, 0u, 0x02u, 0, 0u);
        assert(g_cap_cnt == 1u);
        uint32_t ds = rd32be(g_cap[0] + 38);
        assert((g_cap[0][47] & 0x12u) == 0x12u);

        char greq[64];
        snprintf(greq, sizeof(greq), "GET %s HTTP/1.1\r\nHost: 192.0.2.199\r\n\r\n", ui_paths[up]);
        g_cap_cnt = 0;
        send_host_tcp(hip, dip, sp, 80u, qs, ds + 1u, 0x10u, 0, 0u);
        send_host_tcp(hip, dip, sp, 80u, qs, ds + 1u, 0x18u, greq, (uint32_t)strlen(greq));
        g_cap_cnt = 0;
        http_server_poll();

        int saw_gz = 0;
        for (uint32_t i = 0; i < g_cap_cnt; i++) {
            if (g_cap_len[i] > 54u) {
                char buf[600];
                uint32_t n = g_cap_len[i] - 54u;
                if (n >= sizeof(buf)) n = sizeof(buf) - 1u;
                memcpy(buf, g_cap[i] + 54u, n);
                buf[n] = 0;
                if (strstr(buf, "200 OK") && strstr(buf, "Content-Encoding: gzip")) saw_gz = 1;
            }
        }
        assert(saw_gz == 1);
    }

    // RFC 6455 Sec-WebSocket-Accept exact test vector
    char ws_acc[32];
    http_ws_compute_accept("dGhlIHNhbXBsZSBub25jZQ==", ws_acc);
    assert(strcmp(ws_acc, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0);

    // WebSocket HTTP Upgrade + masked text & binary frames -> unmasked JSON replies
    g_cap_cnt = 0;
    uint32_t ws_seq = 0x40000u;
    send_host_tcp(hip, dip, 51250u, 80u, ws_seq++, 0u, 0x02u, 0, 0u);
    assert(g_cap_cnt == 1u);
    uint32_t ws_dseq = rd32be(g_cap[0] + 38);

    const char *ws_req =
        "GET /ws/upload HTTP/1.1\r\nHost: 192.0.2.199\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    g_cap_cnt = 0;
    send_host_tcp(hip, dip, 51250u, 80u, ws_seq, ws_dseq + 1u, 0x10u, 0, 0u);
    send_host_tcp(hip, dip, 51250u, 80u, ws_seq, ws_dseq + 1u, 0x18u, ws_req, (uint32_t)strlen(ws_req));
    ws_seq += (uint32_t)strlen(ws_req);
    g_cap_cnt = 0;
    http_server_poll();

    int saw_101 = 0;
    for (uint32_t i = 0; i < g_cap_cnt; i++) {
        if (g_cap_len[i] > 54u) {
            char buf[600];
            uint32_t n = g_cap_len[i] - 54u;
            if (n >= sizeof(buf)) n = sizeof(buf) - 1u;
            memcpy(buf, g_cap[i] + 54u, n);
            buf[n] = 0;
            if (strstr(buf, "101 Switching Protocols") &&
                strstr(buf, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="))
                saw_101 = 1;
        }
    }
    assert(saw_101 == 1 && g_ws_mock_conn >= 0);

    // Send masked Text frame {"op":"start"} + masked Binary frame "HELLO"
    const uint8_t mk[4] = {0x12u, 0x34u, 0x56u, 0x78u};
    const char *txt = "{\"op\":\"start\"}";
    uint8_t ftxt[64];
    uint32_t tlen = (uint32_t)strlen(txt);
    ftxt[0] = 0x81u;
    ftxt[1] = (uint8_t)(0x80u | tlen);
    memcpy(ftxt + 2, mk, 4);
    for (uint32_t k = 0; k < tlen; k++) ftxt[6 + k] = (uint8_t)txt[k] ^ mk[k & 3u];

    const char *bin = "HELLO";
    uint8_t fbin[16];
    fbin[0] = 0x82u;
    fbin[1] = 0x80u | 5u;
    memcpy(fbin + 2, mk, 4);
    for (uint32_t k = 0; k < 5u; k++) fbin[6 + k] = (uint8_t)bin[k] ^ mk[k & 3u];

    uint8_t comb[80];
    memcpy(comb, ftxt, 6u + tlen);
    memcpy(comb + 6u + tlen, fbin, 11u);

    g_cap_cnt = 0;
    send_host_tcp(hip, dip, 51250u, 80u, ws_seq, ws_dseq + 1u, 0x18u, comb, 6u + tlen + 11u);
    ws_seq += 6u + tlen + 11u;
    g_cap_cnt = 0;
    http_server_poll();
    assert(g_ws_bin_len == 5u);

    int saw_ready = 0, saw_ack = 0;
    for (uint32_t i = 0; i < g_cap_cnt; i++) {
        if (g_cap_len[i] > 56u) {
            uint32_t plen = g_cap_len[i] - 54u;
            for (uint32_t k = 0; k + 2u < plen; k++) {
                if (g_cap[i][54u + k] == 0x81u) {
                    uint8_t fl = g_cap[i][55u + k];
                    if (k + 2u + fl <= plen) {
                        char tmp[128];
                        memcpy(tmp, &g_cap[i][56u + k], fl);
                        tmp[fl] = 0;
                        if (strstr(tmp, "\"op\":\"ready\"")) saw_ready = 1;
                        if (strstr(tmp, "\"op\":\"ack\"")) saw_ack = 1;
                    }
                }
            }
        }
    }
    assert(saw_ready == 1 && saw_ack == 1);

    // Send masked Close frame (0x88)
    uint8_t fclose_fr[6] = {0x88u, 0x80u, 0x12u, 0x34u, 0x56u, 0x78u};
    send_host_tcp(hip, dip, 51250u, 80u, ws_seq, ws_dseq + 1u, 0x18u, fclose_fr, sizeof(fclose_fr));
    http_server_poll();
    assert(g_ws_closed == 1);

    // GET /api/vga/art -> non-blocking multi-chunk raw streaming > NET_TCP_TX_SIZE (32768 B)
    for (uint32_t i = 0u; i < sizeof(g_mock_art); i++)
        g_mock_art[i] = (uint8_t)((i * 7u + (i >> 8)) & 0xFFu);

    g_cap_cnt = 0;
    uint32_t aseq = 0x50000u;
    send_host_tcp(hip, dip, 51260u, 80u, aseq++, 0u, 0x02u, 0, 0u);
    assert(g_cap_cnt == 1u);
    uint32_t adseq = rd32be(g_cap[0] + 38);
    assert((g_cap[0][47] & 0x12u) == 0x12u);

    const char *areq = "GET /api/vga/art HTTP/1.1\r\nHost: 192.0.2.199\r\n\r\n";
    g_cap_cnt = 0;
    send_host_tcp(hip, dip, 51260u, 80u, aseq, adseq + 1u, 0x10u, 0, 0u);
    send_host_tcp(hip, dip, 51260u, 80u, aseq, adseq + 1u, 0x18u, areq, (uint32_t)strlen(areq));
    aseq += (uint32_t)strlen(areq);

    uint8_t rx_raw[40960];
    uint32_t rx_tot = 0u;
    uint32_t host_ack = adseq + 1u;
    int saw_fin = 0;
    g_cap_cnt = 0;
    for (int iter = 0; iter < 80 && !saw_fin; iter++) {
        http_server_poll();
        net_poll();
        uint32_t prev_ack = host_ack;
        for (uint32_t i = 0; i < g_cap_cnt; i++) {
            uint8_t flags = g_cap[i][47];
            uint32_t seg_seq = rd32be(g_cap[i] + 38);
            uint32_t pay_len = (g_cap_len[i] > 54u) ? (g_cap_len[i] - 54u) : 0u;
            if (seg_seq == host_ack && pay_len > 0u) {
                assert(rx_tot + pay_len <= sizeof(rx_raw));
                memcpy(rx_raw + rx_tot, g_cap[i] + 54u, pay_len);
                rx_tot += pay_len;
                host_ack += pay_len;
            }
            if (flags & 0x01u) { // FIN
                saw_fin = 1;
                if (seg_seq + pay_len == host_ack)
                    host_ack++;
            }
        }
        g_cap_cnt = 0;
        if (host_ack != prev_ack)
            send_host_tcp(hip, dip, 51260u, 80u, aseq, host_ack, 0x10u, 0, 0u);
    }
    assert(saw_fin == 1);
    rx_raw[rx_tot < sizeof(rx_raw) ? rx_tot : sizeof(rx_raw) - 1u] = 0;
    const char *hdr_end = strstr((const char *)rx_raw, "\r\n\r\n");
    assert(hdr_end != 0);
    uint32_t hdr_len = (uint32_t)((hdr_end + 4) - (const char *)rx_raw);
    assert(strstr((const char *)rx_raw, "200 OK") != 0);
    assert(strstr((const char *)rx_raw, "Content-Type: application/octet-stream") != 0);
    assert(strstr((const char *)rx_raw, "Content-Length: 32768") != 0);
    assert(rx_tot - hdr_len == sizeof(g_mock_art));
    assert(memcmp(rx_raw + hdr_len, g_mock_art, sizeof(g_mock_art)) == 0);
}

static char g_mock_proto_names[4][24];
static int  g_mock_proto_cnt = 0;

static int mock_reg_proto(const pmod_proto_ops_t *ops)
{
    if (!ops || !ops->name || g_mock_proto_cnt >= 4)
        return -1;
    snprintf(g_mock_proto_names[g_mock_proto_cnt++], 24, "%s", ops->name);
    return 0;
}

static void mock_log_puts(const char *s) { (void)s; }
static uint32_t mock_push_noop(const uint8_t *d, uint32_t l) { (void)d; return l; }

static uint8_t g_chk_out[64];
static uint32_t g_chk_out_len = 0u;
static void test_chk_sink(const uint8_t *data, uint32_t len, void *ctx)
{
    (void)ctx;
    if (g_chk_out_len + len <= sizeof(g_chk_out)) {
        memcpy(g_chk_out + g_chk_out_len, data, len);
        g_chk_out_len += len;
    }
}

static void test_parsers_and_slimproto(void)
{
    ice_url_t u;
    assert(icecast_parse_url("http://stream.example.org:8000/live.mp3", &u) == 0);
    assert(strcmp(u.host, "stream.example.org") == 0);
    assert(u.port == 8000u);
    assert(strcmp(u.path, "/live.mp3") == 0);

    char out[128];
    const char *m3u = "#EXTM3U\n#EXTINF:-1,Station\nhttp://192.0.2.1:8000/stream.mp3\n";
    assert(icecast_extract_playlist_url(m3u, (uint32_t)strlen(m3u), out, sizeof(out)) == 0);
    assert(strcmp(out, "http://192.0.2.1:8000/stream.mp3") == 0);

    const char *pls = "[playlist]\nNumberOfEntries=1\nFile1=http://192.0.2.1:8080/hi\n";
    assert(icecast_extract_playlist_url(pls, (uint32_t)strlen(pls), out, sizeof(out)) == 0);
    assert(strcmp(out, "http://192.0.2.1:8080/hi") == 0);

    const char *hdr = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
    assert(http_hdr_has_chunked(hdr, (uint32_t)strlen(hdr)) == 1);
    http_chunk_dec_t hc;
    http_chunk_reset(&hc, 1);
    g_chk_out_len = 0u;
    const char *cdata = "5\r\nHELLO\r\n6\r\n_WORLD\r\n0\r\n\r\n";
    http_chunk_feed(&hc, (const uint8_t *)cdata, (uint32_t)strlen(cdata), test_chk_sink, 0);
    assert(hc.done == 1 && g_chk_out_len == 11u && memcmp(g_chk_out, "HELLO_WORLD", 11u) == 0);

    uint8_t helo[160];
    uint32_t hlen = 0;
    slimproto_build_helo(DUT_MAC, helo, &hlen);
    assert(memcmp(helo, "HELO", 4) == 0 && hlen > 44u);
    assert(helo[8] == 12u && memcmp(helo + 10, DUT_MAC, 6) == 0);
    assert(strstr((const char *)(helo + 44), "Model=panotune") != 0);

    uint8_t stat[80];
    uint32_t slen = 0;
    slimproto_build_stat("STMt", 262144u, 4096u, 123456u, 5000u, 65536u, 16384u, 2500u, 99u, stat, &slen);
    assert(memcmp(stat, "STAT", 4) == 0 && slen == 61u && memcmp(stat + 8, "STMt", 4) == 0);

    assert(slimproto_audg_to_vol(0u, 0u) == 0u);
    assert(slimproto_audg_to_vol(32768u, 0u) == 50u);
    assert(slimproto_audg_to_vol(65536u, 65536u) == 100u);

    g_mock_proto_cnt = 0;
    pmod_kernel_api_t kapi;
    memset(&kapi, 0, sizeof(kapi));
    kapi.abi_ver           = PMOD_ABI_VER;
    kapi.api_size          = sizeof(kapi);
    kapi.log_puts          = mock_log_puts;
    kapi.register_proto    = mock_reg_proto;
    kapi.net_tcp_connect   = net_tcp_connect;
    kapi.stream_push_bytes = mock_push_noop;
    assert(icecast_pmod_init(&kapi) == 0);
    assert(slimproto_pmod_init(&kapi) == 0);
    assert(g_mock_proto_cnt == 2);
    assert(strcmp(g_mock_proto_names[0], "icecast") == 0);
    assert(strcmp(g_mock_proto_names[1], "slimproto") == 0);
    icecast_pmod_exit();
    slimproto_pmod_exit();

    char qv[64];
    assert(http_query_get_param("foo=1&name=sample.pmod&dry_run=1", "name", qv, sizeof(qv)) > 0);
    assert(strcmp(qv, "sample.pmod") == 0);
    assert(http_query_get_param("path=%2FMusic%2FTest%20Track.flac&rescan=1", "path", qv, sizeof(qv)) > 0);
    assert(strcmp(qv, "/Music/Test Track.flac") == 0);
}

typedef struct {
    uint8_t *img;
    uint32_t sectors;
} mem_disk_t;

static int mem_disk_read(void *ctx, uint32_t lba, uint32_t count, void *buf)
{
    mem_disk_t *d = (mem_disk_t *)ctx;
    if (lba + count > d->sectors) return -1;
    memcpy(buf, d->img + (size_t)lba * 512u, (size_t)count * 512u);
    return 0;
}

static int mem_disk_write(void *ctx, uint32_t lba, uint32_t count, const void *buf)
{
    mem_disk_t *d = (mem_disk_t *)ctx;
    if (lba + count > d->sectors) return -1;
    memcpy(d->img + (size_t)lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static int count_root_cb(const fat32_dirent_t *ent, void *user)
{
    int *cnt = (int *)user;
    if (strcmp(ent->name, ".") != 0 && strcmp(ent->name, "..") != 0)
        (*cnt)++;
    return 0;
}

static void test_fat32_delete(void)
{
    FILE *fp = fopen("build/test_usb.img", "rb");
    assert(fp != 0);
    assert(fseek(fp, 0, SEEK_END) == 0);
    long sz = ftell(fp);
    assert(sz > 512 && (sz % 512) == 0);
    assert(fseek(fp, 0, SEEK_SET) == 0);

    mem_disk_t disk = { (uint8_t *)malloc((size_t)sz), (uint32_t)(sz / 512) };
    assert(disk.img != 0);
    assert(fread(disk.img, 1u, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);

    fat32_fs_t fs;
    assert(fat32_mount(&fs, mem_disk_read, &disk) == 0);
    fat32_set_write_fn(&fs, mem_disk_write);

    // Root and invalid paths must be rejected
    assert(fat32_delete_recursive(&fs, "/") < 0);
    assert(fat32_delete_recursive(&fs, "/does_not_exist.wav") < 0);

    // Verify LFN file and nested folder exist before creation/deletion
    fat32_file_t f;
    assert(fat32_open(&fs, "/Long Track Name Two.flac", &f) == 0);
    assert(fat32_open(&fs, "/panotune/modules/sample.pmod", &f) == 0);

    // Create a multi-cluster LFN file (12,345 bytes) and verify readback + FAT1==FAT2
    uint8_t up_src[12345];
    for (uint32_t i = 0; i < sizeof(up_src); i++)
        up_src[i] = (uint8_t)((i * 73u + 19u) & 0xFFu);
    fat32_file_t wf;
    assert(fat32_create(&fs, "/panotune/Uploaded Long Song.flac", &wf) == 0);
    for (uint32_t off = 0; off < sizeof(up_src); off += 1000u) {
        uint32_t n = (sizeof(up_src) - off > 1000u) ? 1000u : (uint32_t)(sizeof(up_src) - off);
        assert(fat32_write(&fs, &wf, up_src + off, n) == (int)n);
    }
    assert(fat32_close(&fs, &wf) == 0);

    fat32_fs_t fs_chk;
    assert(fat32_mount(&fs_chk, mem_disk_read, &disk) == 0);
    fat32_file_t rf;
    assert(fat32_open(&fs_chk, "/panotune/Uploaded Long Song.flac", &rf) == 0);
    assert(rf.size == sizeof(up_src));
    uint8_t up_rb[12345];
    assert(fat32_read(&fs_chk, &rf, up_rb, sizeof(up_rb)) == (int)sizeof(up_rb));
    assert(memcmp(up_src, up_rb, sizeof(up_src)) == 0);

    int root_cnt = 0;
    assert(fat32_list_dir(&fs, "/", count_root_cb, &root_cnt) == 0);
    assert(root_cnt == 3);

    // Delete single LFN file
    assert(fat32_delete_recursive(&fs, "/Long Track Name Two.flac") == 0);
    assert(fat32_open(&fs, "/Long Track Name Two.flac", &f) < 0);

    // Recursive delete nested folder /panotune -> modules -> sample.pmod
    assert(fat32_delete_recursive(&fs, "/panotune") == 0);
    assert(fat32_open(&fs, "/panotune/modules/sample.pmod", &f) < 0);

    root_cnt = 0;
    assert(fat32_list_dir(&fs, "/", count_root_cb, &root_cnt) == 0);
    assert(root_cnt == 1); // Only /test_track1.wav remains
    assert(fat32_open(&fs, "/test_track1.wav", &f) == 0);

    // Verify FAT1 and FAT2 remain byte-identical after freeing clusters
    size_t fat_bytes = (size_t)fs.fat_sz * 512u;
    const uint8_t *fat1 = disk.img + (size_t)fs.fat_start_lba * 512u;
    const uint8_t *fat2 = fat1 + fat_bytes;
    assert(memcmp(fat1, fat2, fat_bytes) == 0);

    // Remount from scratch to verify on-disk integrity
    fat32_fs_t fs2;
    assert(fat32_mount(&fs2, mem_disk_read, &disk) == 0);
    root_cnt = 0;
    assert(fat32_list_dir(&fs2, "/", count_root_cb, &root_cnt) == 0);
    assert(root_cnt == 1);

    free(disk.img);
}

static int g_zw_sock = -1;
static void mock_zw_accept(int sock_id, void *ctx)
{
    (void)ctx;
    g_zw_sock = sock_id;
}

static void test_tcp_window_update(void)
{
    uint32_t dip = net_ip4(192, 0, 2, 199);
    uint32_t hip = net_ip4(192, 0, 2, 1);
    net_init(DUT_MAC, dip, net_ip4(255, 255, 255, 0), hip, hip);
    g_zw_sock = -1;
    assert(net_tcp_listen(7777u, mock_zw_accept, 0) == 0);

    g_cap_cnt = 0;
    uint32_t hseq = 0x50000u;
    send_host_tcp(hip, dip, 55000u, 7777u, hseq++, 0u, 0x02u, 0, 0u);
    assert(g_cap_cnt == 1u);
    assert(rd16be(g_cap[0] + 48) <= 2920u);
    uint32_t dseq = rd32be(g_cap[0] + 38);
    send_host_tcp(hip, dip, 55000u, 7777u, hseq, dseq + 1u, 0x10u, 0, 0u);
    assert(g_zw_sock >= 0);

    uint8_t seg[1024];
    memset(seg, 0xA5, sizeof(seg));
    for (uint32_t sent = 0u; sent < NET_TCP_RX_SIZE; sent += sizeof(seg)) {
        g_cap_cnt = 0;
        send_host_tcp(hip, dip, 55000u, 7777u, hseq, dseq + 1u, 0x18u, seg, sizeof(seg));
        hseq += sizeof(seg);
        assert(g_cap_cnt == 1u);
        assert(rd16be(g_cap[0] + 48) <= 2920u);
    }
    assert(rd16be(g_cap[0] + 48) == 0u);

    uint8_t drain[20000];
    g_cap_cnt = 0;
    int got = net_tcp_recv(g_zw_sock, drain, sizeof(drain));
    assert(got == 20000);
    assert(g_cap_cnt == 1u);
    assert((g_cap[0][47] & 0x10u) != 0u);
    assert(rd16be(g_cap[0] + 48) == 2920u);

    /* Verify net_poll_rx() absorbs a segment during codec yield and ACKs with wnd <= 2920. */
    g_cap_cnt = 0;
    send_host_tcp_ex(hip, dip, 55000u, 7777u, hseq, dseq + 1u, 0x18u, seg, sizeof(seg), 1);
    hseq += sizeof(seg);
    assert(g_cap_cnt == 1u);
    assert((g_cap[0][47] & 0x10u) != 0u);
    assert(rd16be(g_cap[0] + 48) <= 2920u);
    assert(net_tcp_avail(g_zw_sock) == (NET_TCP_RX_SIZE - 20000u + sizeof(seg)));
}

static void test_http_net_route_and_timeouts(void)
{
    uint32_t dip = net_ip4(192, 0, 2, 199);
    uint32_t hip = net_ip4(192, 0, 2, 1);
    uint32_t t_us = 1000000u;
    net_test_set_time_us(t_us);
    net_init(DUT_MAC, dip, net_ip4(255, 255, 255, 0), hip, hip);
    http_app_ops_t ops = {
        .get_status_json = mock_status_json,
        .handle_api      = mock_handle_api,
        .get_raw         = mock_get_raw,
        .ws_on_open      = mock_ws_open,
        .ws_on_frame     = mock_ws_frame,
        .ws_on_close     = mock_ws_close,
        .index_gz        = (const uint8_t *)TEST_GZ,
        .index_gz_len    = 12u,
        .ctx             = 0
    };
    http_server_init(&ops);

    /* 1) Repeated GET /configuration requests without client FIN must not leak FIN_WAIT_2 sockets. */
    for (uint16_t k = 0u; k < 14u; k++) {
        uint16_t port = (uint16_t)(53000u + k);
        uint32_t hseq = 0x50000u + (uint32_t)k * 0x1000u;
        g_cap_cnt = 0;
        send_host_tcp(hip, dip, port, 80u, hseq++, 0u, 0x02u, 0, 0u);
        assert(g_cap_cnt == 1u && (g_cap[0][47] & 0x12u) == 0x12u);
        uint32_t dseq = rd32be(g_cap[0] + 38);
        const char *req = "GET /configuration HTTP/1.1\r\nHost: 192.0.2.199\r\n\r\n";
        g_cap_cnt = 0;
        send_host_tcp(hip, dip, port, 80u, hseq, dseq + 1u, 0x18u, req, (uint32_t)strlen(req));
        hseq += (uint32_t)strlen(req);
        g_cap_cnt = 0;
        http_server_poll();
        int saw_200 = 0;
        uint32_t srv_end_seq = dseq + 1u;
        for (uint32_t i = 0; i < g_cap_cnt; i++) {
            uint32_t pay_off = 54u;
            uint32_t plen = (g_cap_len[i] > pay_off) ? (g_cap_len[i] - pay_off) : 0u;
            srv_end_seq = rd32be(g_cap[i] + 38) + plen + ((g_cap[i][47] & 0x01u) ? 1u : 0u);
            if (plen >= 15u && memcmp(g_cap[i] + pay_off, "HTTP/1.0 200 OK", 15u) == 0)
                saw_200 = 1;
        }
        assert(saw_200 == 1);
        /* ACK HTTP payload -> server sends FIN+ACK (FIN_WAIT_1). */
        g_cap_cnt = 0;
        send_host_tcp(hip, dip, port, 80u, hseq, srv_end_seq, 0x10u, 0, 0u);
        assert(g_cap_cnt == 1u && (g_cap[0][47] & 0x01u) != 0u);
        /* ACK server FIN without sending client FIN -> puts socket in FIN_WAIT_2. */
        send_host_tcp(hip, dip, port, 80u, hseq, srv_end_seq + 1u, 0x10u, 0, 0u);
    }

    /* Advance 2.5s so FIN_WAIT_2 timer expires and cleans remaining sockets cleanly. */
    t_us += 2500000u;
    net_test_set_time_us(t_us);
    net_poll();
    http_server_poll();

    /* 2) Idle HCONN_RECV_HDR expires after > 5s and closes connection with FIN. */
    g_cap_cnt = 0;
    uint32_t iseq = 0x70000u;
    send_host_tcp(hip, dip, 53900u, 80u, iseq++, 0u, 0x02u, 0, 0u);
    assert(g_cap_cnt == 1u);
    uint32_t idseq = rd32be(g_cap[0] + 38);
    send_host_tcp(hip, dip, 53900u, 80u, iseq, idseq + 1u, 0x18u, "GET /", 5u);
    http_server_poll();
    g_cap_cnt = 0;
    t_us += 5500000u;
    net_test_set_time_us(t_us);
    http_server_poll();
    int saw_idle_fin = 0;
    for (uint32_t i = 0; i < g_cap_cnt; i++) {
        if (rd16be(g_cap[i] + 36) == 53900u && (g_cap[i][47] & 0x01u) != 0u)
            saw_idle_fin = 1;
    }
    assert(saw_idle_fin == 1);

    /* 3) Opening 3rd SSE stream evicts the oldest SSE connection. */
    for (uint16_t k = 0u; k < 3u; k++) {
        t_us += 20000u;
        net_test_set_time_us(t_us);
        uint16_t port = (uint16_t)(54000u + k);
        uint32_t hseq = 0x80000u + (uint32_t)k * 0x1000u;
        g_cap_cnt = 0;
        send_host_tcp(hip, dip, port, 80u, hseq++, 0u, 0x02u, 0, 0u);
        assert(g_cap_cnt == 1u);
        uint32_t dseq = rd32be(g_cap[0] + 38);
        const char *req = "GET /api/events HTTP/1.0\r\n\r\n";
        send_host_tcp(hip, dip, port, 80u, hseq, dseq + 1u, 0x18u, req, (uint32_t)strlen(req));
        hseq += (uint32_t)strlen(req);
        g_cap_cnt = 0;
        http_server_poll();
        uint32_t sse_end = dseq + 1u;
        int evicted_oldest = 0;
        for (uint32_t i = 0; i < g_cap_cnt; i++) {
            uint16_t dp = rd16be(g_cap[i] + 36);
            if (dp == port) {
                uint32_t plen = (g_cap_len[i] > 54u) ? (g_cap_len[i] - 54u) : 0u;
                sse_end = rd32be(g_cap[i] + 38) + plen;
            }
            if (k == 2u && dp == 54000u && (g_cap[i][47] & 0x01u) != 0u)
                evicted_oldest = 1;
        }
        if (k < 2u) {
            send_host_tcp(hip, dip, port, 80u, hseq, sse_end, 0x10u, 0, 0u);
        } else {
            assert(evicted_oldest == 1);
        }
    }
    net_test_set_time_us(0u);
}

static void test_mdns_dnssd_compressed_ptr(void)
{
    uint32_t dip = net_ip4(192, 0, 2, 199);
    uint32_t hip = net_ip4(192, 0, 2, 1);
    net_init(DUT_MAC, dip, net_ip4(255, 255, 255, 0), hip, hip);

    g_cap_cnt = 0;
    net_mdns_register_svc("_sendspin._tcp", 8927u, "path=/sendspin");
    assert(g_cap_cnt == 1u);

    /* Multi-question DNS-SD query using RFC 1035 0xC023 compression pointer for "local." */
    uint8_t udp[128];
    memset(udp, 0, sizeof(udp));
    uint32_t qo = 8u;
    wr16be(udp + qo + 0, 0x2222u);
    wr16be(udp + qo + 4, 2u); /* QDCOUNT = 2 */
    uint32_t p = qo + 12u;
    /* Q0: _services._dns-sd._udp.local. (local. lands at DNS offset 12+23 = 35 = 0x23) */
    const uint8_t q0[] = {
        9,'_','s','e','r','v','i','c','e','s',
        7,'_','d','n','s','-','s','d',
        4,'_','u','d','p',
        5,'l','o','c','a','l',0,
        0,12,0,1
    };
    memcpy(udp + p, q0, sizeof(q0));
    p += (uint32_t)sizeof(q0);
    /* Q1: _sendspin._tcp.<ptr 0xC023> PTR IN */
    const uint8_t q1[] = {
        9,'_','s','e','n','d','s','p','i','n',
        4,'_','t','c','p',
        0xC0u, 0x23u,
        0,12,0,1
    };
    memcpy(udp + p, q1, sizeof(q1));
    p += (uint32_t)sizeof(q1);

    wr16be(udp + 0, 5353u);
    wr16be(udp + 2, 5353u);
    wr16be(udp + 4, (uint16_t)p);
    add_l4_csum(hip, net_ip4(224u, 0u, 0u, 251u), 17u, udp, p, 6u);

    static const uint8_t MDNS_MAC[6] = {0x01u, 0x00u, 0x5Eu, 0x00u, 0x00u, 0xFBu};
    uint8_t rx[256];
    uint32_t rlen = build_eth_ip_l4(rx, HOST_MAC, MDNS_MAC, hip, net_ip4(224u, 0u, 0u, 251u), 17u, udp, p);
    g_cap_cnt = 0;
    net_test_inject_rx(rx, rlen);
    net_poll();
    assert(g_cap_cnt == 3u);
}

static void test_led_fx_presets(void)
{
    led_fx_init(0);
    assert(led_fx_has_hw_pwm() == 1);
    assert(led_fx_parse_state("idle") == LED_STATE_IDLE);
    assert(led_fx_parse_state("playback") == LED_STATE_PLAYING);
    assert(led_fx_parse_preset("plasma_slow") == LED_PRESET_PLASMA_SLOW);
    assert(led_fx_parse_preset("candle") == LED_PRESET_CANDLE);

    for (uint32_t p = 0u; p < LED_PRESET_COUNT; p++) {
        led_state_cfg_t cfg = { (uint8_t)p, 0xFFu, 0x80u, 0x40u, 160u, 220u, 128u, 0u };
        uint8_t r0 = 0, g0 = 0, b0 = 0, r1 = 0, g1 = 0, b1 = 0;
        led_fx_eval(&cfg, 0u, 1000u, &r0, &g0, &b0);
        led_fx_eval(&cfg, 950u, 24000u, &r1, &g1, &b1);
        if (p == LED_PRESET_OFF) {
            assert(r0 == 0u && g0 == 0u && b0 == 0u);
        } else {
            assert((r0 | g0 | b0 | r1 | g1 | b1) != 0u);
        }
    }

    /* Slow Plasma: hue/saturation vary while keeping luminosity nonzero & bounded; speed override scales transitions */
    led_state_cfg_t pl = { LED_PRESET_PLASMA_SLOW, 0xFFu, 0x00u, 0x80u, 200u, 255u, 200u, 0u };
    uint8_t pr0 = 0, pg0 = 0, pb0 = 0, pr = 0, pg = 0, pb = 0;
    int plasma_changed = 0;
    led_fx_eval(&pl, 1000u, 0u, &pr0, &pg0, &pb0);
    for (uint32_t t = 1030u; t <= 4000u; t += 30u) {
        led_fx_eval(&pl, t, 0u, &pr, &pg, &pb);
        if (pr != pr0 || pg != pg0 || pb != pb0)
            plasma_changed = 1;
        uint8_t mx = (pr > pg) ? ((pr > pb) ? pr : pb) : ((pg > pb) ? pg : pb);
        uint8_t mn = (pr < pg) ? ((pr < pb) ? pr : pb) : ((pg < pb) ? pg : pb);
        assert(mx > 40u && mn < 230u);
    }
    assert(plasma_changed == 1);

    /* Flickering Candle: warm positive licks (higher G/luma) and dimmer dips */
    led_state_cfg_t ca = { LED_PRESET_CANDLE, 0xFFu, 0x30u, 0x00u, 220u, 200u, 180u, 0u };
    uint8_t ca_min_g = 255u, ca_max_g = 0u, ca_min_r = 255u, ca_max_r = 0u;
    for (uint32_t t = 5000u; t <= 9000u; t += 30u) {
        led_fx_eval(&ca, t, 0u, &pr, &pg, &pb);
        if (pr < ca_min_r) ca_min_r = pr;
        if (pr > ca_max_r) ca_max_r = pr;
        if (pg < ca_min_g) ca_min_g = pg;
        if (pg > ca_max_g) ca_max_g = pg;
    }
    assert(ca_max_r > ca_min_r && ca_max_g > ca_min_g);

    /* Explicit Flickering Candle anchor checks for ~26 deg orange (255, 112, 0), scale=255 */
    uint8_t tr = 0, tg = 0, tb = 0;
    led_fx_candle_target(255u, 112u, 0u, 0u, 255u, &tr, &tg, &tb);
    assert(tr >= 126u && tr <= 128u && tg >= 55u && tg <= 57u && tb == 0u);
    led_fx_candle_target(255u, 112u, 0u, 128u, 255u, &tr, &tg, &tb);
    assert(tr == 255u && tg == 112u && tb == 0u);
    led_fx_candle_target(255u, 112u, 0u, 192u, 255u, &tr, &tg, &tb);
    assert(tr == 255u && tg > 165u && tb < 80u);
    led_fx_candle_target(255u, 112u, 0u, 255u, 255u, &tr, &tg, &tb);
    assert(tr == 255u && tg == 255u && tb == 255u);
    led_fx_candle_target(255u, 112u, 0u, 0u, 0u, &tr, &tg, &tb);
    assert(tr == 255u && tg == 112u && tb == 0u);
    led_fx_candle_target(255u, 112u, 0u, 255u, 0u, &tr, &tg, &tb);
    assert(tr == 255u && tg == 112u && tb == 0u);

    led_fx_set_preview(LED_STATE_ERROR, 1000u, 2000u);
    assert(led_fx_get_preview_state(2000u) == LED_STATE_ERROR);
    assert(led_fx_get_preview_state(3000u) == -1);

    /* Verify led_fx_get_cur_hue tracks effect hue across solid, blink-off, and white candle licks */
    led_fx_init(0);
    led_state_cfg_t red_blink = { LED_PRESET_BLINK_FAST, 0x00u, 0xFFu, 0x00u, 128u, 255u, 128u, 0u }; /* pure green hue=512 */
    led_fx_set_state(LED_STATE_IDLE, &red_blink);
    led_fx_tick(0u, LED_STATE_IDLE, 0u);   /* blink on */
    uint16_t cur_h = 0u;
    assert(led_fx_get_cur_hue(&cur_h) == 1 && cur_h == 512u);
    led_fx_tick(200u, LED_STATE_IDLE, 0u); /* blink off -> retains pre-brightness green hue */
    assert(led_fx_get_cur_hue(&cur_h) == 1 && cur_h == 512u);

    led_state_cfg_t off_st = { LED_PRESET_OFF, 0xFFu, 0x00u, 0x00u, 128u, 255u, 128u, 0u };
    led_fx_set_state(LED_STATE_IDLE, &off_st);
    led_fx_tick(300u, LED_STATE_IDLE, 0u);
    assert(led_fx_get_cur_hue(&cur_h) == 0);
}

int main(void)
{
    test_led_fx_presets();
    test_mdns_icmp_apipa();
    test_mdns_dnssd_compressed_ptr();
    test_http_tcp_and_sse();
    test_parsers_and_slimproto();
    test_tcp_window_update();
    test_http_net_route_and_timeouts();
    test_fat32_delete();
    printf("PASS: test_m5b_unit verified APIPA, ARP, ICMP, mDNS panotune.local, TCP HTTP/WS, FAT32 R/W/Delete, M3U/PLS, and SlimProto.\n");
    return 0;
}
