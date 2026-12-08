// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Milestone 5b Network, Web UI, REST/SSE, PTCF, Icecast & SlimProto Harness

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
    std::vector<uint8_t> tx_bytes;
    std::vector<uint8_t> rx_nibs;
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
    uint32_t snd_una = 0x500000u, snd_nxt = 0x500000u, rcv_nxt = 0;
    std::vector<uint8_t> rx, tx;
    size_t tx_off = 0;

    void start_client(VirtualPhy &phy, uint16_t sp, uint16_t dp, std::vector<uint8_t> payload) {
        active = true; est = false; peer_fin = false; sent_fin = false; close_pending = false;
        sport = sp; dport = dp; snd_una = 0x600000u + sp; snd_nxt = snd_una + 1; rcv_nxt = 0;
        rx.clear(); tx = std::move(payload); tx_off = 0;
        phy.queue_frame(build_tcp(sport, dport, snd_una, 0, 0x02, nullptr, 0));
    }

    void flush_tx(VirtualPhy &phy, bool close_after) {
        if (close_after) close_pending = true;
        if (!est) return;
        // Pace TX to max 2 segments (<= 2800 B) in flight so DUT's 4-slot MII RX ring never overflows
        while (tx_off < tx.size() && (snd_nxt - snd_una) < 2800u) {
            size_t chunk = std::min<size_t>(1400, tx.size() - tx_off);
            uint8_t fl = 0x10 | ((tx_off + chunk == tx.size()) ? 0x08 : 0);
            phy.queue_frame(build_tcp(sport, dport, snd_nxt, rcv_nxt, fl, tx.data() + tx_off, chunk));
            snd_nxt += static_cast<uint32_t>(chunk);
            tx_off  += chunk;
        }
        if (close_pending && tx_off == tx.size() && !sent_fin && snd_una == snd_nxt) {
            sent_fin = true;
            phy.queue_frame(build_tcp(sport, dport, snd_nxt++, rcv_nxt, 0x11, nullptr, 0));
        }
    }
};

static std::vector<uint8_t> make_wav_pcm_stream(uint32_t sr, uint32_t frames, bool dual_freq)
{
    std::vector<uint8_t> out(44 + frames * 4, 0);
    std::memcpy(&out[0], "RIFF", 4);
    wr32be(&out[4], 0); // Write LE sizes carefully
    auto wr32 = [&](size_t off, uint32_t v) {
        out[off] = v & 0xFF; out[off+1] = (v>>8)&0xFF; out[off+2] = (v>>16)&0xFF; out[off+3] = (v>>24)&0xFF;
    };
    auto wr16 = [&](size_t off, uint16_t v) { out[off] = v & 0xFF; out[off+1] = (v>>8)&0xFF; };
    wr32(4, 36u + frames * 4u);
    std::memcpy(&out[8], "WAVEfmt ", 8);
    wr32(16, 16u); wr16(20, 1u); wr16(22, 2u); wr32(24, sr);
    wr32(28, sr * 4u); wr16(32, 4u); wr16(34, 16u);
    std::memcpy(&out[36], "data", 4);
    wr32(40, frames * 4u);
    for (uint32_t i = 0; i < frames; i++) {
        double tl = 2.0 * M_PI * (dual_freq ? 480.0 : 450.0) * i / sr;
        double tr = 2.0 * M_PI * (dual_freq ? 960.0 : 900.0) * i / sr;
        int16_t l = static_cast<int16_t>(14745.0 * std::sin(tl));
        int16_t r = static_cast<int16_t>(14745.0 * std::sin(tr));
        wr16(44 + i * 4, static_cast<uint16_t>(l));
        wr16(44 + i * 4 + 2, static_cast<uint16_t>(r));
    }
    return out;
}

static void write_wav(const char *path, uint32_t sr, const std::vector<int16_t> &lr)
{
    FILE *f = std::fopen(path, "wb");
    if (!f) return;
    uint32_t db = static_cast<uint32_t>(lr.size() * 2), rs = 36u + db, fs = 16u, br = sr * 4u;
    uint16_t ft = 1, ch = 2, ba = 4, bps = 16;
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&rs, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f); std::fwrite(&fs, 4, 1, f);
    std::fwrite(&ft, 2, 1, f); std::fwrite(&ch, 2, 1, f); std::fwrite(&sr, 4, 1, f);
    std::fwrite(&br, 4, 1, f); std::fwrite(&ba, 2, 1, f); std::fwrite(&bps, 2, 1, f);
    std::fwrite("data", 1, 4, f); std::fwrite(&db, 4, 1, f);
    if (!lr.empty()) std::fwrite(lr.data(), 2, lr.size(), f);
    std::fclose(f);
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
    std::vector<uint8_t> pmod_bytes = load_bin("build/sample_codec.pmod");
    std::vector<uint8_t> ice_pmod   = load_bin("build/icecast.pmod");
    std::vector<uint8_t> slim_pmod  = load_bin("build/slimproto.pmod");

    Vsoc_sim_top *top = new Vsoc_sim_top;
    VirtualPhy phy;
    set_phase_clocks(top, 0);
    top->rst_n = 0; top->button = 0; top->eth_int_n = 1; top->eth_link = 1;
    top->usb_irq = 1; top->uhub_hs_ind = 0; top->usb_d_drv_en = 0; top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0; top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0; top->audio_scl_drv_low = 0; top->audio_sda_drv_low = 0;

    // 12.288 MHz audio MCLK generator & WM8750 I2C slave + I2S receiver
    const uint32_t mclk_inc = static_cast<uint32_t>((12288000ULL << 32) / 200000000ULL);
    uint32_t mclk_acc = 0;
    int prev_scl = 1, prev_sda = 1, i2c_bit = 0, i2c_bidx = 0, wm_writes = 0;
    bool i2c_act = false, i2c_ok = false, i2c_ack = false, ack_low = false;
    uint8_t i2c_rx = 0, i2c_b0 = 0;
    uint16_t wm_regs[128] = {0};
    int prev_bclk = 0, s_lrc = 0, i2s_bit = 0;
    bool i2s_sync = false, have_l = false, rec_ice = false, rec_slim = false;
    uint16_t i2s_sh = 0; int16_t l_samp = 0;
    std::vector<int16_t> ice_lr, slim_lr;

    const int BIT_CLKS = 217;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;

    HostTcpConn http_cli, srv_ice, srv_slim_ctrl, srv_slim_str;
    uint16_t cli_port = 51000;
    std::vector<uint8_t> slim_rx_accum;
    bool got_mdns = false, got_helo = false, got_stms = false, got_stmd = false;
    int wm_writes_before_audio = 0;

    enum Stage {
        S_DHCP, S_MDNS, S_GET_ROOT, S_GET_SSE, S_POST_AUDIO,
        S_UPLOAD_PMOD, S_GET_MODS, S_POST_CFG, S_GET_CFG,
        S_CHECK_UNLOADED_HTTP, S_UP_ICE, S_POST_ICECAST, S_WAIT_ICE_AUDIO, S_GET_ICE_STATUS,
        S_UP_SLIM, S_POST_SLIM, S_WAIT_SLIM_AUDIO, S_GET_SLIM_STATUS, S_DONE
    };
    Stage st = S_DHCP;

    auto send_http_req = [&](const std::string &req_s, const std::vector<uint8_t> *bin = nullptr) {
        std::vector<uint8_t> p(req_s.begin(), req_s.end());
        if (bin) p.insert(p.end(), bin->begin(), bin->end());
        http_cli.start_client(phy, cli_port++, 80, std::move(p));
    };

    for (uint64_t cyc = 0; cyc < 42000000ULL && st != S_DONE; cyc++) {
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
                                if (i2c_bidx == 0) {
                                    i2c_ok = (i2c_rx == 0x34u);
                                    ack_low = i2c_ok;
                                } else {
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
                                i2c_bidx++;
                                i2c_bit = 0;
                            }
                        } else {
                            ack_low = false; i2c_ack = false; i2c_rx = 0;
                        }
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
                                if (rec_ice && ice_lr.size() < 2400) { ice_lr.push_back(l_samp); ice_lr.push_back(samp); }
                                if (rec_slim && slim_lr.size() < 2400) { slim_lr.push_back(l_samp); slim_lr.push_back(samp); }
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
                            else if (mt == 3) {
                                phy.queue_frame(make_dhcp_reply(5, xid));
                                // Queue mDNS query next once READY logged
                            }
                        } else if (dp == 5353 && st == S_MDNS && rd32be(&tx_f[tx_f.size() - 4]) == TARGET_IP) {
                            got_mdns = true;
                            st = S_GET_ROOT;
                            send_http_req("GET / HTTP/1.0\r\nHost: 192.0.2.199\r\n\r\n");
                        }
                    } else if (et == 0x0800 && tx_f[23] == 6 && tx_f.size() >= 54) {
                        uint16_t sp = rd16be(&tx_f[34]), dp = rd16be(&tx_f[36]);
                        uint32_t seq = rd32be(&tx_f[38]), ack = rd32be(&tx_f[42]);
                        uint8_t fl = tx_f[47]; uint32_t doff = (tx_f[46] >> 4) * 4u;
                        const uint8_t *pay = tx_f.data() + 34 + doff;
                        size_t plen = rd16be(&tx_f[16]) - 20 - doff;

                        HostTcpConn *c = nullptr;
                        if (http_cli.active && sp == 80 && dp == http_cli.sport) c = &http_cli;
                        else if (dp == 8000 && (srv_ice.dport == sp || (fl & 0x02))) {
                            if ((fl & 0x02) && srv_ice.dport != sp) srv_ice.active = false;
                            c = &srv_ice;
                        }
                        else if (dp == 3483 && (srv_slim_ctrl.dport == sp || (!srv_slim_ctrl.active && (fl & 0x02)))) c = &srv_slim_ctrl;
                        else if (dp == 9000 && (srv_slim_str.dport == sp || (!srv_slim_str.active && (fl & 0x02)))) c = &srv_slim_str;

                        if (c) {
                            if (!c->active && (fl & 0x02)) {
                                c->active = true; c->est = false; c->peer_fin = false; c->sent_fin = false; c->close_pending = false;
                                c->sport = dp; c->dport = sp; c->snd_una = 0x700000u + dp; c->snd_nxt = c->snd_una + 1;
                                c->rcv_nxt = seq + 1; c->rx.clear(); c->tx.clear(); c->tx_off = 0;
                                phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_una, c->rcv_nxt, 0x12, nullptr, 0));
                            } else if (c == &http_cli && !c->est && (fl & 0x12) == 0x12) {
                                c->est = true; c->snd_una = ack; c->rcv_nxt = seq + 1;
                                phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                c->flush_tx(phy, false);
                            } else {
                                if (fl & 0x10) {
                                    c->snd_una = ack;
                                    if (c->est) c->flush_tx(phy, false);
                                }
                                if (!c->est && c->active && (fl & 0x10)) {
                                    c->est = true;
                                    c->flush_tx(phy, false);
                                }
                                if (plen > 0 && seq == c->rcv_nxt) {
                                    c->rx.insert(c->rx.end(), pay, pay + plen);
                                    c->rcv_nxt += static_cast<uint32_t>(plen);
                                    phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                } else if (plen > 0) {
                                    phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                }
                                if (fl & 0x01) {
                                    c->rcv_nxt++; c->peer_fin = true;
                                    phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                    if (!c->sent_fin) {
                                        c->sent_fin = true;
                                        phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt++, c->rcv_nxt, 0x11, nullptr, 0));
                                    }
                                    c->active = false;
                                }
                                // Handle passive server HTTP / SlimProto protocols
                                if (c == &srv_ice && c->est && c->tx.empty()) {
                                    std::string s(c->rx.begin(), c->rx.end());
                                    if (s.find("\r\n\r\n") != std::string::npos) {
                                        if (s.find("GET /radio.m3u") != std::string::npos) {
                                            std::string b = "#EXTM3U\nhttp://192.0.2.1:8000/stream\n";
                                            std::string r = "HTTP/1.0 200 OK\r\nContent-Type: audio/x-mpegurl\r\nContent-Length: " +
                                                            std::to_string(b.size()) + "\r\n\r\n" + b;
                                            c->tx.assign(r.begin(), r.end());
                                            c->flush_tx(phy, true);
                                        } else if (s.find("GET /stream") != std::string::npos) {
                                            auto wav = make_wav_pcm_stream(48000, 1600, false);
                                            std::string hdr = "ICY 200 OK\r\nContent-Type: audio/wav\r\nicy-metaint: 512\r\nicy-name: IceInit\r\n\r\n";
                                            c->tx.assign(hdr.begin(), hdr.end());
                                            // Insert ICY StreamTitle metadata every 512 audio bytes
                                            std::string meta = "StreamTitle='PanoTune Live';";
                                            size_t mblocks = (meta.size() + 15) / 16;
                                            std::vector<uint8_t> mblk(1 + mblocks * 16, 0);
                                            mblk[0] = static_cast<uint8_t>(mblocks);
                                            std::memcpy(&mblk[1], meta.data(), meta.size());
                                            for (size_t off = 0; off < wav.size(); off += 512) {
                                                size_t take = std::min<size_t>(512, wav.size() - off);
                                                c->tx.insert(c->tx.end(), wav.begin() + off, wav.begin() + off + take);
                                                if (take == 512)
                                                    c->tx.insert(c->tx.end(), mblk.begin(), mblk.end());
                                            }
                                            c->flush_tx(phy, true);
                                            rec_ice = true;
                                        }
                                    }
                                } else if (c == &srv_slim_ctrl && c->est) {
                                    slim_rx_accum.insert(slim_rx_accum.end(), pay, pay + plen);
                                    while (slim_rx_accum.size() >= 8) {
                                        uint32_t flen = rd32be(&slim_rx_accum[4]);
                                        if (slim_rx_accum.size() < 8 + flen) break;
                                        std::string tag(reinterpret_cast<char *>(slim_rx_accum.data()), 4);
                                        if (tag == "HELO") {
                                            got_helo = true;
                                            // Send audg (vol=75% -> 0xC000) + strm 's'
                                            std::vector<uint8_t> audg(2 + 4 + 18, 0);
                                            wr16be(&audg[0], 22);
                                            std::memcpy(&audg[2], "audg", 4);
                                            wr32be(&audg[6 + 10], 0x0000C000u);
                                            wr32be(&audg[6 + 14], 0x0000C000u);

                                            std::string get_s = "GET /lms.pcm HTTP/1.0\r\n\r\n";
                                            std::vector<uint8_t> strm(2 + 4 + 24 + get_s.size(), 0);
                                            wr16be(&strm[0], static_cast<uint16_t>(4 + 24 + get_s.size()));
                                            std::memcpy(&strm[2], "strm", 4);
                                            uint8_t *sp_pay = &strm[6];
                                            sp_pay[0] = 's'; sp_pay[1] = '1'; sp_pay[2] = 'p';
                                            sp_pay[3] = '1'; sp_pay[4] = '4'; sp_pay[5] = '2'; sp_pay[6] = '1';
                                            wr16be(&sp_pay[18], 9000); wr32be(&sp_pay[20], HOST_IP);
                                            std::memcpy(&sp_pay[24], get_s.data(), get_s.size());

                                            c->tx.insert(c->tx.end(), audg.begin(), audg.end());
                                            c->tx.insert(c->tx.end(), strm.begin(), strm.end());
                                            c->flush_tx(phy, false);
                                        } else if (tag == "STAT" && flen >= 4) {
                                            std::string ev(reinterpret_cast<char *>(slim_rx_accum.data() + 8), 4);
                                            if (ev == "STMs") got_stms = true;
                                            if (ev == "STMd") got_stmd = true;
                                        }
                                        slim_rx_accum.erase(slim_rx_accum.begin(), slim_rx_accum.begin() + 8 + flen);
                                    }
                                } else if (c == &srv_slim_str && c->est && c->tx.empty()) {
                                    std::string s(c->rx.begin(), c->rx.end());
                                    if (s.find("\r\n\r\n") != std::string::npos) {
                                        auto wav = make_wav_pcm_stream(48000, 1600, true);
                                        std::string hdr = "HTTP/1.0 200 OK\r\nContent-Type: audio/L16\r\n\r\n";
                                        c->tx.assign(hdr.begin(), hdr.end());
                                        // Raw PCM after 44-byte RIFF header
                                        c->tx.insert(c->tx.end(), wav.begin() + 44, wav.end());
                                        c->flush_tx(phy, true);
                                        rec_slim = true;
                                    }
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

        // Advance stage machine once previous client request finishes (or stream captures enough frames)
        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.199\n") != std::string::npos) {
            st = S_MDNS;
            std::vector<uint8_t> q(12 + 16 + 4, 0);
            wr16be(&q[0], 0x55AA); wr16be(&q[4], 1);
            size_t o = 12; q[o++] = 8; std::memcpy(&q[o], "panotune", 8); o += 8;
            q[o++] = 5; std::memcpy(&q[o], "local", 5); o += 5; q[o++] = 0;
            wr16be(&q[o], 1); wr16be(&q[o + 2], 1);
            uint8_t mcast[6] = {0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB};
            phy.queue_frame(build_udp(mcast, HOST_IP, 0xE00000FBu, 5353, 5353, q));
        } else if (st == S_GET_ROOT && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            size_t hdr_end = r.find("\r\n\r\n");
            if (hdr_end == std::string::npos || r.find("Content-Encoding: gzip") == std::string::npos ||
                http_cli.rx.size() < hdr_end + 10 || http_cli.rx[hdr_end + 4] != 0x1F || http_cli.rx[hdr_end + 5] != 0x8B) {
                std::fprintf(stderr, "FAIL GET / gzip\n"); delete top; return 1;
            }
            st = S_GET_SSE;
            send_http_req("GET /api/events HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_SSE && http_cli.est && http_cli.rx.size() > 80) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("text/event-stream") != std::string::npos && r.find("data: {") != std::string::npos) {
                phy.queue_frame(build_tcp(http_cli.sport, 80, http_cli.snd_nxt++, http_cli.rcv_nxt, 0x11, nullptr, 0));
                http_cli.active = false;
                wm_writes_before_audio = wm_writes;
                st = S_POST_AUDIO;
                std::string jb = "{\"volume\":70,\"bass\":2,\"treble\":-1,\"route\":\"hp\"}";
                send_http_req("POST /api/audio HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
            }
        } else if (st == S_POST_AUDIO && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("200 OK") == std::string::npos || wm_writes <= wm_writes_before_audio) {
                std::fprintf(stderr, "FAIL POST /api/audio wm_writes=%d\n", wm_writes); delete top; return 1;
            }
            st = S_UPLOAD_PMOD;
            send_http_req("POST /api/modules/upload?name=sample_codec.pmod HTTP/1.0\r\nContent-Length: " +
                          std::to_string(pmod_bytes.size()) + "\r\n\r\n", &pmod_bytes);
        } else if (st == S_UPLOAD_PMOD && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL .pmod upload: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_GET_MODS;
            send_http_req("GET /api/modules HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_MODS && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("sample_codec.pmod") == std::string::npos || r.find("sample_wav") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET /api/modules: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_POST_CFG;
            std::string jb = "{\"mac\":\"00:1C:02:BE:EF:99\",\"flags\":1,\"ip\":\"192.0.2.199\",\"mask\":\"255.255.255.0\",\"gw\":\"192.0.2.1\"}";
            send_http_req("POST /api/config/factory HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_POST_CFG && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/config/factory: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_GET_CFG;
            send_http_req("GET /api/config HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_CFG && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"valid\":true") == std::string::npos || r.find("00:1C:02:BE:EF:99") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET /api/config: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_CHECK_UNLOADED_HTTP;
            std::string jb = "{\"url\":\"http://192.0.2.1:8000/radio.m3u\"}";
            send_http_req("POST /api/stream/http HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_CHECK_UNLOADED_HTTP && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("proto_not_loaded") == std::string::npos) {
                std::fprintf(stderr, "FAIL unloaded /api/stream/http check: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_UP_ICE;
            send_http_req("POST /api/modules/upload?name=icecast.pmod HTTP/1.0\r\nContent-Length: " +
                          std::to_string(ice_pmod.size()) + "\r\n\r\n", &ice_pmod);
        } else if (st == S_UP_ICE && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL upload icecast.pmod: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_POST_ICECAST;
            std::string jb = "{\"url\":\"http://192.0.2.1:8000/radio.m3u\"}";
            send_http_req("POST /api/stream/http HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_POST_ICECAST && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("200 OK") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/stream/http: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_WAIT_ICE_AUDIO;
        } else if (st == S_WAIT_ICE_AUDIO && ice_lr.size() >= 800) {
            rec_ice = false;
            write_wav("build/m5b_icecast.wav", 48000, ice_lr);
            st = S_GET_ICE_STATUS;
            send_http_req("GET /api/status HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_ICE_STATUS && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("PanoTune Live") == std::string::npos || r.find("\"proto\":\"icecast\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL Icecast status: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_UP_SLIM;
            send_http_req("POST /api/modules/upload?name=slimproto.pmod HTTP/1.0\r\nContent-Length: " +
                          std::to_string(slim_pmod.size()) + "\r\n\r\n", &slim_pmod);
        } else if (st == S_UP_SLIM && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL upload slimproto.pmod: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_POST_SLIM;
            std::string jb = "{\"host\":\"192.0.2.1\",\"port\":3483}";
            send_http_req("POST /api/stream/slim HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_POST_SLIM && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("200 OK") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/stream/slim: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_WAIT_SLIM_AUDIO;
        } else if (st == S_WAIT_SLIM_AUDIO && got_helo && got_stms && slim_lr.size() >= 800) {
            rec_slim = false;
            write_wav("build/m5b_slimproto.wav", 48000, slim_lr);
            st = S_GET_SLIM_STATUS;
            send_http_req("GET /api/status HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_SLIM_STATUS && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"proto\":\"slimproto\"") == std::string::npos || r.find("\"vol\":75") == std::string::npos) {
                std::fprintf(stderr, "FAIL SlimProto status: %s\n", r.c_str()); delete top; return 1;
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

    if (st != S_DONE || !got_mdns || !got_helo || !got_stms) {
        std::fprintf(stderr, "\nFAIL tb_soc_net stage=%d mdns=%d helo=%d stms=%d stmd=%d ice=%zu slim=%zu ice_srv(act=%d est=%d rx=%zu tx=%zu/%zu una=%u nxt=%u) rec_ice=%d\n",
                     (int)st, (int)got_mdns, (int)got_helo, (int)got_stms, (int)got_stmd,
                     ice_lr.size(), slim_lr.size(),
                     (int)srv_ice.active, (int)srv_ice.est, srv_ice.rx.size(), srv_ice.tx_off, srv_ice.tx.size(),
                     srv_ice.snd_una, srv_ice.snd_nxt, (int)rec_ice);
        if (!srv_ice.rx.empty())
            std::fprintf(stderr, "srv_ice.rx='%.*s'\n", (int)std::min<size_t>(srv_ice.rx.size(), 120),
                         reinterpret_cast<const char *>(srv_ice.rx.data()));
        return 1;
    }

    double rms_ice  = check_rms(ice_lr, "Icecast");
    double rms_slim = check_rms(slim_lr, "SlimProto");
    std::printf("\n[TB_M5B] mdns=%d ptcf=1 pmod=1 sse=1 ice_frames=%zu (rms=%.1f) slim_frames=%zu (rms=%.1f)\n",
                (int)got_mdns, ice_lr.size() / 2, rms_ice, slim_lr.size() / 2, rms_slim);
    std::printf("ALL VERILATOR M5b NETWORK + WEBUI + ICECAST + SLIMPROTO CHECKS PASSED\n");
    return 0;
}
