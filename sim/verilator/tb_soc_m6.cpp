// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Milestone 6 Verification (snapcast.pmod & rtp_udp.pmod)

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "Vsoc_sim_top.h"
#include "verilated.h"

static inline uint16_t rd16be(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }
static inline uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint16_t rd16le(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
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
static inline void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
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
    wr32be(&f[26], sip);
    wr32be(&f[30], dip);
    wr16be(&f[24], ip_csum(&f[14], 20));
    if (!l4.empty())
        std::memcpy(&f[34], l4.data(), l4.size());
    return f;
}

static std::vector<uint8_t> build_udp(const uint8_t dmac[6], uint32_t sip, uint32_t dip,
                                      uint16_t sport, uint16_t dport,
                                      const std::vector<uint8_t> &pay)
{
    std::vector<uint8_t> s(8 + pay.size(), 0);
    wr16be(&s[0], sport);
    wr16be(&s[2], dport);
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
    bool active = false, est = false, peer_fin = false, sent_fin = false, close_pending = false;
    uint16_t sport = 0, dport = 0;
    uint32_t snd_una = 0x500000u, snd_nxt = 0x500000u, rcv_nxt = 0, tx_base_seq = 0;
    uint32_t dup_acks = 0;
    uint64_t last_tx_cyc = 0;
    std::vector<uint8_t> rx, tx;
    size_t tx_off = 0;

    void start_client(VirtualPhy &phy, uint16_t sp, uint16_t dp, std::vector<uint8_t> payload, uint64_t cyc) {
        active = true; est = false; peer_fin = false; sent_fin = false; close_pending = false;
        sport = sp; dport = dp; snd_una = 0x600000u + sp; snd_nxt = snd_una + 1; rcv_nxt = 0;
        tx_base_seq = snd_nxt; dup_acks = 0; last_tx_cyc = cyc;
        rx.clear(); tx = std::move(payload); tx_off = 0;
        phy.queue_frame(build_tcp(sport, dport, snd_una, 0, 0x02, nullptr, 0));
    }

    bool flush_tx(VirtualPhy &phy, bool close_after, uint64_t cyc) {
        if (close_after) close_pending = true;
        if (!est) return false;
        bool sent_any = false;
        // Keep at most 1 full segment in flight so eth_mac's 4-slot RX ring never overflows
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

static std::vector<uint8_t> make_snap_msg(uint16_t type, uint16_t id, uint16_t ref, const std::vector<uint8_t> &pay)
{
    std::vector<uint8_t> m(26 + pay.size(), 0);
    wr16le(&m[0], type);
    wr16le(&m[2], id);
    wr16le(&m[4], ref);
    wr32le(&m[22], static_cast<uint32_t>(pay.size()));
    if (!pay.empty()) std::memcpy(&m[26], pay.data(), pay.size());
    return m;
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
    auto load_bin = [](const char *path) -> std::vector<uint8_t> {
        std::ifstream f(path, std::ios::binary);
        if (!f) { std::fprintf(stderr, "ERROR: missing %s\n", path); std::exit(1); }
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
    };
    std::vector<uint8_t> snap_pmod = load_bin("build/snapcast.pmod");
    std::vector<uint8_t> rtp_pmod  = load_bin("build/rtp_udp.pmod");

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
    uint16_t wm_regs[128] = {0};
    int prev_bclk = 0, s_lrc = 0, i2s_bit = 0;
    bool i2s_sync = false, have_l = false, rec_snap = false, rec_rtp = false;
    uint16_t i2s_sh = 0; int16_t l_samp = 0;
    std::vector<int16_t> snap_lr, rtp_lr;

    const int BIT_CLKS = 217;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;

    HostTcpConn http_cli, srv_snap;
    uint16_t cli_port = 52000;
    std::vector<uint8_t> snap_rx_accum;
    bool got_hello = false, snap_stream_sent = false;
    uint64_t rtp_next_cyc = 0;
    uint16_t rtp_seq = 1;
    uint32_t rtp_sample_idx = 0;
    int rtp_pkts_sent = 0;

    enum Stage {
        S_DHCP, S_UP_SNAP, S_GET_MODS_SNAP,
        S_START_SNAP, S_WAIT_SNAP_AUDIO, S_GET_SNAP_STATUS,
        S_UP_RTP, S_GET_MODS_RTP,
        S_START_RTP, S_WAIT_RTP_AUDIO, S_GET_RTP_STATUS,
        S_UNLOAD_RTP, S_GET_MODS_EMPTY, S_DONE
    };
    Stage st = S_DHCP;

    uint64_t cur_cyc = 0;
    auto send_http_req = [&](const std::string &req_s, const std::vector<uint8_t> *bin = nullptr) {
        std::vector<uint8_t> p(req_s.begin(), req_s.end());
        if (bin) p.insert(p.end(), bin->begin(), bin->end());
        http_cli.start_client(phy, cli_port++, 80, std::move(p), cur_cyc);
    };

    for (uint64_t cyc = 0; cyc < 60000000ULL && st != S_DONE; cyc++) {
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
                                        else if (i2c_bidx == 2) {
                                            uint8_t reg = (i2c_b0 >> 1) & 0x7Fu;
                                            wm_regs[reg] = static_cast<uint16_t>(((i2c_b0 & 1u) << 8) | i2c_rx);
                                            wm_writes++;
                                        }
                                    }
                                }
                                i2c_bidx++; i2c_bit = 0;
                            }
                        } else { ack_low = false; i2c_ack = false; i2c_rx = 0; }
                    }
                }
                prev_scl = scl; prev_sda = sda;

                int bclk = top->audio_bclk & 1, lrc = top->audio_daclrc & 1, dat = top->audio_dacdat & 1;
                if (!prev_bclk && bclk) {
                    if (lrc != s_lrc) {
                        if (i2s_sync) {
                            int16_t samp = static_cast<int16_t>(i2s_sh);
                            if (s_lrc == 0) { l_samp = samp; have_l = true; }
                            else if (have_l) {
                                if (rec_snap && snap_lr.size() < 2400) { snap_lr.push_back(l_samp); snap_lr.push_back(samp); }
                                if (rec_rtp && rtp_lr.size() < 2400) { rtp_lr.push_back(l_samp); rtp_lr.push_back(samp); }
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

            if (p == 1u) {
                phy.step_mdio(top);
                std::vector<uint8_t> tx_f;
                if (phy.poll_tx_frame(top, tx_f)) {
                    uint16_t et = rd16be(&tx_f[12]);
                    if (et == 0x0806 && rd16be(&tx_f[20]) == 1 && rd32be(&tx_f[38]) == HOST_IP) {
                        std::vector<uint8_t> arp(42, 0);
                        std::memcpy(&arp[0], TARGET_MAC, 6); std::memcpy(&arp[6], HOST_MAC, 6);
                        wr16be(&arp[12], 0x0806); wr16be(&arp[14], 1); wr16be(&arp[16], 0x0800);
                        arp[18] = 6; arp[19] = 4; wr16be(&arp[20], 2);
                        std::memcpy(&arp[22], HOST_MAC, 6); wr32be(&arp[28], HOST_IP);
                        std::memcpy(&arp[32], TARGET_MAC, 6); wr32be(&arp[38], TARGET_IP);
                        phy.queue_frame(arp);
                    } else if (et == 0x0800 && tx_f[23] == 17 && tx_f.size() >= 42) {
                        uint16_t sp = rd16be(&tx_f[34]), dp = rd16be(&tx_f[36]);
                        if (sp == 68 && dp == 67 && st == S_DHCP && tx_f.size() > 282) {
                            uint32_t xid = rd32be(&tx_f[46]);
                            uint8_t mt = 0;
                            for (size_t o = 282; o + 2 < tx_f.size();) {
                                uint8_t opt = tx_f[o++]; if (opt == 255) break; if (opt == 0) continue;
                                uint8_t ol = tx_f[o++]; if (opt == 53 && ol >= 1) mt = tx_f[o]; o += ol;
                            }
                            if (mt == 1) phy.queue_frame(make_dhcp_reply(2, xid));
                            else if (mt == 3) phy.queue_frame(make_dhcp_reply(5, xid));
                        }
                    } else if (et == 0x0800 && tx_f[23] == 6 && tx_f.size() >= 54) {
                        uint16_t sp = rd16be(&tx_f[34]), dp = rd16be(&tx_f[36]);
                        uint32_t seq = rd32be(&tx_f[38]), ack = rd32be(&tx_f[42]);
                        uint8_t fl = tx_f[47]; uint32_t doff = (tx_f[46] >> 4) * 4u;
                        const uint8_t *pay = tx_f.data() + 34 + doff;
                        size_t plen = rd16be(&tx_f[16]) - 20 - doff;

                        HostTcpConn *c = nullptr;
                        if (http_cli.active && sp == 80 && dp == http_cli.sport) c = &http_cli;
                        else if (dp == 1704 && (srv_snap.dport == sp || (!srv_snap.active && (fl & 0x02)))) c = &srv_snap;

                        if (c) {
                            if (!c->active && (fl & 0x02)) {
                                c->active = true; c->est = false; c->peer_fin = false; c->sent_fin = false; c->close_pending = false;
                                c->sport = dp; c->dport = sp; c->snd_una = 0x700000u + dp; c->snd_nxt = c->snd_una + 1;
                                c->tx_base_seq = c->snd_nxt; c->dup_acks = 0; c->last_tx_cyc = cyc;
                                c->rcv_nxt = seq + 1; c->rx.clear(); c->tx.clear(); c->tx_off = 0;
                                phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_una, c->rcv_nxt, 0x12, nullptr, 0));
                            } else if (c == &http_cli && !c->est && (fl & 0x12) == 0x12) {
                                c->est = true; c->snd_una = ack; c->tx_base_seq = c->snd_nxt; c->rcv_nxt = seq + 1;
                                phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                (void)c->flush_tx(phy, false, cyc);
                            } else {
                                if (fl & 0x10) {
                                    int32_t adv = static_cast<int32_t>(ack - c->snd_una);
                                    if (adv > 0) {
                                        c->snd_una = ack;
                                        c->dup_acks = 0;
                                        if (c->est) (void)c->flush_tx(phy, false, cyc);
                                    } else if (c->est && ack == c->snd_una && c->snd_nxt > c->snd_una && plen == 0) {
                                        c->dup_acks++;
                                        if (c->dup_acks >= 1)
                                            c->retransmit(phy, cyc);
                                    }
                                }
                                if (!c->est && c->active && (fl & 0x10)) {
                                    c->est = true;
                                    c->tx_base_seq = c->snd_nxt;
                                    (void)c->flush_tx(phy, false, cyc);
                                }
                                bool need_ack = false;
                                bool got_inorder = false;
                                if (plen > 0 && seq == c->rcv_nxt) {
                                    c->rx.insert(c->rx.end(), pay, pay + plen);
                                    c->rcv_nxt += static_cast<uint32_t>(plen);
                                    need_ack = true;
                                    got_inorder = true;
                                } else if (plen > 0) {
                                    need_ack = true;
                                }
                                if (c == &srv_snap && c->est && got_inorder) {
                                    snap_rx_accum.insert(snap_rx_accum.end(), pay, pay + plen);
                                    while (snap_rx_accum.size() >= 26) {
                                        uint16_t mtype = rd16le(&snap_rx_accum[0]);
                                        uint16_t mid   = rd16le(&snap_rx_accum[2]);
                                        uint32_t msz   = rd32le(&snap_rx_accum[22]);
                                        if (snap_rx_accum.size() < 26 + msz) break;
                                        if (mtype == 5u && !snap_stream_sent) {
                                            std::string htxt(reinterpret_cast<char *>(&snap_rx_accum[30]),
                                                             msz > 4 ? msz - 4 : 0);
                                            if (htxt.find("PanoTune") != std::string::npos)
                                                got_hello = true;
                                            snap_stream_sent = true;

                                            // 1) ServerSettings (vol=80, muted=false)
                                            std::string sjs = "{\"bufferMs\":1000,\"latency\":0,\"muted\":false,\"volume\":80}";
                                            std::vector<uint8_t> spay(4 + sjs.size());
                                            wr32le(&spay[0], static_cast<uint32_t>(sjs.size()));
                                            std::memcpy(&spay[4], sjs.data(), sjs.size());
                                            auto m1 = make_snap_msg(3u, 10u, 0u, spay);

                                            // 2) StreamTags
                                            std::string tjs = "{\"artist\":\"Pano\",\"title\":\"SnapSync\"}";
                                            std::vector<uint8_t> tpay(4 + tjs.size());
                                            wr32le(&tpay[0], static_cast<uint32_t>(tjs.size()));
                                            std::memcpy(&tpay[4], tjs.data(), tjs.size());
                                            auto m2 = make_snap_msg(6u, 11u, 0u, tpay);

                                            // 3) CodecHeader (pcm 48kHz 16-bit stereo)
                                            std::vector<uint8_t> cpay(11 + 44, 0);
                                            wr32le(&cpay[0], 3u); std::memcpy(&cpay[4], "pcm", 3);
                                            wr32le(&cpay[7], 44u);
                                            uint8_t *w = &cpay[11];
                                            std::memcpy(w, "RIFF", 4); wr32le(w + 4, 36u);
                                            std::memcpy(w + 8, "WAVEfmt ", 8); wr32le(w + 16, 16u);
                                            wr16le(w + 20, 1u); wr16le(w + 22, 2u); wr32le(w + 24, 48000u);
                                            wr32le(w + 28, 192000u); wr16le(w + 32, 4u); wr16le(w + 34, 16u);
                                            std::memcpy(w + 36, "data", 4); wr32le(w + 40, 0u);
                                            auto m3 = make_snap_msg(1u, 12u, 0u, cpay);

                                            c->tx.insert(c->tx.end(), m1.begin(), m1.end());
                                            c->tx.insert(c->tx.end(), m2.begin(), m2.end());
                                            c->tx.insert(c->tx.end(), m3.begin(), m3.end());

                                            // 4) WireChunks: 4 chunks x 400 stereo frames = 1600 frames
                                            for (int ch = 0; ch < 4; ch++) {
                                                std::vector<uint8_t> wp(12 + 400 * 4, 0);
                                                wr32le(&wp[0], 1u); wr32le(&wp[4], ch * 8333u); wr32le(&wp[8], 400u * 4u);
                                                for (int i = 0; i < 400; i++) {
                                                    int idx = ch * 400 + i;
                                                    int16_t l = static_cast<int16_t>(14745.0 * std::sin(2.0 * M_PI * 480.0 * idx / 48000.0));
                                                    int16_t r = static_cast<int16_t>(14745.0 * std::sin(2.0 * M_PI * 960.0 * idx / 48000.0));
                                                    wr16le(&wp[12 + i * 4], static_cast<uint16_t>(l));
                                                    wr16le(&wp[12 + i * 4 + 2], static_cast<uint16_t>(r));
                                                }
                                                auto mw = make_snap_msg(2u, static_cast<uint16_t>(20 + ch), 0u, wp);
                                                c->tx.insert(c->tx.end(), mw.begin(), mw.end());
                                            }
                                            rec_snap = true;
                                            if (c->flush_tx(phy, false, cyc))
                                                need_ack = false;
                                        } else if (mtype == 4u) {
                                            std::vector<uint8_t> tp(8, 0);
                                            auto mt = make_snap_msg(4u, 99u, mid, tp);
                                            c->tx.insert(c->tx.end(), mt.begin(), mt.end());
                                            if (c->flush_tx(phy, false, cyc))
                                                need_ack = false;
                                        }
                                        snap_rx_accum.erase(snap_rx_accum.begin(), snap_rx_accum.begin() + 26 + msz);
                                    }
                                }
                                if (fl & 0x01) {
                                    c->rcv_nxt++; c->peer_fin = true;
                                    need_ack = false;
                                    if (!c->sent_fin) {
                                        c->sent_fin = true;
                                        phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt++, c->rcv_nxt, 0x11, nullptr, 0));
                                    } else {
                                        phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                    }
                                    c->active = false;
                                } else if (need_ack) {
                                    phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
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
                    else { if (txd == 1) { char ch = static_cast<char>(urx_b); uart_log.push_back(ch); std::putchar(ch); } urx_st = 0; }
                }
                prev_txd = txd;
            }
        }

        if (srv_snap.est && srv_snap.snd_nxt > srv_snap.snd_una && (cyc - srv_snap.last_tx_cyc) > 400000ULL) {
            srv_snap.retransmit(phy, cyc);
        }

        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.199\n") != std::string::npos) {
            st = S_UP_SNAP;
            send_http_req("POST /api/modules/upload?name=snapcast.pmod HTTP/1.0\r\nContent-Length: " +
                          std::to_string(snap_pmod.size()) + "\r\n\r\n", &snap_pmod);
        } else if (st == S_UP_SNAP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "FAIL upload snap: %s\n", r.c_str()); return 1; }
            st = S_GET_MODS_SNAP;
            send_http_req("GET /api/modules HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_MODS_SNAP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("snapcast.pmod") == std::string::npos || r.find("\"snapcast\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET /api/modules (snap): %s\n", r.c_str()); return 1;
            }
            st = S_START_SNAP;
            std::string jb = "{\"host\":\"192.0.2.1\",\"port\":1704}";
            send_http_req("POST /api/stream/snapcast HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_START_SNAP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "FAIL POST snapcast: %s\n", r.c_str()); return 1; }
            st = S_WAIT_SNAP_AUDIO;
        } else if (st == S_WAIT_SNAP_AUDIO && got_hello && snap_lr.size() >= 800) {
            rec_snap = false;
            st = S_GET_SNAP_STATUS;
            send_http_req("GET /api/status HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_SNAP_STATUS && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"proto\":\"snapcast\"") == std::string::npos ||
                r.find("\"title\":\"SnapSync\"") == std::string::npos ||
                r.find("\"artist\":\"Pano\"") == std::string::npos ||
                r.find("\"vol\":80") == std::string::npos || r.find("\"underruns\":0") == std::string::npos) {
                std::fprintf(stderr, "FAIL Snapcast status: %s\n", r.c_str()); return 1;
            }
            st = S_UP_RTP;
            send_http_req("POST /api/modules/upload?name=rtp_udp.pmod HTTP/1.0\r\nContent-Length: " +
                          std::to_string(rtp_pmod.size()) + "\r\n\r\n", &rtp_pmod);
        } else if (st == S_UP_RTP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "FAIL upload rtp: %s\n", r.c_str()); return 1; }
            st = S_GET_MODS_RTP;
            send_http_req("GET /api/modules HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_MODS_RTP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("rtp_udp.pmod") == std::string::npos || r.find("\"rtp_udp\"") == std::string::npos ||
                r.find("snapcast.pmod") != std::string::npos) {
                std::fprintf(stderr, "FAIL GET /api/modules (rtp exclusivity): %s\n", r.c_str()); return 1;
            }
            st = S_START_RTP;
            std::string jb = "{\"port\":5004,\"rate\":48000,\"bits\":16}";
            send_http_req("POST /api/stream/rtp HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_START_RTP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "FAIL POST rtp: %s\n", r.c_str()); return 1; }
            rec_rtp = true;
            rtp_next_cyc = cyc + 10000;
            st = S_WAIT_RTP_AUDIO;
        } else if (st == S_WAIT_RTP_AUDIO) {
            if (rtp_pkts_sent < 12 && cyc >= rtp_next_cyc && phy.rx_nibs.empty()) {
                std::vector<uint8_t> pkt(12 + 320 * 4, 0);
                pkt[0] = 0x80u; pkt[1] = 96u;
                wr16be(&pkt[2], rtp_seq++);
                wr32be(&pkt[4], rtp_sample_idx);
                wr32be(&pkt[8], 0x12345678u);
                for (int i = 0; i < 320; i++) {
                    int16_t l = static_cast<int16_t>(14745.0 * std::sin(2.0 * M_PI * 525.0 * rtp_sample_idx / 48000.0));
                    int16_t r = static_cast<int16_t>(14745.0 * std::sin(2.0 * M_PI * 1050.0 * rtp_sample_idx / 48000.0));
                    wr16be(&pkt[12 + i * 4], static_cast<uint16_t>(l));
                    wr16be(&pkt[12 + i * 4 + 2], static_cast<uint16_t>(r));
                    rtp_sample_idx++;
                }
                phy.queue_frame(build_udp(TARGET_MAC, HOST_IP, TARGET_IP, 40000, 5004, pkt));
                rtp_pkts_sent++;
                rtp_next_cyc = cyc + 80000;
            }
            if (rtp_lr.size() >= 800) {
                rec_rtp = false;
                st = S_GET_RTP_STATUS;
                send_http_req("GET /api/status HTTP/1.0\r\n\r\n");
            }
        } else if (st == S_GET_RTP_STATUS && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"proto\":\"rtp_udp\"") == std::string::npos || r.find("\"underruns\":0") == std::string::npos) {
                std::fprintf(stderr, "FAIL RTP status: %s\n", r.c_str()); return 1;
            }
            st = S_UNLOAD_RTP;
            std::string jb = "{\"name\":\"rtp_udp.pmod\"}";
            send_http_req("POST /api/modules/unload HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_UNLOAD_RTP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "FAIL unload rtp: %s\n", r.c_str()); return 1; }
            st = S_GET_MODS_EMPTY;
            send_http_req("GET /api/modules HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_MODS_EMPTY && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"modules\":[],\"protos\":[]") == std::string::npos) {
                std::fprintf(stderr, "FAIL modules empty check: %s\n", r.c_str()); return 1;
            }
            st = S_DONE;
        }
    }

    delete top;

    auto check_rms = [](const std::vector<int16_t> &v, const char *name) -> double {
        double s2 = 0.0;
        for (int16_t x : v) s2 += static_cast<double>(x) * static_cast<double>(x);
        double rms = v.empty() ? 0.0 : std::sqrt(s2 / v.size());
        if (rms < 2000.0) {
            std::fprintf(stderr, "FAIL %s RMS=%.1f too low\n", name, rms);
            std::exit(1);
        }
        return rms;
    };

    if (st != S_DONE || !got_hello) {
        std::fprintf(stderr, "\nFAIL tb_soc_m6 stage=%d cur_cyc=%llu hello=%d snap_lr=%zu rtp_lr=%zu rtp_pkts=%d srv(act=%d est=%d tx=%zu/%zu una=%u nxt=%u) wm=%d i2s=%d\n",
                     (int)st, (unsigned long long)cur_cyc, (int)got_hello, snap_lr.size(), rtp_lr.size(), rtp_pkts_sent,
                     (int)srv_snap.active, (int)srv_snap.est, srv_snap.tx_off, srv_snap.tx.size(),
                     srv_snap.snd_una, srv_snap.snd_nxt, wm_writes, (int)i2s_sync);
        return 1;
    }

    double rms_snap = check_rms(snap_lr, "Snapcast");
    double rms_rtp  = check_rms(rtp_lr, "RTP");
    std::printf("\n[TB_M6] snap_frames=%zu (rms=%.1f) rtp_frames=%zu (rms=%.1f) unloaded=1\n",
                snap_lr.size() / 2, rms_snap, rtp_lr.size() / 2, rms_rtp);
    std::printf("ALL VERILATOR M6 SNAPCAST + RTP_UDP MODULE CHECKS PASSED\n");
    return 0;
}
