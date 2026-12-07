// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room IDT ICS307M-02LF Clock Synthesizer Driver

#ifndef IDT_ICS307_H
#define IDT_ICS307_H

#include <stdint.h>

#define IDT_WORD_48K_12288MHZ   0x301C17u // 24 MHz * 2 * (56+8) / ((23+2) * 10) = 12.288000 MHz
#define IDT_WORD_44K1_112896MHZ 0x3243CAu // 24 MHz * 2 * (135+8) / ((74+2) * 8) = 11.289474 MHz

void     idt_set_word(uint32_t word24);
int      idt_set_rate_family(int is_44k1);
uint32_t idt_measure_mclk_khz(void);
int      idt_wait_lock(uint32_t expected_khz, uint32_t tol_khz);

#endif
