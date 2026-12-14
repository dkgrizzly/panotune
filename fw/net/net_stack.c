// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Clean-Room Bare-Metal TCP/IPv4, DHCP/APIPA, ARP, ICMP, DNS, mDNS Stack

#include "net_stack.h"

#ifndef NET_HOST_TEST
#include "panotune_regs.h"
#endif

#define ARP_TABLE_SIZE  16u
#define TCP_MSS         1460u
/* Hardware MAC has 4 RX BRAM slots; cap advertised window to 2 MSS so bursts + control fit cleanly. */
#define TCP_MAX_ADV_WND (2u * TCP_MSS)
#define TCP_RTX_BASE_MS 250u
#define TCP_MAX_RETRIES 8u
#define MDNS_IP         0xE00000FBu /* 224.0.0.251 */
#define MDNS_PORT       5353u
#define DHCP_SRV_PORT   67u
#define DHCP_CLI_PORT   68u
#define DNS_PORT        53u

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u

typedef struct {
    uint32_t ip;
    uint8_t  mac[6];
    uint8_t  valid;
    uint32_t stamp_ms;
} arp_entry_t;

typedef struct {
    uint16_t            port;
    uint8_t             active;
    net_tcp_accept_cb_t accept_cb;
    void               *ctx;
} tcp_listener_t;

typedef struct {
    uint16_t        port;
    uint8_t         active;
    net_udp_rx_cb_t cb;
    void           *ctx;
} udp_bind_t;

typedef struct {
    tcp_state_t state;
    uint16_t    local_port;
    uint16_t    peer_port;
    uint32_t    peer_ip;
    uint32_t    snd_una;
    uint32_t    snd_nxt;
    uint32_t    rcv_nxt;
    uint16_t    peer_wnd;
    uint16_t    last_adv_wnd;
    uint8_t    *rx_buf;
    uint32_t    rx_head;
    uint32_t    rx_len;
    uint8_t    *tx_buf;
    uint32_t    tx_una;
    uint32_t    tx_len;
    uint32_t    tx_sent;
    uint8_t     fin_queued;
    uint8_t     fin_sent;
    uint8_t     retries;
    uint32_t    rtx_deadline_ms;
    uint32_t    tw_deadline_ms;
    uint32_t    arp_wait_ms;
} tcp_sock_t;

static uint8_t  g_mac[6];
static uint32_t g_ip   = 0u;
static uint32_t g_mask = 0xFFFFFF00u;
static uint32_t g_gw   = 0u;
static uint32_t g_dns  = 0u;

static arp_entry_t    g_arp[ARP_TABLE_SIZE];
static tcp_listener_t g_listeners[NET_MAX_LISTENERS];
static udp_bind_t     g_udp_binds[NET_MAX_UDP_BINDS];
static tcp_sock_t     g_socks[NET_MAX_TCP_SOCKS];

static uint8_t __attribute__((aligned(4))) g_rx_pkt[1600];
static uint8_t __attribute__((aligned(4))) g_tx_pkt[1600];
static uint16_t g_next_ephem = 49152u;
static uint16_t g_ip_id      = 1u;
static uint32_t g_isn_seed   = 0x2468ACE1u;
static uint32_t g_rx_cnt     = 0u;
static uint32_t g_tx_cnt     = 0u;

// DHCP state
static uint8_t  g_dhcp_state    = 0u; // 0=idle/bound, 1=discovering, 2=requesting
static uint32_t g_dhcp_xid      = 0x50540001u;
static uint32_t g_dhcp_srv_ip   = 0u;
static uint32_t g_dhcp_offer_ip = 0u;
static uint32_t g_dhcp_offer_mk = 0xFFFFFF00u;
static uint32_t g_dhcp_offer_gw = 0u;
static uint32_t g_dhcp_offer_dn = 0u;
static uint32_t g_dhcp_timer_ms = 0u;
static uint8_t  g_dhcp_tries    = 0u;
static uint8_t  g_apipa_mode    = 0u;
static uint32_t g_apipa_dhcp_ms = 0u;
static uint32_t g_mdns_reann_ms = 0u;

// DNS query state
static volatile int g_dns_pending = 0;
static uint16_t     g_dns_id      = 0x7001u;
static uint32_t     g_dns_ans_ip  = 0u;

#ifdef NET_HOST_TEST
static uint8_t          g_host_rx_rings[NET_MAX_TCP_SOCKS][NET_TCP_RX_SIZE];
static uint8_t          g_host_tx_rings[NET_MAX_TCP_SOCKS][NET_TCP_TX_SIZE];
static net_host_tx_cb_t g_host_tx_cb = 0;
static void            *g_host_tx_ctx = 0;
static uint32_t         g_host_time_us = 0u;

#define TEST_RXQ_SLOTS 16u
static uint8_t  g_test_rxq[TEST_RXQ_SLOTS][1600];
static uint32_t g_test_rxlen[TEST_RXQ_SLOTS];
static uint32_t g_test_rq_hd = 0u;
static uint32_t g_test_rq_tl = 0u;

void net_test_set_hooks(net_host_tx_cb_t tx_cb, void *tx_ctx)
{
    g_host_tx_cb  = tx_cb;
    g_host_tx_ctx = tx_ctx;
}

void net_test_set_time_us(uint32_t now_us)
{
    g_host_time_us = now_us;
}

void net_test_inject_rx(const uint8_t *frame, uint32_t len)
{
    if (len > 1536u || ((g_test_rq_tl + 1u) % TEST_RXQ_SLOTS) == g_test_rq_hd)
        return;
    for (uint32_t i = 0u; i < len; i++)
        g_test_rxq[g_test_rq_tl][i] = frame[i];
    g_test_rxlen[g_test_rq_tl] = len;
    g_test_rq_tl = (g_test_rq_tl + 1u) % TEST_RXQ_SLOTS;
}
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

static inline uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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

static inline void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void mem_cpy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (n >= 16u) {
        while (((uintptr_t)d & 3u) != 0u) {
            *d++ = *s++;
            n--;
        }
        typedef uint32_t __attribute__((may_alias)) u32_a_t;
        u32_a_t *dw = (u32_a_t *)d;
        uint32_t s_off = (uint32_t)((uintptr_t)s & 3u);
        if (s_off == 0u) {
            const u32_a_t *sw = (const u32_a_t *)s;
            while (n >= 4u) {
                *dw++ = *sw++;
                n -= 4u;
            }
            s = (const uint8_t *)sw;
        } else {
            uint32_t lead = 4u - s_off;
            uint32_t w0 = 0u;
            for (uint32_t k = 0u; k < lead; k++)
                w0 |= ((uint32_t)s[k]) << ((s_off + k) * 8u);
            const u32_a_t *sw = (const u32_a_t *)(s + lead);
            uint32_t sbits = s_off * 8u;
            uint32_t lbits = 32u - sbits;
            while (n >= 8u) {
                uint32_t w1 = *sw++;
                *dw++ = (w0 >> sbits) | (w1 << lbits);
                w0 = w1;
                s += 4u;
                n -= 4u;
            }
        }
        d = (uint8_t *)dw;
    }
    while (n > 0u) {
        *d++ = *s++;
        n--;
    }
}

static void ring_write_p2(uint8_t *ring, uint32_t size, uint32_t pos, const uint8_t *src, uint32_t n)
{
    if (n == 0u)
        return;
    uint32_t mask = size - 1u;
    uint32_t off  = pos & mask;
    uint32_t first = size - off;
    if (first > n)
        first = n;
    mem_cpy(ring + off, src, first);
    if (n > first)
        mem_cpy(ring, src + first, n - first);
}

static void ring_read_p2(const uint8_t *ring, uint32_t size, uint32_t pos, uint8_t *dst, uint32_t n)
{
    if (n == 0u)
        return;
    uint32_t mask = size - 1u;
    uint32_t off  = pos & mask;
    uint32_t first = size - off;
    if (first > n)
        first = n;
    mem_cpy(dst, ring + off, first);
    if (n > first)
        mem_cpy(dst + first, ring, n - first);
}

static void mem_set(void *dst, uint8_t v, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0u; i < n; i++)
        d[i] = v;
}

static char to_lower_ascii(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

uint32_t net_now_ms(void)
{
#ifdef NET_HOST_TEST
    return (uint32_t)(g_host_time_us / 1000u);
#else
    uint32_t lo = REG_TIME_US_LO;
    uint32_t hi = REG_TIME_US_HI;
    uint32_t q  = lo / 1000u;
    uint32_t r  = lo - q * 1000u;
    return hi * 4294967u + q + ((hi * 296u + r) / 1000u);
#endif
}

static uint32_t csum_add(uint32_t sum, const uint8_t *buf, uint32_t len)
{
    if (((uintptr_t)buf & 1u) == 0u && len >= 8u) {
        if (((uintptr_t)buf & 2u) != 0u) {
            sum += rd16be(buf);
            buf += 2u;
            len -= 2u;
        }
        typedef uint32_t __attribute__((may_alias)) u32_a_t;
        const u32_a_t *sw = (const u32_a_t *)buf;
        uint32_t le_sum = 0u;
        while (len >= 4u) {
            uint32_t w = *sw++;
            le_sum += (w & 0xFFFFu) + (w >> 16);
            len -= 4u;
        }
        buf = (const uint8_t *)sw;
        le_sum = (le_sum & 0xFFFFu) + (le_sum >> 16);
        le_sum = (le_sum & 0xFFFFu) + (le_sum >> 16);
        sum += ((le_sum & 0xFFu) << 8) | ((le_sum >> 8) & 0xFFu);
    }
    uint32_t i = 0u;
    while (i + 1u < len) {
        sum += rd16be(buf + i);
        i += 2u;
    }
    if (i < len)
        sum += ((uint32_t)buf[i] << 8);
    return sum;
}

static uint16_t csum_finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum & 0xFFFFu);
}

static uint16_t ip_csum(const uint8_t *hdr, uint32_t len)
{
    return csum_finish(csum_add(0u, hdr, len));
}

static uint16_t l4_csum(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                        const uint8_t *seg, uint32_t seg_len)
{
    uint32_t sum = 0u;
    sum += (src_ip >> 16) & 0xFFFFu;
    sum += src_ip & 0xFFFFu;
    sum += (dst_ip >> 16) & 0xFFFFu;
    sum += dst_ip & 0xFFFFu;
    sum += (uint32_t)proto;
    sum += seg_len;
    sum = csum_add(sum, seg, seg_len);
    return csum_finish(sum);
}

static void ll_tx(const uint8_t *frame, uint32_t len)
{
    if (len < 14u || len > 1536u)
        return;
    g_tx_cnt++;
#ifdef NET_HOST_TEST
    if (g_host_tx_cb)
        (void)g_host_tx_cb(frame, len, g_host_tx_ctx);
#else
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_ETH_STATUS & ETH_STAT_TX_READY) == 0u) {
        if ((REG_TIME_US_LO - t0) > 50000u)
            return;
    }
    uint32_t words = (len + 3u) >> 2;
    volatile uint32_t *dst = ETH_BUF_PTR;
    if (((uintptr_t)frame & 3u) == 0u) {
        typedef uint32_t __attribute__((may_alias)) u32_a_t;
        const u32_a_t *sf = (const u32_a_t *)frame;
        for (uint32_t i = 0u; i < words; i++)
            dst[i] = sf[i];
    } else {
        for (uint32_t i = 0u; i < words; i++)
            dst[i] = rd32le(frame + i * 4u);
    }
    REG_ETH_TX_PUSH = len;
#endif
}

static int ll_rx(uint8_t *out, uint32_t *len_out)
{
#ifdef NET_HOST_TEST
    if (g_test_rq_hd == g_test_rq_tl)
        return 0;
    uint32_t len = g_test_rxlen[g_test_rq_hd];
    mem_cpy(out, g_test_rxq[g_test_rq_hd], len);
    g_test_rq_hd = (g_test_rq_hd + 1u) % TEST_RXQ_SLOTS;
    *len_out = len;
    g_rx_cnt++;
    return 1;
#else
    if ((REG_ETH_STATUS & ETH_STAT_RX_AVAIL) == 0u)
        return 0;
    uint32_t len = REG_ETH_RX_LEN & 0x7FFu;
    if (len < 14u || len > 1536u) {
        REG_ETH_RX_POP = 1u;
        return 0;
    }
    volatile uint32_t *src = ETH_BUF_PTR;
    uint32_t words = (len + 3u) >> 2;
    if (((uintptr_t)out & 3u) == 0u) {
        typedef uint32_t __attribute__((may_alias)) u32_a_t;
        u32_a_t *dout = (u32_a_t *)out;
        for (uint32_t i = 0u; i < words; i++)
            dout[i] = src[i];
    } else {
        for (uint32_t i = 0u; i < words; i++)
            wr32le(out + i * 4u, src[i]);
    }
    REG_ETH_RX_POP = 1u;
    *len_out = len;
    g_rx_cnt++;
    return 1;
#endif
}

static uint32_t route_next_hop(uint32_t dst_ip)
{
    if (dst_ip == 0xFFFFFFFFu || ((dst_ip & 0xF0000000u) == 0xE0000000u))
        return dst_ip;
    if (g_ip != 0u && g_mask != 0u && (((dst_ip ^ g_ip) & g_mask) == 0u))
        return dst_ip;
    return (g_gw != 0u) ? g_gw : dst_ip;
}

static int arp_lookup(uint32_t ip, uint8_t mac_out[6])
{
    if (ip == 0xFFFFFFFFu) {
        mem_set(mac_out, 0xFFu, 6u);
        return 1;
    }
    if ((ip & 0xF0000000u) == 0xE0000000u) {
        mac_out[0] = 0x01u; mac_out[1] = 0x00u; mac_out[2] = 0x5Eu;
        mac_out[3] = (uint8_t)((ip >> 16) & 0x7Fu);
        mac_out[4] = (uint8_t)((ip >> 8) & 0xFFu);
        mac_out[5] = (uint8_t)(ip & 0xFFu);
        return 1;
    }
    for (uint32_t i = 0u; i < ARP_TABLE_SIZE; i++) {
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            mem_cpy(mac_out, g_arp[i].mac, 6u);
            return 1;
        }
    }
    return 0;
}

static void arp_update(uint32_t ip, const uint8_t mac[6])
{
    if (ip == 0u || ip == 0xFFFFFFFFu || (mac[0] & 1u))
        return;
    uint32_t now = net_now_ms();
    int free_idx = -1;
    uint32_t old_idx = 0u;
    uint32_t old_age = 0u;
    for (uint32_t i = 0u; i < ARP_TABLE_SIZE; i++) {
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            mem_cpy(g_arp[i].mac, mac, 6u);
            g_arp[i].stamp_ms = now;
            return;
        }
        if (!g_arp[i].valid && free_idx < 0)
            free_idx = (int)i;
        uint32_t age = now - g_arp[i].stamp_ms;
        if (age >= old_age) {
            old_age = age;
            old_idx = i;
        }
    }
    uint32_t slot = (free_idx >= 0) ? (uint32_t)free_idx : old_idx;
    g_arp[slot].ip       = ip;
    g_arp[slot].valid    = 1u;
    g_arp[slot].stamp_ms = now;
    mem_cpy(g_arp[slot].mac, mac, 6u);
}

static void arp_send_req(uint32_t target_ip)
{
    uint8_t f[42];
    mem_set(f + 0, 0xFFu, 6u);
    mem_cpy(f + 6, g_mac, 6u);
    wr16be(f + 12, 0x0806u);
    wr16be(f + 14, 1u);
    wr16be(f + 16, 0x0800u);
    f[18] = 6u;
    f[19] = 4u;
    wr16be(f + 20, 1u);
    mem_cpy(f + 22, g_mac, 6u);
    wr32be(f + 28, g_ip);
    mem_set(f + 32, 0u, 6u);
    wr32be(f + 38, target_ip);
    ll_tx(f, 42u);
}

static void arp_send_reply(const uint8_t dst_mac[6], uint32_t dst_ip)
{
    uint8_t f[42];
    mem_cpy(f + 0, dst_mac, 6u);
    mem_cpy(f + 6, g_mac, 6u);
    wr16be(f + 12, 0x0806u);
    wr16be(f + 14, 1u);
    wr16be(f + 16, 0x0800u);
    f[18] = 6u;
    f[19] = 4u;
    wr16be(f + 20, 2u);
    mem_cpy(f + 22, g_mac, 6u);
    wr32be(f + 28, g_ip);
    mem_cpy(f + 32, dst_mac, 6u);
    wr32be(f + 38, dst_ip);
    ll_tx(f, 42u);
}

static void tcp_send_seg(tcp_sock_t *s, uint8_t flags, uint32_t seq,
                         const uint8_t *payload, uint32_t pay_len);

static void arp_on_resolved(uint32_t resolved_ip)
{
    uint32_t now = net_now_ms();
    for (uint32_t i = 0u; i < NET_MAX_TCP_SOCKS; i++) {
        tcp_sock_t *s = &g_socks[i];
        if (s->state == TCP_SYN_WAIT_ARP && route_next_hop(s->peer_ip) == resolved_ip) {
            s->state           = TCP_SYN_SENT;
            s->retries         = 0u;
            s->rtx_deadline_ms = now + TCP_RTX_BASE_MS;
            tcp_send_seg(s, TCP_SYN, s->snd_una, 0, 0u);
        }
    }
}

static void arp_rx(const uint8_t *f, uint32_t len)
{
    if (len < 42u || rd16be(f + 14) != 1u || rd16be(f + 16) != 0x0800u)
        return;
    uint16_t op  = rd16be(f + 20);
    uint32_t sip = rd32be(f + 28);
    uint32_t tip = rd32be(f + 38);
    arp_update(sip, f + 22);
    if (op == 1u && g_ip != 0u && tip == g_ip) {
        arp_send_reply(f + 22, sip);
    } else if (op == 2u) {
        arp_on_resolved(sip);
    }
}

static int ipv4_tx_raw(const uint8_t dst_mac[6], uint32_t src_ip, uint32_t dst_ip,
                       uint8_t proto, const uint8_t *l4, uint32_t l4_len)
{
    if (14u + 20u + l4_len > 1514u)
        return -1;
    mem_cpy(g_tx_pkt + 0, dst_mac, 6u);
    mem_cpy(g_tx_pkt + 6, g_mac, 6u);
    wr16be(g_tx_pkt + 12, 0x0800u);

    uint8_t *ip = g_tx_pkt + 14;
    ip[0] = 0x45u;
    ip[1] = 0u;
    wr16be(ip + 2, (uint16_t)(20u + l4_len));
    wr16be(ip + 4, g_ip_id++);
    wr16be(ip + 6, 0x4000u);
    ip[8] = 64u;
    ip[9] = proto;
    wr16be(ip + 10, 0u);
    wr32be(ip + 12, src_ip);
    wr32be(ip + 16, dst_ip);
    wr16be(ip + 10, ip_csum(ip, 20u));
    if (l4_len > 0u)
        mem_cpy(ip + 20, l4, l4_len);
    ll_tx(g_tx_pkt, 14u + 20u + l4_len);
    return 0;
}

static int ipv4_tx(uint32_t dst_ip, uint8_t proto, const uint8_t *l4, uint32_t l4_len)
{
    uint32_t nh = route_next_hop(dst_ip);
    uint8_t dmac[6];
    if (!arp_lookup(nh, dmac)) {
        arp_send_req(nh);
        return -1;
    }
    return ipv4_tx_raw(dmac, g_ip, dst_ip, proto, l4, l4_len);
}

int net_udp_send(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
                 const uint8_t *data, uint32_t len)
{
    if (len > 1472u)
        return -1;
    uint8_t seg[1480];
    wr16be(seg + 0, src_port);
    wr16be(seg + 2, dst_port);
    wr16be(seg + 4, (uint16_t)(8u + len));
    wr16be(seg + 6, 0u);
    if (len > 0u)
        mem_cpy(seg + 8, data, len);
    uint16_t cs = l4_csum(g_ip, dst_ip, 17u, seg, 8u + len);
    wr16be(seg + 6, cs ? cs : 0xFFFFu);
    return ipv4_tx(dst_ip, 17u, seg, 8u + len);
}

static void udp_send_src0_bcast(uint16_t src_port, uint16_t dst_port,
                                const uint8_t *data, uint32_t len)
{
    if (len > 1472u)
        return;
    uint8_t seg[1480];
    uint8_t bmac[6] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
    wr16be(seg + 0, src_port);
    wr16be(seg + 2, dst_port);
    wr16be(seg + 4, (uint16_t)(8u + len));
    wr16be(seg + 6, 0u);
    if (len > 0u)
        mem_cpy(seg + 8, data, len);
    uint16_t cs = l4_csum(0u, 0xFFFFFFFFu, 17u, seg, 8u + len);
    wr16be(seg + 6, cs ? cs : 0xFFFFu);
    (void)ipv4_tx_raw(bmac, 0u, 0xFFFFFFFFu, 17u, seg, 8u + len);
}

// -----------------------------------------------------------------------------
// DHCP Client (with APIPA fallback)
// -----------------------------------------------------------------------------
static void dhcp_send_pkt(uint8_t msg_type, uint32_t req_ip, uint32_t srv_ip)
{
    uint8_t p[300];
    mem_set(p, 0u, sizeof(p));
    p[0] = 1u; p[1] = 1u; p[2] = 6u; p[3] = 0u;
    wr32be(p + 4, g_dhcp_xid);
    wr16be(p + 10, 0x8000u); // Broadcast reply
    mem_cpy(p + 28, g_mac, 6u);
    wr32be(p + 236, 0x63825363u);

    uint32_t o = 240u;
    p[o++] = 53u; p[o++] = 1u; p[o++] = msg_type;
    if (req_ip != 0u) {
        p[o++] = 50u; p[o++] = 4u; wr32be(p + o, req_ip); o += 4u;
    }
    if (srv_ip != 0u) {
        p[o++] = 54u; p[o++] = 4u; wr32be(p + o, srv_ip); o += 4u;
    }
    p[o++] = 55u; p[o++] = 3u; p[o++] = 1u; p[o++] = 3u; p[o++] = 6u;
    p[o++] = 255u;
    udp_send_src0_bcast(DHCP_CLI_PORT, DHCP_SRV_PORT, p, 300u);
}

static void dhcp_rx(const uint8_t *p, uint32_t len)
{
    if (len < 244u || g_dhcp_state == 0u)
        return;
    if (p[0] != 2u || rd32be(p + 4) != g_dhcp_xid || rd32be(p + 236) != 0x63825363u)
        return;
    uint32_t yiaddr = rd32be(p + 16);
    uint8_t mtype = 0u;
    uint32_t srv = 0u, mask = 0xFFFFFF00u, gw = 0u, dns = 0u;
    uint32_t o = 240u;
    while (o < len) {
        uint8_t opt = p[o++];
        if (opt == 255u) break;
        if (opt == 0u) continue;
        if (o >= len) break;
        uint8_t olen = p[o++];
        if (o + olen > len) break;
        if (opt == 53u && olen >= 1u) mtype = p[o];
        else if (opt == 54u && olen >= 4u) srv = rd32be(p + o);
        else if (opt == 1u && olen >= 4u) mask = rd32be(p + o);
        else if (opt == 3u && olen >= 4u) gw = rd32be(p + o);
        else if (opt == 6u && olen >= 4u) dns = rd32be(p + o);
        o += olen;
    }
    if (g_dhcp_state == 1u && mtype == 2u && yiaddr != 0u) {
        g_dhcp_state    = 2u;
        g_dhcp_offer_ip = yiaddr;
        g_dhcp_srv_ip   = srv;
        g_dhcp_offer_mk = mask;
        g_dhcp_offer_gw = gw;
        g_dhcp_offer_dn = dns ? dns : gw;
        g_dhcp_timer_ms = net_now_ms() + 1000u;
        dhcp_send_pkt(3u, g_dhcp_offer_ip, g_dhcp_srv_ip);
    } else if (g_dhcp_state == 2u && mtype == 5u && yiaddr != 0u) {
        g_ip            = yiaddr;
        g_mask          = mask ? mask : g_dhcp_offer_mk;
        g_gw            = gw ? gw : g_dhcp_offer_gw;
        g_dns           = dns ? dns : (g_dhcp_offer_dn ? g_dhcp_offer_dn : g_gw);
        g_dhcp_state    = 0u;
        g_apipa_mode    = 0u;
        g_mdns_reann_ms = net_now_ms() - 30000u;
        arp_send_req(g_ip);
    }
}

// -----------------------------------------------------------------------------
// mDNS Responder (panotune.local -> UDP 5353 on 224.0.0.251) & DNS A Resolver
// -----------------------------------------------------------------------------
static int mdns_str_copy(char *dst, uint32_t max_len, const char *src)
{
    uint32_t i = 0u;
    while (src && src[i] && i + 1u < max_len) {
        dst[i] = src[i];
        i++;
    }
    if (max_len > 0u)
        dst[i] = 0;
    return (i > 0u) ? 1 : 0;
}

static uint8_t  g_mdns_svc_active = 0u;
static char     g_mdns_host[32]   = "panotune";
static char     g_mdns_inst[48]   = "PanoTune";
static char     g_mdns_svc[40];
static uint16_t g_mdns_port       = 0u;
static char     g_mdns_txt[64];

static uint32_t mdns_write_fqdn(uint8_t *dst, uint32_t max_len, const char *prefix, const char *svc)
{
    uint32_t o = 0u;
    if (prefix && prefix[0]) {
        uint32_t n = 0u;
        while (prefix[n]) n++;
        if (o + 1u + n >= max_len) return 0u;
        dst[o++] = (uint8_t)n;
        for (uint32_t k = 0u; k < n; k++) dst[o++] = (uint8_t)prefix[k];
    }
    if (svc && svc[0]) {
        const char *p = svc;
        while (*p) {
            if (*p == '.') { p++; continue; }
            uint32_t n = 0u;
            while (p[n] && p[n] != '.') n++;
            if (o + 1u + n >= max_len) return 0u;
            dst[o++] = (uint8_t)n;
            for (uint32_t k = 0u; k < n; k++) dst[o++] = (uint8_t)p[k];
            p += n;
        }
    }
    if (o + 8u > max_len) return 0u;
    dst[o++] = 5u; mem_cpy(dst + o, "local", 5u); o += 5u;
    dst[o++] = 0u;
    return o;
}

static int mdns_match_name_str(const uint8_t *pkt, uint32_t len, uint32_t off,
                               const char *prefix, const char *svc, uint32_t *next_off)
{
    uint8_t exp[128];
    uint32_t elen = mdns_write_fqdn(exp, sizeof(exp), prefix, svc);
    if (elen == 0u)
        return 0;
    uint32_t pos       = off;
    uint32_t ep        = 0u;
    uint32_t end_after = 0u;
    int      jumped    = 0;
    int      hops      = 0;

    while (ep < elen) {
        while (pos < len && (pkt[pos] & 0xC0u) == 0xC0u) {
            if (pos + 1u >= len || ++hops > 4)
                return 0;
            uint32_t ptr = (((uint32_t)(pkt[pos] & 0x3Fu)) << 8) | pkt[pos + 1u];
            if (ptr >= len)
                return 0;
            if (!jumped) {
                end_after = pos + 2u;
                jumped    = 1;
            }
            pos = ptr;
        }
        if (pos >= len)
            return 0;
        uint8_t ll = exp[ep++];
        if (pkt[pos++] != ll)
            return 0;
        if (ll == 0u) {
            if (next_off)
                *next_off = jumped ? end_after : pos;
            return 1;
        }
        if (pos + ll > len)
            return 0;
        for (uint8_t k = 0u; k < ll; k++) {
            if (to_lower_ascii((char)pkt[pos + k]) != to_lower_ascii((char)exp[ep + k]))
                return 0;
        }
        pos += ll;
        ep  += ll;
    }
    return 0;
}

static int mdns_name_match_panotune(const uint8_t *pkt, uint32_t len, uint32_t off, uint32_t *next_off)
{
    return mdns_match_name_str(pkt, len, off, g_mdns_host[0] ? g_mdns_host : "panotune", 0, next_off);
}

static void mdns_send_a_response(uint16_t txid)
{
    if (g_ip == 0u)
        return;
    uint8_t r[96];
    mem_set(r, 0u, sizeof(r));
    wr16be(r + 0, txid);
    wr16be(r + 2, 0x8400u); // QR=1, AA=1
    wr16be(r + 6, 1u);      // ANCOUNT=1
    uint32_t qlen = mdns_write_fqdn(r + 12u, (uint32_t)(sizeof(r) - 22u),
                                    g_mdns_host[0] ? g_mdns_host : "panotune", 0);
    if (qlen == 0u)
        return;
    uint32_t o = 12u + qlen;
    wr16be(r + o, 1u);      o += 2u; // TYPE A
    wr16be(r + o, 0x8001u); o += 2u; // CLASS IN + cache-flush
    wr32be(r + o, 120u);    o += 4u; // TTL 120s
    wr16be(r + o, 4u);      o += 2u; // RDLENGTH 4
    wr32be(r + o, g_ip);    o += 4u;
    (void)net_udp_send(MDNS_IP, MDNS_PORT, MDNS_PORT, r, o);
}

static void mdns_send_svc_response(uint16_t txid)
{
    if (g_ip == 0u || !g_mdns_svc_active)
        return;
    const char *inst = g_mdns_inst[0] ? g_mdns_inst : "PanoTune";
    const char *host = g_mdns_host[0] ? g_mdns_host : "panotune";
    uint8_t svc_fqdn[80], inst_fqdn[128], host_fqdn[48];
    uint32_t svc_len  = mdns_write_fqdn(svc_fqdn, sizeof(svc_fqdn), 0, g_mdns_svc);
    uint32_t inst_len = mdns_write_fqdn(inst_fqdn, sizeof(inst_fqdn), inst, g_mdns_svc);
    uint32_t host_len = mdns_write_fqdn(host_fqdn, sizeof(host_fqdn), host, 0);
    if (svc_len == 0u || inst_len == 0u || host_len == 0u)
        return;

    uint8_t r[512];
    mem_set(r, 0u, sizeof(r));
    wr16be(r + 0, txid);
    wr16be(r + 2, 0x8400u); // QR=1, AA=1
    wr16be(r + 6, 1u);      // ANCOUNT=1 (PTR)
    wr16be(r + 10, 3u);     // ARCOUNT=3 (SRV, TXT, A)
    uint32_t o = 12u;

    /* Answer: PTR <svc>.local -> panotune.<svc>.local */
    if (o + svc_len + 10u + inst_len > sizeof(r)) return;
    mem_cpy(r + o, svc_fqdn, svc_len); o += svc_len;
    wr16be(r + o, 12u); o += 2u;     // TYPE PTR
    wr16be(r + o, 1u);  o += 2u;     // CLASS IN (shared PTR)
    wr32be(r + o, 120u); o += 4u;    // TTL
    wr16be(r + o, (uint16_t)inst_len); o += 2u;
    mem_cpy(r + o, inst_fqdn, inst_len); o += inst_len;

    /* Additional 1: SRV panotune.<svc>.local -> 0 0 port panotune.local */
    if (o + inst_len + 16u + host_len > sizeof(r)) return;
    mem_cpy(r + o, inst_fqdn, inst_len); o += inst_len;
    wr16be(r + o, 33u);     o += 2u; // TYPE SRV
    wr16be(r + o, 0x8001u); o += 2u; // CLASS IN + flush
    wr32be(r + o, 120u);    o += 4u;
    wr16be(r + o, (uint16_t)(6u + host_len)); o += 2u;
    wr16be(r + o, 0u);          o += 2u; // priority
    wr16be(r + o, 0u);          o += 2u; // weight
    wr16be(r + o, g_mdns_port); o += 2u; // port
    mem_cpy(r + o, host_fqdn, host_len); o += host_len;

    /* Additional 2: TXT panotune.<svc>.local */
    uint32_t txt_len = 0u;
    while (g_mdns_txt[txt_len] && txt_len < 63u) txt_len++;
    if (o + inst_len + 11u + txt_len > sizeof(r)) return;
    mem_cpy(r + o, inst_fqdn, inst_len); o += inst_len;
    wr16be(r + o, 16u);     o += 2u; // TYPE TXT
    wr16be(r + o, 0x8001u); o += 2u; // CLASS IN + flush
    wr32be(r + o, 120u);    o += 4u;
    wr16be(r + o, (uint16_t)(1u + txt_len)); o += 2u;
    r[o++] = (uint8_t)txt_len;
    if (txt_len > 0u) {
        mem_cpy(r + o, g_mdns_txt, txt_len);
        o += txt_len;
    }

    /* Additional 3: A panotune.local */
    if (o + host_len + 14u > sizeof(r)) return;
    mem_cpy(r + o, host_fqdn, host_len); o += host_len;
    wr16be(r + o, 1u);      o += 2u; // TYPE A
    wr16be(r + o, 0x8001u); o += 2u; // CLASS IN + flush
    wr32be(r + o, 120u);    o += 4u;
    wr16be(r + o, 4u);      o += 2u;
    wr32be(r + o, g_ip);    o += 4u;

    (void)net_udp_send(MDNS_IP, MDNS_PORT, MDNS_PORT, r, o);
}

void net_mdns_set_identity(const char *hostname, const char *instance_name)
{
    (void)mdns_str_copy(g_mdns_host, sizeof(g_mdns_host),
                        (hostname && hostname[0]) ? hostname : "panotune");
    (void)mdns_str_copy(g_mdns_inst, sizeof(g_mdns_inst),
                        (instance_name && instance_name[0]) ? instance_name : "PanoTune");
    if (g_ip != 0u) {
        mdns_send_a_response(0u);
        if (g_mdns_svc_active) {
            g_mdns_reann_ms = net_now_ms();
            mdns_send_svc_response(0u);
        }
    }
}

void net_mdns_register_svc(const char *svc_type, uint16_t port, const char *txt)
{
    if (!svc_type || !svc_type[0] || port == 0u) {
        g_mdns_svc_active = 0u;
        g_mdns_reann_ms   = 0u;
        g_mdns_port       = 0u;
        g_mdns_svc[0]     = 0;
        g_mdns_txt[0]     = 0;
        return;
    }
    g_mdns_svc_active = (uint8_t)mdns_str_copy(g_mdns_svc, sizeof(g_mdns_svc), svc_type);
    g_mdns_port       = port;
    (void)mdns_str_copy(g_mdns_txt, sizeof(g_mdns_txt), txt ? txt : "");
    if (g_mdns_svc_active && g_ip != 0u) {
        g_mdns_reann_ms = net_now_ms();
        mdns_send_svc_response(0u);
    }
}

static void mdns_send_dnssd_enum_response(uint16_t txid)
{
    if (g_ip == 0u || !g_mdns_svc_active)
        return;
    uint8_t enum_fqdn[48], svc_fqdn[80];
    uint32_t enum_len = mdns_write_fqdn(enum_fqdn, sizeof(enum_fqdn), 0, "_services._dns-sd._udp");
    uint32_t svc_len  = mdns_write_fqdn(svc_fqdn, sizeof(svc_fqdn), 0, g_mdns_svc);
    if (enum_len == 0u || svc_len == 0u)
        return;
    uint8_t r[160];
    mem_set(r, 0u, sizeof(r));
    wr16be(r + 0, txid);
    wr16be(r + 2, 0x8400u);
    wr16be(r + 6, 1u);
    uint32_t o = 12u;
    if (o + enum_len + 10u + svc_len > sizeof(r))
        return;
    mem_cpy(r + o, enum_fqdn, enum_len); o += enum_len;
    wr16be(r + o, 12u); o += 2u;     // TYPE PTR
    wr16be(r + o, 1u);  o += 2u;     // CLASS IN
    wr32be(r + o, 120u); o += 4u;
    wr16be(r + o, (uint16_t)svc_len); o += 2u;
    mem_cpy(r + o, svc_fqdn, svc_len); o += svc_len;
    (void)net_udp_send(MDNS_IP, MDNS_PORT, MDNS_PORT, r, o);
}

static void mdns_rx(const uint8_t *p, uint32_t len)
{
    if (len < 16u || g_ip == 0u)
        return;
    uint16_t flags = rd16be(p + 2);
    if ((flags & 0x8000u) != 0u)
        return; // Response, not query
    uint16_t qd = rd16be(p + 4);
    uint16_t txid = rd16be(p + 0);
    uint32_t o = 12u;
    for (uint16_t qi = 0u; qi < qd && o < len; qi++) {
        uint32_t qend = 0u;
        if (mdns_name_match_panotune(p, len, o, &qend) && qend + 4u <= len) {
            uint16_t qtype  = rd16be(p + qend);
            uint16_t qclass = rd16be(p + qend + 2u) & 0x7FFFu;
            if ((qtype == 1u || qtype == 255u) && qclass == 1u)
                mdns_send_a_response(txid);
            o = qend + 4u;
        } else if (g_mdns_svc_active &&
                   mdns_match_name_str(p, len, o, 0, "_services._dns-sd._udp", &qend) && qend + 4u <= len) {
            uint16_t qtype  = rd16be(p + qend);
            uint16_t qclass = rd16be(p + qend + 2u) & 0x7FFFu;
            if ((qtype == 12u || qtype == 255u) && qclass == 1u) {
                mdns_send_dnssd_enum_response(txid);
                mdns_send_svc_response(txid);
            }
            o = qend + 4u;
        } else if (g_mdns_svc_active &&
                   mdns_match_name_str(p, len, o, 0, g_mdns_svc, &qend) && qend + 4u <= len) {
            uint16_t qtype  = rd16be(p + qend);
            uint16_t qclass = rd16be(p + qend + 2u) & 0x7FFFu;
            if ((qtype == 12u || qtype == 255u) && qclass == 1u)
                mdns_send_svc_response(txid);
            o = qend + 4u;
        } else if (g_mdns_svc_active &&
                   (mdns_match_name_str(p, len, o, g_mdns_inst[0] ? g_mdns_inst : "PanoTune", g_mdns_svc, &qend) ||
                    mdns_match_name_str(p, len, o, g_mdns_host[0] ? g_mdns_host : "panotune", g_mdns_svc, &qend)) &&
                   qend + 4u <= len) {
            uint16_t qtype  = rd16be(p + qend);
            uint16_t qclass = rd16be(p + qend + 2u) & 0x7FFFu;
            if ((qtype == 33u || qtype == 16u || qtype == 255u) && qclass == 1u)
                mdns_send_svc_response(txid);
            o = qend + 4u;
        } else {
            // Skip QNAME safely
            while (o < len) {
                uint8_t c = p[o++];
                if (c == 0u) break;
                if ((c & 0xC0u) == 0xC0u) { o++; break; }
                o += c;
            }
            o += 4u;
        }
    }
}

static void dns_rx(const uint8_t *p, uint32_t len)
{
    if (!g_dns_pending || len < 12u)
        return;
    if (rd16be(p + 0) != g_dns_id || (rd16be(p + 2) & 0x8000u) == 0u)
        return;
    uint16_t qd = rd16be(p + 4);
    uint16_t an = rd16be(p + 6);
    uint32_t o  = 12u;
    for (uint16_t q = 0u; q < qd && o < len; q++) {
        while (o < len) {
            uint8_t c = p[o++];
            if (c == 0u) break;
            if ((c & 0xC0u) == 0xC0u) { o++; break; }
            o += c;
        }
        o += 4u;
    }
    for (uint16_t a = 0u; a < an && o + 12u <= len; a++) {
        if ((p[o] & 0xC0u) == 0xC0u) {
            o += 2u;
        } else {
            while (o < len) {
                uint8_t c = p[o++];
                if (c == 0u) break;
                o += c;
            }
        }
        if (o + 10u > len) break;
        uint16_t rtype = rd16be(p + o);
        uint16_t rcls  = rd16be(p + o + 2u);
        uint16_t rlen  = rd16be(p + o + 8u);
        o += 10u;
        if (o + rlen > len) break;
        if (rtype == 1u && rcls == 1u && rlen == 4u) {
            g_dns_ans_ip  = rd32be(p + o);
            g_dns_pending = 0;
            return;
        }
        o += rlen;
    }
}

int net_parse_ipv4(const char *s, uint32_t *ip_out)
{
    if (!s || !*s)
        return -1;
    uint32_t parts[4] = {0u, 0u, 0u, 0u};
    int idx = 0;
    uint32_t val = 0u;
    int digits = 0;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') {
            val = val * 10u + (uint32_t)(*s - '0');
            if (val > 255u) return -1;
            digits++;
        } else if (*s == '.') {
            if (digits == 0 || idx >= 3) return -1;
            parts[idx++] = val;
            val = 0u;
            digits = 0;
        } else {
            return -1;
        }
    }
    if (digits == 0 || idx != 3)
        return -1;
    parts[3] = val;
    *ip_out = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return 0;
}

static int dns_send_query(const char *host, uint16_t id, uint16_t src_p)
{
    uint32_t srv = g_dns ? g_dns : g_gw;
    if (!host || !*host || srv == 0u || g_ip == 0u)
        return -1;

    uint8_t q[280];
    mem_set(q, 0u, sizeof(q));
    wr16be(q + 0, id);
    wr16be(q + 2, 0x0100u); // RD=1
    wr16be(q + 4, 1u);

    uint32_t o = 12u;
    const char *p = host;
    while (*p && o + 4u < sizeof(q)) {
        uint32_t lpos = o++;
        uint32_t llen = 0u;
        while (*p && *p != '.' && o + 1u < sizeof(q)) {
            q[o++] = (uint8_t)*p++;
            llen++;
        }
        q[lpos] = (uint8_t)llen;
        if (*p == '.') p++;
    }
    q[o++] = 0u;
    wr16be(q + o, 1u); o += 2u; // QTYPE A
    wr16be(q + o, 1u); o += 2u; // QCLASS IN

    return net_udp_send(srv, src_p, DNS_PORT, q, o);
}

int net_dns_start(const char *host, uint32_t *ip_immediate)
{
    if (!host || !*host)
        return -1;
    uint32_t ip = 0u;
    if (net_parse_ipv4(host, &ip) == 0) {
        if (ip_immediate)
            *ip_immediate = ip;
        return 1;
    }
    uint32_t srv = g_dns ? g_dns : g_gw;
    if (srv == 0u || g_ip == 0u)
        return -1;
    g_dns_id++;
    g_dns_pending = 1;
    g_dns_ans_ip  = 0u;
    uint16_t src_p = (uint16_t)(54000u + (g_dns_id & 0x0FFFu));
    if (dns_send_query(host, g_dns_id, src_p) != 0) {
        g_dns_pending = 0;
        return -1;
    }
    return 0;
}

int net_dns_poll(uint32_t *ip_out)
{
    if (!g_dns_pending && g_dns_ans_ip != 0u) {
        if (ip_out)
            *ip_out = g_dns_ans_ip;
        g_dns_ans_ip = 0u;
        return 1;
    }
    if (g_dns_pending)
        return 0;
    return -1;
}

void net_dns_cancel(void)
{
    g_dns_pending = 0;
    g_dns_ans_ip  = 0u;
}

int net_dns_resolve(const char *host, uint32_t *ip_out, uint32_t timeout_ms)
{
    if (!host || !ip_out)
        return -1;
    uint32_t ip = 0u;
    int st = net_dns_start(host, &ip);
    if (st < 0)
        return -1;
    if (st > 0) {
        *ip_out = ip;
        return 0;
    }

    uint16_t src_p = (uint16_t)(54000u + (g_dns_id & 0x0FFFu));
    uint32_t deadline = net_now_ms() + timeout_ms;
    uint32_t retry    = net_now_ms() + 300u;
    while (g_dns_pending) {
        net_poll();
        uint32_t now = net_now_ms();
        if ((int32_t)(now - deadline) >= 0)
            break;
        if ((int32_t)(now - retry) >= 0) {
            (void)dns_send_query(host, g_dns_id, src_p);
            retry = now + 300u;
        }
    }
    if (net_dns_poll(&ip) > 0) {
        *ip_out = ip;
        return 0;
    }
    net_dns_cancel();
    return -1;
}

// -----------------------------------------------------------------------------
// RFC 793 TCP Engine
// -----------------------------------------------------------------------------
static tcp_sock_t *get_sock(int id)
{
    if (id < 0 || id >= (int)NET_MAX_TCP_SOCKS)
        return 0;
    return &g_socks[id];
}

static void tcp_free_sock(tcp_sock_t *s)
{
    s->state           = TCP_CLOSED;
    s->local_port      = 0u;
    s->peer_port       = 0u;
    s->peer_ip         = 0u;
    s->rx_head         = 0u;
    s->rx_len          = 0u;
    s->tx_una          = 0u;
    s->tx_len          = 0u;
    s->tx_sent         = 0u;
    s->fin_queued      = 0u;
    s->fin_sent        = 0u;
    s->retries         = 0u;
    s->rtx_deadline_ms = 0u;
    s->tw_deadline_ms  = 0u;
}

static uint16_t alloc_ephem_port(void)
{
    for (uint32_t k = 0u; k < 256u; k++) {
        uint16_t p = g_next_ephem++;
        if (g_next_ephem < 49152u)
            g_next_ephem = 49152u;
        int used = 0;
        for (uint32_t i = 0u; i < NET_MAX_TCP_SOCKS; i++) {
            if (g_socks[i].state != TCP_CLOSED && g_socks[i].local_port == p) {
                used = 1;
                break;
            }
        }
        if (!used)
            return p;
    }
    return 49152u;
}

static uint16_t tcp_adv_wnd(const tcp_sock_t *s)
{
    uint32_t rfree = (NET_TCP_RX_SIZE > s->rx_len) ? (NET_TCP_RX_SIZE - s->rx_len) : 0u;
    if (rfree > TCP_MAX_ADV_WND)
        rfree = TCP_MAX_ADV_WND;
    return (uint16_t)rfree;
}

static void tcp_send_seg(tcp_sock_t *s, uint8_t flags, uint32_t seq,
                         const uint8_t *payload, uint32_t pay_len)
{
    uint32_t hdr_len = (flags & TCP_SYN) ? 24u : 20u;
    if (hdr_len + pay_len > 1480u)
        pay_len = 1480u - hdr_len;

    uint8_t seg[1480];
    wr16be(seg + 0, s->local_port);
    wr16be(seg + 2, s->peer_port);
    wr32be(seg + 4, seq);
    wr32be(seg + 8, (flags & TCP_ACK) ? s->rcv_nxt : 0u);
    seg[12] = (uint8_t)((hdr_len >> 2) << 4);
    seg[13] = flags;
    uint16_t adv = tcp_adv_wnd(s);
    s->last_adv_wnd = adv;
    wr16be(seg + 14, adv);
    wr16be(seg + 16, 0u);
    wr16be(seg + 18, 0u);
    if (flags & TCP_SYN) {
        seg[20] = 2u; seg[21] = 4u;
        wr16be(seg + 22, TCP_MSS);
    }
    if (pay_len > 0u && payload)
        mem_cpy(seg + hdr_len, payload, pay_len);
    uint16_t cs = l4_csum(g_ip, s->peer_ip, 6u, seg, hdr_len + pay_len);
    wr16be(seg + 16, cs);
    (void)ipv4_tx(s->peer_ip, 6u, seg, hdr_len + pay_len);
}

static void tcp_send_rst_raw(uint32_t dst_ip, uint16_t src_p, uint16_t dst_p,
                             uint32_t seq, uint32_t ack, uint8_t flags)
{
    uint8_t seg[20];
    wr16be(seg + 0, src_p);
    wr16be(seg + 2, dst_p);
    wr32be(seg + 4, seq);
    wr32be(seg + 8, ack);
    seg[12] = 0x50u;
    seg[13] = flags;
    wr16be(seg + 14, 0u);
    wr16be(seg + 16, 0u);
    wr16be(seg + 18, 0u);
    wr16be(seg + 16, l4_csum(g_ip, dst_ip, 6u, seg, 20u));
    (void)ipv4_tx(dst_ip, 6u, seg, 20u);
}

static void tcp_flush_tx(tcp_sock_t *s)
{
    if (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT)
        return;
    uint32_t wnd = s->peer_wnd;
    if (wnd == 0u && s->tx_len > 0u)
        wnd = 1u; // Allow zero-window probe cleanly via rtx

    uint32_t max_send = (s->tx_len < wnd) ? s->tx_len : wnd;
    uint32_t segs     = 0u;
    while (s->tx_sent < max_send && segs < 3u) {
        uint32_t avail = max_send - s->tx_sent;
        uint32_t chunk = (avail > TCP_MSS) ? TCP_MSS : avail;
        uint8_t tmp[TCP_MSS];
        ring_read_p2(s->tx_buf, NET_TCP_TX_SIZE, s->tx_una + s->tx_sent, tmp, chunk);

        uint32_t seq   = s->snd_una + s->tx_sent;
        uint8_t  flags = TCP_ACK | ((s->tx_sent + chunk == s->tx_len) ? TCP_PSH : 0u);
        tcp_send_seg(s, flags, seq, tmp, chunk);
        segs++;
        s->tx_sent += chunk;
        if (s->snd_nxt == seq || (int32_t)(s->snd_nxt - (seq + chunk)) < 0)
            s->snd_nxt = seq + chunk;
        if (s->rtx_deadline_ms == 0u) {
            s->retries         = 0u;
            s->rtx_deadline_ms = net_now_ms() + TCP_RTX_BASE_MS;
        }
    }

    if (s->fin_queued && !s->fin_sent && s->tx_len == 0u) {
        s->fin_sent        = 1u;
        s->retries         = 0u;
        s->rtx_deadline_ms = net_now_ms() + TCP_RTX_BASE_MS;
        tcp_send_seg(s, TCP_FIN | TCP_ACK, s->snd_nxt, 0, 0u);
        s->snd_nxt++;
        s->state = (s->state == TCP_CLOSE_WAIT) ? TCP_LAST_ACK : TCP_FIN_WAIT_1;
    }
}

static tcp_listener_t *find_listener(uint16_t port)
{
    for (uint32_t i = 0u; i < NET_MAX_LISTENERS; i++) {
        if (g_listeners[i].active && g_listeners[i].port == port)
            return &g_listeners[i];
    }
    return 0;
}

static int tcp_alloc_sock(void)
{
    int tw_id = -1;
    int32_t oldest_tw = 0;
    uint32_t now = net_now_ms();
    for (int i = 0; i < (int)NET_MAX_TCP_SOCKS; i++) {
        if (g_socks[i].state == TCP_CLOSED)
            return i;
        if (g_socks[i].state == TCP_TIME_WAIT ||
            g_socks[i].state == TCP_FIN_WAIT_2) {
            int32_t rem = (int32_t)(g_socks[i].tw_deadline_ms - now);
            if (tw_id < 0 || rem < oldest_tw) {
                tw_id     = i;
                oldest_tw = rem;
            }
        }
    }
    if (tw_id >= 0)
        tcp_free_sock(&g_socks[tw_id]);
    return tw_id;
}

static void tcp_rx(uint32_t src_ip, const uint8_t *seg, uint32_t len)
{
    if (len < 20u)
        return;
    uint32_t doff = ((uint32_t)(seg[12] >> 4)) * 4u;
    if (doff < 20u || doff > len)
        return;

    uint16_t sport = rd16be(seg + 0);
    uint16_t dport = rd16be(seg + 2);
    uint32_t seq   = rd32be(seg + 4);
    uint32_t ack   = rd32be(seg + 8);
    uint8_t  flags = seg[13];
    uint16_t wnd   = rd16be(seg + 14);
    const uint8_t *pay     = seg + doff;
    uint32_t       pay_len = len - doff;

    tcp_sock_t *s = 0;
    for (uint32_t i = 0u; i < NET_MAX_TCP_SOCKS; i++) {
        if (g_socks[i].state != TCP_CLOSED &&
            g_socks[i].peer_ip == src_ip &&
            g_socks[i].peer_port == sport &&
            g_socks[i].local_port == dport) {
            s = &g_socks[i];
            break;
        }
    }

    if (!s) {
        tcp_listener_t *lst = find_listener(dport);
        if (lst && (flags & TCP_SYN) && !(flags & TCP_ACK)) {
            int free_id = tcp_alloc_sock();
            if (free_id >= 0) {
                s = &g_socks[free_id];
                s->state           = TCP_SYN_RCVD;
                s->local_port      = dport;
                s->peer_port       = sport;
                s->peer_ip         = src_ip;
                g_isn_seed        += 0x01010101u + net_now_ms();
                s->snd_una         = g_isn_seed;
                s->snd_nxt         = g_isn_seed + 1u;
                s->rcv_nxt         = seq + 1u;
                s->peer_wnd        = wnd;
                s->rx_head         = 0u;
                s->rx_len          = 0u;
                s->tx_una          = 0u;
                s->tx_len          = 0u;
                s->tx_sent         = 0u;
                s->fin_queued      = 0u;
                s->fin_sent        = 0u;
                s->retries         = 0u;
                s->rtx_deadline_ms = net_now_ms() + TCP_RTX_BASE_MS;
                tcp_send_seg(s, TCP_SYN | TCP_ACK, s->snd_una, 0, 0u);
                return;
            }
        }
        if (!(flags & TCP_RST)) {
            if (flags & TCP_ACK)
                tcp_send_rst_raw(src_ip, dport, sport, ack, 0u, TCP_RST);
            else
                tcp_send_rst_raw(src_ip, dport, sport, 0u, seq + pay_len + ((flags & TCP_SYN) ? 1u : 0u),
                                 TCP_RST | TCP_ACK);
        }
        return;
    }

    if (flags & TCP_RST) {
        tcp_free_sock(s);
        return;
    }

    if (s->state == TCP_SYN_SENT) {
        if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) && ack == s->snd_una + 1u) {
            s->snd_una         = ack;
            s->snd_nxt         = ack;
            s->rcv_nxt         = seq + 1u;
            s->peer_wnd        = wnd;
            s->state           = TCP_ESTABLISHED;
            s->rtx_deadline_ms = 0u;
            tcp_send_seg(s, TCP_ACK, s->snd_nxt, 0, 0u);
        } else if ((flags & TCP_SYN) && !(flags & TCP_ACK)) {
            s->rcv_nxt = seq + 1u;
            s->state   = TCP_SYN_RCVD;
            tcp_send_seg(s, TCP_SYN | TCP_ACK, s->snd_una, 0, 0u);
        }
        return;
    }

    if (s->state == TCP_SYN_RCVD) {
        if ((flags & TCP_SYN) && !(flags & TCP_ACK)) {
            tcp_send_seg(s, TCP_SYN | TCP_ACK, s->snd_una, 0, 0u);
            return;
        }
        if ((flags & TCP_ACK) && ack == s->snd_una + 1u) {
            s->snd_una         = ack;
            s->snd_nxt         = ack;
            s->peer_wnd        = wnd;
            s->state           = TCP_ESTABLISHED;
            s->rtx_deadline_ms = 0u;
            tcp_listener_t *lst = find_listener(s->local_port);
            if (lst && lst->accept_cb) {
                int sid = (int)(s - g_socks);
                lst->accept_cb(sid, lst->ctx);
            }
        } else {
            return;
        }
    }

    // Advance TX ACK if in window
    if (flags & TCP_ACK) {
        s->peer_wnd = wnd;
        int32_t adv = (int32_t)(ack - s->snd_una);
        if (adv > 0 && (uint32_t)adv <= s->tx_len) {
            uint32_t uadv = (uint32_t)adv;
            s->snd_una   += uadv;
            s->tx_una     = (s->tx_una + uadv) & (NET_TCP_TX_SIZE - 1u);
            s->tx_len    -= uadv;
            s->tx_sent    = (s->tx_sent > uadv) ? (s->tx_sent - uadv) : 0u;
            s->retries    = 0u;
            s->rtx_deadline_ms = (s->tx_len > 0u) ? (net_now_ms() + TCP_RTX_BASE_MS) : 0u;
        } else if (adv > 0 && s->fin_sent && ack == s->snd_nxt) {
            s->snd_una         = ack;
            s->rtx_deadline_ms = 0u;
            if (s->state == TCP_FIN_WAIT_1) {
                s->state          = TCP_FIN_WAIT_2;
                s->tw_deadline_ms = net_now_ms() + 2000u;
            } else if (s->state == TCP_LAST_ACK) {
                tcp_free_sock(s);
                return;
            }
        }
    }

    // In-order payload absorption (accept exact seq, or trim partial overlap <= rcv_nxt)
    int need_ack = 0;
    if (pay_len > 0u) {
        int32_t diff = (int32_t)(s->rcv_nxt - seq);
        if (diff >= 0 && (uint32_t)diff < pay_len) {
            uint32_t skip = (uint32_t)diff;
            const uint8_t *p2 = pay + skip;
            uint32_t n2       = pay_len - skip;
            uint32_t rfree    = NET_TCP_RX_SIZE - s->rx_len;
            uint32_t take     = (n2 < rfree) ? n2 : rfree;
            ring_write_p2(s->rx_buf, NET_TCP_RX_SIZE, s->rx_head + s->rx_len, p2, take);
            s->rx_len  += take;
            s->rcv_nxt += take;
            need_ack    = 1;
        } else if (diff != 0) {
            need_ack = 1; // Out-of-order/duplicate packet -> send ACK with expected rcv_nxt
        }
    }

    if ((flags & TCP_FIN) && (int32_t)(seq + pay_len - s->rcv_nxt) <= 0) {
        if (s->rcv_nxt == seq + pay_len) {
            s->rcv_nxt++;
            need_ack = 1;
            if (s->state == TCP_ESTABLISHED) {
                s->state = TCP_CLOSE_WAIT;
            } else if (s->state == TCP_FIN_WAIT_1 || s->state == TCP_FIN_WAIT_2) {
                s->state          = TCP_TIME_WAIT;
                s->tw_deadline_ms = net_now_ms() + 1000u;
            }
        }
    }

    if (need_ack)
        tcp_send_seg(s, TCP_ACK, s->snd_nxt, 0, 0u);

    tcp_flush_tx(s);
}

static void tcp_timers(void)
{
    uint32_t now = net_now_ms();
    for (uint32_t i = 0u; i < NET_MAX_TCP_SOCKS; i++) {
        tcp_sock_t *s = &g_socks[i];
        if (s->state == TCP_CLOSED)
            continue;
        if (s->state == TCP_TIME_WAIT || s->state == TCP_FIN_WAIT_2) {
            if ((int32_t)(now - s->tw_deadline_ms) >= 0)
                tcp_free_sock(s);
            continue;
        }
        if (s->state == TCP_SYN_WAIT_ARP) {
            uint32_t nh = route_next_hop(s->peer_ip);
            uint8_t dmac[6];
            if (arp_lookup(nh, dmac)) {
                arp_on_resolved(nh);
            } else if ((int32_t)(now - s->arp_wait_ms) >= 0) {
                if (++s->retries >= TCP_MAX_RETRIES) {
                    tcp_free_sock(s);
                } else {
                    arp_send_req(nh);
                    s->arp_wait_ms = now + TCP_RTX_BASE_MS;
                }
            }
            continue;
        }
        if (s->rtx_deadline_ms != 0u && (int32_t)(now - s->rtx_deadline_ms) >= 0) {
            if (++s->retries >= TCP_MAX_RETRIES) {
                tcp_free_sock(s);
                continue;
            }
            uint32_t backoff = TCP_RTX_BASE_MS << ((s->retries > 4u) ? 4u : s->retries);
            s->rtx_deadline_ms = now + backoff;
            if (s->state == TCP_SYN_SENT) {
                tcp_send_seg(s, TCP_SYN, s->snd_una, 0, 0u);
            } else if (s->state == TCP_SYN_RCVD) {
                tcp_send_seg(s, TCP_SYN | TCP_ACK, s->snd_una, 0, 0u);
            } else if (s->tx_len > 0u) {
                uint32_t chunk = (s->tx_len > TCP_MSS) ? TCP_MSS : s->tx_len;
                uint8_t tmp[TCP_MSS];
                ring_read_p2(s->tx_buf, NET_TCP_TX_SIZE, s->tx_una, tmp, chunk);
                tcp_send_seg(s, TCP_ACK | TCP_PSH, s->snd_una, tmp, chunk);
            } else if (s->fin_sent) {
                tcp_send_seg(s, TCP_FIN | TCP_ACK, s->snd_nxt - 1u, 0, 0u);
            }
        }
    }
}

// -----------------------------------------------------------------------------
// IPv4 & Top-Level Poll
// -----------------------------------------------------------------------------
static void icmp_rx(uint32_t src_ip, const uint8_t *icmp, uint32_t len)
{
    if (len < 8u || icmp[0] != 8u || icmp[1] != 0u)
        return;
    uint8_t reply[1480];
    if (len > sizeof(reply))
        return;
    mem_cpy(reply, icmp, len);
    reply[0] = 0u;
    reply[2] = 0u;
    reply[3] = 0u;
    wr16be(reply + 2, ip_csum(reply, len));
    (void)ipv4_tx(src_ip, 1u, reply, len);
}

static void ipv4_rx(const uint8_t *f, uint32_t len, int allow_udp_cbs)
{
    if (len < 34u)
        return;
    const uint8_t *ip = f + 14;
    if ((ip[0] >> 4) != 4u)
        return;
    uint32_t ihl = ((uint32_t)(ip[0] & 0x0Fu)) * 4u;
    uint32_t tot = rd16be(ip + 2);
    if (ihl < 20u || tot < ihl || 14u + tot > len)
        return;
    if (ip_csum(ip, ihl) != 0u)
        return;

    uint32_t src_ip = rd32be(ip + 12);
    uint32_t dst_ip = rd32be(ip + 16);
    uint8_t  proto  = ip[9];

    arp_update(src_ip, f + 6);

    int for_us = (dst_ip == 0xFFFFFFFFu) || (dst_ip == MDNS_IP) ||
                 (g_ip != 0u && dst_ip == g_ip) ||
                 (g_dhcp_state != 0u && proto == 17u);
    if (!for_us)
        return;

    const uint8_t *l4 = ip + ihl;
    uint32_t       l4_len = tot - ihl;
    if (proto == 1u && g_ip != 0u && dst_ip == g_ip) {
        icmp_rx(src_ip, l4, l4_len);
    } else if (proto == 17u && l4_len >= 8u) {
        uint16_t sport = rd16be(l4 + 0);
        uint16_t dport = rd16be(l4 + 2);
        uint16_t ulen  = rd16be(l4 + 4);
        if (ulen < 8u || ulen > l4_len)
            return;
        const uint8_t *upay = l4 + 8u;
        uint32_t       up_len = ulen - 8u;
        if (dport == DHCP_CLI_PORT) {
            dhcp_rx(upay, up_len);
        } else if (dport == MDNS_PORT && dst_ip == MDNS_IP) {
            mdns_rx(upay, up_len);
        } else if (dst_ip == g_ip && g_dns_pending && sport == DNS_PORT) {
            dns_rx(upay, up_len);
        } else if ((dst_ip == g_ip || dst_ip == 0xFFFFFFFFu) && allow_udp_cbs) {
            for (uint32_t i = 0u; i < NET_MAX_UDP_BINDS; i++) {
                if (g_udp_binds[i].active && g_udp_binds[i].port == dport && g_udp_binds[i].cb) {
                    g_udp_binds[i].cb(src_ip, sport, upay, up_len, g_udp_binds[i].ctx);
                    break;
                }
            }
        }
    } else if (proto == 6u && g_ip != 0u && dst_ip == g_ip) {
        tcp_rx(src_ip, l4, l4_len);
    }
}

void net_init(const uint8_t mac[6], uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns)
{
    mem_cpy(g_mac, mac, 6u);
    g_ip   = ip;
    g_mask = mask ? mask : 0xFFFFFF00u;
    g_gw   = gw;
    g_dns  = dns ? dns : gw;
    g_rx_cnt = 0u;
    g_tx_cnt = 0u;

    mem_set(g_arp, 0u, sizeof(g_arp));
    mem_set(g_listeners, 0u, sizeof(g_listeners));
    mem_set(g_udp_binds, 0u, sizeof(g_udp_binds));
    g_mdns_svc_active = 0u;
    g_mdns_reann_ms   = 0u;
    if (!g_mdns_host[0])
        (void)mdns_str_copy(g_mdns_host, sizeof(g_mdns_host), "panotune");
    if (!g_mdns_inst[0])
        (void)mdns_str_copy(g_mdns_inst, sizeof(g_mdns_inst), "PanoTune");

    for (uint32_t i = 0u; i < NET_MAX_TCP_SOCKS; i++) {
        mem_set(&g_socks[i], 0u, sizeof(tcp_sock_t));
#ifdef NET_HOST_TEST
        g_socks[i].rx_buf = g_host_rx_rings[i];
        g_socks[i].tx_buf = g_host_tx_rings[i];
#else
        uint32_t base = NET_RING_ARENA_BASE + i * (NET_TCP_RX_SIZE + NET_TCP_TX_SIZE);
        g_socks[i].rx_buf = (uint8_t *)base;
        g_socks[i].tx_buf = (uint8_t *)(base + NET_TCP_RX_SIZE);
#endif
    }

#ifndef NET_HOST_TEST
    // Keep RX & TX enabled on eth_mac; preserve GMII mode set by bootloader/PHY sync
    REG_ETH_CTRL = (REG_ETH_CTRL & ETH_CTRL_GMII) | ETH_CTRL_RX_EN | ETH_CTRL_TX_EN;
#endif

    g_apipa_mode    = 0u;
    g_apipa_dhcp_ms = 0u;
    if (g_ip == 0u) {
        g_dhcp_state    = 1u;
        g_dhcp_tries    = 0u;
        g_dhcp_xid      = 0x50540000u | ((uint32_t)mac[4] << 8) | mac[5];
        g_dhcp_timer_ms = net_now_ms() + 1000u;
        dhcp_send_pkt(1u, 0u, 0u);
    } else {
        g_dhcp_state = 0u;
    }
}

static void poll_rx_frames(int max_frames, int allow_udp_cbs)
{
    uint32_t len = 0u;
    int budget = max_frames;
    while (budget-- > 0 && ll_rx(g_rx_pkt, &len)) {
        uint16_t et = rd16be(g_rx_pkt + 12);
        if (et == 0x0806u)
            arp_rx(g_rx_pkt, len);
        else if (et == 0x0800u)
            ipv4_rx(g_rx_pkt, len, allow_udp_cbs);
    }
}

void net_poll_rx(void)
{
    poll_rx_frames(8, 0);
}

void net_poll(void)
{
    poll_rx_frames(16, 1);

    uint32_t now = net_now_ms();
    if (g_dhcp_state != 0u && (int32_t)(now - g_dhcp_timer_ms) >= 0) {
        g_dhcp_tries++;
        if (g_dhcp_tries >= 4u) {
            if (!g_apipa_mode) {
                // APIPA deterministic fallback (169.254.x.y)
                uint8_t a = (uint8_t)((g_mac[4] & 0xFEu) | 1u);
                uint8_t b = (uint8_t)((g_mac[5] == 0u || g_mac[5] == 255u) ? 42u : g_mac[5]);
                g_ip            = net_ip4(169u, 254u, a, b);
                g_mask          = 0xFFFF0000u;
                g_gw            = 0u;
                g_dns           = 0u;
                g_apipa_mode    = 1u;
                g_apipa_dhcp_ms = now + 5000u;
                arp_send_req(g_ip);
            } else {
                g_apipa_dhcp_ms = now + 15000u;
            }
            g_dhcp_state = 0u;
        } else {
            g_dhcp_timer_ms = now + 1000u;
            if (g_dhcp_state == 1u)
                dhcp_send_pkt(1u, 0u, 0u);
            else
                dhcp_send_pkt(3u, g_dhcp_offer_ip, g_dhcp_srv_ip);
        }
    }
    if (g_apipa_mode != 0u && g_dhcp_state == 0u && (int32_t)(now - g_apipa_dhcp_ms) >= 0) {
        g_dhcp_state    = 1u;
        g_dhcp_tries    = 2u;
        g_dhcp_timer_ms = now + 1000u;
        dhcp_send_pkt(1u, 0u, 0u);
    }

    if (g_mdns_svc_active && g_ip != 0u && g_dhcp_state == 0u &&
        (uint32_t)(now - g_mdns_reann_ms) >= 30000u) {
        g_mdns_reann_ms = now;
        mdns_send_svc_response(0u);
    }

    tcp_timers();
}

int      net_is_ready(void) { return g_ip != 0u && (g_dhcp_state == 0u || g_apipa_mode != 0u); }
uint32_t net_get_ip(void)   { return g_ip; }
uint32_t net_get_mask(void) { return g_mask; }
uint32_t net_get_gw(void)   { return g_gw; }
uint32_t net_get_dns(void)  { return g_dns; }
void     net_get_mac(uint8_t out[6]) { mem_cpy(out, g_mac, 6u); }
uint32_t net_rx_count(void) { return g_rx_cnt; }
uint32_t net_tx_count(void) { return g_tx_cnt; }

int net_udp_bind(uint16_t port, net_udp_rx_cb_t cb, void *ctx)
{
    for (uint32_t i = 0u; i < NET_MAX_UDP_BINDS; i++) {
        if (!g_udp_binds[i].active || g_udp_binds[i].port == port) {
            g_udp_binds[i].port   = port;
            g_udp_binds[i].active = 1u;
            g_udp_binds[i].cb     = cb;
            g_udp_binds[i].ctx    = ctx;
            return 0;
        }
    }
    return -1;
}

void net_udp_unbind(uint16_t port)
{
    for (uint32_t i = 0u; i < NET_MAX_UDP_BINDS; i++) {
        if (g_udp_binds[i].active && g_udp_binds[i].port == port) {
            g_udp_binds[i].active = 0u;
            g_udp_binds[i].cb     = 0;
            g_udp_binds[i].ctx    = 0;
        }
    }
}

int net_tcp_listen(uint16_t port, net_tcp_accept_cb_t accept_cb, void *ctx)
{
    for (uint32_t i = 0u; i < NET_MAX_LISTENERS; i++) {
        if (!g_listeners[i].active || g_listeners[i].port == port) {
            g_listeners[i].port      = port;
            g_listeners[i].active    = 1u;
            g_listeners[i].accept_cb = accept_cb;
            g_listeners[i].ctx       = ctx;
            return 0;
        }
    }
    return -1;
}

void net_tcp_unlisten(uint16_t port)
{
    for (uint32_t i = 0u; i < NET_MAX_LISTENERS; i++) {
        if (g_listeners[i].active && g_listeners[i].port == port) {
            g_listeners[i].active    = 0u;
            g_listeners[i].accept_cb = 0;
            g_listeners[i].ctx       = 0;
        }
    }
}

int net_tcp_connect(uint32_t dst_ip, uint16_t dst_port)
{
    if (g_ip == 0u || dst_ip == 0u || dst_port == 0u)
        return -1;
    int free_id = tcp_alloc_sock();
    if (free_id < 0)
        return -1;

    tcp_sock_t *s = &g_socks[free_id];
    uint8_t *rx = s->rx_buf;
    uint8_t *tx = s->tx_buf;
    mem_set(s, 0u, sizeof(*s));
    s->rx_buf     = rx;
    s->tx_buf     = tx;
    s->local_port = alloc_ephem_port();
    s->peer_ip    = dst_ip;
    s->peer_port  = dst_port;
    g_isn_seed   += 0x02030507u + net_now_ms();
    s->snd_una    = g_isn_seed;
    s->snd_nxt    = g_isn_seed + 1u;
    s->peer_wnd   = 16384u;

    uint32_t nh = route_next_hop(dst_ip);
    uint8_t dmac[6];
    uint32_t now = net_now_ms();
    if (arp_lookup(nh, dmac)) {
        s->state           = TCP_SYN_SENT;
        s->rtx_deadline_ms = now + TCP_RTX_BASE_MS;
        tcp_send_seg(s, TCP_SYN, s->snd_una, 0, 0u);
    } else {
        s->state       = TCP_SYN_WAIT_ARP;
        s->arp_wait_ms = now + TCP_RTX_BASE_MS;
        arp_send_req(nh);
    }
    return free_id;
}

int net_tcp_send(int sock_id, const void *data, uint32_t len)
{
    tcp_sock_t *s = get_sock(sock_id);
    if (!s || (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT))
        return -1;
    uint32_t free_sp = NET_TCP_TX_SIZE - s->tx_len;
    uint32_t take    = (len < free_sp) ? len : free_sp;
    const uint8_t *src = (const uint8_t *)data;
    ring_write_p2(s->tx_buf, NET_TCP_TX_SIZE, s->tx_una + s->tx_len, src, take);
    s->tx_len += take;
    tcp_flush_tx(s);
    return (int)take;
}

int net_tcp_recv(int sock_id, void *out, uint32_t max_len)
{
    tcp_sock_t *s = get_sock(sock_id);
    if (!s || s->rx_len == 0u)
        return 0;
    uint32_t take = (s->rx_len < max_len) ? s->rx_len : max_len;
    uint8_t *dst  = (uint8_t *)out;
    ring_read_p2(s->rx_buf, NET_TCP_RX_SIZE, s->rx_head, dst, take);
    s->rx_head = (s->rx_head + take) & (NET_TCP_RX_SIZE - 1u);
    s->rx_len -= take;
    uint16_t new_wnd = tcp_adv_wnd(s);
    if (s->state == TCP_ESTABLISHED &&
        ((s->last_adv_wnd < TCP_MSS && new_wnd >= TCP_MSS) ||
         (new_wnd > s->last_adv_wnd && (uint32_t)(new_wnd - s->last_adv_wnd) >= TCP_MSS))) {
        tcp_send_seg(s, TCP_ACK, s->snd_nxt, 0, 0u);
    }
    return (int)take;
}

int net_tcp_peek(int sock_id, void *out, uint32_t max_len)
{
    tcp_sock_t *s = get_sock(sock_id);
    if (!s || s->rx_len == 0u)
        return 0;
    uint32_t take = (s->rx_len < max_len) ? s->rx_len : max_len;
    uint8_t *dst  = (uint8_t *)out;
    ring_read_p2(s->rx_buf, NET_TCP_RX_SIZE, s->rx_head, dst, take);
    return (int)take;
}

uint32_t net_tcp_avail(int sock_id)
{
    tcp_sock_t *s = get_sock(sock_id);
    return s ? s->rx_len : 0u;
}

uint32_t net_tcp_tx_free(int sock_id)
{
    tcp_sock_t *s = get_sock(sock_id);
    if (!s || (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT))
        return 0u;
    return NET_TCP_TX_SIZE - s->tx_len;
}

tcp_state_t net_tcp_state(int sock_id)
{
    tcp_sock_t *s = get_sock(sock_id);
    return s ? s->state : TCP_CLOSED;
}

void net_tcp_close(int sock_id)
{
    tcp_sock_t *s = get_sock(sock_id);
    if (!s || s->state == TCP_CLOSED)
        return;
    if (s->state == TCP_SYN_WAIT_ARP || s->state == TCP_SYN_SENT) {
        tcp_free_sock(s);
        return;
    }
    if (s->state == TCP_SYN_RCVD || s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT) {
        s->fin_queued = 1u;
        tcp_flush_tx(s);
    }
}

void net_tcp_abort(int sock_id)
{
    tcp_sock_t *s = get_sock(sock_id);
    if (!s || s->state == TCP_CLOSED)
        return;
    if (s->state != TCP_SYN_WAIT_ARP)
        tcp_send_seg(s, TCP_RST | TCP_ACK, s->snd_nxt, 0, 0u);
    tcp_free_sock(s);
}

uint32_t net_tcp_peer_ip(int sock_id)
{
    tcp_sock_t *s = get_sock(sock_id);
    return s ? s->peer_ip : 0u;
}

uint16_t net_tcp_peer_port(int sock_id)
{
    tcp_sock_t *s = get_sock(sock_id);
    return s ? s->peer_port : 0u;
}
