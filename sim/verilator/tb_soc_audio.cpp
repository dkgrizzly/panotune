// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Audio Subsystem, CODEC CPU% & I2S .wav Capture Verification

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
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

static void write_wav(const char *path, uint32_t sr, const std::vector<int16_t> &lr)
{
    FILE *f = std::fopen(path, "wb");
    if (!f) return;
    uint32_t data_bytes = static_cast<uint32_t>(lr.size() * sizeof(int16_t));
    uint32_t riff_size  = 36u + data_bytes;
    uint16_t fmt_tag = 1u, ch = 2u, block_align = 4u, bps = 16u;
    uint32_t fmt_sz = 16u, byte_rate = sr * 4u;

    std::fwrite("RIFF", 1, 4, f);
    std::fwrite(&riff_size, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmt_sz, 4, 1, f);
    std::fwrite(&fmt_tag, 2, 1, f);
    std::fwrite(&ch, 2, 1, f);
    std::fwrite(&sr, 4, 1, f);
    std::fwrite(&byte_rate, 4, 1, f);
    std::fwrite(&block_align, 2, 1, f);
    std::fwrite(&bps, 2, 1, f);
    std::fwrite("data", 1, 4, f);
    std::fwrite(&data_bytes, 4, 1, f);
    if (!lr.empty())
        std::fwrite(lr.data(), sizeof(int16_t), lr.size(), f);
    std::fclose(f);
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);

    Vsoc_sim_top *top = new Vsoc_sim_top;
    set_phase_clocks(top, 0u);
    top->rst_n = 0;
    top->button = 0;
    top->eth_int_n = 1;
    top->eth_rxc = 0;
    top->eth_txc = 0;
    top->eth_rxd = 0;
    top->eth_rxdv = 0;
    top->eth_rxer = 0;
    top->eth_col = 0;
    top->eth_crs = 0;
    top->eth_link = 0;
    top->eth_mdio_drv_en = 0;
    top->eth_mdio_drv_val = 1;
    top->usb_irq = 1;
    top->uhub_hs_ind = 0;
    top->usb_d_drv_en = 0;
    top->usb_d_drv_val = 0xFFFF;
    top->uhub_scl_drv_low = 0;
    top->uhub_sda_drv_low = 0;
    top->audio_mclk_in = 0;
    top->audio_scl_drv_low = 0;
    top->audio_sda_drv_low = 0;

    // UART 115200 @ 25 MHz -> 217 clk_25 cycles per bit
    const int BIT_CLKS = 217;
    int rx_state = 0, rx_cnt = 0, rx_byte = 0, prev_txd = 1;
    std::string uart_log;

    // 12.288 MHz MCLK generator at 200 MHz tick (5 ns per p phase step)
    const uint32_t mclk_inc = static_cast<uint32_t>((12288000ULL << 32) / 200000000ULL);
    uint32_t mclk_acc = 0;

    // IDT ICS307M serial monitor
    int prev_idt_sclk = 0, prev_idt_stb = 0;
    uint32_t idt_shift = 0, idt_latched = 0;
    bool idt_got = false;

    // WM8750BL open-drain I2C slave (7-bit 0x1A -> write 0x34)
    int prev_scl = 1, prev_sda = 1;
    bool i2c_active = false, i2c_addr_ok = false, i2c_in_ack = false, slave_ack_low = false;
    int i2c_bit = 0, i2c_byte_idx = 0;
    uint8_t i2c_rx = 0, i2c_b0 = 0;
    uint16_t wm_regs[128] = {0};
    bool wm_written[128] = {false};
    int wm_writes = 0;

    // Philips I2S receiver
    int prev_bclk = 0, sample_lrc = 0, i2s_bit = 0;
    bool i2s_synced = false, have_left = false;
    uint16_t i2s_sh = 0;
    int16_t left_sample = 0;
    std::vector<int16_t> captured_lr;

    bool passed = false, failed = false;
    const uint64_t max_cycles = 30000000;

    for (uint64_t cyc = 0; cyc < max_cycles; cyc++) {
        if (cyc == 10)
            top->rst_n = 1;

        for (uint32_t p = 0; p < 8u; p++) {
            mclk_acc += mclk_inc;
            top->audio_mclk_in = (mclk_acc >> 31) & 1u;
            top->audio_sda_drv_low = slave_ack_low ? 1 : 0;
            set_phase_clocks(top, p);
            top->eval();

            if (cyc > 10) {
                // IDT ICS307M monitor
                int isclk = top->idt_sclk & 1;
                int idat  = top->idt_data & 1;
                int istb  = top->idt_strobe & 1;
                if (!prev_idt_sclk && isclk)
                    idt_shift = (idt_shift << 1) | static_cast<uint32_t>(idat);
                if (!prev_idt_stb && istb) {
                    idt_latched = idt_shift & 0xFFFFFFu;
                    idt_got = true;
                }
                prev_idt_sclk = isclk;
                prev_idt_stb  = istb;

                // WM8750BL open-drain I2C slave monitor
                int scl = top->audio_scl_obs & 1;
                int sda = top->audio_sda_obs & 1;
                if (prev_scl && scl && prev_sda && !sda) {
                    i2c_active = true;
                    i2c_addr_ok = false;
                    i2c_in_ack = false;
                    slave_ack_low = false;
                    i2c_bit = 0;
                    i2c_byte_idx = 0;
                    i2c_rx = 0;
                } else if (prev_scl && scl && !prev_sda && sda) {
                    i2c_active = false;
                    i2c_in_ack = false;
                    slave_ack_low = false;
                } else if (i2c_active) {
                    if (!prev_scl && scl) {
                        if (!i2c_in_ack) {
                            i2c_rx = static_cast<uint8_t>((i2c_rx << 1) | sda);
                            i2c_bit++;
                        }
                    } else if (prev_scl && !scl) {
                        if (!i2c_in_ack) {
                            if (i2c_bit == 8) {
                                i2c_in_ack = true;
                                if (i2c_byte_idx == 0) {
                                    i2c_addr_ok = (i2c_rx == 0x34u);
                                    slave_ack_low = i2c_addr_ok;
                                } else {
                                    slave_ack_low = i2c_addr_ok;
                                    if (i2c_addr_ok) {
                                        if (i2c_byte_idx == 1) {
                                            i2c_b0 = i2c_rx;
                                        } else if (i2c_byte_idx == 2) {
                                            uint8_t reg = (i2c_b0 >> 1) & 0x7Fu;
                                            uint16_t val9 = static_cast<uint16_t>(((i2c_b0 & 1u) << 8) | i2c_rx);
                                            wm_regs[reg] = val9;
                                            wm_written[reg] = true;
                                            wm_writes++;
                                        }
                                    }
                                }
                                i2c_byte_idx++;
                                i2c_bit = 0;
                            }
                        } else {
                            slave_ack_low = false;
                            i2c_in_ack = false;
                            i2c_rx = 0;
                        }
                    }
                }
                prev_scl = scl;
                prev_sda = sda;

                // Philips I2S receiver
                int bclk = top->audio_bclk & 1;
                int lrc  = top->audio_daclrc & 1;
                int dat  = top->audio_dacdat & 1;
                if (!prev_bclk && bclk) {
                    if (!i2s_synced) {
                        if (lrc == 0) {
                            i2s_synced = true;
                            sample_lrc = 0;
                            i2s_bit = 0;
                            i2s_sh = 0;
                        }
                    } else if (lrc != sample_lrc) {
                        if (i2s_bit >= 16) {
                            int16_t samp = static_cast<int16_t>(i2s_sh);
                            if (sample_lrc == 0) {
                                left_sample = samp;
                                have_left = true;
                            } else if (have_left) {
                                captured_lr.push_back(left_sample);
                                captured_lr.push_back(samp);
                            }
                        }
                        sample_lrc = lrc;
                        i2s_bit = 0;
                        i2s_sh = 0;
                    } else {
                        if (i2s_bit < 16)
                            i2s_sh = static_cast<uint16_t>((i2s_sh << 1) | dat);
                        i2s_bit++;
                    }
                }
                prev_bclk = bclk;
            }

            // UART decoder @ 25 MHz
            if (p == 1u && cyc > 10) {
                int txd = top->uart_txd & 1;
                if (rx_state == 0) {
                    if (prev_txd == 1 && txd == 0) {
                        rx_state = 1;
                        rx_cnt = BIT_CLKS + (BIT_CLKS / 2);
                        rx_byte = 0;
                    }
                } else if (--rx_cnt == 0) {
                    if (rx_state <= 8) {
                        rx_byte |= (txd << (rx_state - 1));
                        rx_state++;
                        rx_cnt = BIT_CLKS;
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

        if (cyc > 10) {
            if (uart_log.find("PANOTUNE M3 AUDIO APP PASS\n") != std::string::npos) {
                passed = true;
                break;
            }
            if (uart_log.find("PANOTUNE M3 AUDIO APP FAIL\n") != std::string::npos ||
                uart_log.find("AUDIO_APP TRAP\n") != std::string::npos ||
                uart_log.find("ERR:") != std::string::npos ||
                uart_log.find("CRC ERR") != std::string::npos) {
                failed = true;
                break;
            }
        }
    }

    write_wav("build/m3_capture.wav", 48000u, captured_lr);

    uint32_t frames = static_cast<uint32_t>(captured_lr.size() / 2);
    double sum_l = 0.0, sum_r = 0.0;
    int peak_l = 0, peak_r = 0;
    for (uint32_t i = 0; i < frames; i++) {
        int l = captured_lr[2 * i];
        int r = captured_lr[2 * i + 1];
        sum_l += static_cast<double>(l) * l;
        sum_r += static_cast<double>(r) * r;
        if (std::abs(l) > peak_l) peak_l = std::abs(l);
        if (std::abs(r) > peak_r) peak_r = std::abs(r);
    }
    double rms_l = frames ? std::sqrt(sum_l / frames) : 0.0;
    double rms_r = frames ? std::sqrt(sum_r / frames) : 0.0;

    static const int req_regs[] = {15, 25, 26, 7, 8, 12, 13, 2, 3, 40, 41, 5};
    bool wm_ok = (wm_writes >= 12);
    for (int r : req_regs) {
        if (!wm_written[r])
            wm_ok = false;
    }

    std::printf("\n[TB_M3] idt_got=%d word=0x%06X wm_writes=%d wm_ok=%d captured_frames=%u peak=(%d,%d) rms=(%.1f,%.1f)\n",
                idt_got ? 1 : 0, idt_latched, wm_writes, wm_ok ? 1 : 0, frames, peak_l, peak_r, rms_l, rms_r);

    delete top;

    if (failed || !passed) {
        std::fprintf(stderr, "FAIL: UART did not reach PASS marker\n");
        return 1;
    }
    if (!idt_got || idt_latched != 0x301C17u) {
        std::fprintf(stderr, "FAIL: IDT ICS307M word mismatch (got 0x%06X)\n", idt_latched);
        return 2;
    }
    if (!wm_ok) {
        std::fprintf(stderr, "FAIL: WM8750BL required register writes missing\n");
        return 3;
    }
    if (frames < 200 || peak_l <= 1000 || peak_r <= 1000 || rms_l < 500.0 || rms_r < 500.0) {
        std::fprintf(stderr, "FAIL: I2S WAV capture insufficient (%u frames, peak %d/%d)\n", frames, peak_l, peak_r);
        return 4;
    }
    std::printf("ALL VERILATOR M3 AUDIO CHECKS PASSED\n");
    return 0;
}
