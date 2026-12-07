// SPDX-License-Identifier: GPL-3.0-or-later
// Milestone 1 SoC Test Application (runs from 0x4000_0000 after LZ4 SPI boot).
// Verifies RV32M mul/div, RV32C, I$/D$ cache, uncached alias coherency, and timer IRQ.

#include <stdint.h>
#include "panotune_regs.h"

static volatile uint32_t irq_fired = 0;

static void uart_putc(char c)
{
    while (REG_UART_STATUS & UART_TX_FULL) {
    }
    REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) {
        uart_putc(*s++);
    }
}

static void uart_flush(void)
{
    while (!(REG_UART_STATUS & UART_TX_EMPTY)) {
    }
}

void app_trap_handler(void)
{
    uint32_t mcause;
    __asm__ volatile ("csrr %0, mcause" : "=r"(mcause));
    if (mcause == 0x80000007u) {
        // Machine timer interrupt: push MTIMECMP far into future to clear MTIP
        REG_MTIMECMP_HI = 0xFFFFFFFFu;
        REG_MTIMECMP_LO = 0xFFFFFFFFu;
        irq_fired++;
    }
}

int app_main(void)
{
    // 1. Check SYS_ID
    if (REG_SYS_ID != 0x50540001u) {
        REG_GPIO_OUT = LED_RED_BIT;
        uart_puts("ERR:SYSID\n");
        uart_flush();
        return 1;
    }

    // 2. Check RV32M mul/div/rem
    volatile int32_t a = -12345;
    volatile int32_t b = 67;
    int32_t prod = a * b;
    int32_t quot = prod / b;
    if (prod != -827115 || quot != -12345) {
        REG_GPIO_OUT = LED_RED_BIT;
        uart_puts("ERR:MULDIV\n");
        uart_flush();
        return 2;
    }

    // 3. Check D-cache + uncached alias coherency (0x4002_0000 vs 0x6002_0000)
    volatile uint32_t *cached_ptr   = (volatile uint32_t *)0x40020000u;
    volatile uint32_t *uncached_ptr = (volatile uint32_t *)0x60020000u;
    cached_ptr[0] = 0xCAFEBABEu;
    if (uncached_ptr[0] != 0xCAFEBABEu) {
        REG_GPIO_OUT = LED_RED_BIT;
        uart_puts("ERR:WT\n");
        uart_flush();
        return 3;
    }
    uncached_ptr[0] = 0xDEADBEEFu;
    if (cached_ptr[0] != 0xDEADBEEFu) {
        REG_GPIO_OUT = LED_RED_BIT;
        uart_puts("ERR:COH\n");
        uart_flush();
        return 4;
    }

    // 3b. Multi-bank LPDDR (0..3) byte/halfword/word & uncached/cached check
    static const uint32_t bank_addrs[4] = {
        0x60002000u, 0x60802000u, 0x61002000u, 0x61802000u
    };
    for (uint32_t b = 0; b < 4u; b++) {
        REG32(bank_addrs[b]) = 0x55AA0011u ^ (b * 0x11223344u);
    }
    for (uint32_t b = 0; b < 4u; b++) {
        if (REG32(bank_addrs[b]) != (0x55AA0011u ^ (b * 0x11223344u))) {
            REG_GPIO_OUT = LED_RED_BIT;
            uart_puts("ERR:BANK\n");
            uart_flush();
            return 5;
        }
    }
    volatile uint8_t  *b8  = (volatile uint8_t  *)0x60002000u;
    volatile uint16_t *b16 = (volatile uint16_t *)0x60002000u;
    b8[0] = 0x78u;
    b8[1] = 0x56u;
    b16[1] = 0x1234u;
    if (REG32(0x60002000u) != 0x12345678u || REG32(0x40002000u) != 0x12345678u) {
        REG_GPIO_OUT = LED_RED_BIT;
        uart_puts("ERR:DM\n");
        uart_flush();
        return 6;
    }

    // 4. Check 1 us monotonic timer + MTIMECMP IRQ delivery
    uint32_t now_lo = REG_TIME_US_LO;
    uint32_t now_hi = REG_TIME_US_HI;
    uint64_t target = (((uint64_t)now_hi << 32) | now_lo) + 25ull;
    REG_MTIMECMP_HI = 0xFFFFFFFFu;
    REG_MTIMECMP_LO = (uint32_t)(target & 0xFFFFFFFFu);
    REG_MTIMECMP_HI = (uint32_t)(target >> 32);

    // Enable MTIE (mie bit 7) and MIE (mstatus bit 3)
    __asm__ volatile ("csrs mie, %0" :: "r"(1u << 7));
    __asm__ volatile ("csrs mstatus, %0" :: "r"(1u << 3));

    while (irq_fired == 0u) {
    }

    REG_GPIO_OUT = LED_GREEN_BIT | LED_BLUE_BIT;
    uart_puts("PANOTUNE M2 LPDDR APP PASS\n");
    uart_flush();
    return 0;
}
