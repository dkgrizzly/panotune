// SPDX-License-Identifier: GPL-3.0-or-later
// Verilator Full-SoC Ethernet Netboot Verification Harness (DHCP 192.0.2.199, ARP, ICMP, UDP/5054)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "Vsoc_sim_top.h"
#include "verilated.h"

static inline uint32_t crc32_ieee(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

static inline uint16_t ip_csum(const uint8_t *buf, size_t len)
{
    uint32_t sum = 0;
    for (size_t i = 0; i + 1 < len; i += 2)
        sum += ((uint32_t)buf[i] << 8) | buf[i + 1];
    if (len & 1)
        sum += ((uint32_t)buf[len - 1] << 8);
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum & 0xFFFFu);
}

static inline void wr16be(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v & 0xFF; }
static inline void wr32be(uint8_t *p, uint32_t v) {
    p[0] = (v >> 24) & 0xFF; p[1] = (v >> 16) & 0xFF; p[2] = (v >> 8) & 0xFF; p[3] = v & 0xFF;
}
static inline void wr32le(uint8_t *p, uint32_t v) {
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}
static inline uint16_t rd16be(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }
static inline uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static std::vector<uint8_t> build_udp_frame(const uint8_t src_mac[6], const uint8_t dst_mac[6],
                                            uint32_t src_ip, uint32_t dst_ip,
                                            uint16_t sport, uint16_t dport,
                                            const std::vector<uint8_t> &payload)
{
    std::vector<uint8_t> f(42 + payload.size(), 0);
    std::memcpy(&f[0], dst_mac, 6);
    std::memcpy(&f[6], src_mac, 6);
    wr16be(&f[12], 0x0800);
    f[14] = 0x45;
    wr16be(&f[16], static_cast<uint16_t>(28 + payload.size()));
    wr16be(&f[20], 0x4000);
    f[22] = 64; f[23] = 17;
    wr32be(&f[26], src_ip);
    wr32be(&f[30], dst_ip);
    wr16be(&f[24], ip_csum(&f[14], 20));
    wr16be(&f[34], sport);
    wr16be(&f[36], dport);
    wr16be(&f[38], static_cast<uint16_t>(8 + payload.size()));
    if (!payload.empty())
        std::memcpy(&f[42], payload.data(), payload.size());
    return f;
}

static const uint8_t HOST_MAC[6]   = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
static const uint8_t TARGET_MAC[6] = {0x00, 0x1C, 0x02, 0xBE, 0xEF, 0x99};
static const uint32_t HOST_IP      = 0xC0000201u; // 192.0.2.1
static const uint32_t TARGET_IP    = 0xC00002C7u; // 192.0.2.199

struct VirtualPhy {
    // MDIO state
    uint16_t regs[32]{};
    int prev_mdc = 0;
    int ones = 0;
    bool in_frame = false;
    int bit = 0;
    uint32_t shift = 0;
    uint16_t rdata = 0;
    bool reading = false;
    int drv_en = 0;
    int drv_val = 1;

    // TX capture from DUT
    bool tx_active = false;
    bool tx_sfd = false;
    bool tx_hi = false;
    uint8_t tx_lo = 0;
    std::vector<uint8_t> tx_bytes;

    // RX queue to DUT
    std::vector<uint8_t> rx_nibs;
    size_t rx_pos = 0;

    VirtualPhy() {
        regs[0] = 0x1000;
        regs[1] = 0x786D; // Link UP
        regs[2] = 0x0022;
        regs[3] = 0x1619;
    }

    void queue_frame(std::vector<uint8_t> frame) {
        if (frame.size() < 60)
            frame.resize(60, 0);
        uint32_t fcs = crc32_ieee(frame.data(), frame.size());
        for (int i = 0; i < 4; i++)
            frame.push_back((fcs >> (i * 8)) & 0xFF);
        for (int i = 0; i < 15; i++) rx_nibs.push_back(0x5);
        rx_nibs.push_back(0xD);
        for (uint8_t b : frame) {
            rx_nibs.push_back(b & 0xF);
            rx_nibs.push_back((b >> 4) & 0xF);
        }
        for (int i = 0; i < 24; i++) rx_nibs.push_back(0x10); // idle gap marker (>0xF)
    }

    void step_mdio(Vsoc_sim_top *top) {
        int mdc = top->eth_mdc & 1;
        if (!prev_mdc && mdc) {
            int inb = top->eth_mdio_obs & 1;
            if (!in_frame) {
                if (inb) {
                    if (ones < 32) ones++;
                } else {
                    if (ones >= 20) {
                        in_frame = true;
                        bit = 1;
                        shift = 0;
                        reading = false;
                    }
                    ones = 0;
                }
            } else {
                shift = (shift << 1) | inb;
                if (bit == 13) {
                    if (((shift >> 10) & 3) == 2 && ((shift >> 5) & 0x1F) == 1) {
                        uint8_t reg = shift & 0x1F;
                        rdata = regs[reg];
                        reading = true;
                    }
                }
                if (bit == 14 && reading) {
                    drv_en = 1; drv_val = 0;
                } else if (bit >= 15 && bit <= 30 && reading) {
                    drv_en = 1; drv_val = (rdata >> (30 - bit)) & 1;
                }
                if (bit == 31) {
                    if (!reading && ((shift >> 28) & 3) == 1 && ((shift >> 23) & 0x1F) == 1) {
                        regs[(shift >> 18) & 0x1F] = shift & 0xFFFF;
                    }
                    drv_en = 0; drv_val = 1;
                    reading = false;
                    in_frame = false;
                } else {
                    bit++;
                }
            }
        }
        prev_mdc = mdc;
        top->eth_mdio_drv_en = drv_en;
        top->eth_mdio_drv_val = drv_val;
    }

    bool poll_tx_frame(Vsoc_sim_top *top, std::vector<uint8_t> &out) {
        if (top->eth_txen) {
            if (!tx_active) {
                tx_active = true; tx_sfd = false; tx_hi = false; tx_bytes.clear();
            } else if (!tx_sfd) {
                if (top->eth_txd == 0xD) tx_sfd = true;
            } else {
                if (!tx_hi) { tx_lo = top->eth_txd & 0xF; tx_hi = true; }
                else { tx_bytes.push_back(((top->eth_txd & 0xF) << 4) | tx_lo); tx_hi = false; }
            }
            return false;
        } else if (tx_active) {
            tx_active = false;
            if (tx_bytes.size() >= 64) {
                uint32_t got = crc32_ieee(tx_bytes.data(), tx_bytes.size() - 4);
                uint32_t exp = rd32le(&tx_bytes[tx_bytes.size() - 4]);
                if (got == exp) {
                    tx_bytes.resize(tx_bytes.size() - 4);
                    out = tx_bytes;
                    return true;
                }
            }
        }
        return false;
    }

    void drive_rx(Vsoc_sim_top *top) {
        if (rx_pos < rx_nibs.size()) {
            uint8_t v = rx_nibs[rx_pos++];
            if (v <= 0xF) {
                top->eth_rxdv = 1;
                top->eth_rxd  = v;
            } else {
                top->eth_rxdv = 0;
                top->eth_rxd  = 0;
            }
        } else {
            rx_nibs.clear();
            rx_pos = 0;
            top->eth_rxdv = 0;
            top->eth_rxd  = 0;
        }
    }
};

static inline void set_phase_clocks(Vsoc_sim_top *top, uint32_t p)
{
    uint32_t q = p & 3u;
    int c25 = (p >= 1u && p <= 4u) ? 1 : 0;
    top->clk_100 = (p & 1u) ? 1 : 0;
    top->clk_50  = (q == 1u || q == 2u) ? 1 : 0;
    top->clk_25  = c25;
    top->eth_rxc = c25;
    top->eth_txc = c25;
}

static std::vector<uint8_t> make_dhcp_reply(uint8_t mtype)
{
    std::vector<uint8_t> d(300, 0);
    d[0] = 2; d[1] = 1; d[2] = 6;
    wr32be(&d[4], 0x50544E31u);
    wr32be(&d[16], TARGET_IP);
    std::memcpy(&d[28], TARGET_MAC, 6);
    wr32be(&d[236], 0x63825363u);
    size_t o = 240;
    d[o++] = 53; d[o++] = 1; d[o++] = mtype;
    d[o++] = 54; d[o++] = 4; wr32be(&d[o], HOST_IP); o += 4;
    d[o++] = 1;  d[o++] = 4; wr32be(&d[o], 0xFFFFFF00u); o += 4;
    d[o++] = 3;  d[o++] = 4; wr32be(&d[o], HOST_IP); o += 4;
    d[o++] = 255;
    return build_udp_frame(HOST_MAC, TARGET_MAC, HOST_IP, 0xFFFFFFFFu, 67, 68, d);
}

static std::vector<uint8_t> make_pt_req(uint8_t cmd, uint32_t seq, uint32_t a0, uint32_t a1,
                                        const std::vector<uint8_t> &extra = {})
{
    std::vector<uint8_t> p(16 + extra.size(), 0);
    p[0] = 'P'; p[1] = 'T'; p[2] = cmd; p[3] = 0;
    wr32le(&p[4], seq); wr32le(&p[8], a0); wr32le(&p[12], a1);
    if (!extra.empty())
        std::memcpy(&p[16], extra.data(), extra.size());
    return build_udp_frame(HOST_MAC, TARGET_MAC, HOST_IP, TARGET_IP, 40000, 5054, p);
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);

    std::ifstream bf("build/test_app.bin", std::ios::binary);
    if (!bf) {
        std::fprintf(stderr, "ERROR: cannot open build/test_app.bin\n");
        return 1;
    }
    std::vector<uint8_t> app_bin((std::istreambuf_iterator<char>(bf)), {});
    uint32_t app_crc = crc32_ieee(app_bin.data(), app_bin.size());

    Vsoc_sim_top *top = new Vsoc_sim_top;
    VirtualPhy phy;

    set_phase_clocks(top, 0);
    top->rst_n = 0;
    top->button = 1; // Hold button at boot to force Ethernet netboot mode
    top->eth_int_n = 1;
    top->eth_link = 1;
    top->usb_irq = 1;
    top->uhub_hs_ind = 0;
    top->usb_d_drv_en = 0;
    top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0;
    top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0;
    top->audio_scl_drv_low = 0;
    top->audio_sda_drv_low = 0;

    // UART receiver @ 115200 baud
    const int BIT_CLKS = 217;
    int rx_state = 0, rx_cnt = 0, rx_byte = 0, prev_txd = 1;
    std::string uart_log;

    enum Stage {
        ST_WAIT_DISCOVER, ST_WAIT_REQ, ST_WAIT_BEACON,
        ST_ARP, ST_ICMP, ST_PT_DISCOVER, ST_PT_PEEK, ST_PT_MDIO,
        ST_PT_CONSOLE, ST_BOOT_BEGIN, ST_BOOT_DATA, ST_BOOT_EXEC,
        ST_WAIT_APP
    };
    Stage st = ST_WAIT_DISCOVER;
    bool passed = false;

    for (uint64_t cyc = 0; cyc < 3500000; cyc++) {
        if (cyc == 10) top->rst_n = 1;
        if (uart_log.find("ETH NETBOOT\n") != std::string::npos)
            top->button = 0;

        for (uint32_t p = 0; p < 8u; p++) {
            set_phase_clocks(top, p);
            top->eval();

            if (p == 1u) {
                phy.step_mdio(top);
                std::vector<uint8_t> tx_f;
                if (phy.poll_tx_frame(top, tx_f)) {
                    uint16_t et = rd16be(&tx_f[12]);
                    if (et == 0x0806 && st == ST_ARP && rd16be(&tx_f[20]) == 2 &&
                        rd32be(&tx_f[28]) == TARGET_IP) {
                        // Send ICMP ping next
                        std::vector<uint8_t> icmp(42, 0);
                        std::memcpy(&icmp[0], TARGET_MAC, 6);
                        std::memcpy(&icmp[6], HOST_MAC, 6);
                        wr16be(&icmp[12], 0x0800);
                        icmp[14] = 0x45; wr16be(&icmp[16], 28); wr16be(&icmp[20], 0x4000);
                        icmp[22] = 64; icmp[23] = 1;
                        wr32be(&icmp[26], HOST_IP); wr32be(&icmp[30], TARGET_IP);
                        wr16be(&icmp[24], ip_csum(&icmp[14], 20));
                        icmp[34] = 8; icmp[35] = 0;
                        wr16be(&icmp[38], 0x1234); wr16be(&icmp[40], 1);
                        wr16be(&icmp[36], ip_csum(&icmp[34], 8));
                        phy.queue_frame(icmp);
                        st = ST_ICMP;
                    } else if (et == 0x0800 && tx_f[23] == 1 && st == ST_ICMP && tx_f[34] == 0) {
                        phy.queue_frame(make_pt_req(0x01, 1, 0, 0));
                        st = ST_PT_DISCOVER;
                    } else if (et == 0x0800 && tx_f[23] == 17 && tx_f.size() >= 42) {
                        uint16_t sport = rd16be(&tx_f[34]);
                        uint16_t dport = rd16be(&tx_f[36]);
                        if (sport == 68 && dport == 67 && tx_f.size() > 282) {
                            if (st == ST_WAIT_DISCOVER) {
                                phy.queue_frame(make_dhcp_reply(2)); // OFFER
                                st = ST_WAIT_REQ;
                            } else if (st == ST_WAIT_REQ) {
                                phy.queue_frame(make_dhcp_reply(5)); // ACK
                                st = ST_WAIT_BEACON;
                            }
                        } else if (st == ST_WAIT_BEACON && dport == 5055) {
                            std::vector<uint8_t> arp(42, 0);
                            std::memset(&arp[0], 0xFF, 6);
                            std::memcpy(&arp[6], HOST_MAC, 6);
                            wr16be(&arp[12], 0x0806);
                            wr16be(&arp[14], 1); wr16be(&arp[16], 0x0800);
                            arp[18] = 6; arp[19] = 4; wr16be(&arp[20], 1);
                            std::memcpy(&arp[22], HOST_MAC, 6);
                            wr32be(&arp[28], HOST_IP);
                            wr32be(&arp[38], TARGET_IP);
                            phy.queue_frame(arp);
                            st = ST_ARP;
                        } else if (dport == 40000 && tx_f.size() >= 58 && tx_f[42] == 'p' && tx_f[43] == 't') {
                            uint8_t cmd = tx_f[44];
                            uint8_t status = tx_f[45];
                            uint32_t a1 = rd32le(&tx_f[54]);
                            if (status != 0) {
                                std::fprintf(stderr, "FAIL: cmd=0x%02X status=%d\n", cmd, status);
                                delete top; return 1;
                            }
                            if (st == ST_PT_DISCOVER && cmd == 0x01) {
                                if (rd32be(&tx_f[58 + 8]) != rd32be(&tx_f[26]) && tx_f[58 + 6] != 4) {
                                    std::fprintf(stderr, "FAIL: unexpected discover payload\n");
                                    delete top; return 1;
                                }
                                phy.queue_frame(make_pt_req(0x02, 2, 0x10000000u, 1));
                                st = ST_PT_PEEK;
                            } else if (st == ST_PT_PEEK && cmd == 0x02) {
                                if (rd32le(&tx_f[58]) != 0x50540001u) {
                                    std::fprintf(stderr, "FAIL: PEEK SYS_ID=0x%08X\n", rd32le(&tx_f[58]));
                                    delete top; return 1;
                                }
                                phy.queue_frame(make_pt_req(0x04, 3, 1, 2));
                                st = ST_PT_MDIO;
                            } else if (st == ST_PT_MDIO && cmd == 0x04) {
                                if (a1 != 0x0022u) {
                                    std::fprintf(stderr, "FAIL: MDIO_RD=0x%04X\n", a1);
                                    delete top; return 1;
                                }
                                std::string c = "info";
                                phy.queue_frame(make_pt_req(0x20, 4, c.size(), 0,
                                                            std::vector<uint8_t>(c.begin(), c.end())));
                                st = ST_PT_CONSOLE;
                            } else if (st == ST_PT_CONSOLE && cmd == 0x20) {
                                std::string out(reinterpret_cast<const char *>(&tx_f[58]), tx_f.size() - 58);
                                if (out.find("ip=C00002C7") == std::string::npos) {
                                    std::fprintf(stderr, "FAIL: console out='%s'\n", out.c_str());
                                    delete top; return 1;
                                }
                                phy.queue_frame(make_pt_req(0x10, 5, 0x40000000u, app_bin.size()));
                                st = ST_BOOT_BEGIN;
                            } else if (st == ST_BOOT_BEGIN && cmd == 0x10) {
                                phy.queue_frame(make_pt_req(0x11, 6, 0, app_bin.size(), app_bin));
                                st = ST_BOOT_DATA;
                            } else if (st == ST_BOOT_DATA && cmd == 0x11) {
                                phy.queue_frame(make_pt_req(0x12, 7, 0x40000000u, app_crc));
                                st = ST_BOOT_EXEC;
                            } else if (st == ST_BOOT_EXEC && cmd == 0x12) {
                                st = ST_WAIT_APP;
                            }
                        }
                    }
                }
            } else if (p == 5u) {
                phy.drive_rx(top);
            }

            if (p == 1u && cyc > 10) {
                int txd = top->uart_txd & 1;
                if (rx_state == 0) {
                    if (prev_txd == 1 && txd == 0) {
                        rx_state = 1; rx_cnt = BIT_CLKS + (BIT_CLKS / 2); rx_byte = 0;
                    }
                } else if (--rx_cnt == 0) {
                    if (rx_state <= 8) {
                        rx_byte |= (txd << (rx_state - 1));
                        rx_state++; rx_cnt = BIT_CLKS;
                    } else {
                        if (txd == 1) {
                            char c = static_cast<char>(rx_byte);
                            uart_log.push_back(c);
                            std::putchar(c);
                        }
                        rx_state = 0;
                    }
                }
                prev_txd = txd;
            }
        }

        if (st == ST_WAIT_APP &&
            uart_log.find("NETBOOT OK\n") != std::string::npos &&
            uart_log.find("PANOTUNE M2 LPDDR APP PASS\n") != std::string::npos &&
            top->led_green == 0 && top->led_blue == 0 && top->led_red == 1) {
            passed = true;
            break;
        }
    }

    delete top;
    if (!passed) {
        std::fprintf(stderr, "\nFAIL tb_soc_eth at stage=%d uart='%s'\n", (int)st, uart_log.c_str());
        return 1;
    }
    std::printf("VERILATOR M5a ETHERNET NETBOOT TEST PASS (192.0.2.199 DHCP + ARP + ICMP + UDP/5054 + LPDDR Netboot)\n");
    return 0;
}
