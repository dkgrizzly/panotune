// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Milestone 11 Verification (Dynamic Codec Plugin ABI + maxmod.pmod)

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
    if (len & 1) sum += ((uint32_t)buf[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum & 0xFFFFu);
}

static void write_wav(const char *path, uint32_t sr, const std::vector<int16_t> &lr)
{
    FILE *f = std::fopen(path, "wb");
    if (!f) return;
    uint32_t data_bytes = static_cast<uint32_t>(lr.size() * sizeof(int16_t));
    uint32_t riff_size  = 36u + data_bytes;
    uint16_t fmt_tag = 1u, ch = 2u, block_align = 4u, bps = 16u;
    uint32_t fmt_sz = 16u, byte_rate = sr * 4u;
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riff_size, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f); std::fwrite(&fmt_sz, 4, 1, f);
    std::fwrite(&fmt_tag, 2, 1, f); std::fwrite(&ch, 2, 1, f);
    std::fwrite(&sr, 4, 1, f); std::fwrite(&byte_rate, 4, 1, f);
    std::fwrite(&block_align, 2, 1, f); std::fwrite(&bps, 2, 1, f);
    std::fwrite("data", 1, 4, f); std::fwrite(&data_bytes, 4, 1, f);
    if (!lr.empty()) std::fwrite(lr.data(), sizeof(int16_t), lr.size(), f);
    std::fclose(f);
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

static std::vector<uint8_t> read_file(const char *path)
{
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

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

static std::vector<uint8_t> make_sim_mod(void)
{
    std::vector<uint8_t> mod(1084 + 1024 + 128, 0);
    const char *title = "Sim Test MOD";
    std::memcpy(mod.data(), title, std::strlen(title));
    uint8_t *s1 = mod.data() + 20;
    std::memcpy(s1, "Square", 6);
    wr16be(s1 + 22, 64u);
    s1[25] = 64u;
    wr16be(s1 + 26, 0u);
    wr16be(s1 + 28, 64u);
    mod[950] = 1u;
    mod[952] = 0u;
    std::memcpy(mod.data() + 1080, "M.K.", 4);

    uint8_t *p0 = mod.data() + 1084;
    /* Row 0 ch 0..3: C-2, E-2, G-2, C-3 with F06, 125 BPM */
    const uint16_t per[4] = {428u, 339u, 285u, 214u};
    for (int c = 0; c < 4; c++) {
        p0[c * 4 + 0] = static_cast<uint8_t>((per[c] >> 8) & 0x0Fu);
        p0[c * 4 + 1] = static_cast<uint8_t>(per[c] & 0xFFu);
        p0[c * 4 + 2] = static_cast<uint8_t>(0x10u | ((c == 0) ? 0x0Fu : 0x08u));
        p0[c * 4 + 3] = static_cast<uint8_t>((c == 0) ? 0x03u : ((c & 1) ? 0xE0u : 0x20u));
    }
    int8_t *sd = reinterpret_cast<int8_t *>(mod.data() + 1084 + 1024);
    for (int i = 0; i < 128; i++)
        sd[i] = ((i & 31) < 16) ? 105 : -105;
    return mod;
}

static std::vector<uint8_t> make_sim_xm(void)
{
    std::vector<uint8_t> xm(2048, 0);
    uint8_t *out = xm.data();
    std::memcpy(out, "Extended Module: ", 17);
    std::memcpy(out + 17, "Sim Test XM         ", 20);
    out[37] = 0x1Au;
    wr16le(out + 58, 0x0104u);
    wr32le(out + 60, 276u);
    wr16le(out + 64, 1u);
    wr16le(out + 68, 4u);
    wr16le(out + 70, 1u);
    wr16le(out + 72, 1u);
    wr16le(out + 74, 1u);
    wr16le(out + 76, 3u);
    wr16le(out + 78, 125u);

    uint8_t *pat = out + 336;
    wr32le(pat, 9u);
    wr16le(pat + 5, 16u);
    uint8_t pdata[96];
    size_t pl = 0;
    pdata[pl++] = 0x80u | 0x0Fu; pdata[pl++] = 49u; pdata[pl++] = 1u; pdata[pl++] = 0x50u; pdata[pl++] = 0x08u;
    pdata[pl++] = 0x80u | 0x1Fu; pdata[pl++] = 56u; pdata[pl++] = 1u; pdata[pl++] = 0x50u; pdata[pl++] = 0x08u; pdata[pl++] = 0xE0u;
    pdata[pl++] = 0x80u;
    pdata[pl++] = 0x80u;
    for (int r = 1; r < 16; r++)
        for (int c = 0; c < 4; c++)
            pdata[pl++] = 0x80u;
    wr16le(pat + 7, static_cast<uint16_t>(pl));
    std::memcpy(pat + 9, pdata, pl);

    uint8_t *inst = pat + 9 + pl;
    wr32le(inst, 263u);
    wr16le(inst + 27, 1u);
    wr32le(inst + 29, 40u);
    uint8_t *sh = inst + 263;
    const uint32_t nsamp = 128u;
    wr32le(sh + 0, nsamp * 2u);
    wr32le(sh + 8, nsamp * 2u);
    sh[12] = 64u;
    sh[14] = 16u | 1u;
    sh[15] = 128u;
    uint8_t *sdata = sh + 40;
    int16_t prev = 0;
    for (uint32_t i = 0; i < nsamp; i++) {
        int16_t cur = static_cast<int16_t>(std::sin(2.0 * 3.14159265358979 * i / 32.0) * 24000.0);
        int16_t delta = static_cast<int16_t>(cur - prev);
        wr16le(sdata + i * 2u, static_cast<uint16_t>(delta));
        prev = cur;
    }
    xm.resize(static_cast<size_t>((sdata + nsamp * 2u) - out));
    return xm;
}

static void check_wav_stats(const char *tag, const std::vector<int16_t> &lr, uint32_t min_frames)
{
    uint32_t frames = static_cast<uint32_t>(lr.size() / 2);
    double sl = 0.0, sr = 0.0;
    int pl = 0, pr = 0;
    for (uint32_t i = 0; i < frames; i++) {
        int l = lr[2 * i], r = lr[2 * i + 1];
        sl += static_cast<double>(l) * l;
        sr += static_cast<double>(r) * r;
        if (std::abs(l) > pl) pl = std::abs(l);
        if (std::abs(r) > pr) pr = std::abs(r);
    }
    double rms_l = frames ? std::sqrt(sl / frames) : 0.0;
    double rms_r = frames ? std::sqrt(sr / frames) : 0.0;
    std::printf("[TB_M11] %s frames=%u peak=(%d,%d) rms=(%.1f,%.1f)\n", tag, frames, pl, pr, rms_l, rms_r);
    if (frames < min_frames || rms_l < 500.0 || rms_r < 500.0 || pl < 1500 || pr < 1500) {
        std::fprintf(stderr, "FAIL: %s audio insufficient\n", tag);
        std::exit(1);
    }
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);
    auto ice_pmod    = read_file("build/icecast.pmod");
    auto maxmod_pmod = read_file("build/maxmod.pmod");
    if (ice_pmod.empty() || maxmod_pmod.empty()) {
        std::fprintf(stderr, "ERROR: run make fw-modules first\n");
        return 1;
    }
    auto mod_bytes = make_sim_mod();
    auto xm_bytes  = make_sim_xm();

    Vsoc_sim_top *top = new Vsoc_sim_top;
    top->clk_100 = 0; top->clk_50 = 0; top->clk_25 = 0; top->rst_n = 0;
    top->button = 0; top->eth_int_n = 1; top->eth_rxc = 0; top->eth_txc = 0;
    top->eth_rxd = 0; top->eth_rxdv = 0; top->eth_rxer = 0; top->eth_col = 0;
    top->eth_crs = 0; top->eth_link = 1; top->eth_mdio_drv_en = 0; top->eth_mdio_drv_val = 1;
    top->usb_irq = 1; top->uhub_hs_ind = 0; top->usb_d_drv_en = 0; top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0; top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0; top->audio_scl_drv_low = 0; top->audio_sda_drv_low = 0;

    VirtualPhy phy;
    HostTcpConn http_cli, srv_http;
    uint16_t cli_port = 56100;

    const int BIT_CLKS = 217;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;

    const uint32_t mclk_inc = static_cast<uint32_t>((11289600ULL << 32) / 200000000ULL);
    uint32_t mclk_acc = 0;
    int prev_bclk = 0, samp_lrc = 0, i2s_bit = 0;
    uint16_t i2s_sh = 0;
    int16_t l_samp = 0;
    bool i2s_sync = false, have_l = false;

    std::vector<int16_t> audio_lr;
    bool rec_audio = false;
    bool capture_active_mod = true;
    std::vector<int16_t> mod_lr, xm_lr;

    enum Stage {
        S_DHCP = 0, S_UP_ICE, S_UP_MAXMOD, S_GET_MODS,
        S_START_MOD, S_WAIT_MOD, S_STATUS_MOD,
        S_START_XM, S_WAIT_XM, S_STATUS_XM,
        S_UNLOAD_MM, S_STATUS_IDLE, S_DONE
    };
    Stage st = S_DHCP;
    bool mods_ok = false, mod_status_ok = false, xm_status_ok = false, unload_ok = false;
    std::vector<uint8_t> cur_stream_payload;
    std::string cur_ctype = "audio/mod";

    uint64_t cur_cyc = 0;
    auto send_http = [&](const std::string &hdr, const std::vector<uint8_t> *body = nullptr) {
        std::vector<uint8_t> req(hdr.begin(), hdr.end());
        if (body) req.insert(req.end(), body->begin(), body->end());
        http_cli.start_client(phy, cli_port++, 80, std::move(req), cur_cyc);
    };

    const uint64_t MAX_CYC = 45000000ULL;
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
            mclk_acc += mclk_inc;
            top->audio_mclk_in = (mclk_acc >> 31) & 1u;
            top->eval();

            int bclk = top->audio_bclk & 1, lrc = top->audio_daclrc & 1, dat = top->audio_dacdat & 1;
            if (!prev_bclk && bclk) {
                if (!i2s_sync) { if (lrc == 0) { i2s_sync = true; samp_lrc = 0; i2s_bit = 0; i2s_sh = 0; } }
                else if (lrc != samp_lrc) {
                    if (i2s_bit >= 16) {
                        int16_t smp = static_cast<int16_t>(i2s_sh);
                        if (samp_lrc == 0) { l_samp = smp; have_l = true; }
                        else if (have_l && rec_audio && (l_samp != 0 || smp != 0)) {
                            audio_lr.push_back(l_samp);
                            audio_lr.push_back(smp);
                        }
                    }
                    samp_lrc = lrc; i2s_bit = 0; i2s_sh = 0;
                } else {
                    if (i2s_bit < 16) i2s_sh = static_cast<uint16_t>((i2s_sh << 1) | dat);
                    i2s_bit++;
                }
            }
            prev_bclk = bclk;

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

                            if (dp == 8000 && (srv_http.dport == sp || (!srv_http.active && (fl & 0x02)))) {
                                HostTcpConn *c = &srv_http;
                                if (!c->active && (fl & 0x02)) {
                                    c->active = true; c->est = false; c->peer_fin = false; c->sent_fin = false; c->close_pending = false;
                                    c->sport = 8000; c->dport = sp; c->snd_una = 0x710000u + sp; c->snd_nxt = c->snd_una + 1;
                                    c->tx_base_seq = c->snd_nxt; c->dup_acks = 0; c->last_tx_cyc = cyc;
                                    c->rcv_nxt = seq + 1; c->rx.clear(); c->tx.clear(); c->tx_off = 0;
                                    phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_una, c->rcv_nxt, 0x12, nullptr, 0));
                                } else {
                                    if (fl & 0x10) {
                                        if (ack > c->snd_una && ack <= c->snd_nxt) { c->snd_una = ack; c->dup_acks = 0; }
                                        else if (c->est && ack == c->snd_una && c->snd_nxt > c->snd_una && plen == 0) {
                                            if (++c->dup_acks >= 2) c->retransmit(phy, cyc);
                                        }
                                    }
                                    if (!c->est && (fl & 0x10)) { c->est = true; c->tx_base_seq = c->snd_nxt; }
                                    bool need_ack = false;
                                    if (plen > 0 && seq == c->rcv_nxt) {
                                        c->rx.insert(c->rx.end(), tx.data() + pay_off, tx.data() + pay_off + plen);
                                        c->rcv_nxt += static_cast<uint32_t>(plen);
                                        need_ack = true;
                                        std::string rq(c->rx.begin(), c->rx.end());
                                        if (c->tx.empty() && rq.find("\r\n\r\n") != std::string::npos) {
                                            std::string hdr = "HTTP/1.0 200 OK\r\nContent-Type: " + cur_ctype +
                                                              "\r\nContent-Length: " + std::to_string(cur_stream_payload.size()) + "\r\n\r\n";
                                            c->tx.insert(c->tx.end(), hdr.begin(), hdr.end());
                                            c->tx.insert(c->tx.end(), cur_stream_payload.begin(), cur_stream_payload.end());
                                            c->close_pending = true;
                                        }
                                    }
                                    (void)c->flush_tx(phy, c->close_pending, cyc);
                                    if (fl & 0x01) {
                                        c->rcv_nxt++; c->peer_fin = true; c->active = false;
                                        phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                    } else if (need_ack) {
                                        phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                    }
                                }
                            } else if (http_cli.active && sp == 80 && dp == http_cli.sport) {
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
        if (cyc % 1000 == 0 && srv_http.active && srv_http.est && (cyc - srv_http.last_tx_cyc) > 150000)
            srv_http.retransmit(phy, cyc);

        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.199") != std::string::npos) {
            std::printf("\n[TB_M11] DHCP OK @ cyc=%llu -> upload icecast\n", (unsigned long long)cyc);
            st = S_UP_ICE;
            send_http("POST /api/modules/upload?name=icecast.pmod HTTP/1.0\r\nContent-Length: " +
                      std::to_string(ice_pmod.size()) + "\r\n\r\n", &ice_pmod);
        } else if (st == S_UP_ICE && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "ice upload fail: %s\n", rb.c_str()); return 1; }
            std::printf("[TB_M11] upload maxmod @ cyc=%llu\n", (unsigned long long)cyc);
            st = S_UP_MAXMOD;
            send_http("POST /api/modules/upload?name=maxmod.pmod HTTP/1.0\r\nContent-Length: " +
                      std::to_string(maxmod_pmod.size()) + "\r\n\r\n", &maxmod_pmod);
        } else if (st == S_UP_MAXMOD && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "maxmod upload fail: %s\n", rb.c_str()); return 1; }
            std::printf("[TB_M11] GET /api/modules @ cyc=%llu\n", (unsigned long long)cyc);
            st = S_GET_MODS;
            send_http("GET /api/modules HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_MODS && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"name\":\"maxmod\"") == std::string::npos ||
                rb.find("mod,xm,s3m,it,mas") == std::string::npos ||
                rb.find("\"mod\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET /api/modules: %s\n", rb.c_str());
                return 1;
            }
            std::printf("[TB_M11] /api/modules OK @ cyc=%llu -> stream MOD\n", (unsigned long long)cyc);
            mods_ok = true;
            cur_stream_payload = mod_bytes;
            cur_ctype = "audio/mod";
            capture_active_mod = true;
            srv_http.active = false;
            audio_lr.clear();
            rec_audio = false;
            st = S_START_MOD;
            std::string jb = "{\"url\":\"http://192.0.2.1:8000/track.mod\"}";
            send_http("POST /api/stream/http HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_START_MOD && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "start mod fail: %s\n", rb.c_str()); return 1; }
            std::printf("[TB_M11] MOD stream started @ cyc=%llu\n", (unsigned long long)cyc);
            audio_lr.clear();
            rec_audio = true;
            st = S_WAIT_MOD;
        } else if (st == S_WAIT_MOD && audio_lr.size() >= 2400u) {
            rec_audio = false;
            mod_lr = std::move(audio_lr);
            audio_lr.clear();
            write_wav("build/m11_mod.wav", 44100u, mod_lr);
            std::printf("[TB_M11] MOD 1200 frames captured @ cyc=%llu -> GET status\n", (unsigned long long)cyc);
            st = S_STATUS_MOD;
            send_http("GET /api/status HTTP/1.0\r\n\r\n");
        } else if (st == S_STATUS_MOD && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"codec\":\"maxmod\"") == std::string::npos ||
                rb.find("Sim Test MOD [MOD]") == std::string::npos ||
                rb.find("\"rate\":44100") == std::string::npos ||
                rb.find("\"underruns\":0") == std::string::npos) {
                std::fprintf(stderr, "FAIL MOD status: %s\n", rb.c_str());
                return 1;
            }
            std::printf("[TB_M11] MOD status OK @ cyc=%llu -> stream XM\n", (unsigned long long)cyc);
            mod_status_ok = true;
            cur_stream_payload = xm_bytes;
            cur_ctype = "audio/xm";
            capture_active_mod = false;
            srv_http.active = false;
            audio_lr.clear();
            rec_audio = false;
            st = S_START_XM;
            std::string jb = "{\"url\":\"http://192.0.2.1:8000/track.xm\"}";
            send_http("POST /api/stream/http HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_START_XM && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "start xm fail: %s\n", rb.c_str()); return 1; }
            std::printf("[TB_M11] XM stream started @ cyc=%llu\n", (unsigned long long)cyc);
            audio_lr.clear();
            rec_audio = true;
            st = S_WAIT_XM;
        } else if (st == S_WAIT_XM && audio_lr.size() >= 2000u) {
            rec_audio = false;
            xm_lr = std::move(audio_lr);
            audio_lr.clear();
            write_wav("build/m11_xm.wav", 44100u, xm_lr);
            st = S_STATUS_XM;
            send_http("GET /api/status HTTP/1.0\r\n\r\n");
        } else if (st == S_STATUS_XM && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"codec\":\"maxmod\"") == std::string::npos ||
                rb.find("Sim Test XM [XM]") == std::string::npos ||
                rb.find("\"underruns\":0") == std::string::npos) {
                std::fprintf(stderr, "FAIL XM status: %s\n", rb.c_str());
                return 1;
            }
            xm_status_ok = true;
            st = S_UNLOAD_MM;
            std::string jb = "{\"name\":\"maxmod.pmod\"}";
            send_http("POST /api/modules/unload HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_UNLOAD_MM && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "unload fail: %s\n", rb.c_str()); return 1; }
            st = S_STATUS_IDLE;
            send_http("GET /api/status HTTP/1.0\r\n\r\n");
        } else if (st == S_STATUS_IDLE && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"state\":\"idle\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL status after unload: %s\n", rb.c_str());
                return 1;
            }
            unload_ok = true;
            st = S_DONE;
        }
    }

    delete top;

    if (st != S_DONE || !mods_ok || !mod_status_ok || !xm_status_ok || !unload_ok) {
        std::fprintf(stderr, "FAIL M11 Verilator st=%d mods=%d mod=%d xm=%d unload=%d\n",
                     (int)st, mods_ok, mod_status_ok, xm_status_ok, unload_ok);
        return 1;
    }

    check_wav_stats("MOD", mod_lr, 1000u);
    check_wav_stats("XM",  xm_lr,  800u);

    /* Extract MAXMOD CPU=XX.X% measurements from UART */
    std::vector<double> cpu_pcts;
    size_t spos = 0;
    while ((spos = uart_log.find("MAXMOD CPU=", spos)) != std::string::npos) {
        spos += 11;
        double v = std::atof(uart_log.c_str() + spos);
        cpu_pcts.push_back(v);
    }
    if (cpu_pcts.size() < 2u) {
        std::fprintf(stderr, "FAIL: missing MAXMOD CPU telemetry (%zu entries)\n", cpu_pcts.size());
        return 1;
    }
    std::printf("[TB_M11] mods=%d mod_ok=%d xm_ok=%d unload=%d cpu_mod=%.1f%% cpu_xm=%.1f%%\n",
                mods_ok, mod_status_ok, xm_status_ok, unload_ok, cpu_pcts[0], cpu_pcts[1]);
    if (cpu_pcts[0] >= 75.0 || cpu_pcts[1] >= 75.0) {
        std::fprintf(stderr, "FAIL: CPU utilization >= 75%% (%.1f%%, %.1f%%)\n", cpu_pcts[0], cpu_pcts[1]);
        return 1;
    }
    std::printf("ALL VERILATOR M11 MAXMOD TRACKER CHECKS PASSED\n");
    return 0;
}
