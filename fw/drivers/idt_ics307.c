// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room IDT ICS307M-02LF Clock Synthesizer Driver

#include "idt_ics307.h"
#include "panotune_regs.h"

static void delay_us(uint32_t us)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < us) {
    }
}

void idt_set_word(uint32_t word24)
{
    while (REG_IDT_STATUS & IDT_STAT_BUSY) {
    }
    REG_IDT_WORD = word24 & 0x00FFFFFFu;
    while (REG_IDT_STATUS & IDT_STAT_BUSY) {
    }
}

int idt_set_rate_family(int is_44k1)
{
    uint32_t word = is_44k1 ? IDT_WORD_44K1_112896MHZ : IDT_WORD_48K_12288MHZ;
    uint32_t exp_khz = is_44k1 ? 11290u : 12288u;
    idt_set_word(word);
    return idt_wait_lock(exp_khz, 250u);
}

uint32_t idt_measure_mclk_khz(void)
{
    // IDT_STATUS[31:16] counts rising edges over 1024 clk_25 cycles (40.96 us).
    uint32_t cnt = REG_IDT_STATUS >> 16;
    return (cnt * 25000u + 512u) >> 10;
}

int idt_wait_lock(uint32_t expected_khz, uint32_t tol_khz)
{
    // Allow 2 measurement windows (~85 us) + PLL settle (~2 ms)
    for (int i = 0; i < 40; i++) {
        delay_us(100u);
        uint32_t khz = idt_measure_mclk_khz();
        uint32_t diff = (khz >= expected_khz) ? (khz - expected_khz) : (expected_khz - khz);
        if (diff <= tol_khz)
            return 0;
    }
    return -1;
}
