// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune BRAM Netboot & Two-Way UDP Console (DHCP -> APIPA, ARP, ICMP, UDP/5054 & 5055)

#include <stdint.h>
#include "panotune_regs.h"
#include "boot_internal.h"

#define UDP_PORT_CTRL   5054u
#define UDP_PORT_BEACON 5055u
#define UDP_PORT_DHCP_S 67u
#define UDP_PORT_DHCP_C 68u

#define PT_REQ_MAGIC0   'P'
#define PT_REQ_MAGIC1   'T'
#define PT_RSP_MAGIC0   'p'
#define PT_RSP_MAGIC1   't'

#define CMD_DISCOVER    0x01u
#define CMD_PEEK        0x02u
#define CMD_POKE        0x03u
#define CMD_MDIO_RD     0x04u
#define CMD_MDIO_WR     0x05u
#define CMD_MEMTEST     0x06u
#define CMD_BOOT_BEGIN  0x10u
#define CMD_BOOT_DATA   0x11u
#define CMD_BOOT_EXEC   0x12u
#define CMD_CONSOLE     0x20u

enum {
    NET_WAIT_LINK = 0,
    NET_DHCP_DISC = 1,
    NET_DHCP_REQ  = 2,
    NET_READY     = 3
};

static uint8_t  g_mac[6];
static uint32_t g_ip = 0u;
static uint32_t g_mask = 0xFFFFFF00u;
static uint32_t g_gw = 0u;
static uint32_t g_dhcp_srv = 0u;
static uint32_t g_dhcp_offer_ip = 0u;
static uint32_t g_console_ip = 0u;
static uint16_t g_console_port = 0u;
static uint32_t g_phy_addr = 1u;
static uint8_t  g_net_state = NET_WAIT_LINK;
static uint32_t g_pkt_flash_until = 0u;

static uint32_t g_boot_load = LPDDR_CACHED_BASE;
static uint32_t g_boot_size = 0u;

static inline uint16_t rd16be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wr16be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFu);
}

static inline void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static void mem_copy(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        dst[i] = src[i];
}

static void mem_zero(uint8_t *dst, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        dst[i] = 0u;
}

static void delay_us(uint32_t us)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < us) {
    }
}

static uint16_t mdio_read(uint32_t phy, uint32_t reg)
{
    while (REG_ETH_STATUS & ETH_STAT_MDIO_BSY) {
    }
    REG_ETH_MDIO_CMD = ((phy & 0x1Fu) << 5) | (reg & 0x1Fu) | ETH_MDIO_READ;
    while (REG_ETH_STATUS & ETH_STAT_MDIO_BSY) {
    }
    return (uint16_t)(REG_ETH_MDIO_DATA & 0xFFFFu);
}

static void mdio_write(uint32_t phy, uint32_t reg, uint16_t val)
{
    while (REG_ETH_STATUS & ETH_STAT_MDIO_BSY) {
    }
    REG_ETH_MDIO_CMD = ((uint32_t)val << 16) | ((phy & 0x1Fu) << 5) | (reg & 0x1Fu);
    while (REG_ETH_STATUS & ETH_STAT_MDIO_BSY) {
    }
}

static void eth_sync_speed(void)
{
    if (!BOARD_IS_G2())
        return;
    uint32_t ctrl = REG_ETH_CTRL;
    if (mdio_read(g_phy_addr, 2u) == 0x0141u) {
        uint16_t ssr = mdio_read(g_phy_addr, 17u);
        if (((ssr >> 14) & 3u) == 2u)
            ctrl |= ETH_CTRL_GMII;
        else
            ctrl &= ~ETH_CTRL_GMII;
        REG_ETH_CTRL = ctrl;
    }
}

static int phy_link_up(void)
{
    (void)mdio_read(g_phy_addr, 1u);
    uint16_t bmsr = mdio_read(g_phy_addr, 1u);
    int up = (bmsr != 0xFFFFu && (bmsr & (1u << 2)) != 0u);
    if (up)
        eth_sync_speed();
    return up;
}

static void eth_tx_frame(const uint8_t *frame, uint32_t len)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_ETH_STATUS & ETH_STAT_TX_READY) == 0u) {
        if ((REG_TIME_US_LO - t0) > 100000u)
            return;
    }

    uint32_t words = (len + 3u) >> 2;
    volatile uint32_t *dst = ETH_BUF_PTR;
    for (uint32_t i = 0; i < words; i++) {
        dst[i] = rd32le(frame + (i * 4u));
    }
    REG_ETH_TX_PUSH = len;
    g_pkt_flash_until = REG_TIME_US_LO + 80000u;
}

static uint16_t ip_checksum(const uint8_t *buf, uint32_t len, uint32_t sum_init)
{
    uint32_t sum = sum_init;
    for (uint32_t i = 0; i + 1u < len; i += 2u) {
        sum += rd16be(buf + i);
    }
    if (len & 1u) {
        sum += ((uint32_t)buf[len - 1u] << 8);
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFu);
}

static void build_ip_udp(uint8_t *tx, const uint8_t dst_mac[6], uint32_t src_ip, uint32_t dst_ip,
                         uint16_t src_port, uint16_t dst_port, uint32_t udp_payload_len)
{
    mem_copy(tx + 0, dst_mac, 6u);
    mem_copy(tx + 6, g_mac, 6u);
    wr16be(tx + 12, 0x0800u);

    uint32_t ip_len = 28u + udp_payload_len;
    uint8_t *ip = tx + 14;
    ip[0] = 0x45u; ip[1] = 0u;
    wr16be(ip + 2, (uint16_t)ip_len);
    wr16be(ip + 4, 0u); wr16be(ip + 6, 0x4000u);
    ip[8] = 64u; ip[9] = 17u; wr16be(ip + 10, 0u);
    wr32be(ip + 12, src_ip);
    wr32be(ip + 16, dst_ip);
    wr16be(ip + 10, ip_checksum(ip, 20u, 0u));

    uint8_t *udp = tx + 34;
    wr16be(udp + 0, src_port);
    wr16be(udp + 2, dst_port);
    wr16be(udp + 4, (uint16_t)(8u + udp_payload_len));
    wr16be(udp + 6, 0u);
}

static void send_arp(uint16_t op, const uint8_t dst_mac[6], const uint8_t target_mac[6], uint32_t target_ip)
{
    uint8_t *tx = (uint8_t *)NETBOOT_SCRATCH_TX;
    mem_copy(tx + 0, dst_mac, 6u);
    mem_copy(tx + 6, g_mac, 6u);
    wr16be(tx + 12, 0x0806u);
    wr16be(tx + 14, 1u);
    wr16be(tx + 16, 0x0800u);
    tx[18] = 6u; tx[19] = 4u;
    wr16be(tx + 20, op);
    mem_copy(tx + 22, g_mac, 6u);
    wr32be(tx + 28, g_ip);
    mem_copy(tx + 32, target_mac, 6u);
    wr32be(tx + 38, target_ip);
    eth_tx_frame(tx, 42u);
}

static void send_dhcp(uint8_t msg_type)
{
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    uint8_t *tx = (uint8_t *)NETBOOT_SCRATCH_TX;
    uint8_t *d = tx + 42;
    mem_zero(d, 300u);

    d[0] = 1u; d[1] = 1u; d[2] = 6u; d[3] = 0u;
    wr32be(d + 4, 0x50544E31u); // XID "PTN1"
    wr16be(d + 10, 0x8000u);    // Broadcast flag
    mem_copy(d + 28, g_mac, 6u);
    wr32be(d + 236, 0x63825363u);

    uint32_t o = 240u;
    d[o++] = 53u; d[o++] = 1u; d[o++] = msg_type;
    if (msg_type == 3u) {
        d[o++] = 50u; d[o++] = 4u; wr32be(d + o, g_dhcp_offer_ip); o += 4u;
        d[o++] = 54u; d[o++] = 4u; wr32be(d + o, g_dhcp_srv); o += 4u;
    }
    static const char host[] = "panotune";
    d[o++] = 12u; d[o++] = 8u;
    mem_copy(d + o, (const uint8_t *)host, 8u); o += 8u;
    d[o++] = 55u; d[o++] = 2u; d[o++] = 1u; d[o++] = 3u;
    d[o++] = 255u;

    uint32_t dhcp_len = o;
    if (dhcp_len < 300u)
        dhcp_len = 300u;
    build_ip_udp(tx, bcast, 0u, 0xFFFFFFFFu, UDP_PORT_DHCP_C, UDP_PORT_DHCP_S, dhcp_len);
    eth_tx_frame(tx, 42u + dhcp_len);
}

static void fill_discover_payload(uint8_t *p)
{
    mem_copy(p + 0, g_mac, 6u);
    p[6] = (uint8_t)(REG_LPDDR_CAL & 7u);
    p[7] = (uint8_t)phy_link_up();
    wr32le(p + 8,  g_ip);
    wr32le(p + 12, g_mask);
    wr32le(p + 16, g_gw);
    wr32le(p + 20, REG_TIME_US_LO);
    wr32le(p + 24, REG_ETH_RX_COUNT);
    wr32le(p + 28, REG_ETH_TX_COUNT);
}

static void send_beacon(void)
{
    if (g_ip == 0u)
        return;
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    uint8_t *tx = (uint8_t *)NETBOOT_SCRATCH_TX;
    uint8_t *p = tx + 42;
    p[0] = PT_RSP_MAGIC0; p[1] = PT_RSP_MAGIC1; p[2] = CMD_DISCOVER; p[3] = 0u;
    wr32le(p + 4, 0u);
    wr32le(p + 8, 32u);
    wr32le(p + 12, g_phy_addr);
    fill_discover_payload(p + 16);
    build_ip_udp(tx, bcast, g_ip, 0xFFFFFFFFu, UDP_PORT_CTRL, UDP_PORT_BEACON, 48u);
    eth_tx_frame(tx, 42u + 48u);
}

static int str_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) {
        a++; b++;
    }
    return (*a == 0 && *b == 0);
}

static uint32_t append_str(uint8_t *dst, uint32_t pos, const char *s)
{
    while (*s)
        dst[pos++] = (uint8_t)(*s++);
    return pos;
}

static uint32_t append_hex(uint8_t *dst, uint32_t pos, uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        uint32_t n = (v >> i) & 0xFu;
        dst[pos++] = (uint8_t)(n < 10u ? ('0' + n) : ('A' + n - 10u));
    }
    return pos;
}

static void handle_ctrl_udp(const uint8_t *rx, uint32_t udp_payload_len,
                            const uint8_t src_mac[6], uint32_t src_ip, uint16_t src_port)
{
    const uint8_t *req = rx + 42;
    if (udp_payload_len < 16u || req[0] != PT_REQ_MAGIC0 || req[1] != PT_REQ_MAGIC1)
        return;

    uint8_t  cmd  = req[2];
    uint32_t seq  = rd32le(req + 4);
    uint32_t arg0 = rd32le(req + 8);
    uint32_t arg1 = rd32le(req + 12);
    const uint8_t *rpay = req + 16;
    uint32_t rpay_len = udp_payload_len - 16u;

    uint8_t *tx = (uint8_t *)NETBOOT_SCRATCH_TX;
    uint8_t *rsp = tx + 42;
    rsp[0] = PT_RSP_MAGIC0; rsp[1] = PT_RSP_MAGIC1; rsp[2] = cmd; rsp[3] = 0u;
    wr32le(rsp + 4, seq);
    wr32le(rsp + 8, arg0);
    wr32le(rsp + 12, arg1);

    uint32_t tpay_len = 0u;
    uint32_t jump_entry = 0u;

    switch (cmd) {
        case CMD_DISCOVER:
            fill_discover_payload(rsp + 16);
            wr32le(rsp + 8, 32u);
            wr32le(rsp + 12, g_phy_addr);
            tpay_len = 32u;
            break;

        case CMD_PEEK: {
            uint32_t cnt = (arg1 == 0u) ? 1u : (arg1 > 256u ? 256u : arg1);
            if (arg0 & 3u) {
                rsp[3] = 1u;
            } else {
                for (uint32_t i = 0; i < cnt; i++)
                    wr32le(rsp + 16 + (i * 4u), REG32(arg0 + (i * 4u)));
                tpay_len = cnt * 4u;
            }
            break;
        }

        case CMD_POKE:
            if (arg0 & 3u) {
                rsp[3] = 1u;
            } else {
                REG32(arg0) = arg1;
                tpay_len = 0u;
            }
            break;

        case CMD_MDIO_RD:
            wr32le(rsp + 12, (uint32_t)mdio_read(arg0 & 0x1Fu, arg1 & 0x1Fu));
            break;

        case CMD_MDIO_WR:
            mdio_write((arg0 >> 8) & 0x1Fu, arg0 & 0x1Fu, (uint16_t)arg1);
            break;

        case CMD_MEMTEST: {
            uint32_t fi[4] = {0u, 0u, 0u, 0u};
            if (lpddr_hw_selftest_ex(0, fi) != 0) {
                rsp[3] = 1u;
                for (uint32_t i = 0; i < 4u; i++)
                    wr32le(rsp + 16 + (i * 4u), fi[i]);
                tpay_len = 16u;
            }
            break;
        }

        case CMD_BOOT_BEGIN:
            if ((arg0 & 3u) != 0u || arg0 < LPDDR_CACHED_BASE || arg1 == 0u ||
                arg0 > 0x41FE0000u || arg1 > (0x41FE0000u - arg0)) {
                rsp[3] = 1u;
            } else {
                g_boot_load = arg0;
                g_boot_size = arg1;
            }
            break;

        case CMD_BOOT_DATA:
            if (arg1 > 1024u || arg1 > rpay_len || (arg0 + arg1) > g_boot_size) {
                rsp[3] = 1u;
            } else {
                mem_copy((uint8_t *)(g_boot_load + arg0), rpay, arg1);
            }
            break;

        case CMD_BOOT_EXEC:
            if (g_boot_size == 0u || arg0 < g_boot_load || arg0 >= (g_boot_load + g_boot_size)) {
                rsp[3] = 1u;
            } else if (crc32_ieee((const uint8_t *)g_boot_load, g_boot_size) != arg1) {
                rsp[3] = 2u;
            } else {
                boot_info_t *bi = (boot_info_t *)BOOT_INFO_UNCACHED;
                bi->magic        = BOOT_INFO_MAGIC;
                bi->version      = BOOT_INFO_VERSION;
                bi->lpddr_rd_tap = (uint8_t)(REG_LPDDR_CAL & 7u);
                bi->reserved0    = 0u;
                mem_copy(bi->mac, g_mac, 6u);
                bi->console_port = src_port;
                bi->ip_addr      = g_ip;
                bi->netmask      = g_mask;
                bi->gateway      = g_gw;
                bi->console_ip   = src_ip;
                jump_entry       = arg0;
            }
            break;

        case CMD_CONSOLE: {
            g_console_ip   = src_ip;
            g_console_port = src_port;
            char line[64];
            uint32_t clen = (arg0 < rpay_len) ? arg0 : rpay_len;
            if (clen > 63u) clen = 63u;
            mem_copy((uint8_t *)line, rpay, clen);
            while (clen > 0u && (line[clen - 1u] == '\n' || line[clen - 1u] == '\r' || line[clen - 1u] == ' '))
                clen--;
            line[clen] = 0;

            uint32_t pos = 0u;
            if (str_eq(line, "help")) {
                pos = append_str(rsp + 16, pos, "cmds: help info memtest mdio reset\n");
            } else if (str_eq(line, "info")) {
                pos = append_str(rsp + 16, pos, "ip=");
                pos = append_hex(rsp + 16, pos, g_ip);
                pos = append_str(rsp + 16, pos, " tap=");
                pos = append_hex(rsp + 16, pos, REG_LPDDR_CAL);
                pos = append_str(rsp + 16, pos, " rx=");
                pos = append_hex(rsp + 16, pos, REG_ETH_RX_COUNT);
                pos = append_str(rsp + 16, pos, "\n");
            } else if (str_eq(line, "mdio")) {
                for (uint32_t r = 0; r < 6u; r++) {
                    pos = append_hex(rsp + 16, pos, (uint32_t)mdio_read(g_phy_addr, r));
                    rsp[16 + pos++] = (r == 5u) ? '\n' : ' ';
                }
            } else if (str_eq(line, "memtest")) {
                uint32_t fi[4];
                int rc = lpddr_hw_selftest_ex(0, fi);
                pos = append_str(rsp + 16, pos, rc == 0 ? "LPDDR 32MB OK\n" : "LPDDR FAIL\n");
            } else if (str_eq(line, "reset")) {
                REG_SOFT_RESET = 0x52535401u;
            } else {
                pos = append_str(rsp + 16, pos, "unknown cmd (try help)\n");
            }
            tpay_len = pos;
            break;
        }

        default:
            rsp[3] = 0xFFu;
            break;
    }

    build_ip_udp(tx, src_mac, g_ip, src_ip, UDP_PORT_CTRL, src_port, 16u + tpay_len);
    eth_tx_frame(tx, 42u + 16u + tpay_len);

    if (jump_entry != 0u) {
        REG_CACHE_CTRL = CACHE_FLUSH_I | CACHE_FLUSH_D;
        __asm__ volatile ("fence.i");
        set_leds(LED_GREEN_BIT);
        uart_puts("NETBOOT OK\n");
        uart_flush();
        typedef void (*net_entry_fn_t)(boot_info_t *);
        ((net_entry_fn_t)jump_entry)((boot_info_t *)BOOT_INFO_ADDR);
    }
}

static void handle_rx_packet(void)
{
    uint32_t len = REG_ETH_RX_LEN & 0x7FFu;
    if (len < 42u || len > 1536u) {
        REG_ETH_RX_POP = 1u;
        return;
    }

    uint8_t *rx = (uint8_t *)NETBOOT_SCRATCH_RX;
    uint32_t words = (len + 3u) >> 2;
    volatile uint32_t *src = ETH_BUF_PTR;
    for (uint32_t i = 0; i < words; i++) {
        wr32le(rx + (i * 4u), src[i]);
    }
    REG_ETH_RX_POP = 1u;
    g_pkt_flash_until = REG_TIME_US_LO + 80000u;

    uint16_t ethertype = rd16be(rx + 12);

    if (ethertype == 0x0806u && len >= 42u) {
        // ARP request
        if (g_ip != 0u && rd16be(rx + 20) == 1u && rd32be(rx + 38) == g_ip) {
            send_arp(2u, rx + 6, rx + 22, rd32be(rx + 28));
        }
        return;
    }

    if (ethertype != 0x0800u || (rx[14] & 0xF0u) != 0x40u)
        return;

    uint32_t ihl = (uint32_t)(rx[14] & 0x0Fu) * 4u;
    if (ihl < 20u || (14u + ihl) > len)
        return;

    uint8_t  proto  = rx[23];
    uint32_t src_ip = rd32be(rx + 26);
    uint32_t dst_ip = rd32be(rx + 30);

    if (proto == 1u && g_ip != 0u && dst_ip == g_ip && (14u + ihl + 8u) <= len) {
        // ICMP Echo Request
        uint8_t *icmp = rx + 14 + ihl;
        uint32_t icmp_len = rd16be(rx + 16) - ihl;
        if (icmp[0] == 8u && icmp[1] == 0u && (14u + ihl + icmp_len) <= len) {
            uint8_t *tx = (uint8_t *)NETBOOT_SCRATCH_TX;
            mem_copy(tx, rx, 14u + ihl + icmp_len);
            mem_copy(tx + 0, rx + 6, 6u);
            mem_copy(tx + 6, g_mac, 6u);
            wr32be(tx + 26, g_ip);
            wr32be(tx + 30, src_ip);
            wr16be(tx + 24, 0u);
            wr16be(tx + 24, ip_checksum(tx + 14, ihl, 0u));
            tx[14 + ihl] = 0u; // Echo Reply
            wr16be(tx + 14 + ihl + 2u, 0u);
            wr16be(tx + 14 + ihl + 2u, ip_checksum(tx + 14 + ihl, icmp_len, 0u));
            eth_tx_frame(tx, 14u + ihl + icmp_len);
        }
        return;
    }

    if (proto != 17u || ihl != 20u || len < 42u)
        return;

    uint16_t src_port = rd16be(rx + 34);
    uint16_t dst_port = rd16be(rx + 36);
    uint16_t udp_len  = rd16be(rx + 38);
    if (udp_len < 8u || (34u + udp_len) > len)
        return;
    uint32_t ulen = (uint32_t)udp_len - 8u;

    if (dst_port == UDP_PORT_DHCP_C && ulen >= 244u &&
        rx[42] == 2u && rd32be(rx + 46) == 0x50544E31u &&
        rd32be(rx + 278) == 0x63825363u) {
        // Parse DHCP options
        uint8_t msg_type = 0u;
        uint32_t srv_id = 0u, mask = 0xFFFFFF00u, gw = 0u;
        uint32_t yiaddr = rd32be(rx + 58);
        uint32_t o = 282u;
        while (o < (42u + ulen)) {
            uint8_t opt = rx[o++];
            if (opt == 255u) break;
            if (opt == 0u) continue;
            if (o >= (42u + ulen)) break;
            uint8_t olen = rx[o++];
            if ((o + olen) > (42u + ulen)) break;
            if (opt == 53u && olen >= 1u) msg_type = rx[o];
            else if (opt == 54u && olen >= 4u) srv_id = rd32be(rx + o);
            else if (opt == 1u  && olen >= 4u) mask = rd32be(rx + o);
            else if (opt == 3u  && olen >= 4u) gw = rd32be(rx + o);
            o += olen;
        }
        if (msg_type == 2u && g_net_state == NET_DHCP_DISC && yiaddr != 0u) {
            g_dhcp_offer_ip = yiaddr;
            g_dhcp_srv      = (srv_id != 0u) ? srv_id : src_ip;
            g_net_state     = NET_DHCP_REQ;
            send_dhcp(3u);
        } else if (msg_type == 5u && yiaddr != 0u) {
            g_ip   = yiaddr;
            g_mask = mask;
            g_gw   = gw;
            g_net_state = NET_READY;
            uart_puts("IP ");
            uart_puthex(g_ip);
            uart_putc('\n');
            uart_flush();
            static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
            send_arp(1u, bcast, bcast, g_ip);
            send_beacon();
        }
        return;
    }

    if (dst_port == UDP_PORT_CTRL && g_ip != 0u &&
        (dst_ip == g_ip || dst_ip == 0xFFFFFFFFu)) {
        handle_ctrl_udp(rx, ulen, rx + 6, src_ip, src_port);
    }
}

void eth_netboot_main(const uint8_t mac[6])
{
    mem_copy(g_mac, mac, 6u);

    uart_puts("ETH NETBOOT\n");
    uart_flush();

    // Reset KSZ8721BL PHY on G1; keep 88E1119R out of reset on G2 (supplies 125 MHz osc)
    if (!BOARD_IS_G2()) {
        g_gpio_rst_mask = 0u;
        set_leds(LED_BLUE_BIT);
        delay_us(10000u);
    }
    g_gpio_rst_mask = GPIO_ETH_RST_N;
    set_leds(LED_BLUE_BIT);
    delay_us(2000u);

    // Scan MDIO 1..31 then 0 for responding PHY
    for (uint32_t a = 1u; a <= 32u; a++) {
        uint32_t p = a & 31u;
        uint16_t id = mdio_read(p, 2u);
        if (id != 0xFFFFu && id != 0x0000u) {
            g_phy_addr = p;
            break;
        }
    }

    uint16_t bmcr = mdio_read(g_phy_addr, 0u);
    if (bmcr != 0xFFFFu && (bmcr & 0x0C00u)) {
        mdio_write(g_phy_addr, 0u, (uint16_t)((bmcr & ~0x0C00u) | 0x1200u));
    }

    REG_ETH_CTRL = ETH_CTRL_RX_EN | ETH_CTRL_TX_EN;
    eth_sync_speed();

    g_net_state = NET_WAIT_LINK;
    uint32_t t_dhcp_start = 0u;
    uint32_t t_dhcp_tx    = 0u;
    uint32_t t_link_poll  = 0u;
    uint32_t t_beacon     = 0u;

    for (;;) {
        if (REG_ETH_STATUS & ETH_STAT_RX_AVAIL) {
            handle_rx_packet();
        }

        uint32_t now = REG_TIME_US_LO;

        if (g_net_state == NET_WAIT_LINK) {
            if ((now - t_link_poll) >= 50000u) {
                t_link_poll = now;
                if (phy_link_up()) {
                    g_net_state  = NET_DHCP_DISC;
                    t_dhcp_start = now;
                    t_dhcp_tx    = now;
                    send_dhcp(1u);
                }
            }
        } else if (g_net_state == NET_DHCP_DISC || g_net_state == NET_DHCP_REQ) {
            if ((now - t_dhcp_start) >= 4500000u) {
                // APIPA 169.254.mac4.mac5 fallback
                g_ip   = 0xA9FE0000u | ((uint32_t)g_mac[4] << 8) | g_mac[5];
                g_mask = 0xFFFF0000u;
                g_gw   = 0u;
                g_net_state = NET_READY;
                uart_puts("IP APIPA ");
                uart_puthex(g_ip);
                uart_putc('\n');
                uart_flush();
                static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
                send_arp(1u, bcast, bcast, g_ip);
                send_beacon();
                t_beacon = now;
            } else if ((now - t_dhcp_tx) >= 1000000u) {
                t_dhcp_tx = now;
                send_dhcp(g_net_state == NET_DHCP_REQ ? 3u : 1u);
            }
        } else if (g_net_state == NET_READY) {
            if ((now - t_beacon) >= 5000000u) {
                t_beacon = now;
                send_beacon();
            }
        }

        uint32_t leds = 0u;
        if (g_net_state != NET_READY) {
            leds = ((now >> 18) & 1u) ? LED_BLUE_BIT : 0u;
        } else {
            leds = ((now >> 19) & 1u) ? LED_GREEN_BIT : 0u;
            if ((int32_t)(g_pkt_flash_until - now) > 0)
                leds |= LED_BLUE_BIT;
        }
        if (REG_GPIO_IN & 1u)
            leds |= LED_BLUE_BIT;
        set_leds(leds);
    }
}
