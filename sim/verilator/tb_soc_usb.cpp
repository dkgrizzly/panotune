// SPDX-License-Identifier: GPL-3.0-or-later
// Verilator Full-SoC Milestone 4 Testbench: USB2513 SMBus + ISP1761 Host + FAT32 + HID + .pmod + Button UI

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "Vsoc_sim_top.h"
#include "verilated.h"

static inline void set_phase_clocks(Vsoc_sim_top *top, uint32_t p)
{
    uint32_t q = p & 3u;
    top->clk_100 = (p & 1u) ? 1 : 0;
    top->clk_50  = (q == 1u || q == 2u) ? 1 : 0;
    top->clk_25  = (p >= 1u && p <= 4u) ? 1 : 0;
}

static inline void wr16le(uint8_t *p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static inline void wr32le(uint8_t *p, uint32_t v) {
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = v >> 24;
}
static inline uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// -----------------------------------------------------------------------------
// Virtual SMSC USB2513 SMBus Slave (0x2C)
// -----------------------------------------------------------------------------
struct VirtualUsb2513 {
    int prev_rst_n = 0;
    int prev_scl = 1;
    int prev_sda = 1;
    int active   = 0;
    int bit_cnt  = 0;
    uint8_t cur_byte = 0;
    int byte_idx = 0;
    uint8_t reg_addr = 0;
    bool ack_addr = false;
    bool attached = false;
    uint8_t regs[256]{};

    void step(Vsoc_sim_top *top) {
        if (!top->uhub_rst_n) {
            prev_rst_n = 0;
            prev_scl = 1; prev_sda = 1; active = 0; bit_cnt = 0;
            byte_idx = 0; ack_addr = false; attached = false;
            top->uhub_scl_drv_low = 0;
            top->uhub_sda_drv_low = 0;
            return;
        }
        int scl = top->uhub_scl_obs & 1;
        int sda = top->uhub_sda_obs & 1;
        if (!prev_rst_n) {
            prev_rst_n = 1;
            if (scl == 0)
                attached = true; // CFG_SEL[1:0] = 00 (Internal Default Mode)
        }

        if (prev_scl && scl) {
            if (prev_sda && !sda) { // START
                active = 1; bit_cnt = 0; cur_byte = 0; byte_idx = 0; ack_addr = false;
                top->uhub_sda_drv_low = 0;
            } else if (!prev_sda && sda) { // STOP
                active = 0;
                top->uhub_sda_drv_low = 0;
            }
        } else if (active) {
            if (!prev_scl && scl) { // SCL rising edge
                if (bit_cnt < 8) {
                    cur_byte = (uint8_t)((cur_byte << 1) | sda);
                    bit_cnt++;
                }
            } else if (prev_scl && !scl) { // SCL falling edge
                if (bit_cnt == 8) {
                    if (byte_idx == 0) {
                        ack_addr = (cur_byte == 0x58);
                    } else if (ack_addr) {
                        if (byte_idx == 1) reg_addr = cur_byte;
                        else if (byte_idx >= 3) {
                            uint8_t idx = (uint8_t)(reg_addr + (byte_idx - 3));
                            regs[idx] = cur_byte;
                            if (reg_addr == 0xFF && (cur_byte & 1u))
                                attached = true;
                        }
                    }
                    byte_idx++;
                    bit_cnt = 9; // ACK phase
                    top->uhub_sda_drv_low = ack_addr ? 1 : 0;
                } else if (bit_cnt == 9) {
                    top->uhub_sda_drv_low = 0;
                    bit_cnt = 0;
                    cur_byte = 0;
                }
            }
        }
        prev_scl = scl;
        prev_sda = sda;
    }
};

// -----------------------------------------------------------------------------
// Virtual USB Devices behind USB2513 (Port 1: MSC Disk, Port 2: HID Keyboard)
// -----------------------------------------------------------------------------
struct VirtualUsbBus {
    std::vector<uint8_t> disk;
    uint8_t hub_addr = 0;
    uint8_t msc_addr = 0;
    uint8_t hid_addr = 0;
    uint32_t port_status[4] = {0, 0x0501, 0x0101, 0x0100}; // P1=HS MSC, P2=FS HID, P3=empty
    bool hid_armed = false;
    bool hid_sent  = false;
    bool hid_trigger = false;

    // BOT SCSI state
    uint32_t cbw_tag = 0;
    uint32_t scsi_xfer_lba = 0;
    uint32_t scsi_xfer_cnt = 0;
    uint8_t  scsi_cmd = 0;
    int      bot_stage = 0; // 0=CBW, 1=DATA_IN, 2=CSW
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

        if (bm == 0x00 && req == 0x05) { // SET_ADDRESS
            uint8_t na = s[2];
            if (hub_addr == 0) hub_addr = na;
            else if (msc_addr == 0 && (port_status[1] & 2)) msc_addr = na;
            else if (hid_addr == 0 && (port_status[2] & 2)) hid_addr = na;
            return 0;
        }
        if (bm == 0x00 && req == 0x09) return 0; // SET_CONFIGURATION
        if (bm == 0x21) return 0; // HID SET_PROTOCOL / SET_IDLE
        if (bm == 0x02 && req == 0x01) return 0; // CLEAR_FEATURE

        if (bm == 0x80 && req == 0x06) { // GET_DESCRIPTOR
            uint8_t dt = wv >> 8;
            if (dt == 1) { // Device descriptor
                reply.assign(18, 0);
                reply[0] = 18; reply[1] = 1; reply[2] = 0x00; reply[3] = 0x02;
                if (addr == 0 ? (hub_addr == 0) : (addr == hub_addr)) {
                    reply[4] = 0x09; reply[7] = 64;
                    wr16le(&reply[8], 0x0424); wr16le(&reply[10], 0x2513);
                } else if (addr == 0 ? (msc_addr == 0 && (port_status[1] & 2)) : (addr == msc_addr)) {
                    reply[7] = 64;
                    wr16le(&reply[8], 0x5054); wr16le(&reply[10], 0x0001);
                } else {
                    reply[7] = 8;
                    wr16le(&reply[8], 0x5054); wr16le(&reply[10], 0x0002);
                }
                reply[17] = 1;
            } else if (dt == 2) { // Config descriptor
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
        if (bm == 0xA0 && req == 0x06 && wv == 0x2900) { // HUB descriptor
            reply = {9, 0x29, 3, 0,0, 5, 0, 0, 0xFF};
            if (reply.size() > wl) reply.resize(wl);
            return 0;
        }
        if (bm == 0xA3 && req == 0x00 && wi >= 1 && wi <= 3) { // GET_PORT_STATUS
            reply.resize(4);
            wr32le(reply.data(), port_status[wi]);
            return 0;
        }
        if (bm == 0x23 && wi >= 1 && wi <= 3) {
            if (req == 0x03 && wv == 4) { // PORT_RESET
                if (port_status[wi] & 1) port_status[wi] |= (1u << 1) | (1u << 20);
            } else if (req == 0x01 && wv == 20) {
                port_status[wi] &= ~(1u << 20);
            } else if (req == 0x01 && wv == 16) {
                port_status[wi] &= ~(1u << 16);
            }
            return 0;
        }
        return -1;
    }

    int handle_bulk_out(const uint8_t *buf, uint16_t len) {
        if (len == 31 && rd32le(buf) == 0x43425355u) {
            cbw_tag = rd32le(buf + 4);
            scsi_cmd = buf[15];
            bot_buf.clear();
            if (scsi_cmd == 0x12) { // INQUIRY
                bot_buf.assign(36, 0);
                std::memcpy(&bot_buf[8],  "PANOTUNE", 8);
                std::memcpy(&bot_buf[16], "VIRTUAL USB DISK", 16);
                bot_stage = 1;
            } else if (scsi_cmd == 0x00) { // TUR
                bot_stage = 2;
            } else if (scsi_cmd == 0x25) { // READ CAPACITY
                bot_buf.resize(8, 0);
                uint32_t last_lba = (uint32_t)(disk.size() / 512) - 1u;
                bot_buf[0] = last_lba >> 24; bot_buf[1] = (last_lba >> 16) & 0xFF;
                bot_buf[2] = (last_lba >> 8) & 0xFF; bot_buf[3] = last_lba & 0xFF;
                bot_buf[6] = 0x02; bot_buf[7] = 0x00; // 512 B
                bot_stage = 1;
            } else if (scsi_cmd == 0x28) { // READ(10)
                scsi_xfer_lba = rd32be(buf + 17);
                scsi_xfer_cnt = ((uint16_t)buf[22] << 8) | buf[23];
                size_t off = (size_t)scsi_xfer_lba * 512u;
                size_t bytes = (size_t)scsi_xfer_cnt * 512u;
                if (off + bytes <= disk.size()) {
                    bot_buf.assign(disk.begin() + off, disk.begin() + off + bytes);
                } else {
                    bot_buf.assign(bytes, 0);
                }
                bot_stage = 1;
            }
        }
        return (int)len;
    }

    int handle_bulk_in(uint8_t *dst, uint16_t len) {
        if (bot_stage == 1) {
            uint16_t take = (bot_buf.size() < len) ? (uint16_t)bot_buf.size() : len;
            std::memcpy(dst, bot_buf.data(), take);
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

// -----------------------------------------------------------------------------
// Virtual ISP1761 Controller Model
// -----------------------------------------------------------------------------
struct VirtualIsp1761 {
    uint8_t sram[65536]{};
    uint32_t hw_mode_ctrl = 0x0100; // Starts 32-bit!
    uint32_t scratch = 0;
    uint32_t port1_ctrl = 0;
    uint32_t usbcmd = 0;
    uint32_t configflag = 0;
    uint32_t portsc1 = 0;
    uint32_t atl_skip = 0xFFFFFFFFu;
    uint32_t atl_done = 0;
    uint32_t int_skip = 0xFFFFFFFFu;
    uint32_t int_done = 0;
    uint32_t buf_status = 0;
    uint32_t memory_reg = 0;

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

    void wr_reg16(uint16_t a16, uint16_t val, const VirtualUsb2513 &hub, VirtualUsbBus &bus) {
        bool hi = (a16 & 2u) != 0;
        switch (a16 & ~3u) {
            case 0x0020:
                if (!hi) { usbcmd = (usbcmd & 0xFFFF0000u) | (val & ~2u); }
                else     { usbcmd = (usbcmd & 0x0000FFFFu) | ((uint32_t)val << 16); }
                break;
            case 0x0060:
                if (!hi) configflag = val;
                break;
            case 0x0064:
                if (!hi) {
                    uint32_t prev = portsc1;
                    portsc1 = val;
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
            case 0x0334:
                if (!hi) buf_status = val;
                break;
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
                    sram[a16]     = val & 0xFF;
                    sram[a16 + 1] = val >> 8;
                    if (a16 == 0x0C00 && (val & 1u)) atl_done &= ~1u;
                    if (a16 == 0x0800 && (val & 1u)) int_done &= ~1u;
                }
                break;
        }
        (void)bus;
    }

    void step(Vsoc_sim_top *top, const VirtualUsb2513 &hub, VirtualUsbBus &bus) {
        if (!top->usb_rst_n) {
            hw_mode_ctrl = 0x0100; scratch = 0; port1_ctrl = 0;
            usbcmd = 0; portsc1 = 0; buf_status = 0; atl_done = 0; int_done = 0;
            top->usb_d_drv_en = 0;
            prev_wr_n = 1;
            return;
        }
        uint16_t a16 = (uint16_t)(top->usb_a << 1);

        if (!top->usb_cs_n && !prev_wr_n && top->usb_wr_n) {
            wr_reg16(a16, top->usb_d_obs & 0xFFFF, hub, bus);
        }
        prev_wr_n = top->usb_wr_n;

        if (!top->usb_cs_n && !top->usb_rd_n) {
            top->usb_d_drv_en  = 1;
            top->usb_d_drv_val = rd_reg16(a16, hub);
        } else {
            top->usb_d_drv_en  = 0;
            top->usb_d_drv_val = 0xFFFF;
        }

        // Execute ATL PTD0 when armed
        if ((buf_status & 1u) && !(atl_skip & 1u)) {
            uint32_t dw0 = sram_rd32(0x0C00);
            uint32_t dw1 = sram_rd32(0x0C04);
            uint32_t dw2 = sram_rd32(0x0C08);
            uint32_t dw3 = sram_rd32(0x0C0C);
            if ((dw0 & 1u) && (dw3 & 0x80000000u)) {
                uint16_t len   = (uint16_t)((dw0 >> 3) & 0x7FFFu);
                uint8_t  addr  = (uint8_t)((dw1 >> 3) & 0x7Fu);
                uint8_t  tok   = (uint8_t)((dw1 >> 10) & 3u);
                uint8_t  ept   = (uint8_t)((dw1 >> 12) & 3u);
                uint16_t dsa   = (uint16_t)((dw2 >> 8) & 0xFFFFu);
                uint16_t poff  = (uint16_t)(0x0400u + (dsa << 3));
                uint8_t  dt    = (uint8_t)((dw3 >> 25) & 1u);
                int xferred    = 0;

                if (ept == 0) { // CONTROL
                    if (tok == 2) { // SETUP
                        bus.handle_setup(addr, &sram[poff], ctrl_reply, ctrl_dir_in);
                        xferred = len;
                    } else if (tok == 1) { // IN
                        xferred = (int)((ctrl_reply.size() < len) ? ctrl_reply.size() : len);
                        if (xferred > 0) {
                            std::memcpy(&sram[poff], ctrl_reply.data(), xferred);
                            ctrl_reply.erase(ctrl_reply.begin(), ctrl_reply.begin() + xferred);
                        }
                    } else {
                        xferred = len;
                    }
                } else if (ept == 2) { // BULK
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

        // Execute INT PTD0 when armed and HID event triggered
        if ((buf_status & 2u) && !(int_skip & 1u) && bus.hid_trigger && !bus.hid_sent) {
            uint32_t dw0 = sram_rd32(0x0800);
            uint32_t dw2 = sram_rd32(0x0808);
            uint32_t dw3 = sram_rd32(0x080C);
            if ((dw0 & 1u) && (dw3 & 0x80000000u)) {
                uint16_t dsa  = (uint16_t)((dw2 >> 8) & 0xFFFFu);
                uint16_t poff = (uint16_t)(0x0400u + (dsa << 3));
                uint8_t rep[8] = {0, 0, 0x4F, 0, 0, 0, 0, 0}; // Right Arrow (NEXT)
                std::memcpy(&sram[poff], rep, 8);
                uint8_t dt = (uint8_t)(((dw3 >> 25) & 1u) ^ 1u);
                dw3 = (dw3 & ~0x80007FFFu & ~(1u << 25)) | ((uint32_t)dt << 25) | 8u;
                sram_wr32(0x080C, dw3);
                sram_wr32(0x0800, dw0 & ~1u);
                int_done |= 1u;
                buf_status &= ~2u;
                bus.hid_sent = true;
            }
        }
    }
};

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);

    VirtualUsbBus usb_bus;
    if (!usb_bus.load_disk("build/test_usb.img")) {
        std::fprintf(stderr, "ERROR: cannot load build/test_usb.img\n");
        return 1;
    }

    Vsoc_sim_top *top = new Vsoc_sim_top;
    VirtualUsb2513 hub2513;
    VirtualIsp1761 isp1761;

    set_phase_clocks(top, 0u);
    top->rst_n = 0;
    top->button = 0;
    top->eth_int_n = 1;
    top->eth_rxc = 0; top->eth_txc = 0; top->eth_rxd = 0; top->eth_rxdv = 0;
    top->eth_rxer = 0; top->eth_col = 0; top->eth_crs = 0; top->eth_link = 0;
    top->eth_mdio_drv_en = 0; top->eth_mdio_drv_val = 1;
    top->usb_irq = 1;
    top->uhub_hs_ind = 0;
    top->usb_d_drv_en = 0;
    top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0;
    top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0;
    top->audio_scl_drv_low = 0;
    top->audio_sda_drv_low = 0;

    const int BIT_CLKS = 217;
    int rx_state = 0, rx_cnt = 0, rx_byte = 0, prev_txd = 1;
    std::string uart_log;
    uint64_t hid_ready_cyc = 0;
    bool passed = false;

    for (uint64_t cyc = 0; cyc < 30000000; cyc++) {
        if (cyc == 10) top->rst_n = 1;

        if (hid_ready_cyc == 0 && uart_log.find("USB HID READY\n") != std::string::npos)
            hid_ready_cyc = cyc;

        if (hid_ready_cyc != 0) {
            uint64_t dt = cyc - hid_ready_cyc;
            if (dt == 50000) usb_bus.hid_trigger = true; // Inject HID Right Arrow
            if (dt == 200000) top->button = 1;           // Press button (>20 ms debounce)
            if (dt == 1200000) top->button = 0;          // Release -> triggers click after 350 ms gap
        }

        for (uint32_t p = 0; p < 8u; p++) {
            set_phase_clocks(top, p);
            top->eval();
            if (p == 2) {
                hub2513.step(top);
                isp1761.step(top, hub2513, usb_bus);
            }
        }

        int txd = top->uart_txd & 1;
        if (rx_state == 0) {
            if (prev_txd == 1 && txd == 0) {
                rx_state = 1; rx_cnt = BIT_CLKS + (BIT_CLKS / 2); rx_byte = 0;
            }
        } else {
            if (--rx_cnt == 0) {
                if (rx_state <= 8) {
                    rx_byte |= (txd << (rx_state - 1));
                    rx_cnt = BIT_CLKS;
                    rx_state++;
                } else {
                    char ch = static_cast<char>(rx_byte);
                    uart_log.push_back(ch);
                    std::putchar(ch);
                    rx_state = 0;
                    if (uart_log.find("PANOTUNE M4 USB APP PASS\n") != std::string::npos) {
                        passed = true;
                        break;
                    }
                    if (uart_log.find("PANOTUNE M4 USB APP FAIL\n") != std::string::npos)
                        break;
                }
            }
        }
        prev_txd = txd;
    }

    delete top;
    if (!passed) {
        std::fprintf(stderr, "FAIL: M4 USB Verilator simulation failed.\n");
        return 1;
    }
    std::printf("VERILATOR M4 USB HOST TEST PASS (USB2513 + ISP1761 + FAT32 LFN + HID + .pmod + Button UI)\n");
    return 0;
}
