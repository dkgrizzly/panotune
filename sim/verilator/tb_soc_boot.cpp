// SPDX-License-Identifier: GPL-3.0-or-later
// Verilator Full-SoC Boot, LZ4 & Mobile LPDDR Verification Harness

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "Vsoc_sim_top.h"
#include "verilated.h"

static inline void set_phase_clocks(Vsoc_sim_top *top, uint32_t p)
{
    uint32_t q = p & 3u;
    top->clk_100 = (p & 1u) ? 1 : 0;
    top->clk_50  = (q == 1u || q == 2u) ? 1 : 0;
    top->clk_25  = (p >= 1u && p <= 4u) ? 1 : 0;
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);

    bool expect_crc_err = false;
    uint64_t max_cycles = 1000000;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--expect-crc-err") == 0) {
            expect_crc_err = true;
        }
    }

    Vsoc_sim_top *top = new Vsoc_sim_top;
    set_phase_clocks(top, 0u);
    top->rst_n  = 0;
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
    int rx_state = 0; // 0=idle, 1..8=data, 9=stop
    int rx_cnt   = 0;
    int rx_byte  = 0;
    int prev_txd = 1;
    std::string uart_log;

    bool passed = false;
    bool failed = false;

    for (uint64_t cyc = 0; cyc < max_cycles; cyc++) {
        if (cyc == 10)
            top->rst_n = 1;

        for (uint32_t p = 0; p < 8u; p++) {
            set_phase_clocks(top, p);
            top->eval();

            if (p == 1u && cyc > 10) {
                int txd = top->uart_txd & 1;
                if (rx_state == 0) {
                    if (prev_txd == 1 && txd == 0) {
                        rx_state = 1;
                        rx_cnt   = BIT_CLKS + (BIT_CLKS / 2);
                        rx_byte  = 0;
                    }
                } else {
                    if (--rx_cnt == 0) {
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
                }
                prev_txd = txd;
            }
        }

        if (cyc > 10) {
            if (!expect_crc_err) {
                if (uart_log.find("BOOT OK\n") != std::string::npos &&
                    uart_log.find("PANOTUNE M2 LPDDR APP PASS\n") != std::string::npos &&
                    top->led_green == 0 && top->led_blue == 0 && top->led_red == 1) {
                    passed = true;
                    break;
                }
                if (uart_log.find("ERR:") != std::string::npos ||
                    uart_log.find("CRC ERR") != std::string::npos ||
                    uart_log.find("HDR ERR") != std::string::npos ||
                    uart_log.find("LZ4 ERR") != std::string::npos) {
                    failed = true;
                    break;
                }
            } else {
                if (uart_log.find("CRC ERR\n") != std::string::npos && top->led_red == 0) {
                    passed = true;
                    break;
                }
                if (uart_log.find("BOOT OK") != std::string::npos) {
                    failed = true;
                    break;
                }
            }
        }
    }

    delete top;

    if (!passed || failed) {
        std::fprintf(stderr, "\nFAIL (expect_crc_err=%d): uart_log='%s'\n",
                     expect_crc_err ? 1 : 0, uart_log.c_str());
        return 1;
    }

    std::printf("VERILATOR SOC TEST PASS (expect_crc_err=%d)\n", expect_crc_err ? 1 : 0);
    return 0;
}
