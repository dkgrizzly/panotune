// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Milestone 7 Verification (Optional Text-Only 640x480 4096-Color VGA + PPM Frame Capture)

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include "Vsoc_sim_top.h"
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
    if (len & 1) sum += ((uint32_t)buf[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum & 0xFFFFu);
}

static const uint8_t HOST_MAC[6]   = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
static const uint8_t TARGET_MAC[6] = {0x00, 0x1C, 0x02, 0xBE, 0xEF, 0x99};
static const uint32_t HOST_IP      = 0xC0000201u;
static const uint32_t TARGET_IP    = 0xC00002C7u;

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
    if (!l4.empty()) std::memcpy(&f[34], l4.data(), l4.size());
    return f;
}

static std::vector<uint8_t> build_udp(const uint8_t dmac[6], uint32_t sip, uint32_t dip,
                                      uint16_t sport, uint16_t dport,
                                      const std::vector<uint8_t> &pay)
{
    std::vector<uint8_t> s(8 + pay.size(), 0);
    wr16be(&s[0], sport); wr16be(&s[2], dport);
    wr16be(&s[4], static_cast<uint16_t>(s.size()));
    if (!pay.empty()) std::memcpy(&s[8], pay.data(), pay.size());
    uint32_t psum = ((sip >> 16) & 0xFFFFu) + (sip & 0xFFFFu) +
                    ((dip >> 16) & 0xFFFFu) + (dip & 0xFFFFu) + 17u + s.size();
    uint16_t cs = ip_csum(s.data(), s.size(), psum);
    wr16be(&s[6], cs ? cs : 0xFFFFu);
    return build_eth_ip_l4(dmac, sip, dip, 17, s);
}

static std::vector<uint8_t> build_tcp(uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                                      uint8_t flags, const uint8_t *pay, size_t plen)
{
    std::vector<uint8_t> s(20 + plen, 0);
    wr16be(&s[0], sport); wr16be(&s[2], dport);
    wr32be(&s[4], seq);   wr32be(&s[8], ack);
    s[12] = 0x50; s[13] = flags;
    wr16be(&s[14], 32768);
    if (plen > 0) std::memcpy(&s[20], pay, plen);
    uint32_t psum = ((HOST_IP >> 16) & 0xFFFFu) + (HOST_IP & 0xFFFFu) +
                    ((TARGET_IP >> 16) & 0xFFFFu) + (TARGET_IP & 0xFFFFu) + 6u + s.size();
    wr16be(&s[16], ip_csum(s.data(), s.size(), psum));
    return build_eth_ip_l4(TARGET_MAC, HOST_IP, TARGET_IP, 6, s);
}

struct VirtualPhy {
    uint16_t regs[32]{};
    int prev_mdc = 0, ones = 0, bit = 0, drv_en = 0, drv_val = 1;
    bool in_frame = false, reading = false;
    uint32_t shift = 0; uint16_t rdata = 0;
    bool tx_active = false, tx_sfd = false, tx_hi = false;
    uint8_t tx_lo = 0;
    std::vector<uint8_t> tx_bytes, rx_nibs;
    size_t rx_pos = 0;

    VirtualPhy() { regs[0] = 0x1000; regs[1] = 0x786D; regs[2] = 0x0022; regs[3] = 0x1619; }

    void queue_frame(std::vector<uint8_t> frame) {
        if (frame.size() < 60) frame.resize(60, 0);
        uint32_t fcs = crc32_ieee(frame.data(), frame.size());
        for (int i = 0; i < 4; i++) frame.push_back((fcs >> (i * 8)) & 0xFF);
        for (int i = 0; i < 15; i++) rx_nibs.push_back(0x5);
        rx_nibs.push_back(0xD);
        for (uint8_t b : frame) { rx_nibs.push_back(b & 0xF); rx_nibs.push_back((b >> 4) & 0xF); }
        for (int i = 0; i < 24; i++) rx_nibs.push_back(0x10);
    }

    void step_mdio(Vsoc_sim_top *top) {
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
        top->eth_mdio_drv_en = drv_en; top->eth_mdio_drv_val = drv_val;
    }

    bool poll_tx_frame(Vsoc_sim_top *top, std::vector<uint8_t> &out) {
        if (top->eth_txen) {
            if (!tx_active) { tx_active = true; tx_sfd = false; tx_hi = false; tx_bytes.clear(); }
            else if (!tx_sfd) { if (top->eth_txd == 0xD) tx_sfd = true; }
            else {
                if (!tx_hi) { tx_lo = top->eth_txd & 0xF; tx_hi = true; }
                else { tx_bytes.push_back(((top->eth_txd & 0xF) << 4) | tx_lo); tx_hi = false; }
            }
            return false;
        } else if (tx_active) {
            tx_active = false;
            if (tx_bytes.size() >= 64) {
                uint32_t got = crc32_ieee(tx_bytes.data(), tx_bytes.size() - 4);
                uint32_t exp = rd32le(&tx_bytes[tx_bytes.size() - 4]);
                if (got == exp) { tx_bytes.resize(tx_bytes.size() - 4); out = tx_bytes; return true; }
            }
        }
        return false;
    }

    void drive_rx(Vsoc_sim_top *top) {
        if (rx_pos < rx_nibs.size()) {
            uint8_t v = rx_nibs[rx_pos++];
            top->eth_rxdv = (v <= 0xF) ? 1 : 0;
            top->eth_rxd  = (v <= 0xF) ? (v & 0xF) : 0;
        } else {
            rx_nibs.clear(); rx_pos = 0; top->eth_rxdv = 0; top->eth_rxd = 0;
        }
    }
};

struct HostTcpConn {
    bool active = false, est = false, peer_fin = false, peer_rst = false, sent_fin = false, close_pending = false;
    uint16_t sport = 0, dport = 0;
    uint32_t snd_una = 0x500000u, snd_nxt = 0x500000u, rcv_nxt = 0, tx_base_seq = 0;
    uint32_t dup_acks = 0;
    uint64_t last_tx_cyc = 0;
    std::vector<uint8_t> rx, tx;
    size_t tx_off = 0;

    void start_client(VirtualPhy &phy, uint16_t sp, uint16_t dp, std::vector<uint8_t> payload, uint64_t cyc) {
        active = true; est = false; peer_fin = false; peer_rst = false; sent_fin = false; close_pending = false;
        sport = sp; dport = dp; snd_una = 0x600000u + sp; snd_nxt = snd_una + 1; rcv_nxt = 0;
        tx_base_seq = snd_nxt; dup_acks = 0; last_tx_cyc = cyc;
        rx.clear(); tx = std::move(payload); tx_off = 0;
        phy.queue_frame(build_tcp(sport, dport, snd_una, 0, 0x02, nullptr, 0));
    }

    bool flush_tx(VirtualPhy &phy, bool close_after, uint64_t cyc) {
        if (close_after) close_pending = true;
        if (!est) return false;
        bool sent_any = false;
        while (tx_off < tx.size() && (snd_nxt - snd_una) < 1400u) {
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

    void retransmit(VirtualPhy &phy, uint64_t cyc) {
        if (!est || snd_una == snd_nxt) return;
        snd_nxt = snd_una;
        tx_off = static_cast<size_t>(snd_una - tx_base_seq);
        dup_acks = 0;
        (void)flush_tx(phy, close_pending, cyc);
    }
};

static std::vector<uint8_t> make_dhcp_reply(uint8_t msg_type, uint32_t xid)
{
    std::vector<uint8_t> p(300, 0);
    p[0] = 2; p[1] = 1; p[2] = 6;
    wr32be(&p[4], xid);
    wr32be(&p[16], TARGET_IP);
    std::memcpy(&p[28], TARGET_MAC, 6);
    p[236] = 99; p[237] = 130; p[238] = 83; p[239] = 99;
    size_t o = 240;
    p[o++] = 53; p[o++] = 1; p[o++] = msg_type;
    p[o++] = 54; p[o++] = 4; wr32be(&p[o], HOST_IP); o += 4;
    p[o++] = 1;  p[o++] = 4; wr32be(&p[o], 0xFFFFFF00u); o += 4;
    p[o++] = 3;  p[o++] = 4; wr32be(&p[o], HOST_IP); o += 4;
    p[o++] = 255;
    p.resize(o);
    return build_udp(TARGET_MAC, HOST_IP, TARGET_IP, 67, 68, p);
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);
    auto *top = new Vsoc_sim_top;
    top->rst_n = 0; top->button = 0;
    top->eth_mdio_drv_en = 0; top->eth_mdio_drv_val = 1;
    top->eth_rxd = 0; top->eth_rxdv = 0; top->eth_rxer = 0;
    top->eth_col = 0; top->eth_crs = 0; top->eth_int_n = 1; top->eth_link = 1;
    top->usb_irq = 0; top->uhub_hs_ind = 0;
    top->usb_d_drv_en = 0; top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0; top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0; top->audio_scl_drv_low = 0; top->audio_sda_drv_low = 0;
    top->vga_scl_drv_low = 0; top->vga_sda_drv_low = 0;

    VirtualPhy phy;
    HostTcpConn http_cli;
    uint16_t cli_port = 57100;

    const int BIT_CLKS = 217;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;

    enum Stage {
        S_DHCP = 0, S_GET_DIAG, S_GET_SLEEP, S_POST_ON, S_WAIT_FRAME_ON,
        S_GET_ON, S_POST_BARS, S_WAIT_BARS,
        S_POST_OFF, S_GET_OFF, S_DONE
    };
    Stage st = S_DHCP;

    std::vector<uint8_t> frame_rgb;
    std::vector<uint8_t> bar_line;
    bool cap_arm = false, cap_active = false;
    int prev_vsync = 0;
    uint64_t wait_target_cyc = 0;

    bool diag_ok = false, sleep_ok = false, frame_ok = false, bars_ok = false, off_ok = false;

    uint64_t cur_cyc = 0;
    auto send_http = [&](const std::string &req_str) {
        std::vector<uint8_t> req(req_str.begin(), req_str.end());
        http_cli.start_client(phy, cli_port++, 80, std::move(req), cur_cyc);
    };

    const uint64_t MAX_CYC = 32000000ULL;
    for (uint64_t cyc = 0; cyc < MAX_CYC && st != S_DONE; cyc++) {
        cur_cyc = cyc;
        top->rst_n = (cyc >= 20) ? 1 : 0;
        for (uint32_t p = 0u; p < 8u; p++) {
            uint32_t q = p & 3u;
            top->clk_100 = (p & 1u) ? 1 : 0;
            top->clk_50  = (q == 1u || q == 2u) ? 1 : 0;
            top->clk_25  = (p >= 1u && p <= 4u) ? 1 : 0;
            top->eth_rxc = (p >= 4u) ? 1 : 0;
            top->eth_txc = (p >= 4u) ? 1 : 0;
            top->eval();

            // Capture VGA pixels at clk_25 falling edge (stable settled RGB outputs)
            if (p == 5u && cyc > 10) {
                int vs = top->vga_vsync & 1;
                if (st == S_WAIT_FRAME_ON && cyc >= wait_target_cyc) {
                    if (!cap_arm && prev_vsync == 0 && vs == 1) {
                        cap_arm = true;
                        cap_active = true;
                        frame_rgb.clear();
                        frame_rgb.reserve(640u * 480u * 3u);
                    } else if (cap_active) {
                        if (top->vga_blank_n) {
                            frame_rgb.push_back(top->vga_r);
                            frame_rgb.push_back(top->vga_g);
                            frame_rgb.push_back(top->vga_b);
                        }
                        if (prev_vsync == 1 && vs == 0 && !frame_rgb.empty()) {
                            cap_active = false;
                            cap_arm = false;
                            st = S_GET_ON;
                            send_http("GET /api/vga HTTP/1.0\r\n\r\n");
                        }
                    }
                } else if (st == S_WAIT_BARS && cyc >= wait_target_cyc) {
                    if (!cap_arm) {
                        if (prev_vsync == 0 && vs == 1)
                            cap_arm = true;
                    } else if (top->vga_blank_n && bar_line.size() < 640u * 3u) {
                        bar_line.push_back(top->vga_r);
                        bar_line.push_back(top->vga_g);
                        bar_line.push_back(top->vga_b);
                    } else if (!top->vga_blank_n && bar_line.size() >= 640u * 3u) {
                        // Line 0 of top 360 lines has 8 vertical color bars of 80px each
                        bars_ok = (bar_line[0] == 0xFF && bar_line[1] == 0xFF && bar_line[2] == 0xFF) &&
                                  (bar_line[(500u * 3u) + 0u] == 0x00 && bar_line[(500u * 3u) + 1u] == 0x00 &&
                                   bar_line[(500u * 3u) + 2u] == 0xFF);
                        cap_arm = false;
                        st = S_POST_OFF;
                        std::string jb = "{\"mode\":\"off\"}";
                        send_http("POST /api/vga HTTP/1.0\r\nContent-Length: " +
                                  std::to_string(jb.size()) + "\r\n\r\n" + jb);
                    }
                }
                prev_vsync = vs;
            }

            if (p == 1u && cyc > 10) {
                phy.step_mdio(top);
                std::vector<uint8_t> tx;
                if (phy.poll_tx_frame(top, tx) && tx.size() >= 34) {
                    uint16_t et = rd16be(&tx[12]);
                    if (et == 0x0806 && tx.size() >= 42 && rd16be(&tx[20]) == 1) {
                        uint32_t tpa = rd32be(&tx[38]);
                        if (tpa == HOST_IP) {
                            std::vector<uint8_t> arp(42, 0);
                            std::memcpy(&arp[0], &tx[6], 6); std::memcpy(&arp[6], HOST_MAC, 6);
                            wr16be(&arp[12], 0x0806); wr16be(&arp[14], 1); wr16be(&arp[16], 0x0800);
                            arp[18] = 6; arp[19] = 4; wr16be(&arp[20], 2);
                            std::memcpy(&arp[22], HOST_MAC, 6); wr32be(&arp[28], HOST_IP);
                            std::memcpy(&arp[32], &tx[22], 10);
                            phy.queue_frame(arp);
                        }
                    } else if (et == 0x0800 && tx.size() >= 34) {
                        uint8_t pr = tx[23];
                        if (pr == 17 && tx.size() >= 42) {
                            uint16_t sp = rd16be(&tx[34]), dp = rd16be(&tx[36]);
                            if (sp == 68 && dp == 67 && tx.size() >= 282) {
                                uint32_t xid = rd32be(&tx[46]); uint8_t mt = 0;
                                size_t o = 282;
                                while (o + 2 <= tx.size() && tx[o] != 255) {
                                    uint8_t code = tx[o], l = tx[o + 1];
                                    if (code == 53 && l == 1 && o + 2 < tx.size()) mt = tx[o + 2];
                                    o += 2 + l;
                                }
                                if (mt == 1) phy.queue_frame(make_dhcp_reply(2, xid));
                                else if (mt == 3) phy.queue_frame(make_dhcp_reply(5, xid));
                            }
                        } else if (pr == 6 && tx.size() >= 54) {
                            uint16_t sp = rd16be(&tx[34]), dp = rd16be(&tx[36]);
                            uint32_t seq = rd32be(&tx[38]), ack = rd32be(&tx[42]);
                            uint8_t fl = tx[47];
                            size_t hdr_bytes = ((tx[46] >> 4) & 0xF) * 4u;
                            size_t pay_off = 34 + hdr_bytes;
                            size_t plen = rd16be(&tx[16]) - 20 - hdr_bytes;

                            if (http_cli.active && sp == 80 && dp == http_cli.sport) {
                                HostTcpConn *hc = &http_cli;
                                if (fl & 0x04) { hc->peer_rst = true; hc->active = false; }
                                else if ((fl & 0x12) == 0x12) {
                                    hc->est = true; hc->rcv_nxt = seq + 1; hc->snd_una = ack; hc->snd_nxt = ack;
                                    hc->last_tx_cyc = cyc;
                                    phy.queue_frame(build_tcp(hc->sport, 80, hc->snd_nxt, hc->rcv_nxt, 0x10, nullptr, 0));
                                    (void)hc->flush_tx(phy, true, cyc);
                                } else {
                                    if (hc->est && (fl & 0x10)) {
                                        if (ack > hc->snd_una && ack <= hc->snd_nxt) { hc->snd_una = ack; hc->dup_acks = 0; }
                                        else if (ack == hc->snd_una && hc->snd_una < hc->snd_nxt && plen == 0) {
                                            if (++hc->dup_acks >= 2) hc->retransmit(phy, cyc);
                                        }
                                    }
                                    if (hc->est && plen > 0 && seq == hc->rcv_nxt) {
                                        hc->rcv_nxt += static_cast<uint32_t>(plen);
                                        hc->rx.insert(hc->rx.end(), tx.data() + pay_off, tx.data() + pay_off + plen);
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
            } else if (p == 5u) {
                phy.drive_rx(top);
            }

            if (p == 1u && cyc > 10) {
                int txd = top->uart_txd & 1;
                if (urx_st == 0) { if (prev_txd == 1 && txd == 0) { urx_st = 1; urx_cnt = BIT_CLKS + BIT_CLKS / 2; urx_b = 0; } }
                else if (--urx_cnt == 0) {
                    if (urx_st <= 8) { urx_b |= (txd << (urx_st - 1)); urx_st++; urx_cnt = BIT_CLKS; }
                    else { if (txd == 1) { char ch = static_cast<char>(urx_b); std::putchar(ch); uart_log.push_back(ch); } urx_st = 0; }
                }
                prev_txd = txd;
            }
        }

        if (cyc % 1000 == 0 && uart_log.find("NET_APP TRAP") != std::string::npos) {
            std::fprintf(stderr, "ERROR: NET_APP TRAP @ cyc=%llu st=%d\n", (unsigned long long)cyc, (int)st);
            return 1;
        }
        if (cyc % 1000 == 0 && http_cli.active && !http_cli.est && (cyc - http_cli.last_tx_cyc) > 150000) {
            http_cli.last_tx_cyc = cyc;
            phy.queue_frame(build_tcp(http_cli.sport, 80, http_cli.snd_una, 0, 0x02, nullptr, 0));
        }
        if (cyc % 1000 == 0 && http_cli.active && http_cli.est && (cyc - http_cli.last_tx_cyc) > 150000)
            http_cli.retransmit(phy, cyc);

        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.199") != std::string::npos) {
            std::printf("\n[TB_M7] DHCP OK @ cyc=%llu -> check /diag route & headless sleep\n", (unsigned long long)cyc);
            st = S_GET_DIAG;
            send_http("GET /diag HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_DIAG && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("200 OK") == std::string::npos ||
                rb.find("Content-Encoding: gzip") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET /diag check!\n");
                return 1;
            }
            diag_ok = true;
            st = S_GET_SLEEP;
            send_http("GET /api/vga HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_SLEEP && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"enabled\":false") == std::string::npos ||
                rb.find("\"ddc\":false") == std::string::npos ||
                top->vga_hsync != 0 || top->vga_vsync != 0 || top->vga_blank_n != 0) {
                std::fprintf(stderr, "FAIL headless sleep check: %s\n", rb.c_str());
                return 1;
            }
            sleep_ok = true;
            std::printf("[TB_M7] Headless sleep PASS -> POST /api/vga mode=on\n");
            st = S_POST_ON;
            std::string jb = "{\"mode\":\"on\"}";
            send_http("POST /api/vga HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_POST_ON && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"enabled\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/vga on: %s\n", rb.c_str());
                return 1;
            }
            std::printf("[TB_M7] VGA enabled @ cyc=%llu -> capturing 640x480 frame\n", (unsigned long long)cyc);
            wait_target_cyc = cyc + 450000ULL; // allow 1 frame settle after FB flip
            cap_arm = false;
            cap_active = false;
            st = S_WAIT_FRAME_ON;
        } else if (st == S_GET_ON && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"enabled\":true") == std::string::npos ||
                rb.find("\"sprite\":true") == std::string::npos ||
                rb.find("\"ui_theme\":\"default\"") == std::string::npos ||
                rb.find("\"net_info_visible\":true") == std::string::npos ||
                rb.find("\"usb_info_visible\":true") == std::string::npos ||
                rb.find("\"overrun\":false") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET /api/vga active status: %s\n", rb.c_str());
                return 1;
            }
            if (frame_rgb.size() != 640u * 480u * 3u) {
                std::fprintf(stderr, "FAIL captured pixel count %zu != %u\n",
                             frame_rgb.size(), 640u * 480u * 3u);
                return 1;
            }
            FILE *ppm = std::fopen("build/vga_m7_frame.ppm", "wb");
            if (!ppm) { std::fprintf(stderr, "FAIL opening PPM output\n"); return 1; }
            std::fprintf(ppm, "P6\n640 480\n255\n");
            std::fwrite(frame_rgb.data(), 1, frame_rgb.size(), ppm);
            std::fclose(ppm);

            std::set<uint32_t> uniq_colors, spr_colors;
            for (uint32_t y = 0; y < 480u; y++) {
                for (uint32_t x = 0; x < 640u; x++) {
                    size_t idx = (y * 640u + x) * 3u;
                    uint8_t r = frame_rgb[idx + 0u];
                    uint8_t g = frame_rgb[idx + 1u];
                    uint8_t b = frame_rgb[idx + 2u];
                    if (y < 16u || y >= 464u || (x < 16u || x >= 624u)) {
                        uint8_t er = 0x00u;
                        uint8_t eg = (y >= 48u && y < 96u) ? 0x33u : 0x11u;
                        uint8_t eb = (y >= 48u && y < 96u) ? 0x55u : 0x22u;
                        if (r != er || g != eg || b != eb) {
                            std::fprintf(stderr,
                                         "FAIL safe-border pixel (%u,%u) got #%02X%02X%02X != #%02X%02X%02X\n",
                                         x, y, r, g, b, er, eg, eb);
                            return 1;
                        }
                    }
                    uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
                    uniq_colors.insert(rgb);
                    if (x >= 28u && x < 284u && y >= 128u && y < 384u)
                        spr_colors.insert(rgb);
                }
            }
            std::printf("[TB_M7] Safe border + 80-col banner verified (outer=#001122, banner rows 3..5=#003355)\n");
            std::printf("[TB_M7] Captured 640x480 PPM (%zu total colors, %zu sprite colors) -> test bars\n",
                        uniq_colors.size(), spr_colors.size());
            if (uniq_colors.size() < 64u || spr_colors.size() < 64u) {
                std::fprintf(stderr, "FAIL insufficient color diversity (total=%zu spr=%zu)\n",
                             uniq_colors.size(), spr_colors.size());
                return 1;
            }
            frame_ok = true;
            st = S_POST_BARS;
            std::string jb = "{\"mode\":\"bars\",\"ui_theme\":\"cable_music\",\"vu_mode\":\"disabled\",\"save\":0}";
            send_http("POST /api/vga HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_POST_BARS && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"mode\":\"bars\"") == std::string::npos ||
                rb.find("\"ui_theme\":\"cable_music\"") == std::string::npos ||
                rb.find("\"vu_mode\":\"disabled\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/vga bars: %s\n", rb.c_str());
                return 1;
            }
            bar_line.clear();
            cap_arm = false;
            wait_target_cyc = cyc + 1000ULL;
            st = S_WAIT_BARS;
        } else if (st == S_POST_OFF && !http_cli.active && http_cli.peer_fin) {
            st = S_GET_OFF;
            send_http("GET /api/vga HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_OFF && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"enabled\":false") == std::string::npos ||
                rb.find("\"overrun\":false") == std::string::npos ||
                top->vga_hsync != 0 || top->vga_vsync != 0 || top->vga_blank_n != 0) {
                std::fprintf(stderr, "FAIL POST /api/vga off check: %s\n", rb.c_str());
                return 1;
            }
            off_ok = true;
            st = S_DONE;
        }
    }

    delete top;

    if (st != S_DONE || !diag_ok || !sleep_ok || !frame_ok || !bars_ok || !off_ok) {
        std::fprintf(stderr, "FAIL M7 Verilator st=%d diag=%d sleep=%d frame=%d bars=%d off=%d\n",
                     (int)st, diag_ok, sleep_ok, frame_ok, bars_ok, off_ok);
        return 1;
    }

    std::printf("[TB_M7] diag=%d sleep=%d frame=%d bars=%d off=%d -> build/vga_m7_frame.ppm\n",
                diag_ok, sleep_ok, frame_ok, bars_ok, off_ok);
    std::printf("ALL VERILATOR M7 VGA DISPLAY CHECKS PASSED\n");
    return 0;
}
