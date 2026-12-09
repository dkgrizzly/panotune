// SPDX-License-Identifier: GPL-3.0-or-later
// Verilator Full-SoC Milestone 14 Testbench: FAT32 /playlists CRUD + Multi-Track Audio Sequencer Advance

#include <algorithm>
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

struct VirtualUsb2513 {
    int prev_rst_n = 0, prev_scl = 1, prev_sda = 1, active = 0, bit_cnt = 0, byte_idx = 0;
    uint8_t cur_byte = 0, reg_addr = 0;
    bool ack_addr = false, attached = false;
    uint8_t regs[256]{};

    void step(Vsoc_sim_top *top) {
        if (!top->uhub_rst_n) {
            prev_rst_n = 0; prev_scl = 1; prev_sda = 1; active = 0; bit_cnt = 0;
            byte_idx = 0; ack_addr = false; attached = false;
            top->uhub_scl_drv_low = 0; top->uhub_sda_drv_low = 0;
            return;
        }
        int scl = top->uhub_scl_obs & 1;
        int sda = top->uhub_sda_obs & 1;
        if (!prev_rst_n) {
            prev_rst_n = 1;
            if (scl == 0) attached = true;
        }
        if (prev_scl && scl) {
            if (prev_sda && !sda) {
                active = 1; bit_cnt = 0; cur_byte = 0; byte_idx = 0; ack_addr = false;
                top->uhub_sda_drv_low = 0;
            } else if (!prev_sda && sda) {
                active = 0; top->uhub_sda_drv_low = 0;
            }
        } else if (active) {
            if (!prev_scl && scl) {
                if (bit_cnt < 8) { cur_byte = (uint8_t)((cur_byte << 1) | sda); bit_cnt++; }
            } else if (prev_scl && !scl) {
                if (bit_cnt == 8) {
                    if (byte_idx == 0) ack_addr = (cur_byte == 0x58);
                    else if (ack_addr) {
                        if (byte_idx == 1) reg_addr = cur_byte;
                        else if (byte_idx >= 3) {
                            uint8_t idx = (uint8_t)(reg_addr + (byte_idx - 3));
                            regs[idx] = cur_byte;
                            if (reg_addr == 0xFF && (cur_byte & 1u)) attached = true;
                        }
                    }
                    byte_idx++; bit_cnt = 9;
                    top->uhub_sda_drv_low = ack_addr ? 1 : 0;
                } else if (bit_cnt == 9) {
                    top->uhub_sda_drv_low = 0; bit_cnt = 0; cur_byte = 0;
                }
            }
        }
        prev_scl = scl; prev_sda = sda;
    }
};

struct VirtualUsbBus {
    std::vector<uint8_t> disk;
    uint8_t hub_addr = 0, msc_addr = 0;
    uint32_t port_status[4] = {0, 0x0501, 0x0100, 0x0100};

    uint32_t cbw_tag = 0, scsi_xfer_lba = 0, scsi_xfer_cnt = 0;
    uint8_t  scsi_cmd = 0;
    int      bot_stage = 0;
    size_t   write_off = 0, write_rem = 0;
    std::vector<uint8_t> bot_buf;

    bool load_disk(const char *path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        disk.assign((std::istreambuf_iterator<char>(f)), {});
        return disk.size() >= 512;
    }

    int handle_setup(uint8_t addr, const uint8_t s[8], std::vector<uint8_t> &reply, bool &dir_in) {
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
                } else {
                    reply[7] = 64; wr16le(&reply[8], 0x5054); wr16le(&reply[10], 0x0001);
                }
                reply[17] = 1;
            } else if (dt == 2) {
                if (addr == hub_addr) {
                    reply = {9,2, 25,0, 1,1,0,0xE0,50, 9,4,0,0,1, 0x09,0,0,0, 7,5,0x81,0x03, 1,0, 12};
                } else {
                    reply = {9,2, 32,0, 1,1,0,0x80,50,
                             9,4,0,0,2, 0x08,0x06,0x50,0,
                             7,5,0x81,0x02, 0x00,0x02, 0,
                             7,5,0x02,0x02, 0x00,0x02, 0};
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
            size_t copy_n = std::min<size_t>(len, write_rem);
            if (write_off + copy_n <= disk.size())
                std::memcpy(&disk[write_off], buf, copy_n);
            write_off += copy_n;
            write_rem -= copy_n;
            if (write_rem == 0)
                bot_stage = 2;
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
            if (bot_buf.empty())
                bot_stage = 2;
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

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);

    VirtualUsbBus usb_bus;
    if (!usb_bus.load_disk("build/test_usb_m14.img")) {
        std::fprintf(stderr, "ERROR: cannot load build/test_usb_m14.img\n");
        return 1;
    }

    Vsoc_sim_top *top = new Vsoc_sim_top;
    VirtualPhy phy;
    VirtualUsb2513 hub2513;
    VirtualIsp1761 isp1761;

    set_phase_clocks(top, 0u);
    top->rst_n = 0; top->button = 0; top->eth_int_n = 1; top->eth_link = 1;
    top->usb_irq = 1; top->uhub_hs_ind = 0; top->usb_d_drv_en = 0; top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0; top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0; top->audio_scl_drv_low = 0; top->audio_sda_drv_low = 0;

    const uint32_t mclk_inc = static_cast<uint32_t>((12288000ULL << 32) / 200000000ULL);
    uint32_t mclk_acc = 0;
    int prev_bclk = 0, samp_lrc = 0, i2s_bit = 0;
    uint16_t i2s_sh = 0;
    int16_t l_samp = 0;
    bool i2s_sync = false, have_l = false, rec_audio = false;
    std::vector<int16_t> audio_lr;

    const int BIT_CLKS = 217;
    int urx_st = 0, urx_cnt = 0, urx_b = 0, prev_txd = 1;
    std::string uart_log;
    HostTcpConn http_cli;
    uint16_t cli_port = 53000;

    enum Stage {
        S_DHCP = 0,
        S_GET_EMPTY,
        S_SAVE_ONE,
        S_APPEND_TWO,
        S_GET_FAV,
        S_RENAME_REORDER,
        S_PLAY_START,
        S_POLL_TRACK0,
        S_POLL_TRACK1,
        S_POLL_EOS_IDLE,
        S_DELETE_PL,
        S_GET_AFTER_DEL,
        S_DONE
    };
    Stage st = S_DHCP;
    uint64_t next_poll_cyc = 0;
    bool saw_track0 = false, saw_track1 = false;

    auto send_http_req = [&](const std::string &req_s) {
        std::vector<uint8_t> p(req_s.begin(), req_s.end());
        http_cli.start_client(phy, cli_port++, 80, std::move(p));
    };

    for (uint64_t cyc = 0; cyc < 55000000ULL && st != S_DONE; cyc++) {
        if (cyc == 10) top->rst_n = 1;
        for (uint32_t p = 0; p < 8u; p++) {
            set_phase_clocks(top, p);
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

            if (p == 2u) {
                hub2513.step(top);
                isp1761.step(top, hub2513, usb_bus);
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
                        if (http_cli.active && sp == 80 && dp == http_cli.sport) {
                            HostTcpConn *c = &http_cli;
                            if (!c->est && (fl & 0x12) == 0x12) {
                                c->est = true; c->snd_una = ack; c->rcv_nxt = seq + 1;
                                phy.queue_frame(build_tcp(c->sport, c->dport, c->snd_nxt, c->rcv_nxt, 0x10, nullptr, 0));
                                c->flush_tx(phy, false);
                            } else {
                                if (fl & 0x10) { c->snd_una = ack; if (c->est) c->flush_tx(phy, false); }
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

        if (st == S_DHCP && uart_log.find("NET READY 192.0.2.199\n") != std::string::npos) {
            st = S_GET_EMPTY;
            send_http_req("GET /api/playlists HTTP/1.0\r\nHost: 192.0.2.199\r\n\r\n");
        } else if (st == S_GET_EMPTY && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"usb_mounted\":true") == std::string::npos ||
                r.find("\"playlists\":[]") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET_EMPTY: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_SAVE_ONE;
            std::string jb = "{\"name\":\"Favorites\",\"mode\":\"overwrite\",\"entries\":[{\"title\":\"Tone A\",\"uri\":\"/media/tone_a.wav\"}]}";
            send_http_req("POST /api/playlists/save HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_SAVE_ONE && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos || r.find("\"count\":1") == std::string::npos) {
                std::fprintf(stderr, "FAIL SAVE_ONE: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_APPEND_TWO;
            std::string jb = "{\"name\":\"Favorites\",\"mode\":\"append\",\"entries\":[{\"title\":\"Tone B\",\"uri\":\"/media/tone_b.wav\"}]}";
            send_http_req("POST /api/playlists/save HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_APPEND_TWO && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos || r.find("\"count\":2") == std::string::npos) {
                std::fprintf(stderr, "FAIL APPEND_TWO: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_GET_FAV;
            send_http_req("GET /api/playlists/get?name=Favorites HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_FAV && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"count\":2") == std::string::npos ||
                r.find("/media/tone_a.wav") == std::string::npos ||
                r.find("/media/tone_b.wav") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET_FAV: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_RENAME_REORDER;
            std::string jb = "{\"name\":\"Evening Mix\",\"rename_from\":\"Favorites\",\"mode\":\"overwrite\",\"entries\":[{\"title\":\"Tone B\",\"uri\":\"/media/tone_b.wav\"},{\"title\":\"Tone A\",\"uri\":\"/media/tone_a.wav\"}]}";
            send_http_req("POST /api/playlists/save HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_RENAME_REORDER && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos || r.find("Evening Mix") == std::string::npos) {
                std::fprintf(stderr, "FAIL RENAME_REORDER: %s\n", r.c_str()); delete top; return 1;
            }
            rec_audio = true;
            st = S_PLAY_START;
            std::string jb = "{\"name\":\"Evening Mix\",\"index\":0,\"repeat\":\"off\",\"shuffle\":false}";
            send_http_req("POST /api/playlists/play HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
        } else if (st == S_PLAY_START && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos || r.find("\"playing\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL PLAY_START: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_POLL_TRACK0;
            next_poll_cyc = cyc + 120000ULL;
        } else if ((st == S_POLL_TRACK0 || st == S_POLL_TRACK1 || st == S_POLL_EOS_IDLE) &&
                   !http_cli.active && cyc >= next_poll_cyc) {
            if (!http_cli.rx.empty()) {
                std::string r(http_cli.rx.begin(), http_cli.rx.end());
                if (r.find("\"underruns\":0") == std::string::npos && r.find("\"underruns\"") != std::string::npos) {
                    std::fprintf(stderr, "FAIL underrun in status: %s\n", r.c_str()); delete top; return 1;
                }
                if (r.find("\"pl_active\":true") != std::string::npos && r.find("\"pl_idx\":0") != std::string::npos)
                    saw_track0 = true;
                if (r.find("\"pl_active\":true") != std::string::npos && r.find("\"pl_idx\":1") != std::string::npos) {
                    saw_track1 = true;
                    st = S_POLL_EOS_IDLE;
                }
                if (saw_track1 && r.find("\"state\":\"idle\"") != std::string::npos &&
                    r.find("\"pl_active\":false") != std::string::npos) {
                    st = S_DELETE_PL;
                    std::string jb = "{\"name\":\"Evening Mix\"}";
                    send_http_req("POST /api/playlists/delete HTTP/1.0\r\nContent-Length: " + std::to_string(jb.size()) + "\r\n\r\n" + jb);
                    continue;
                }
            }
            next_poll_cyc = cyc + 120000ULL;
            send_http_req("GET /api/status HTTP/1.0\r\n\r\n");
        } else if (st == S_DELETE_PL && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"ok\":true") == std::string::npos) {
                std::fprintf(stderr, "FAIL DELETE_PL: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_GET_AFTER_DEL;
            send_http_req("GET /api/playlists HTTP/1.0\r\n\r\n");
        } else if (st == S_GET_AFTER_DEL && !http_cli.active) {
            std::string r(http_cli.rx.begin(), http_cli.rx.end());
            if (r.find("\"playlists\":[]") == std::string::npos) {
                std::fprintf(stderr, "FAIL GET_AFTER_DEL: %s\n", r.c_str()); delete top; return 1;
            }
            st = S_DONE;
        }
    }

    delete top;
    if (st != S_DONE || !saw_track0 || !saw_track1 || audio_lr.size() < 4000u) {
        std::fprintf(stderr, "FAIL tb_soc_m14 st=%d saw0=%d saw1=%d samples=%zu\n",
                     static_cast<int>(st), saw_track0 ? 1 : 0, saw_track1 ? 1 : 0, audio_lr.size());
        return 1;
    }
    std::printf("PASS VERILATOR M14 TEST (/playlists CRUD, EOS multi-track advance, %zu PCM samples, 0 underruns)\n",
                audio_lr.size() / 2);
    return 0;
}
