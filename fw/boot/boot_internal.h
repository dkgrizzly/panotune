// SPDX-License-Identifier: GPL-3.0-or-later
// Internal helper prototypes shared across PanoTune bootloader translation units

#ifndef BOOT_INTERNAL_H
#define BOOT_INTERNAL_H

#include <stdint.h>

extern uint32_t g_gpio_rst_mask;
void set_leds(uint32_t led_bits);
void uart_putc(char c);
void uart_puts(const char *s);
void uart_puthex(uint32_t v);
void uart_flush(void);
uint32_t crc32_ieee(const uint8_t *data, uint32_t len);
int lpddr_hw_selftest_ex(int halt_on_fail, uint32_t *fail_info);
void eth_netboot_main(const uint8_t mac[6]);

#endif
