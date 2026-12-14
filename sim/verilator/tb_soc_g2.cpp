// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Milestone 20 Panologic G2 Testbench:
// 50 MHz Hazard3 RV32IMC + Dual-Bank 128 MB DDR2 + 16 MB M25P128 (256 KB sectors)
// + 0x8C000D Factory MAC Fallback + Marvell 88E1119R 8-bit GMII 1000 Mbps +
// CH7301C I2C Encoder Init (0x76 & 0x75) + USB3300 ULPI PHY + /api/flash/info Parity

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "Vsoc_g2_sim_top.h"
#include "verilated.h"

static inline uint16_t rd16be(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }
static inline uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr16be(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v & 0xFF; }
static inline void wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (v >> 24) & 0xFF; p[1] = (v >> 16) & 0xFF; p[2] = (v >> 8) & 0xFF; p[3] = v & 0xFF;
}

static uint32_t crc32_ieee(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

static uint16_t ip_csum(const uint8_t *buf, size_t len, uint32_t init = 0u)
{
    uint32_t sum = init;
    for (size_t i = 0; i + 1 < len; i += 2)
        sum += ((uint32_t)buf[i] << 8) | buf[i + 1];
    if (len & 1)
        sum += ((uint32_t)buf[len - 1] << 8);
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum & 0xFFFFu);
}

static const uint8_t  HOST_MAC[6]   = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
static const uint8_t  TARGET_MAC[6] = {0x00, 0x1C, 0x02, 0xCA, 0xFE, 0x02};
static const uint32_t HOST_IP       = 0xC0000201u;
static const uint32_t TARGET_IP     = 0xC00002C8u;

static std::vector<uint8_t> build_eth_ip_l4(const uint8_t dmac[6], uint32_t sip, uint32_t dip,
                                            uint8_t proto, const std::vector<uint8_t> &l4)
{
    std::vector<uint8_t> f(34 + l4.size(), 0);
    std::memcpy(&f[0], dmac, 6);
    std::memcpy(&f[6], HOST_MAC, 6);
    wr16be(&f[12], 0x0800);
    f[14] = 0x45;
    wr16be(&f[16], static_cast<uint16_t>(20 + l4.size()));
    wr16be(&f[20], 0x4000);
    f[22] = 64; f[23] = proto;
    wr32be(&f[26], sip); wr32be(&f[30], dip);
    wr16be(&f[24], ip_csum(&f[14], 20));
    std::memcpy(&f[34], l4.data(), l4.size());
    return f;
}

static std::vector<uint8_t> build_udp(const uint8_t dmac[6], uint32_t sip, uint32_t dip,
                                      uint16_t sp, uint16_t dp, const std::vector<uint8_t> &pay)
{
    std::vector<uint8_t> u(8 + pay.size(), 0);
    wr16be(&u[0], sp); wr16be(&u[2], dp);
    wr16be(&u[4], static_cast<uint16_t>(u.size()));
    if (!pay.empty()) std::memcpy(&u[8], pay.data(), pay.size());
    return build_eth_ip_l4(dmac, sip, dip, 17, u);
}

static std::vector<uint8_t> build_tcp(uint16_t sp, uint16_t dp, uint32_t seq, uint32_t ack,
                                      uint8_t flags, const uint8_t *pay, size_t plen)
{
    std::vector<uint8_t> t(20 + plen, 0);
    wr16be(&t[0], sp); wr16be(&t[2], dp);
    wr32be(&t[4], seq); wr32be(&t[8], ack);
    t[12] = 0x50; t[13] = flags;
    wr16be(&t[14], 8192);
    if (plen && pay) std::memcpy(&t[20], pay, plen);
    uint32_t psum = (HOST_IP >> 16) + (HOST_IP & 0xFFFF) + (TARGET_IP >> 16) + (TARGET_IP & 0xFFFF)
                  + 6u + static_cast<uint32_t>(t.size());
    wr16be(&t[16], ip_csum(t.data(), t.size(), psum));
    return build_eth_ip_l4(TARGET_MAC, HOST_IP, TARGET_IP, 6, t);
}

static std::vector<uint8_t> build_dhcp_reply(uint32_t xid, uint8_t mtype)
{
    std::vector<uint8_t> d(300, 0);
    d[0] = 2; d[1] = 1; d[2] = 6; wr32be(&d[4], xid); wr32be(&d[16], TARGET_IP);
    std::memcpy(&d[28], TARGET_MAC, 6); wr32be(&d[236], 0x63825363u);
    size_t o = 240;
    d[o++] = 53; d[o++] = 1; d[o++] = mtype;
    d[o++] = 54; d[o++] = 4; wr32be(&d[o], HOST_IP); o += 4;
    d[o++] = 1;  d[o++] = 4; wr32be(&d[o], 0xFFFFFF00u); o += 4;
    d[o++] = 3;  d[o++] = 4; wr32be(&d[o], HOST_IP); o += 4;
    d[o++] = 255;
    return build_udp(TARGET_MAC, HOST_IP, 0xFFFFFFFFu, 67, 68, d);
}

static std::vector<uint8_t> build_arp_reply(const uint8_t req_mac[6], uint32_t req_ip, uint32_t target_ip)
{
    std::vector<uint8_t> f(42, 0);
    std::memcpy(&f[0], req_mac, 6);
    std::memcpy(&f[6], HOST_MAC, 6);
    wr16be(&f[12], 0x0806);
    wr16be(&f[14], 1); wr16be(&f[16], 0x0800); f[18] = 6; f[19] = 4; wr16be(&f[20], 2);
    std::memcpy(&f[22], HOST_MAC, 6); wr32be(&f[28], target_ip);
    std::memcpy(&f[32], req_mac, 6);  wr32be(&f[38], req_ip);
    return f;
}

struct VirtualGmiiPhy {
    uint16_t regs[32]{};
    int prev_mdc = 0, ones = 0, bit = 0, drv_en = 0, drv_val = 1;
    bool in_frame = false, reading = false;
    uint32_t shift = 0; uint16_t rdata = 0;

    bool tx_active = false, tx_sfd = false, tx_is_gmii = false, tx_hi = false;
    uint8_t tx_lo = 0;
    std::vector<uint8_t> tx_bytes;
    std::vector<uint16_t> rx_sym;
    size_t rx_pos = 0;
    uint32_t gmii_tx_frames = 0;
    int prev_rxc = 0, prev_txclk = 0;

    VirtualGmiiPhy() {
        regs[0]  = 0x1140; // Auto-neg enabled, 1000M capability
        regs[1]  = 0x786D; // Link up + Auto-neg complete
        regs[2]  = 0x0141; // Marvell OUI
        regs[3]  = 0x0E90; // 88E1119R model
        regs[17] = 0xAC00; // Marvell SSR: 1000 Mbps (2'b10 @ [15:14]), Full Duplex, Link Up
    }

    void queue_frame(std::vector<uint8_t> frame, bool gmii_mode = true) {
        if (frame.size() < 60) frame.resize(60, 0);
        uint32_t fcs = crc32_ieee(frame.data(), frame.size());
        for (int i = 0; i < 4; i++) frame.push_back((fcs >> (i * 8)) & 0xFF);
        if (gmii_mode) {
            for (int i = 0; i < 7; i++) rx_sym.push_back(0x55u);
            rx_sym.push_back(0xD5u);
            for (uint8_t b : frame) rx_sym.push_back(b);
            for (int i = 0; i < 12; i++) rx_sym.push_back(0x100u);
        } else {
            for (int i = 0; i < 15; i++) rx_sym.push_back(0x5u);
            rx_sym.push_back(0xDu);
            for (uint8_t b : frame) {
                rx_sym.push_back(b & 0xFu);
                rx_sym.push_back((b >> 4) & 0xFu);
            }
            for (int i = 0; i < 24; i++) rx_sym.push_back(0x100u);
        }
    }

    void step_mdio(Vsoc_g2_sim_top *top) {
        int mdc = top->eth_mdc & 1;
        if (!prev_mdc && mdc) {
            int inb = top->eth_mdio_obs & 1;
            if (!in_frame) {
                if (inb) { if (ones < 32) ones++; }
                else { if (ones >= 20) { in_frame = true; bit = 1; shift = 0; reading = false; } ones = 0; }
            } else {
                shift = (shift << 1) | inb;
                if (bit == 13 && ((shift >> 10) & 3) == 2 && ((shift >> 5) & 0x1F) == 1) {
                    rdata = regs[shift & 0x1F]; reading = true;
                }
                if (bit == 14 && reading) { drv_en = 1; drv_val = 0; }
                else if (bit >= 15 && bit <= 30 && reading) { drv_en = 1; drv_val = (rdata >> (30 - bit)) & 1; }
                if (bit == 31) {
                    if (!reading && ((shift >> 28) & 3) == 1 && ((shift >> 23) & 0x1F) == 1)
                        regs[(shift >> 18) & 0x1F] = shift & 0xFFFF;
                    drv_en = 0; drv_val = 1; reading = false; in_frame = false;
                } else { bit++; }
            }
        }
        prev_mdc = mdc;
        top->eth_mdio_drv_en = drv_en;
        top->eth_mdio_drv_val = drv_val;
    }

    bool step_tx(Vsoc_g2_sim_top *top, int txclk_sig, std::vector<uint8_t> &out) {
        int pos = (!prev_txclk && txclk_sig);
        prev_txclk = txclk_sig;
        if (!pos) return false;
        if (top->eth_txen) {
            uint8_t d = top->eth_txd & 0xFFu;
            if (!tx_active) {
                tx_active = true; tx_sfd = false; tx_hi = false; tx_bytes.clear();
                tx_is_gmii = (d == 0x55u || d == 0xD5u);
                if (tx_is_gmii && d == 0xD5u) tx_sfd = true;
            } else if (!tx_sfd) {
                if (tx_is_gmii) { if (d == 0xD5u) tx_sfd = true; }
                else            { if ((d & 0xFu) == 0xDu) tx_sfd = true; }
            } else {
                if (tx_is_gmii) {
                    tx_bytes.push_back(d);
                } else {
                    if (!tx_hi) { tx_lo = d & 0xFu; tx_hi = true; }
                    else { tx_bytes.push_back(((d & 0xFu) << 4) | tx_lo); tx_hi = false; }
                }
            }
            return false;
        } else if (tx_active) {
            tx_active = false;
            if (tx_bytes.size() >= 64) {
                uint32_t got = crc32_ieee(tx_bytes.data(), tx_bytes.size() - 4);
                uint32_t exp = rd32le(&tx_bytes[tx_bytes.size() - 4]);
                if (got == exp) {
                    if (tx_is_gmii) gmii_tx_frames++;
                    tx_bytes.resize(tx_bytes.size() - 4);
                    out = tx_bytes;
                    return true;
                }
            }
        }
        return false;
    }

    void step_rx(Vsoc_g2_sim_top *top) {
        int neg = (prev_rxc && !top->eth_rxc);
        prev_rxc = top->eth_rxc & 1;
        if (!neg) return;
        if (rx_pos < rx_sym.size()) {
            uint16_t v = rx_sym[rx_pos++];
            top->eth_rxdv = (v <= 0xFFu) ? 1 : 0;
            top->eth_rxd  = (v <= 0xFFu) ? (v & 0xFFu) : 0;
        } else {
            rx_sym.clear(); rx_pos = 0; top->eth_rxdv = 0; top->eth_rxd = 0;
        }
    }
};

struct VirtualCh7301 {
    int prev_scl = 1, prev_sda = 1;
    bool active = false, ack_phase = false, match_addr = false, got_addr = false, got_reg = false;
    int bit_idx = 0;
    uint8_t cur_byte = 0, addr7 = 0, cur_reg = 0;
    std::map<uint16_t, uint8_t> regs;

    void step(Vsoc_g2_sim_top *top) {
        int scl = top->enc_scl_oe_n & 1;
        int sda = top->enc_sda_oe_n & 1;

        if (prev_scl && scl) {
            if (prev_sda && !sda) {
                active = true; ack_phase = false; got_addr = false; got_reg = false;
                bit_idx = 0; cur_byte = 0; match_addr = false;
            } else if (!prev_sda && sda) {
                active = false; ack_phase = false; top->enc_sda_drv_low = 0;
            }
        } else if (active) {
            if (!prev_scl && scl) {
                if (!ack_phase) {
                    cur_byte = (uint8_t)((cur_byte << 1) | sda);
                    if (++bit_idx == 8) {
                        if (!got_addr) {
                            addr7 = cur_byte >> 1;
                            match_addr = ((cur_byte & 1u) == 0u) && (addr7 == 0x76u || addr7 == 0x75u);
                            got_addr = true;
                        } else if (!got_reg) {
                            cur_reg = cur_byte;
                            got_reg = true;
                        } else if (match_addr) {
                            regs[(uint16_t)(((uint16_t)addr7 << 8) | cur_reg)] = cur_byte;
                            cur_reg++;
                        }
                        ack_phase = true;
                    }
                }
            } else if (prev_scl && !scl) {
                if (ack_phase) {
                    top->enc_sda_drv_low = match_addr ? 1 : 0;
                    if (bit_idx == 8) {
                        bit_idx = 9;
                    } else {
                        top->enc_sda_drv_low = 0;
                        ack_phase = false; bit_idx = 0; cur_byte = 0;
                    }
                } else {
                    top->enc_sda_drv_low = 0;
                }
            }
        }
        prev_scl = scl;
        prev_sda = sda;
    }
};

struct VirtualUlpiPhy {
    uint8_t regs[64]{};
    int prev_clk = 0;
    int st = 0; // 0=idle, 1=regw_nxt, 2=regw_wait_stp, 3=regr_turn, 4=regr_data
    uint8_t reg_addr = 0;

    VirtualUlpiPhy() {
        regs[0x00] = 0x24u; // SMSC VID low
        regs[0x01] = 0x04u; // SMSC VID high
        regs[0x02] = 0x09u; // USB3300 PID low
        regs[0x03] = 0x00u;
    }

    void step(Vsoc_g2_sim_top *top) {
        int clk = top->ulpi_clk & 1;
        int pos = (!prev_clk && clk);
        prev_clk = clk;
        if (!pos) return;
        if (!top->ulpi_rst_n) {
            st = 0; top->ulpi_dir = 0; top->ulpi_nxt = 0; top->ulpi_data_drv_en = 0;
            return;
        }
        if (st == 0) {
            top->ulpi_dir = 0; top->ulpi_nxt = 0; top->ulpi_data_drv_en = 0;
            uint8_t d = top->ulpi_data_obs & 0xFFu;
            if (!top->ulpi_stp && (d & 0xC0u) == 0x80u) {
                reg_addr = d & 0x3Fu;
                st = 1; top->ulpi_nxt = 1;
            } else if (!top->ulpi_stp && (d & 0xC0u) == 0xC0u) {
                reg_addr = d & 0x3Fu;
                st = 3; top->ulpi_nxt = 1; top->ulpi_dir = 0; top->ulpi_data_drv_en = 0;
            }
        } else if (st == 1) {
            regs[reg_addr] = top->ulpi_data_obs & 0xFFu;
            top->ulpi_nxt = 1;
            st = 2;
        } else if (st == 2) {
            if (top->ulpi_stp) { top->ulpi_nxt = 0; st = 0; }
        } else if (st == 3) {
            top->ulpi_dir = 1; top->ulpi_nxt = 0; top->ulpi_data_drv_en = 1;
            top->ulpi_data_drv_val = 0x00u; // 0->1 ULPI turnaround cycle
            st = 4;
        } else if (st == 4) {
            top->ulpi_data_drv_val = regs[reg_addr];
            st = 5;
        } else if (st == 5) {
            top->ulpi_dir = 0; top->ulpi_nxt = 0; top->ulpi_data_drv_en = 0;
            st = 0;
        }
    }
};

struct HostTcpConn {
    bool active = false, est = false, peer_fin = false, peer_rst = false, sent_fin = false, close_pending = false;
    uint16_t sport = 0, dport = 0;
    uint32_t snd_una = 0x500000u, snd_nxt = 0x500000u, tx_base_seq = 0x500001u, rcv_nxt = 0;
    uint32_t dup_acks = 0;
    uint64_t last_tx_cyc = 0;
    std::vector<uint8_t> rx, tx;
    size_t tx_off = 0;

    void start_client(VirtualGmiiPhy &phy, uint16_t sp, uint16_t dp, std::vector<uint8_t> payload, uint64_t cyc) {
        active = true; est = false; peer_fin = false; peer_rst = false; sent_fin = false; close_pending = false;
        sport = sp; dport = dp; snd_una = 0x600000u + sp; snd_nxt = snd_una + 1; rcv_nxt = 0;
        tx_base_seq = snd_nxt; dup_acks = 0; last_tx_cyc = cyc;
        rx.clear(); tx = std::move(payload); tx_off = 0;
        phy.queue_frame(build_tcp(sport, dport, snd_una, 0, 0x02, nullptr, 0));
    }

    bool flush_tx(VirtualGmiiPhy &phy, bool close_after, uint64_t cyc) {
        if (close_after) close_pending = true;
        if (!est) return false;
        bool sent_any = false;
        while (tx_off < tx.size() && (snd_nxt - snd_una) < 2800u) {
            size_t chunk = std::min<size_t>(1400, tx.size() - tx_off);
            uint8_t fl = 0x10 | ((tx_off + chunk == tx.size()) ? 0x08 : 0);
            phy.queue_frame(build_tcp(sport, dport, snd_nxt, rcv_nxt, fl, tx.data() + tx_off, chunk));
            snd_nxt += static_cast<uint32_t>(chunk);
            tx_off  += chunk;
            last_tx_cyc = cyc;
            sent_any = true;
        }
        if (close_pending && tx_off == tx.size() && !sent_fin && snd_una == snd_nxt) {
            sent_fin = true;
            phy.queue_frame(build_tcp(sport, dport, snd_nxt++, rcv_nxt, 0x11, nullptr, 0));
            last_tx_cyc = cyc;
            sent_any = true;
        }
        return sent_any;
    }

    void retransmit(VirtualGmiiPhy &phy, uint64_t cyc) {
        if (!est || snd_una == snd_nxt) return;
        snd_nxt = snd_una;
        tx_off = static_cast<size_t>(snd_una - tx_base_seq);
        dup_acks = 0;
        (void)flush_tx(phy, close_pending, cyc);
    }
};

static inline void set_phase_clocks(Vsoc_g2_sim_top *top, uint32_t p)
{
    int c100 = (p & 1u) ? 1 : 0;
    int c50  = (p == 1u || p == 2u) ? 1 : 0;
    top->clk_100        = c100;
    top->clk_50         = c50;
    top->eth_gtx_clk_in = c100;
    top->eth_rxc        = c100;
    top->eth_txc        = c50;
    top->ulpi_clk       = c50;
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);
    auto *top = new Vsoc_g2_sim_top;
    VirtualGmiiPhy phy;
    VirtualCh7301  ch7301;
    VirtualUlpiPhy ulpi;
    HostTcpConn    http_cli;

    set_phase_clocks(top, 0u);
    top->rst_n = 0;
    top->button = 1; // G2 active-low button idle = HIGH
    top->uart_rxd = 1;
    top->eth_int_n = 1; top->eth_link = 1;
    top->eth_rxer = 0; top->eth_col = 0; top->eth_crs = 0;
    top->eth_mdio_drv_en = 0; top->eth_mdio_drv_val = 1;
    top->ulpi_dir = 0; top->ulpi_nxt = 0;
    top->ulpi_data_drv_en = 0; top->ulpi_data_drv_val = 0;
    top->audio_mclk_in = 0; top->audio_adcdat = 0;
    top->audio_scl_drv_low = 0; top->audio_sda_drv_low = 0;
    top->vga_scl_drv_low = 0; top->vga_sda_drv_low = 0;
    top->enc_scl_drv_low = 0; top->enc_sda_drv_low = 0;

    // 50 MHz / 115200 baud = 434 clks/bit (matches gpio_ctrl DEFAULT_BAUD_DIV=433)
    const int BIT_CLKS = 434;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;

    enum Stage { S_DHCP = 0, S_HTTP_INFO, S_DONE };
    Stage st = S_DHCP;
    std::string flash_info_json;
    bool seen_eth_rst_high = false;

    bool seen_gtx_clk = false;

    const uint64_t MAX_CYC = 50000000ULL;
    for (uint64_t cyc = 0; cyc < MAX_CYC && st != S_DONE; cyc++) {
        if (cyc == 20) top->rst_n = 1;

        for (uint32_t p = 0u; p < 4u; p++) {
            set_phase_clocks(top, p);
            top->eval();

            if (top->eth_rst_n) seen_eth_rst_high = true;
            if (seen_eth_rst_high && !top->eth_rst_n) {
                std::fprintf(stderr, "FAIL G2 eth_rst_n dropped LOW @ cyc=%llu!\n", (unsigned long long)cyc);
                delete top; return 1;
            }
            if (top->eth_gtx_clk_out) seen_gtx_clk = true;

            {
                std::vector<uint8_t> tx_f;
                int txclk = seen_gtx_clk ? top->eth_gtx_clk_out : top->eth_txc;
                if (phy.step_tx(top, txclk, tx_f)) {
                    uint16_t et = rd16be(&tx_f[12]);
                    if (et == 0x0806 && tx_f.size() >= 42 && rd16be(&tx_f[20]) == 1) {
                        uint32_t spa = rd32be(&tx_f[28]), tpa = rd32be(&tx_f[38]);
                        if (tpa == HOST_IP)
                            phy.queue_frame(build_arp_reply(&tx_f[22], spa, tpa));
                    } else if (et == 0x0800 && tx_f[23] == 17 && tx_f.size() >= 42) {
                        uint16_t dp = rd16be(&tx_f[36]);
                        if (dp == 67 && tx_f.size() >= 282) {
                            uint32_t xid = rd32be(&tx_f[46]);
                            uint8_t msg = 0;
                            size_t o = 282;
                            while (o + 1 < tx_f.size() && tx_f[o] != 255) {
                                uint8_t opt = tx_f[o], ol = tx_f[o + 1];
                                if (opt == 53 && ol >= 1) { msg = tx_f[o + 2]; break; }
                                o += 2 + ol;
                            }
                            if (msg == 1) phy.queue_frame(build_dhcp_reply(xid, 2));
                            else phy.queue_frame(build_dhcp_reply(xid, 5), phy.tx_is_gmii);
                        }
                    } else if (et == 0x0800 && tx_f[23] == 6 && tx_f.size() >= 54) {
                        uint16_t sp = rd16be(&tx_f[34]), dp = rd16be(&tx_f[36]);
                        uint32_t seq = rd32be(&tx_f[38]), ack = rd32be(&tx_f[42]);
                        uint8_t fl = tx_f[47];
                        size_t doff = ((tx_f[46] >> 4) & 0xF) * 4u;
                        const uint8_t *pay = tx_f.data() + 34 + doff;
                        size_t plen = rd16be(&tx_f[16]) - 20 - doff;

                        if (http_cli.active && sp == 80 && dp == http_cli.sport) {
                            HostTcpConn *hc = &http_cli;
                            if (fl & 0x04) { hc->peer_rst = true; hc->active = false; }
                            else if ((fl & 0x12) == 0x12) {
                                if (!hc->est) {
                                    hc->est = true; hc->rcv_nxt = seq + 1; hc->snd_una = ack; hc->snd_nxt = ack;
                                    hc->last_tx_cyc = cyc;
                                    phy.queue_frame(build_tcp(hc->sport, 80, hc->snd_nxt, hc->rcv_nxt, 0x10, nullptr, 0));
                                    (void)hc->flush_tx(phy, true, cyc);
                                }
                            } else {
                                if (hc->est && (fl & 0x10)) {
                                    if (ack > hc->snd_una && ack <= hc->snd_nxt) { hc->snd_una = ack; hc->dup_acks = 0; }
                                    else if (ack == hc->snd_una && hc->snd_una < hc->snd_nxt && plen == 0) {
                                        if (++hc->dup_acks >= 2) hc->retransmit(phy, cyc);
                                    }
                                }
                                if (hc->est && plen > 0 && seq == hc->rcv_nxt) {
                                    hc->rcv_nxt += static_cast<uint32_t>(plen);
                                    hc->rx.insert(hc->rx.end(), pay, pay + plen);
                                    phy.queue_frame(build_tcp(hc->sport, 80, hc->snd_nxt, hc->rcv_nxt, 0x10, nullptr, 0));
                                }
                                if (hc->est && (fl & 0x01) && !hc->peer_fin) {
                                    hc->peer_fin = true; hc->rcv_nxt++;
                                    phy.queue_frame(build_tcp(hc->sport, 80, hc->snd_nxt, hc->rcv_nxt, 0x10, nullptr, 0));
                                    hc->active = false;
                                }
                                (void)hc->flush_tx(phy, hc->close_pending, cyc);
                            }
                        }
                    }
                }
            }

            phy.step_rx(top);
            ulpi.step(top);

            if (p == 1u) {
                phy.step_mdio(top);
                ch7301.step(top);

                if (cyc > 10) {
                    int txd = top->uart_txd & 1;
                    if (urx_st == 0) {
                        if (prev_txd == 1 && txd == 0) { urx_st = 1; urx_cnt = BIT_CLKS + BIT_CLKS / 2; urx_b = 0; }
                    } else if (--urx_cnt == 0) {
                        if (urx_st <= 8) { urx_b |= (txd << (urx_st - 1)); urx_st++; urx_cnt = BIT_CLKS; }
                        else {
                            if (txd == 1) {
                                char ch = static_cast<char>(urx_b);
                                uart_log.push_back(ch);
                                std::putchar(ch);
                                if (ch == '\n') std::fflush(stdout);
                            }
                            urx_st = 0;
                        }
                    }
                    prev_txd = txd;
                }
            }
        }

        if (cyc > 0 && (cyc % 1000000ULL) == 0u) {
            std::printf("[TB_G2] cyc=%llu st=%d pc=0x%08x gmii_tx=%u ch7301=%zu ulpi_fc=0x%02x eth_txen=%d\n",
                        (unsigned long long)cyc, (int)st, top->dbg_pc,
                        phy.gmii_tx_frames, ch7301.regs.size(), ulpi.regs[0x04], (int)top->eth_txen);
            std::fflush(stdout);
        }

        if (cyc % 1000u == 0u) {
            if (uart_log.find("NET_APP TRAP") != std::string::npos) {
                std::fprintf(stderr, "ERROR: NET_APP TRAP @ cyc=%llu st=%d\n", (unsigned long long)cyc, (int)st);
                delete top; return 1;
            }
            if (http_cli.active && !http_cli.est && (cyc - http_cli.last_tx_cyc) > 1000000ULL) {
                http_cli.last_tx_cyc = cyc;
                phy.queue_frame(build_tcp(http_cli.sport, 80, http_cli.snd_una, 0, 0x02, nullptr, 0));
            }
            if (http_cli.active && http_cli.est && (cyc - http_cli.last_tx_cyc) > 1000000ULL)
                http_cli.retransmit(phy, cyc);
        }

        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.200\n") != std::string::npos) {
            std::printf("\n[TB_G2] DHCP ready over GMII! Requesting GET /api/flash/info @ cyc=%llu\n",
                        (unsigned long long)cyc);
            std::string req_s = "GET /api/flash/info HTTP/1.0\r\n\r\n";
            std::vector<uint8_t> req(req_s.begin(), req_s.end());
            http_cli.start_client(phy, 58500, 80, std::move(req), cyc);
            st = S_HTTP_INFO;
        } else if (st == S_HTTP_INFO && !http_cli.active && http_cli.peer_fin) {
            flash_info_json.assign(http_cli.rx.begin(), http_cli.rx.end());
            st = S_DONE;
        }
    }

    delete top;

    if (st != S_DONE) {
        std::fprintf(stderr, "FAIL G2 Verilator timeout st=%d\n", (int)st);
        return 1;
    }

    const struct { uint8_t reg; uint8_t val; } ch_exp[9] = {
        {0x1Cu, 0x00u}, {0x1Du, 0x47u}, {0x1Fu, 0x80u}, {0x21u, 0x09u},
        {0x33u, 0x08u}, {0x34u, 0x16u}, {0x36u, 0x60u}, {0x48u, 0x18u},
        {0x49u, 0xC0u}
    };
    for (uint8_t addr7 : {(uint8_t)0x76u, (uint8_t)0x75u}) {
        for (const auto &e : ch_exp) {
            uint16_t k = (uint16_t)(((uint16_t)addr7 << 8) | e.reg);
            if (ch7301.regs.find(k) == ch7301.regs.end() || ch7301.regs[k] != e.val) {
                std::fprintf(stderr, "FAIL CH7301C addr=0x%02x reg=0x%02x missing/wrong!\n", addr7, e.reg);
                return 1;
            }
        }
    }

    if (ulpi.regs[0x04] != 0x45u || ulpi.regs[0x0A] != 0x06u) {
        std::fprintf(stderr, "FAIL ULPI PHY init: FuncCtrl=0x%02x OtgCtrl=0x%02x\n",
                     ulpi.regs[0x04], ulpi.regs[0x0A]);
        return 1;
    }

    if (phy.gmii_tx_frames == 0u) {
        std::fprintf(stderr, "FAIL G2 did not transmit any 8-bit GMII frames!\n");
        return 1;
    }

    if (uart_log.find("SPIFS MOUNT OK (6.25 MB)") == std::string::npos) {
        std::fprintf(stderr, "FAIL missing 'SPIFS MOUNT OK (6.25 MB)' in UART log\n");
        return 1;
    }

    const char *req_substrings[] = {
        "\"board\":\"panologic-g2\"",
        "\"chip_name\":\"Micron M25P128 (16 MB)\"",
        "\"flash_bytes\":16777216",
        "\"spifs_mounted\":true",
        "\"spifs_total\":6553600",
        "\"mac\":\"00:1C:02:CA:FE:02\"",
        "\"gateware\":{\"off\":4718592,\"max\":4456448}",
        "\"app\":{\"off\":9437184,\"max\":262144}",
        "\"config\":{\"off\":9699328,\"max\":262144}"
    };
    for (const char *sub : req_substrings) {
        if (flash_info_json.find(sub) == std::string::npos) {
            std::fprintf(stderr, "FAIL /api/flash/info missing '%s' in:\n%s\n",
                         sub, flash_info_json.c_str());
            return 1;
        }
    }

    std::printf("\nALL VERILATOR M20 PANOLOGIC G2 FULL-SOC CHECKS PASSED (gmii_frames=%u, ch7301=0x76+0x75 OK, ulpi=OK)!\n",
                phy.gmii_tx_frames);
    return 0;
}
