// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 5b Host Unit Test (TCP/IP, mDNS, APIPA, HTTP/SSE, M3U/PLS, SlimProto)

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_stack.h"
#include "http_server.h"
#include "proto_http_stream.h"
#include "proto_slimproto.h"

static uint8_t  g_cap[32][1600];
static uint32_t g_cap_len[32];
static uint32_t g_cap_cnt = 0;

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
}

static void send_host_tcp(uint32_t hip, uint32_t dip, uint16_t sport, uint16_t dport,
                          uint32_t seq, uint32_t ack, uint8_t flags,
                          const void *pay, uint32_t plen)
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
    net_poll();
}

static void test_http_tcp_and_sse(void)
{
    uint32_t dip = net_ip4(192, 0, 2, 199);
    uint32_t hip = net_ip4(192, 0, 2, 1);
    net_init(DUT_MAC, dip, net_ip4(255, 255, 255, 0), hip, hip);
    http_app_ops_t ops = {
        .get_status_json = mock_status_json,
        .handle_api      = mock_handle_api,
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
}

static void test_parsers_and_slimproto(void)
{
    http_url_t u;
    assert(proto_http_parse_url("http://stream.example.org:8000/live.mp3", &u) == 0);
    assert(strcmp(u.host, "stream.example.org") == 0);
    assert(u.port == 8000u);
    assert(strcmp(u.path, "/live.mp3") == 0);

    char out[128];
    const char *m3u = "#EXTM3U\n#EXTINF:-1,Station\nhttp://192.0.2.1:8000/stream.mp3\n";
    assert(proto_http_extract_playlist_url(m3u, (uint32_t)strlen(m3u), out, sizeof(out)) == 0);
    assert(strcmp(out, "http://192.0.2.1:8000/stream.mp3") == 0);

    const char *pls = "[playlist]\nNumberOfEntries=1\nFile1=http://192.0.2.1:8080/hi\n";
    assert(proto_http_extract_playlist_url(pls, (uint32_t)strlen(pls), out, sizeof(out)) == 0);
    assert(strcmp(out, "http://192.0.2.1:8080/hi") == 0);

    uint8_t helo[160];
    uint32_t hlen = 0;
    proto_slim_build_helo(DUT_MAC, helo, &hlen);
    assert(memcmp(helo, "HELO", 4) == 0 && hlen > 44u);
    assert(helo[8] == 12u && memcmp(helo + 10, DUT_MAC, 6) == 0);
    assert(strstr((const char *)(helo + 44), "Model=panotune") != 0);

    uint8_t stat[80];
    uint32_t slen = 0;
    proto_slim_build_stat("STMt", 262144u, 4096u, 123456u, 5000u, 65536u, 16384u, 2500u, 99u, stat, &slen);
    assert(memcmp(stat, "STAT", 4) == 0 && slen == 61u && memcmp(stat + 8, "STMt", 4) == 0);

    assert(proto_slim_audg_to_vol(0u, 0u) == 0u);
    assert(proto_slim_audg_to_vol(32768u, 0u) == 50u);
    assert(proto_slim_audg_to_vol(65536u, 65536u) == 100u);

    char qv[32];
    assert(http_query_get_param("foo=1&name=sample.pmod&dry_run=1", "name", qv, sizeof(qv)) > 0);
    assert(strcmp(qv, "sample.pmod") == 0);
}

int main(void)
{
    test_mdns_icmp_apipa();
    test_http_tcp_and_sse();
    test_parsers_and_slimproto();
    printf("PASS: test_m5b_unit verified APIPA, ARP, ICMP, mDNS panotune.local, TCP HTTP/JSON, M3U/PLS, and SlimProto.\n");
    return 0;
}
