// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Milestone 19 Testbench:
// PTCF PTX8 OTA Persistence + TLS 1.3 manifest.json Fetch + SHA-256 Verified Staging (/updates)
// + In-Place .pmod Update + PTFW Flash Commit & Reboot Trigger

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>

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
static inline void wr16le(uint8_t *p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static inline void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = v >> 24;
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

static std::string sha256_hex(const std::vector<uint8_t> &buf)
{
    uint8_t dig[SHA256_DIGEST_LENGTH];
    SHA256(buf.data(), buf.size(), dig);
    static const char hx[] = "0123456789abcdef";
    std::string out(64, '0');
    for (size_t i = 0; i < 32; i++) {
        out[i * 2]     = hx[(dig[i] >> 4) & 0xFu];
        out[i * 2 + 1] = hx[dig[i] & 0xFu];
    }
    return out;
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
static const uint8_t  TARGET_MAC[6] = {0x00, 0x1C, 0x02, 0xBE, 0xEF, 0x99};
static const uint32_t HOST_IP       = 0xC0000201u;
static const uint32_t TARGET_IP     = 0xC00002C7u;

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

static std::string decode_dns_qname(const uint8_t *dns, size_t len, size_t &qend)
{
    std::string out;
    size_t o = 12;
    while (o < len) {
        uint8_t l = dns[o++];
        if (l == 0) break;
        if (o + l > len) { qend = len; return ""; }
        if (!out.empty()) out.push_back('.');
        out.append(reinterpret_cast<const char *>(dns + o), l);
        o += l;
    }
    qend = o + 4;
    return out;
}

static std::vector<uint8_t> make_dns_reply(const uint8_t *q, size_t qlen, size_t qend, uint32_t ans_ip)
{
    std::vector<uint8_t> r(qend + 16, 0);
    std::memcpy(r.data(), q, qend);
    wr16be(&r[2], 0x8180u);
    wr16be(&r[6], 1u);
    size_t o = qend;
    wr16be(&r[o], 0xC00Cu); o += 2;
    wr16be(&r[o], 1u);      o += 2;
    wr16be(&r[o], 1u);      o += 2;
    wr32be(&r[o], 60u);     o += 4;
    wr16be(&r[o], 4u);      o += 2;
    wr32be(&r[o], ans_ip);  o += 4;
    (void)qlen;
    return r;
}

static inline void set_phase_clocks(Vsoc_sim_top *top, uint32_t p)
{
    uint32_t q = p & 3u;
    int c25 = (p >= 1u && p <= 4u) ? 1 : 0;
    top->clk_100 = (p & 1u) ? 1 : 0;
    top->clk_50  = (q == 1u || q == 2u) ? 1 : 0;
    top->clk_25  = c25;
    top->eth_rxc = (p >= 4u) ? 1 : 0;
    top->eth_txc = (p >= 4u) ? 1 : 0;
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
    uint32_t snd_una = 0x500000u, snd_nxt = 0x500000u, tx_base_seq = 0x500001u, rcv_nxt = 0;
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

    void retransmit(VirtualPhy &phy, uint64_t cyc) {
        if (!est || snd_una == snd_nxt) return;
        snd_nxt = snd_una;
        tx_off = static_cast<size_t>(snd_una - tx_base_seq);
        dup_acks = 0;
        (void)flush_tx(phy, close_pending, cyc);
    }
};

struct VirtualUsb2513 {
    bool attached = true;
    void step(Vsoc_sim_top *) {}
};

struct VirtualUsbBus {
    std::vector<uint8_t> disk;
    uint8_t hub_addr = 0, msc_addr = 0, hid_addr = 0;
    uint32_t port_status[4]{};
    int bot_stage = 0; /* 0=idle, 1=data-in, 2=csw, 3=data-out (WRITE10) */
    uint32_t cbw_tag = 0;
    uint8_t scsi_cmd = 0;
    uint32_t scsi_xfer_lba = 0, scsi_xfer_cnt = 0;
    size_t write_off = 0, write_rem = 0;
    std::vector<uint8_t> bot_buf;

    bool load_disk(const char *path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        disk.assign((std::istreambuf_iterator<char>(f)), {});
        port_status[1] = 0x00010501u;
        port_status[2] = 0x00010101u;
        port_status[3] = 0x00000100u;
        return !disk.empty();
    }

    int handle_setup(uint8_t addr, const uint8_t *s, std::vector<uint8_t> &reply, bool &dir_in) {
        uint8_t bm = s[0], req = s[1];
        uint16_t wv = s[2] | ((uint16_t)s[3] << 8);
        uint16_t wi = s[4] | ((uint16_t)s[5] << 8);
        uint16_t wl = s[6] | ((uint16_t)s[7] << 8);
        dir_in = (bm & 0x80) != 0;
        reply.clear();

        if (bm == 0x00 && req == 0x05) {
            uint8_t na = s[2];
            if (hub_addr == 0) hub_addr = na;
            else if (msc_addr == 0 && (port_status[1] & 2)) msc_addr = na;
            else if (hid_addr == 0 && (port_status[2] & 2)) hid_addr = na;
            return 0;
        }
        if ((bm == 0x00 && req == 0x09) || bm == 0x21 || (bm == 0x02 && req == 0x01)) return 0;

        if (bm == 0x80 && req == 0x06) {
            uint8_t dt = wv >> 8;
            if (dt == 1) {
                reply.assign(18, 0);
                reply[0] = 18; reply[1] = 1; reply[2] = 0x00; reply[3] = 0x02;
                if (addr == 0 ? (hub_addr == 0) : (addr == hub_addr)) {
                    reply[4] = 0x09; reply[7] = 64; wr16le(&reply[8], 0x0424); wr16le(&reply[10], 0x2513);
                } else if (addr == 0 ? (msc_addr == 0 && (port_status[1] & 2)) : (addr == msc_addr)) {
                    reply[7] = 64; wr16le(&reply[8], 0x5054); wr16le(&reply[10], 0x0001);
                } else {
                    reply[7] = 8; wr16le(&reply[8], 0x5054); wr16le(&reply[10], 0x0002);
                }
                reply[17] = 1;
            } else if (dt == 2) {
                if (addr == hub_addr) {
                    reply = {9,2, 25,0, 1,1,0,0xE0,50, 9,4,0,0,1, 0x09,0,0,0, 7,5,0x81,0x03, 1,0, 12};
                } else if (addr == msc_addr) {
                    reply = {9,2, 32,0, 1,1,0,0x80,50,
                             9,4,0,0,2, 0x08,0x06,0x50,0,
                             7,5,0x81,0x02, 0x00,0x02, 0,
                             7,5,0x02,0x02, 0x00,0x02, 0};
                } else {
                    reply = {9,2, 34,0, 1,1,0,0xA0,50,
                             9,4,0,0,1, 0x03,0x01,0x01,0,
                             9,0x21,0x11,0x01,0,1,0x22,63,0,
                             7,5,0x81,0x03, 8,0, 10};
                }
            }
            if (reply.size() > wl) reply.resize(wl);
            return 0;
        }
        if (bm == 0xA0 && req == 0x06 && wv == 0x2900) {
            reply = {9, 0x29, 3, 0,0, 5, 0, 0, 0xFF};
            if (reply.size() > wl) reply.resize(wl);
            return 0;
        }
        if (bm == 0xA3 && req == 0x00 && wi >= 1 && wi <= 3) {
            reply.resize(4); wr32le(reply.data(), port_status[wi]); return 0;
        }
        if (bm == 0x23 && wi >= 1 && wi <= 3) {
            if (req == 0x03 && wv == 4 && (port_status[wi] & 1)) port_status[wi] |= (1u << 1) | (1u << 20);
            else if (req == 0x01 && wv == 20) port_status[wi] &= ~(1u << 20);
            else if (req == 0x01 && wv == 16) port_status[wi] &= ~(1u << 16);
            return 0;
        }
        return -1;
    }

    int handle_bulk_out(const uint8_t *buf, uint16_t len) {
        if (bot_stage == 3) {
            size_t take = std::min<size_t>(len, write_rem);
            if (write_off + take <= disk.size())
                std::memcpy(disk.data() + write_off, buf, take);
            write_off += take;
            write_rem -= take;
            if (write_rem == 0) bot_stage = 2;
            return (int)len;
        }
        if (len == 31 && rd32le(buf) == 0x43425355u) {
            cbw_tag = rd32le(buf + 4);
            scsi_cmd = buf[15];
            bot_buf.clear();
            if (scsi_cmd == 0x12) {
                bot_buf.assign(36, 0);
                std::memcpy(&bot_buf[8],  "PANOTUNE", 8);
                std::memcpy(&bot_buf[16], "VIRTUAL USB DISK", 16);
                bot_stage = 1;
            } else if (scsi_cmd == 0x00) {
                bot_stage = 2;
            } else if (scsi_cmd == 0x25) {
                bot_buf.resize(8, 0);
                uint32_t last_lba = (uint32_t)(disk.size() / 512) - 1u;
                bot_buf[0] = last_lba >> 24; bot_buf[1] = (last_lba >> 16) & 0xFF;
                bot_buf[2] = (last_lba >> 8) & 0xFF; bot_buf[3] = last_lba & 0xFF;
                bot_buf[6] = 0x02; bot_buf[7] = 0x00;
                bot_stage = 1;
            } else if (scsi_cmd == 0x28) {
                scsi_xfer_lba = rd32be(buf + 17);
                scsi_xfer_cnt = ((uint16_t)buf[22] << 8) | buf[23];
                size_t off = (size_t)scsi_xfer_lba * 512u;
                size_t bytes = (size_t)scsi_xfer_cnt * 512u;
                if (off + bytes <= disk.size())
                    bot_buf.assign(disk.begin() + off, disk.begin() + off + bytes);
                else
                    bot_buf.assign(bytes, 0);
                bot_stage = 1;
            } else if (scsi_cmd == 0x2A) {
                scsi_xfer_lba = rd32be(buf + 17);
                scsi_xfer_cnt = ((uint16_t)buf[22] << 8) | buf[23];
                write_off = (size_t)scsi_xfer_lba * 512u;
                write_rem = (size_t)scsi_xfer_cnt * 512u;
                bot_stage = (write_rem > 0) ? 3 : 2;
            }
        }
        return (int)len;
    }

    int handle_bulk_in(uint8_t *dst, uint16_t len) {
        if (bot_stage == 1) {
            uint16_t take = (bot_buf.size() < len) ? (uint16_t)bot_buf.size() : len;
            std::memcpy(dst, bot_buf.data(), take);
            bot_buf.erase(bot_buf.begin(), bot_buf.begin() + take);
            if (bot_buf.empty()) bot_stage = 2;
            return (int)take;
        }
        if (bot_stage == 2 && len >= 13) {
            std::memset(dst, 0, 13);
            wr32le(dst + 0, 0x53425355u);
            wr32le(dst + 4, cbw_tag);
            bot_stage = 0;
            return 13;
        }
        return 0;
    }
};

struct VirtualIsp1761 {
    uint8_t sram[65536]{};
    uint32_t hw_mode_ctrl = 0x0100, scratch = 0, port1_ctrl = 0, usbcmd = 0, configflag = 0, portsc1 = 0;
    uint32_t atl_skip = 0xFFFFFFFFu, atl_done = 0, int_skip = 0xFFFFFFFFu, int_done = 0, buf_status = 0, memory_reg = 0;
    int prev_wr_n = 1;
    std::vector<uint8_t> ctrl_reply;
    bool ctrl_dir_in = false;

    uint32_t sram_rd32(uint16_t off) const { return rd32le(&sram[off]); }
    void sram_wr32(uint16_t off, uint32_t v) { wr32le(&sram[off], v); }

    uint16_t rd_reg16(uint16_t a16, const VirtualUsb2513 &hub) const {
        uint16_t word_off = (hw_mode_ctrl & 0x100u) ? (a16 & ~3u) : a16;
        uint32_t w = 0;
        switch (word_off & ~3u) {
            case 0x0020: w = usbcmd; break;
            case 0x0060: w = configflag; break;
            case 0x0064: w = portsc1 | (hub.attached ? 1u : 0u); break;
            case 0x0140: w = int_done; break;
            case 0x0144: w = int_skip; break;
            case 0x0150: w = atl_done; break;
            case 0x0154: w = atl_skip; break;
            case 0x0300: w = hw_mode_ctrl; break;
            case 0x0304: w = 0x00011761u; break;
            case 0x0308: w = scratch; break;
            case 0x0334: w = buf_status; break;
            case 0x033C: w = memory_reg; break;
            case 0x0374: w = port1_ctrl; break;
            default:     w = sram_rd32(word_off & ~3u); break;
        }
        return (word_off & 2u) ? (uint16_t)(w >> 16) : (uint16_t)(w & 0xFFFFu);
    }

    void wr_reg16(uint16_t a16, uint16_t val, const VirtualUsb2513 &hub) {
        bool hi = (a16 & 2u) != 0;
        switch (a16 & ~3u) {
            case 0x0020:
                if (!hi) usbcmd = (usbcmd & 0xFFFF0000u) | (val & ~2u);
                else     usbcmd = (usbcmd & 0x0000FFFFu) | ((uint32_t)val << 16);
                break;
            case 0x0060: if (!hi) configflag = val; break;
            case 0x0064:
                if (!hi) {
                    uint32_t prev = portsc1; portsc1 = val;
                    if ((prev & (1u << 8)) && !(val & (1u << 8)) && hub.attached && (port1_ctrl & 0x1E) == 0x1E)
                        portsc1 |= (1u << 2) | (1u << 0);
                    else if (!(val & (1u << 8)) && (prev & (1u << 2)))
                        portsc1 |= (1u << 2);
                }
                break;
            case 0x0144:
                if (!hi) int_skip = (int_skip & 0xFFFF0000u) | val;
                else     int_skip = (int_skip & 0x0000FFFFu) | ((uint32_t)val << 16);
                break;
            case 0x0154:
                if (!hi) atl_skip = (atl_skip & 0xFFFF0000u) | val;
                else     atl_skip = (atl_skip & 0x0000FFFFu) | ((uint32_t)val << 16);
                break;
            case 0x0300:
                if (!hi) hw_mode_ctrl = (hw_mode_ctrl & 0xFFFF0000u) | val;
                else     hw_mode_ctrl = (hw_mode_ctrl & 0x0000FFFFu) | ((uint32_t)val << 16);
                break;
            case 0x0308:
                if (!hi) scratch = (scratch & 0xFFFF0000u) | val;
                else     scratch = (scratch & 0x0000FFFFu) | ((uint32_t)val << 16);
                break;
            case 0x030C:
                if (!hi && (val & 1u)) {
                    hw_mode_ctrl = 0x0100; port1_ctrl = 0; portsc1 = 0;
                    atl_skip = 0xFFFFFFFFu; int_skip = 0xFFFFFFFFu; buf_status = 0;
                }
                break;
            case 0x0334: if (!hi) buf_status = val; break;
            case 0x033C:
                if (!hi) memory_reg = (memory_reg & 0xFFFF0000u) | val;
                else     memory_reg = (memory_reg & 0x0000FFFFu) | ((uint32_t)val << 16);
                break;
            case 0x0374:
                if (!hi) port1_ctrl |= val;
                else     port1_ctrl &= ~((uint32_t)val);
                break;
            default:
                if (a16 >= 0x0400) {
                    sram[a16] = val & 0xFF; sram[a16 + 1] = val >> 8;
                    if (a16 == 0x0C00 && (val & 1u)) atl_done &= ~1u;
                    if (a16 == 0x0800 && (val & 1u)) int_done &= ~1u;
                }
                break;
        }
    }

    void step(Vsoc_sim_top *top, const VirtualUsb2513 &hub, VirtualUsbBus &bus) {
        if (!top->usb_rst_n) {
            hw_mode_ctrl = 0x0100; scratch = 0; port1_ctrl = 0;
            usbcmd = 0; portsc1 = 0; buf_status = 0; atl_done = 0; int_done = 0;
            top->usb_d_drv_en = 0; prev_wr_n = 1;
            return;
        }
        uint16_t a16 = (uint16_t)(top->usb_a << 1);
        if (!top->usb_cs_n && !prev_wr_n && top->usb_wr_n)
            wr_reg16(a16, top->usb_d_obs & 0xFFFF, hub);
        prev_wr_n = top->usb_wr_n;

        if (!top->usb_cs_n && !top->usb_rd_n) {
            top->usb_d_drv_en = 1; top->usb_d_drv_val = rd_reg16(a16, hub);
        } else {
            top->usb_d_drv_en = 0; top->usb_d_drv_val = 0xFFFF;
        }

        if ((buf_status & 1u) && !(atl_skip & 1u)) {
            uint32_t dw0 = sram_rd32(0x0C00);
            uint32_t dw1 = sram_rd32(0x0C04);
            uint32_t dw2 = sram_rd32(0x0C08);
            uint32_t dw3 = sram_rd32(0x0C0C);
            if ((dw0 & 1u) && (dw3 & 0x80000000u)) {
                uint16_t len  = (uint16_t)((dw0 >> 3) & 0x7FFFu);
                uint8_t  addr = (uint8_t)((dw1 >> 3) & 0x7Fu);
                uint8_t  tok  = (uint8_t)((dw1 >> 10) & 3u);
                uint8_t  ept  = (uint8_t)((dw1 >> 12) & 3u);
                uint16_t dsa  = (uint16_t)((dw2 >> 8) & 0xFFFFu);
                uint16_t poff = (uint16_t)(0x0400u + (dsa << 3));
                uint8_t  dt   = (uint8_t)((dw3 >> 25) & 1u);
                int xferred   = 0;

                if (ept == 0) {
                    if (tok == 2) { bus.handle_setup(addr, &sram[poff], ctrl_reply, ctrl_dir_in); xferred = len; }
                    else if (tok == 1) {
                        xferred = (int)((ctrl_reply.size() < len) ? ctrl_reply.size() : len);
                        if (xferred > 0) std::memcpy(&sram[poff], ctrl_reply.data(), xferred);
                    } else xferred = len;
                } else if (ept == 2) {
                    if (tok == 0) xferred = bus.handle_bulk_out(&sram[poff], len);
                    else          xferred = bus.handle_bulk_in(&sram[poff], len);
                }

                dt ^= 1u;
                dw3 = (dw3 & ~0x80007FFFu & ~(1u << 25)) | ((uint32_t)dt << 25) | ((uint32_t)xferred & 0x7FFFu);
                sram_wr32(0x0C0C, dw3);
                sram_wr32(0x0C00, dw0 & ~1u);
                atl_done |= 1u;
                buf_status &= ~1u;
            }
        }
    }
};

struct OtaTlsServer {
    HostTcpConn tcp;
    SSL *ssl = nullptr;
    BIO *ext_bio = nullptr;
    std::string plain_rx;
    std::vector<uint8_t> plain_tx;
    size_t plain_off = 0;
    bool req_parsed = false, close_after = false, shutdown_sent = false;
    uint32_t tls_conns = 0;

    std::vector<uint8_t> manifest_buf;
    std::vector<uint8_t> ptfw_buf;
    std::vector<uint8_t> pmod_buf;

    void reset_ssl(SSL_CTX *ctx) {
        if (ssl) { SSL_free(ssl); ssl = nullptr; }
        if (ext_bio) { BIO_free(ext_bio); ext_bio = nullptr; }
        plain_rx.clear(); plain_tx.clear(); plain_off = 0;
        req_parsed = false; close_after = false; shutdown_sent = false;
        ssl = SSL_new(ctx);
        BIO *int_bio = nullptr;
        BIO_new_bio_pair(&int_bio, 32768, &ext_bio, 32768);
        SSL_set_bio(ssl, int_bio, int_bio);
        SSL_set_accept_state(ssl);
        tls_conns++;
    }

    void close_ssl() {
        if (ssl) { SSL_free(ssl); ssl = nullptr; }
        if (ext_bio) { BIO_free(ext_bio); ext_bio = nullptr; }
    }

    void pump(VirtualPhy &phy, uint64_t cyc) {
        if (!tcp.active || !ssl || !ext_bio) return;
        if (!tcp.rx.empty()) {
            int w = BIO_write(ext_bio, tcp.rx.data(), static_cast<int>(tcp.rx.size()));
            if (w > 0) tcp.rx.erase(tcp.rx.begin(), tcp.rx.begin() + w);
        }
        if (!SSL_is_init_finished(ssl)) {
            int hrc = SSL_do_handshake(ssl);
            if (hrc <= 0) {
                int err = SSL_get_error(ssl, hrc);
                if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE)
                    ERR_print_errors_fp(stderr);
            }
        } else {
            char tmp[1024];
            for (;;) {
                int r = SSL_read(ssl, tmp, sizeof(tmp));
                if (r > 0) plain_rx.append(tmp, tmp + r);
                else break;
            }
            if (!req_parsed && plain_rx.find("\r\n\r\n") != std::string::npos) {
                req_parsed = true;
                const std::vector<uint8_t> *body = &manifest_buf;
                const char *ctype = "application/json";
                const char *tag = "/manifest.json";
                if (plain_rx.find("GET /net_app.ptfw") != std::string::npos) {
                    body = &ptfw_buf; ctype = "application/octet-stream"; tag = "/net_app.ptfw";
                } else if (plain_rx.find("GET /icecast.pmod") != std::string::npos) {
                    body = &pmod_buf; ctype = "application/octet-stream"; tag = "/icecast.pmod";
                }
                std::printf("[TB_M19] TLS serve %s (%zu B) cyc=%llu\n", tag, body->size(), (unsigned long long)cyc);
                std::fflush(stdout);
                std::string hdr = std::string("HTTP/1.0 200 OK\r\nContent-Type: ") + ctype +
                                  "\r\nContent-Length: " + std::to_string(body->size()) + "\r\n\r\n";
                plain_tx.insert(plain_tx.end(), hdr.begin(), hdr.end());
                plain_tx.insert(plain_tx.end(), body->begin(), body->end());
                close_after = true;
            }
            while (plain_off < plain_tx.size()) {
                int chunk = static_cast<int>(std::min<size_t>(4096u, plain_tx.size() - plain_off));
                int w = SSL_write(ssl, plain_tx.data() + plain_off, chunk);
                if (w > 0) plain_off += static_cast<size_t>(w);
                else break;
            }
            if (close_after && plain_off == plain_tx.size() && !shutdown_sent) {
                (void)SSL_shutdown(ssl);
                shutdown_sent = true;
            }
        }
        uint8_t ctmp[4096];
        for (;;) {
            int r = BIO_read(ext_bio, ctmp, sizeof(ctmp));
            if (r > 0) tcp.tx.insert(tcp.tx.end(), ctmp, ctmp + r);
            else break;
        }
        bool ready_close = close_after && shutdown_sent && (plain_off == plain_tx.size()) &&
                           (BIO_ctrl_pending(ext_bio) == 0);
        (void)tcp.flush_tx(phy, ready_close, cyc);
    }
};

static std::vector<uint8_t> load_file(const char *path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
}

static std::vector<uint8_t> build_compact_ptfw(uint32_t payload_len)
{
    std::vector<uint8_t> b(32u + payload_len, 0);
    for (uint32_t i = 0; i < payload_len; i++)
        b[32u + i] = static_cast<uint8_t>((i * 29u + 7u) & 0xFFu);
    uint32_t pcrc = crc32_ieee(b.data() + 32u, payload_len);
    wr32le(&b[0], 0x57465450u);  /* PTFW */
    wr32le(&b[4], 1u);           /* version 1 */
    wr32le(&b[8], 0u);           /* flags uncompressed */
    wr32le(&b[12], 0x40000000u); /* load_addr */
    wr32le(&b[16], 0x40000000u); /* entry_addr */
    wr32le(&b[20], payload_len);
    wr32le(&b[24], payload_len);
    wr32le(&b[28], pcrc);        /* wait: header field order: let's check panotune_regs.h! */
    return b;
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);

    VirtualUsbBus usb_bus;
    if (!usb_bus.load_disk("build/test_usb_m19.img")) {
        std::fprintf(stderr, "ERROR: cannot load build/test_usb_m19.img\n");
        return 1;
    }

    SSL_CTX *sctx = SSL_CTX_new(TLS_server_method());
    if (!sctx ||
        SSL_CTX_set_min_proto_version(sctx, TLS1_3_VERSION) != 1 ||
        SSL_CTX_set_max_proto_version(sctx, TLS1_3_VERSION) != 1 ||
        SSL_CTX_set_ciphersuites(sctx, "TLS_AES_128_GCM_SHA256") != 1 ||
        SSL_CTX_use_certificate_file(sctx, "build/m18_certs/srv.pem", SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(sctx, "build/m18_certs/srv.key", SSL_FILETYPE_PEM) != 1) {
        std::fprintf(stderr, "ERROR: failed loading TLS context\n");
        if (sctx) SSL_CTX_free(sctx);
        return 1;
    }

    /* Prepare real icecast.pmod + compact valid PTFW for OTA manifest */
    OtaTlsServer srv_tls;
    srv_tls.pmod_buf = load_file("build/icecast.pmod");
    if (srv_tls.pmod_buf.empty()) {
        std::fprintf(stderr, "ERROR: build/icecast.pmod missing\n");
        SSL_CTX_free(sctx);
        return 1;
    }
    /* Flip benign trailing byte in icecast.pmod (or wrap real pmod? No! Re-use exact valid pmod OR wait!) */
    /*Wait: if build/icecast.pmod ALREADY equals /pmods/icecast.pmod on test_usb_m19.img, append nothing OR check net_app.ptfw only!*/
    /* Even better: load compact valid PTFW using panotune_regs.h ptfw_header_t layout via explicit struct offsets */
    (void)build_compact_ptfw;
    {
        uint32_t plen = 4096u;
        srv_tls.ptfw_buf.assign(32u + plen, 0);
        for (uint32_t i = 0; i < plen; i++)
            srv_tls.ptfw_buf[32u + i] = static_cast<uint8_t>((i * 41u + 3u) & 0xFFu);
        uint32_t pcrc = crc32_ieee(srv_tls.ptfw_buf.data() + 32u, plen);
        wr32le(&srv_tls.ptfw_buf[0], 0x57465450u);  /* magic */
        wr16le(&srv_tls.ptfw_buf[4], 1u);           /* version */
        wr16le(&srv_tls.ptfw_buf[6], 0u);           /* flags */
        wr32le(&srv_tls.ptfw_buf[8], plen);         /* comp_size */
        wr32le(&srv_tls.ptfw_buf[12], plen);        /* uncomp_size */
        wr32le(&srv_tls.ptfw_buf[16], 0x40000000u); /* load_addr */
        wr32le(&srv_tls.ptfw_buf[20], 0x40000000u); /* entry_addr */
        wr32le(&srv_tls.ptfw_buf[24], pcrc);        /* payload_crc32 */
        uint32_t hcrc = crc32_ieee(srv_tls.ptfw_buf.data(), 28u);
        wr32le(&srv_tls.ptfw_buf[28], hcrc);        /* header_crc32 */
    }
    std::string fw_sha = sha256_hex(srv_tls.ptfw_buf);
    std::string pmod_sha = sha256_hex(srv_tls.pmod_buf);
    std::string man_s = std::string("{") +
        "\"schema_version\":1,\"target\":\"panologic-g1\",\"version\":\"99.0.0\",\"git_rev\":\"feedbeef\",\"dirty\":false," +
        "\"gateware\":{\"filename\":\"gateware.bin\",\"size\":0,\"crc32\":\"00000000\",\"sha256\":\"\",\"url\":\"https://radio.panotune.test/gateware.bin\"}," +
        "\"firmware\":{\"filename\":\"net_app.ptfw\",\"size\":" + std::to_string(srv_tls.ptfw_buf.size()) +
        ",\"crc32\":\"00000000\",\"sha256\":\"" + fw_sha + "\",\"url\":\"https://radio.panotune.test/net_app.ptfw\"}," +
        "\"pmods\":[{\"name\":\"rtp_udp\",\"filename\":\"rtp_udp.pmod\",\"size\":" + std::to_string(srv_tls.pmod_buf.size()) +
        ",\"crc32\":\"00000000\",\"sha256\":\"" + pmod_sha + "\",\"url\":\"https://radio.panotune.test/icecast.pmod\"}]}";
    srv_tls.manifest_buf.assign(man_s.begin(), man_s.end());

    auto *top = new Vsoc_sim_top;
    VirtualPhy phy;
    VirtualUsb2513 hub2513;
    VirtualIsp1761 isp1761;
    HostTcpConn http_cli;
    uint16_t cli_port = 58400;

    set_phase_clocks(top, 0u);
    top->rst_n = 0; top->button = 0;
    top->eth_int_n = 1; top->eth_link = 1;
    top->eth_rxer = 0; top->eth_col = 0; top->eth_crs = 0;
    top->eth_mdio_drv_en = 0; top->eth_mdio_drv_val = 1;
    top->usb_irq = 1; top->uhub_hs_ind = 0; top->usb_d_drv_en = 0; top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0; top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0; top->audio_scl_drv_low = 0; top->audio_sda_drv_low = 0;
    top->vga_scl_drv_low = 0; top->vga_sda_drv_low = 0;

    const int BIT_CLKS = 217;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;

    enum Stage {
        S_DHCP = 0,
        S_GET_OTA_INIT,
        S_POST_OTA_CFG,
        S_GET_OTA_PERSIST,
        S_OTA_CHECK,
        S_OTA_DOWNLOAD,
        S_OTA_APPLY,
        S_WAIT_REBOOT_LOG,
        S_DONE
    };
    Stage st = S_DHCP;
    uint64_t wait_start_cyc = 0;

    uint64_t cur_cyc = 0;
    auto send_http = [&](const std::string &req_s) {
        std::vector<uint8_t> req(req_s.begin(), req_s.end());
        http_cli.start_client(phy, cli_port++, 80, std::move(req), cur_cyc);
    };

    const uint64_t MAX_CYC = 400000000ULL;
    for (uint64_t cyc = 0; cyc < MAX_CYC && st != S_DONE; cyc++) {
        cur_cyc = cyc;
        if (cyc == 20) top->rst_n = 1;
        for (uint32_t p = 0u; p < 8u; p++) {
            set_phase_clocks(top, p);
            top->eval();

            if (p == 2u) {
                hub2513.step(top);
                isp1761.step(top, hub2513, usb_bus);
            }

            if (p == 1u && cyc > 10) {
                phy.step_mdio(top);
                std::vector<uint8_t> tx_f;
                if (phy.poll_tx_frame(top, tx_f) && tx_f.size() >= 34) {
                    uint16_t et = rd16be(&tx_f[12]);
                    if (et == 0x0806 && tx_f.size() >= 42 && rd16be(&tx_f[20]) == 1 && rd32be(&tx_f[38]) == HOST_IP) {
                        std::vector<uint8_t> arp(42, 0);
                        std::memcpy(&arp[0], &tx_f[6], 6); std::memcpy(&arp[6], HOST_MAC, 6);
                        wr16be(&arp[12], 0x0806); wr16be(&arp[14], 1); wr16be(&arp[16], 0x0800);
                        arp[18] = 6; arp[19] = 4; wr16be(&arp[20], 2);
                        std::memcpy(&arp[22], HOST_MAC, 6); wr32be(&arp[28], HOST_IP);
                        std::memcpy(&arp[32], &tx_f[22], 10);
                        phy.queue_frame(arp);
                    } else if (et == 0x0800 && tx_f[23] == 17 && tx_f.size() >= 42) {
                        uint16_t sp = rd16be(&tx_f[34]), dp = rd16be(&tx_f[36]);
                        if (sp == 68 && dp == 67 && tx_f.size() > 282) {
                            uint32_t xid = rd32be(&tx_f[46]);
                            uint8_t mt = 0;
                            for (size_t o = 282; o + 2 < tx_f.size();) {
                                uint8_t opt = tx_f[o++]; if (opt == 255) break; if (opt == 0) continue;
                                uint8_t ol = tx_f[o++]; if (opt == 53 && ol >= 1) mt = tx_f[o]; o += ol;
                            }
                            if (mt == 1) phy.queue_frame(make_dhcp_reply(2, xid));
                            else if (mt == 3) phy.queue_frame(make_dhcp_reply(5, xid));
                        } else if (dp == 53 && tx_f.size() > 42 + 12) {
                            const uint8_t *dns = tx_f.data() + 42;
                            size_t dlen = tx_f.size() - 42, qend = 0;
                            std::string qname = decode_dns_qname(dns, dlen, qend);
                            if (qname == "radio.panotune.test" && qend <= dlen)
                                phy.queue_frame(build_udp(TARGET_MAC, HOST_IP, TARGET_IP, 53, sp,
                                                          make_dns_reply(dns, dlen, qend, HOST_IP)));
                        }
                    } else if (et == 0x0800 && tx_f[23] == 6 && tx_f.size() >= 54) {
                        uint16_t sp = rd16be(&tx_f[34]), dp = rd16be(&tx_f[36]);
                        uint32_t seq = rd32be(&tx_f[38]), ack = rd32be(&tx_f[42]);
                        uint8_t fl = tx_f[47];
                        size_t doff = ((tx_f[46] >> 4) & 0xF) * 4u;
                        const uint8_t *pay = tx_f.data() + 34 + doff;
                        size_t plen = rd16be(&tx_f[16]) - 20 - doff;

                        if (dp == 443) {
                            HostTcpConn *c = &srv_tls.tcp;
                            if (fl & 0x02) {
                                c->active = true; c->est = false; c->peer_fin = false;
                                c->peer_rst = false; c->sent_fin = false; c->close_pending = false;
                                c->sport = 443; c->dport = sp;
                                c->snd_una = 0x720000u + sp; c->snd_nxt = c->snd_una + 1;
                                c->tx_base_seq = c->snd_nxt; c->dup_acks = 0; c->last_tx_cyc = cyc;
                                c->rcv_nxt = seq + 1; c->rx.clear(); c->tx.clear(); c->tx_off = 0;
                                srv_tls.reset_ssl(sctx);
                                phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_una, c->rcv_nxt, 0x12, nullptr, 0));
                            } else if (c->active && c->dport == sp) {
                                if (fl & 0x04) {
                                    c->peer_rst = true; c->active = false;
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
                                        c->rx.insert(c->rx.end(), pay, pay + plen);
                                        c->rcv_nxt += static_cast<uint32_t>(plen);
                                        need_ack = true;
                                    }
                                    if (fl & 0x01) {
                                        c->rcv_nxt++; c->peer_fin = true; c->active = false;
                                        phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                    } else if (need_ack) {
                                        phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                    }
                                }
                            }
                        } else if (http_cli.active && sp == 80 && dp == http_cli.sport) {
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

        if (cyc % 200u == 0u)
            srv_tls.pump(phy, cyc);

        if (cyc % 1000u == 0u) {
            if (uart_log.find("NET_APP TRAP") != std::string::npos) {
                std::fprintf(stderr, "ERROR: NET_APP TRAP @ cyc=%llu st=%d\n", (unsigned long long)cyc, (int)st);
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
            if (http_cli.active && !http_cli.est && (cyc - http_cli.last_tx_cyc) > 1000000ULL) {
                http_cli.last_tx_cyc = cyc;
                phy.queue_frame(build_tcp(http_cli.sport, 80, http_cli.snd_una, 0, 0x02, nullptr, 0));
            }
            if (http_cli.active && http_cli.est && (cyc - http_cli.last_tx_cyc) > 1000000ULL)
                http_cli.retransmit(phy, cyc);
            if (srv_tls.tcp.active && srv_tls.tcp.est && (cyc - srv_tls.tcp.last_tx_cyc) > 1000000ULL)
                srv_tls.tcp.retransmit(phy, cyc);
        }

        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.199\n") != std::string::npos) {
            std::printf("[TB_M19] S_GET_OTA_INIT cyc=%llu\n", (unsigned long long)cyc);
            std::fflush(stdout);
            st = S_GET_OTA_INIT;
            send_http("GET /api/ota HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_OTA_INIT && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"mode\":\"disabled\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL initial GET /api/ota: %s\n", rb.c_str());
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
            st = S_POST_OTA_CFG;
            std::string jb = "{\"mode\":\"apply\",\"hour\":4,\"minute\":15,\"manifest_url\":\"https://radio.panotune.test/manifest.json\"}";
            send_http("POST /api/ota HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_POST_OTA_CFG && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"saved\":true") == std::string::npos ||
                rb.find("\"mode\":\"apply\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/ota: %s\n", rb.c_str());
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
            st = S_GET_OTA_PERSIST;
            send_http("GET /api/ota HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_OTA_PERSIST && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"mode\":\"apply\"") == std::string::npos ||
                rb.find("\"minute\":15") == std::string::npos ||
                rb.find("https://radio.panotune.test/manifest.json") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET /api/ota persist: %s\n", rb.c_str());
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
            std::printf("[TB_M19] S_OTA_CHECK cyc=%llu\n", (unsigned long long)cyc);
            std::fflush(stdout);
            st = S_OTA_CHECK;
            send_http("POST /api/ota/check HTTP/1.0\r\nContent-Length: 2\r\n\r\n{}");
        } else if (st == S_OTA_CHECK && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"update_available\":true") == std::string::npos ||
                rb.find("\"remote_version\":\"99.0.0\"") == std::string::npos ||
                rb.find("\"fw_update\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/ota/check: %s\n", rb.c_str());
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
            std::printf("[TB_M19] S_OTA_DOWNLOAD cyc=%llu\n", (unsigned long long)cyc);
            std::fflush(stdout);
            st = S_OTA_DOWNLOAD;
            send_http("POST /api/ota/download HTTP/1.0\r\nContent-Length: 2\r\n\r\n{}");
        } else if (st == S_OTA_DOWNLOAD && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"all_staged\":true") == std::string::npos ||
                rb.find("\"state\":\"downloaded\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/ota/download: %s\n", rb.c_str());
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
            std::printf("[TB_M19] S_OTA_APPLY cyc=%llu\n", (unsigned long long)cyc);
            std::fflush(stdout);
            st = S_OTA_APPLY;
            send_http("POST /api/ota/apply HTTP/1.0\r\nContent-Length: 2\r\n\r\n{}");
        } else if (st == S_OTA_APPLY && !http_cli.active && http_cli.peer_fin) {
            std::string rb(http_cli.rx.begin(), http_cli.rx.end());
            if (rb.find("\"fw_applied\":true") == std::string::npos ||
                rb.find("\"state\":\"rebooting\"") == std::string::npos) {
                std::fprintf(stderr, "FAIL POST /api/ota/apply: %s\n", rb.c_str());
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
            st = S_WAIT_REBOOT_LOG;
            wait_start_cyc = cyc;
        } else if (st == S_WAIT_REBOOT_LOG &&
                   (uart_log.find("OTA APPLY OK (REBOOTING)") != std::string::npos ||
                    (cyc - wait_start_cyc) > 1000000ULL)) {
            if (uart_log.find("OTA APPLY OK (REBOOTING)") != std::string::npos)
                st = S_DONE;
            else {
                std::fprintf(stderr, "FAIL missing OTA APPLY OK log\n");
                srv_tls.close_ssl(); SSL_CTX_free(sctx); delete top; return 1;
            }
        }
    }

    srv_tls.close_ssl();
    SSL_CTX_free(sctx);
    delete top;

    if (st != S_DONE || srv_tls.tls_conns < 2u) {
        std::fprintf(stderr, "FAIL M19 Verilator st=%d tls_conns=%u\n", (int)st, srv_tls.tls_conns);
        return 1;
    }
    std::printf("ALL VERILATOR M19 OTA TLS-MANIFEST + STAGE + APPLY CHECKS PASSED (tls_conns=%u)\n", srv_tls.tls_conns);
    return 0;
}
