// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Milestone 9 Verification (sendspin.pmod: mDNS + WS + Noise KKpsk2 + Audio)

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "Vsoc_sim_top.h"
#include "verilated.h"
#include "../../fw/modules/sendspin_crypto.h"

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
static inline void wr16le(uint8_t *p, uint16_t v) { p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; }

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
static const uint32_t HOST_IP      = 0xC0000201u; // 192.0.2.1
static const uint32_t TARGET_IP    = 0xC00002C7u; // 192.0.2.199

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

    void queue_send(VirtualPhy &phy, const std::vector<uint8_t> &more, uint64_t cyc) {
        tx.insert(tx.end(), more.begin(), more.end());
        (void)flush_tx(phy, close_pending, cyc);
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

static std::vector<uint8_t> wrap_ws_masked(uint8_t opcode, const uint8_t *pay, size_t plen)
{
    std::vector<uint8_t> f;
    f.push_back(0x80u | (opcode & 0x0Fu));
    if (plen < 126) {
        f.push_back(0x80u | static_cast<uint8_t>(plen));
    } else {
        f.push_back(0x80u | 126u);
        f.push_back(static_cast<uint8_t>(plen >> 8));
        f.push_back(static_cast<uint8_t>(plen & 0xFF));
    }
    const uint8_t m[4] = {0x12, 0x34, 0x56, 0x78};
    f.insert(f.end(), m, m + 4);
    for (size_t i = 0; i < plen; i++) f.push_back(pay[i] ^ m[i & 3]);
    return f;
}

static bool pop_ws_unmasked(std::vector<uint8_t> &rx, uint8_t &opcode, std::vector<uint8_t> &pay)
{
    if (rx.size() < 2) return false;
    opcode = rx[0] & 0x0Fu;
    size_t plen = rx[1] & 0x7Fu;
    size_t hlen = 2;
    if (plen == 126) {
        if (rx.size() < 4) return false;
        plen = (static_cast<size_t>(rx[2]) << 8) | rx[3];
        hlen = 4;
    }
    if (rx.size() < hlen + plen) return false;
    pay.assign(rx.begin() + hlen, rx.begin() + hlen + plen);
    rx.erase(rx.begin(), rx.begin() + hlen + plen);
    return true;
}

static std::vector<uint8_t> make_dhcp_reply(uint8_t mtype, uint32_t xid)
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

static std::string to_hex32(const uint8_t b[32])
{
    static const char hx[] = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 32; i++) {
        s.push_back(hx[(b[i] >> 4) & 0xFu]);
        s.push_back(hx[b[i] & 0xFu]);
    }
    return s;
}

static inline void set_phase_clocks(Vsoc_sim_top *top, uint32_t p)
{
    uint32_t q = p & 3u;
    int c25 = (p >= 1u && p <= 4u) ? 1 : 0;
    top->clk_100 = (p & 1u) ? 1 : 0;
    top->clk_50  = (q == 1u || q == 2u) ? 1 : 0;
    top->clk_25  = c25; top->eth_rxc = c25; top->eth_txc = c25;
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);
    std::ifstream pf("build/sendspin.pmod", std::ios::binary);
    if (!pf) { std::fprintf(stderr, "ERROR: missing build/sendspin.pmod\n"); return 1; }
    std::vector<uint8_t> ss_pmod((std::istreambuf_iterator<char>(pf)), {});

    uint8_t unit_priv[32], unit_pub[32];
    ss_derive_unit_key(TARGET_MAC, unit_priv, unit_pub);
    uint8_t srv_priv[32], srv_pub[32], psk[32], e_i[32];
    for (int i = 0; i < 32; i++) {
        srv_priv[i] = static_cast<uint8_t>(0x41 + i);
        psk[i]      = static_cast<uint8_t>(0x81 + i);
        e_i[i]      = static_cast<uint8_t>(0x21 + i);
    }
    srv_priv[0] &= 248u; srv_priv[31] &= 127u; srv_priv[31] |= 64u;
    e_i[0] &= 248u; e_i[31] &= 127u; e_i[31] |= 64u;
    ss_x25519_base(srv_pub, srv_priv);

    ss_noise_state_t ini;
    ss_noise_init(&ini, 1, nullptr, 0u, srv_priv, unit_pub, psk);

    Vsoc_sim_top *top = new Vsoc_sim_top;
    VirtualPhy phy;
    set_phase_clocks(top, 0);
    top->rst_n = 0; top->button = 0; top->eth_int_n = 1; top->eth_link = 1;
    top->usb_irq = 1; top->uhub_hs_ind = 0; top->usb_d_drv_en = 0; top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0; top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0; top->audio_scl_drv_low = 0; top->audio_sda_drv_low = 0;

    const uint32_t mclk_inc = static_cast<uint32_t>((12288000ULL << 32) / 200000000ULL);
    uint32_t mclk_acc = 0;
    int prev_scl = 1, prev_sda = 1, i2c_bit = 0, i2c_bidx = 0, wm_writes = 0;
    bool i2c_act = false, i2c_ok = false, i2c_ack = false, ack_low = false;
    uint8_t i2c_rx = 0, i2c_b0 = 0;
    int prev_bclk = 0, s_lrc = 0, i2s_bit = 0;
    bool i2s_sync = false, have_l = false, rec_audio = false;
    uint16_t i2s_sh = 0; int16_t l_samp = 0;
    std::vector<int16_t> audio_lr;

    const int BIT_CLKS = 217;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;

    HostTcpConn http_cli, ss_cli, rst_cli;
    uint16_t cli_port = 55000;
    bool mdns_ok = false, ws_upgraded = false, hs_done = false, hello_ok = false, unloaded_ok = false;
    int wm_before_vol = 0;
    std::vector<uint8_t> ws_rx_buf;

    enum Stage {
        S_DHCP, S_UP_PMOD, S_MDNS_WAIT, S_CFG_PAIR, S_WS_OPEN,
        S_WAIT_NOISE_HS, S_STREAM_AUDIO, S_UNLOAD, S_CHK_RST, S_DONE
    };
    Stage st = S_DHCP;

    uint64_t cur_cyc = 0;
    auto send_http = [&](const std::string &req_s, const std::vector<uint8_t> *bin = nullptr) {
        std::vector<uint8_t> p(req_s.begin(), req_s.end());
        if (bin) p.insert(p.end(), bin->begin(), bin->end());
        http_cli.start_client(phy, cli_port++, 80, std::move(p), cur_cyc);
    };

    for (uint64_t cyc = 0; cyc < 200000000ULL && st != S_DONE; cyc++) {
        cur_cyc = cyc;
        if (cyc == 10) top->rst_n = 1;
        for (uint32_t p = 0; p < 8u; p++) {
            mclk_acc += mclk_inc;
            top->audio_mclk_in = (mclk_acc >> 31) & 1u;
            top->audio_sda_drv_low = ack_low ? 1 : 0;
            set_phase_clocks(top, p);
            top->eval();

            if (cyc > 10) {
                int scl = top->audio_scl_obs & 1, sda = top->audio_sda_obs & 1;
                if (prev_scl && scl && prev_sda && !sda) {
                    i2c_act = true; i2c_ok = false; i2c_ack = false; ack_low = false;
                    i2c_bit = 0; i2c_bidx = 0; i2c_rx = 0;
                } else if (prev_scl && scl && !prev_sda && sda) {
                    i2c_act = false; i2c_ack = false; ack_low = false;
                } else if (i2c_act) {
                    if (!prev_scl && scl) {
                        if (!i2c_ack) { i2c_rx = static_cast<uint8_t>((i2c_rx << 1) | sda); i2c_bit++; }
                    } else if (prev_scl && !scl) {
                        if (!i2c_ack) {
                            if (i2c_bit == 8) {
                                i2c_ack = true;
                                if (i2c_bidx == 0) { i2c_ok = (i2c_rx == 0x34u); ack_low = i2c_ok; }
                                else {
                                    ack_low = i2c_ok;
                                    if (i2c_ok) {
                                        if (i2c_bidx == 1) i2c_b0 = i2c_rx;
                                        else if (i2c_bidx == 2) wm_writes++;
                                    }
                                }
                                i2c_bidx++; i2c_bit = 0;
                            }
                        } else { ack_low = false; i2c_ack = false; i2c_rx = 0; }
                    }
                }
                prev_scl = scl; prev_sda = sda;

                if (rec_audio) {
                    int bclk = top->audio_bclk & 1, lrc = top->audio_daclrc & 1, dat = top->audio_dacdat & 1;
                    if (!prev_bclk && bclk) {
                        if (lrc != s_lrc) {
                            if (i2s_sync) {
                                int16_t samp = static_cast<int16_t>(i2s_sh);
                                if (s_lrc == 0) { l_samp = samp; have_l = true; }
                                else if (have_l) {
                                    if (audio_lr.size() < 2400) { audio_lr.push_back(l_samp); audio_lr.push_back(samp); }
                                    have_l = false;
                                }
                            }
                            s_lrc = lrc; i2s_bit = 0; i2s_sh = 0; i2s_sync = true;
                        }
                        if (i2s_sync && i2s_bit < 16) i2s_sh = (i2s_sh << 1) | dat;
                        i2s_bit++;
                    }
                    prev_bclk = bclk;
                }
            }

            if (p == 1u) {
                phy.step_mdio(top);
                std::vector<uint8_t> tx;
                if (phy.poll_tx_frame(top, tx) && tx.size() >= 34) {
                    uint16_t et = rd16be(&tx[12]);
                    if (et == 0x0806 && rd16be(&tx[20]) == 1 && rd32be(&tx[38]) == HOST_IP) {
                        std::vector<uint8_t> arp(42, 0);
                        std::memcpy(&arp[0], TARGET_MAC, 6); std::memcpy(&arp[6], HOST_MAC, 6);
                        wr16be(&arp[12], 0x0806); wr16be(&arp[14], 1); wr16be(&arp[16], 0x0800);
                        arp[18] = 6; arp[19] = 4; wr16be(&arp[20], 2);
                        std::memcpy(&arp[22], HOST_MAC, 6); wr32be(&arp[28], HOST_IP);
                        std::memcpy(&arp[32], TARGET_MAC, 6); wr32be(&arp[38], TARGET_IP);
                        phy.queue_frame(arp);
                    } else if (et == 0x0800) {
                        uint8_t pr = tx[23];
                        uint32_t sip = rd32be(&tx[26]);
                        if (pr == 17 && tx.size() >= 42) {
                            uint16_t sp = rd16be(&tx[34]), dp = rd16be(&tx[36]);
                            if (sp == 68 && dp == 67 && st == S_DHCP && tx.size() > 282) {
                                uint32_t xid = rd32be(&tx[46]);
                                uint8_t mt = 0;
                                for (size_t o = 282; o + 2 < tx.size();) {
                                    uint8_t opt = tx[o++]; if (opt == 255) break; if (opt == 0) continue;
                                    uint8_t ol = tx[o++]; if (opt == 53 && ol >= 1) mt = tx[o]; o += ol;
                                }
                                if (mt == 1) phy.queue_frame(make_dhcp_reply(2, xid));
                                else if (mt == 3) phy.queue_frame(make_dhcp_reply(5, xid));
                            } else if (sp == 5353 && dp == 5353 && sip == TARGET_IP) {
                                std::string raw(reinterpret_cast<const char *>(&tx[42]), tx.size() - 42);
                                if (raw.find("_sendspin") != std::string::npos &&
                                    raw.find("panotune") != std::string::npos &&
                                    raw.find("path=/sendspin") != std::string::npos) {
                                    mdns_ok = true;
                                }
                            }
                        } else if (pr == 6 && tx.size() >= 54) {
                            uint16_t sp = rd16be(&tx[34]), dp = rd16be(&tx[36]);
                            uint32_t seq = rd32be(&tx[38]), ack = rd32be(&tx[42]);
                            uint8_t fl = tx[47];
                            size_t hdr_bytes = ((tx[46] >> 4) & 0xF) * 4u;
                            size_t pay_off = 34 + hdr_bytes;
                            size_t plen = rd16be(&tx[16]) - 20 - hdr_bytes;

                            auto handle_tcp_pkt = [&](HostTcpConn &hc, uint16_t tgt_port, bool is_ws) {
                                if (dp != hc.sport || sp != tgt_port || !hc.active) return false;
                                if (fl & 0x04) { hc.peer_rst = true; hc.active = false; return true; }
                                if ((fl & 0x12) == 0x12) {
                                    hc.est = true; hc.rcv_nxt = seq + 1; hc.snd_una = ack; hc.snd_nxt = ack;
                                    hc.last_tx_cyc = cyc;
                                    phy.queue_frame(build_tcp(hc.sport, tgt_port, hc.snd_nxt, hc.rcv_nxt, 0x10, nullptr, 0));
                                    (void)hc.flush_tx(phy, !is_ws, cyc);
                                    return true;
                                }
                                if (hc.est && (fl & 0x10)) {
                                    if (ack > hc.snd_una && ack <= hc.snd_nxt) { hc.snd_una = ack; hc.dup_acks = 0; }
                                    else if (ack == hc.snd_una && hc.snd_una < hc.snd_nxt && plen == 0) {
                                        if (++hc.dup_acks >= 2) hc.retransmit(phy, cyc);
                                    }
                                }
                                if (hc.est && plen > 0 && seq == hc.rcv_nxt) {
                                    hc.rcv_nxt += static_cast<uint32_t>(plen);
                                    if (is_ws) ws_rx_buf.insert(ws_rx_buf.end(), tx.data() + pay_off, tx.data() + pay_off + plen);
                                    else hc.rx.insert(hc.rx.end(), tx.data() + pay_off, tx.data() + pay_off + plen);
                                    phy.queue_frame(build_tcp(hc.sport, tgt_port, hc.snd_nxt, hc.rcv_nxt, 0x10, nullptr, 0));
                                }
                                if (hc.est && (fl & 0x01) && !hc.peer_fin) {
                                    hc.peer_fin = true; hc.rcv_nxt++;
                                    phy.queue_frame(build_tcp(hc.sport, tgt_port, hc.snd_nxt, hc.rcv_nxt, 0x10, nullptr, 0));
                                    hc.active = false;
                                }
                                (void)hc.flush_tx(phy, hc.close_pending, cyc);
                                return true;
                            };
                            (void)(handle_tcp_pkt(http_cli, 80, false) ||
                                   handle_tcp_pkt(ss_cli, 8927, true) ||
                                   handle_tcp_pkt(rst_cli, 8927, false));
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

        if (cyc % 1000 == 0 && http_cli.active && http_cli.est && (cyc - http_cli.last_tx_cyc) > 150000)
            http_cli.retransmit(phy, cyc);
        if (cyc % 1000 == 0 && ss_cli.active && ss_cli.est && (cyc - ss_cli.last_tx_cyc) > 150000)
            ss_cli.retransmit(phy, cyc);

        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.199") != std::string::npos) {
            st = S_UP_PMOD;
            std::string h = "POST /api/modules/upload?name=sendspin.pmod HTTP/1.0\r\nContent-Length: " +
                            std::to_string(ss_pmod.size()) + "\r\n\r\n";
            send_http(h, &ss_pmod);
        } else if (st == S_UP_PMOD && !http_cli.active && http_cli.peer_fin) {
            std::string rbody(http_cli.rx.begin(), http_cli.rx.end());
            if (rbody.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "ERROR: upload failed: %s\n", rbody.c_str()); return 1;
            }
            std::printf("\n[TB_M9] upload OK, querying mDNS...\n");
            /* Query mDNS _sendspin._tcp.local PTR */
            std::vector<uint8_t> q(12, 0);
            wr16be(&q[0], 0x4242); wr16be(&q[4], 1);
            const char *labs[] = {"_sendspin", "_tcp", "local"};
            for (const char *lb : labs) {
                q.push_back(static_cast<uint8_t>(std::strlen(lb)));
                q.insert(q.end(), lb, lb + std::strlen(lb));
            }
            q.push_back(0); q.push_back(0); q.push_back(12); q.push_back(0); q.push_back(1);
            phy.queue_frame(build_udp(TARGET_MAC, HOST_IP, 0xE00000FBu, 5353, 5353, q));
            st = S_MDNS_WAIT;
        } else if (st == S_MDNS_WAIT && mdns_ok) {
            std::printf("[TB_M9] mdns OK @ cyc=%llu\n", (unsigned long long)cyc);
            st = S_CFG_PAIR;
            std::string body = "{\"host\":\"\",\"port\":8927,\"psk\":\"" + to_hex32(psk) +
                               "\",\"server_pk\":\"" + to_hex32(srv_pub) + "\"}";
            std::string h = "POST /api/stream/sendspin HTTP/1.0\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
            send_http(h);
        } else if (st == S_CFG_PAIR && !http_cli.active && http_cli.peer_fin) {
            std::printf("[TB_M9] cfg pair OK @ cyc=%llu\n", (unsigned long long)cyc);
            st = S_WS_OPEN;
            std::string ws_req =
                "GET /sendspin HTTP/1.1\r\nHost: 192.0.2.199:8927\r\n"
                "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
            std::vector<uint8_t> req_b(ws_req.begin(), ws_req.end());
            ss_cli.start_client(phy, 56001, 8927, {}, cyc);
            ss_cli.tx = std::move(req_b);
        } else if (st == S_WS_OPEN && !ws_upgraded) {
            std::string s(ws_rx_buf.begin(), ws_rx_buf.end());
            size_t hend = s.find("\r\n\r\n");
            if (hend != std::string::npos && s.find("101 Switching Protocols") != std::string::npos) {
                std::printf("[TB_M9] WS 101 OK @ cyc=%llu\n", (unsigned long long)cyc);
                ws_rx_buf.erase(ws_rx_buf.begin(), ws_rx_buf.begin() + hend + 4);
                ws_upgraded = true;
                uint8_t msg1[64]; uint32_t m1l = 0u;
                ss_noise_write_msg1(&ini, e_i, nullptr, 0u, msg1, &m1l);
                ss_cli.queue_send(phy, wrap_ws_masked(0x02u, msg1, m1l), cyc);
                st = S_WAIT_NOISE_HS;
            }
        } else if (st == S_WAIT_NOISE_HS) {
            if (!ss_cli.active && (ss_cli.peer_fin || ss_cli.peer_rst)) {
                std::fprintf(stderr, "ERROR: ss_cli closed during Noise handshake @ cyc=%llu\n", (unsigned long long)cyc);
                return 1;
            }
            uint8_t op = 0; std::vector<uint8_t> pay;
            while (pop_ws_unmasked(ws_rx_buf, op, pay)) {
                if (!hs_done && op == 0x02u && pay.size() == 48u) {
                    uint8_t out[64]; uint32_t pl = 0u;
                    if (ss_noise_read_msg2(&ini, pay.data(), static_cast<uint32_t>(pay.size()), out, &pl) != 0) {
                        std::fprintf(stderr, "ERROR: Noise msg2 auth failed\n"); return 1;
                    }
                    std::printf("[TB_M9] Noise KKpsk2 msg2 OK @ cyc=%llu\n", (unsigned long long)cyc);
                    hs_done = true;
                } else if (hs_done && op == 0x02u && pay.size() > 16u) {
                    std::vector<uint8_t> pt(pay.size()); uint32_t ptl = 0u;
                    if (ss_noise_decrypt(&ini, pay.data(), static_cast<uint32_t>(pay.size()), pt.data(), &ptl) == 0 && ptl > 1u) {
                        std::string js(reinterpret_cast<const char *>(pt.data() + 1), ptl - 1);
                        if (js.find("\"client/hello\"") != std::string::npos) {
                            hello_ok = true;
                            wm_before_vol = wm_writes;
                            auto send_enc_json = [&](const std::string &j) {
                                std::vector<uint8_t> bp(1 + j.size()), ct(1 + j.size() + 16);
                                bp[0] = 0x00u;
                                std::memcpy(&bp[1], j.data(), j.size());
                                uint32_t cl = 0u;
                                ss_noise_encrypt(&ini, bp.data(), static_cast<uint32_t>(bp.size()), ct.data(), &cl);
                                ss_cli.queue_send(phy, wrap_ws_masked(0x02u, ct.data(), cl), cyc);
                            };
                            send_enc_json("{\"type\":\"server/hello\",\"payload\":{\"server_id\":\"sim\"}}");
                            send_enc_json("{\"type\":\"server/command\",\"payload\":{\"player\":{\"command\":\"volume\",\"volume\":72}}}");
                            send_enc_json("{\"type\":\"stream/start\",\"payload\":{\"player\":{\"codec\":\"pcm\",\"sample_rate\":48000,\"channels\":2,\"bit_depth\":16}}}");

                            /* Send 1440 stereo frames (6 x 240 frames > 1024-frame sim prebuf) via Type 0x04 */
                            rec_audio = true;
                            uint32_t sidx = 0;
                            for (int c = 0; c < 6; c++) {
                                std::vector<uint8_t> ach(9 + 240 * 4), act(9 + 240 * 4 + 16);
                                ach[0] = 0x04u;
                                wr32be(&ach[1], 0u); wr32be(&ach[5], static_cast<uint32_t>(2000000 + c * 5000));
                                for (int i = 0; i < 240; i++) {
                                    int16_t v = static_cast<int16_t>(std::sin(2.0 * 3.14159265358979 * 1000.0 * sidx++ / 48000.0) * 28000.0);
                                    wr16le(&ach[9 + i * 4 + 0], static_cast<uint16_t>(v));
                                    wr16le(&ach[9 + i * 4 + 2], static_cast<uint16_t>(v));
                                }
                                uint32_t acl = 0u;
                                ss_noise_encrypt(&ini, ach.data(), static_cast<uint32_t>(ach.size()), act.data(), &acl);
                                ss_cli.queue_send(phy, wrap_ws_masked(0x02u, act.data(), acl), cyc);
                            }
                            st = S_STREAM_AUDIO;
                        }
                    }
                }
            }
        } else if (st == S_STREAM_AUDIO && audio_lr.size() >= 800) {
            st = S_UNLOAD;
            ss_cli.flush_tx(phy, true, cyc);
            std::string body = "{\"name\":\"sendspin.pmod\"}";
            std::string h = "POST /api/modules/unload HTTP/1.0\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
            send_http(h);
        } else if (st == S_UNLOAD && !http_cli.active && http_cli.peer_fin) {
            std::string rbody(http_cli.rx.begin(), http_cli.rx.end());
            if (rbody.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "ERROR: unload failed: %s\n", rbody.c_str()); return 1;
            }
            st = S_CHK_RST;
            rst_cli.start_client(phy, cli_port++, 8927, {}, cyc);
        } else if (st == S_CHK_RST && rst_cli.peer_rst) {
            unloaded_ok = true;
            st = S_DONE;
        }
    }

    double sum_sq = 0.0;
    size_t n = audio_lr.size() / 2;
    for (size_t i = 0; i < n; i++) {
        double v = static_cast<double>(audio_lr[2 * i]);
        sum_sq += v * v;
    }
    double rms = (n > 0) ? std::sqrt(sum_sq / n) : 0.0;
    std::printf("\n[TB_M9] mdns=%d hs=%d hello=%d wm_delta=%d frames=%zu (rms=%.1f) unloaded=%d\n",
                mdns_ok ? 1 : 0, hs_done ? 1 : 0, hello_ok ? 1 : 0,
                wm_writes - wm_before_vol, n, rms, unloaded_ok ? 1 : 0);

    if (st != S_DONE || !mdns_ok || !hs_done || !hello_ok || (wm_writes - wm_before_vol) < 2 ||
        n < 400 || rms < 10000.0 || !unloaded_ok) {
        std::fprintf(stderr, "ERROR: M9 Verilator failed (st=%d)\n", static_cast<int>(st));
        return 1;
    }
    std::printf("ALL VERILATOR M9 SENDSPIN MODULE CHECKS PASSED\n");
    delete top;
    return 0;
}
