// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune 8 KB BRAM Bootloader: SPI M25P80 -> LZ4 Decompress -> CRC32 -> Jump

#include <stdint.h>
#include "panotune_regs.h"

extern int lz4_decompress_stream(uint8_t (*read_byte)(void *), void *ctx,
                                 uint32_t comp_size, uint8_t *dst, uint32_t max_uncomp);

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

static inline uint8_t spi_xfer8(uint8_t v)
{
    REG_SPI_TXRX = (uint32_t)v;
    while (REG_SPI_STATUS & SPI_BUSY) {
    }
    return (uint8_t)REG_SPI_TXRX;
}

static void spi_begin_read(uint32_t flash_addr)
{
    REG_SPI_CTRL = (1u << 8) | SPI_CS_ASSERT; // 12.5 MHz, CS# asserted
    (void)spi_xfer8(0x03u);
    (void)spi_xfer8((uint8_t)(flash_addr >> 16));
    (void)spi_xfer8((uint8_t)(flash_addr >> 8));
    (void)spi_xfer8((uint8_t)flash_addr);
}

static void spi_end(void)
{
    REG_SPI_CTRL = (1u << 8);
}

static uint8_t spi_stream_byte(void *ctx)
{
    (void)ctx;
    return spi_xfer8(0xFFu);
}

static uint32_t crc32_ieee(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static void halt_error(const char *msg)
{
    REG_GPIO_OUT = LED_RED_BIT;
    uart_puts(msg);
    uart_flush();
    for (;;) {
    }
}

static void uart_puthex(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        uint32_t n = (v >> i) & 0xFu;
        uart_putc((char)(n < 10u ? ('0' + n) : ('A' + n - 10u)));
    }
}

static void lpddr_fail(uint32_t stage, uint32_t addr, uint32_t exp, uint32_t got)
{
    uart_puts("LPDDR FAIL ");
    uart_puthex(addr);
    uart_putc(' ');
    uart_puthex(exp);
    uart_putc(' ');
    uart_puthex(got);
    uart_putc('\n');
    uart_flush();
    for (;;) {
        if ((REG_GPIO_IN & 1u) == 0u) {
            REG_GPIO_OUT = LED_RED_BIT;
        } else {
            // Diagnostic on button press: Green blinks `stage` times per ~2 s cycle,
            // Blue indicates all-zero or all-one stuck read bus.
            uint32_t slot = (REG_TIME_US_LO >> 18) & 0x7u; // ~262 ms per slot, ~2.1 s cycle
            uint32_t leds = (got == 0u || got == 0xFFFFFFFFu) ? LED_BLUE_BIT : 0u;
            if (slot < (stage * 2u) && (slot & 1u) == 0u)
                leds |= LED_GREEN_BIT;
            REG_GPIO_OUT = leds;
        }
    }
}

static void lpddr_hw_selftest(void)
{
    // 1. Verify address uniqueness across all 4 banks x 64 sampled rows (32 MB span)
    for (uint32_t b = 0; b < 4u; b++) {
        for (uint32_t rs = 0; rs < 64u; rs++) {
            uint32_t off = (b << 23) | (rs << 17) | ((rs & 0x7u) << 4);
            uint32_t val = 0xA55A0001u ^ (b << 24) ^ (rs << 12) ^ off;
            REG32(LPDDR_UNCACHED_BASE + off) = val;
        }
    }
    for (uint32_t b = 0; b < 4u; b++) {
        for (uint32_t rs = 0; rs < 64u; rs++) {
            uint32_t off = (b << 23) | (rs << 17) | ((rs & 0x7u) << 4);
            uint32_t exp = 0xA55A0001u ^ (b << 24) ^ (rs << 12) ^ off;
            uint32_t got = REG32(LPDDR_UNCACHED_BASE + off);
            if (got != exp) {
                lpddr_fail(1u, LPDDR_UNCACHED_BASE + off, exp, got);
            }
        }
    }

    // 2. Verify DM[3:0] byte & halfword masking + cached alias readback
    volatile uint32_t *u32 = (volatile uint32_t *)(LPDDR_UNCACHED_BASE + 0x2000u);
    volatile uint8_t  *u8  = (volatile uint8_t  *)(LPDDR_UNCACHED_BASE + 0x2000u);
    volatile uint16_t *u16 = (volatile uint16_t *)(LPDDR_UNCACHED_BASE + 0x2000u);
    *u32 = 0x11223344u;
    u8[0] = 0xAAu;
    u8[1] = 0xBBu;
    u8[2] = 0xCCu;
    u8[3] = 0xDDu;
    if (*u32 != 0xDDCCBBAAu) {
        lpddr_fail(2u, LPDDR_UNCACHED_BASE + 0x2000u, 0xDDCCBBAAu, *u32);
    }
    u16[0] = 0xBEEFu;
    u16[1] = 0xCAFEu;
    REG_CACHE_CTRL = CACHE_FLUSH_D;
    uint32_t cval = REG32(LPDDR_CACHED_BASE + 0x2000u);
    if (cval != 0xCAFEBEEFu) {
        lpddr_fail(2u, LPDDR_CACHED_BASE + 0x2000u, 0xCAFEBEEFu, cval);
    }

    // 3. Verify 20 ms auto-refresh retention (> 2,500 tREFI intervals)
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < 20000u) {
    }
    for (uint32_t b = 0; b < 4u; b++) {
        uint32_t off = (b << 23);
        uint32_t exp = 0xA55A0001u ^ (b << 24) ^ off;
        uint32_t got = REG32(LPDDR_UNCACHED_BASE + off);
        if (got != exp) {
            lpddr_fail(3u, LPDDR_UNCACHED_BASE + off, exp, got);
        }
    }

    uart_puts("LPDDR OK 32MB\n");
    uart_flush();
}

static void lpddr_calibrate(void)
{
    static const uint32_t pat[4] = {
        0xA55A1234u, 0x5AA55678u, 0x13579BDFu, 0x2468ACE0u
    };
    static const uint32_t taps[7] = { 4u, 3u, 5u, 2u, 6u, 1u, 0u };

    for (uint32_t i = 0; i < 4u; i++) {
        REG32(LPDDR_UNCACHED_BASE + (i * 4u)) = pat[i];
        REG32(LPDDR_UNCACHED_BASE + 16u + (i * 4u)) = ~pat[i];
    }

    int seen_zero = 0;
    int seen_ones = 0;
    int seen_other = 0;

    for (uint32_t t = 0; t < 7u; t++) {
        uint32_t tap = taps[t];
        REG_LPDDR_CAL = tap;

        int ok = 1;
        for (uint32_t i = 0; i < 4u; i++) {
            uint32_t w = REG32(LPDDR_UNCACHED_BASE + (i * 4u));
            if (w == 0u)
                seen_zero = 1;
            else if (w == 0xFFFFFFFFu)
                seen_ones = 1;
            else
                seen_other = 1;
            if (w != pat[i])
                ok = 0;
        }
        if (ok) {
            for (uint32_t i = 0; i < 4u; i++) {
                if (REG32(LPDDR_UNCACHED_BASE + 16u + (i * 4u)) != ~pat[i]) {
                    ok = 0;
                    break;
                }
            }
        }
        if (ok) {
            uart_puts("CAL TAP ");
            uart_putc((char)('0' + tap));
            uart_putc('\n');
            uart_flush();
            return;
        }
    }

    uart_puts("CAL FAIL\n");
    uart_flush();
    for (;;) {
        if ((REG_GPIO_IN & 1u) == 0u) {
            REG_GPIO_OUT = LED_RED_BIT;
        } else if (seen_other) {
            REG_GPIO_OUT = LED_GREEN_BIT | LED_BLUE_BIT;
        } else if (seen_zero && !seen_ones) {
            REG_GPIO_OUT = LED_BLUE_BIT;
        } else if (seen_ones && !seen_zero) {
            REG_GPIO_OUT = LED_RED_BIT | LED_BLUE_BIT;
        } else {
            REG_GPIO_OUT = LED_RED_BIT | LED_GREEN_BIT;
        }
    }
}

static void fallback_heartbeat(uint32_t magic)
{
    uart_puts("NO PTFW ");
    uart_puthex(magic);
    uart_putc('\n');
    uart_flush();
    lpddr_calibrate();
    lpddr_hw_selftest();
    for (;;) {
        uint32_t t = REG_TIME_US_LO;
        uint32_t leds = ((t >> 19) & 1u) ? LED_GREEN_BIT : 0u;
        if (REG_GPIO_IN & 1u)
            leds |= LED_BLUE_BIT;
        REG_GPIO_OUT = leds;
    }
}

void boot_main(void)
{
    REG_GPIO_OUT = LED_BLUE_BIT;

    // Wait for Mobile LPDDR JEDEC initialization before accessing SDRAM
    while ((REG_SYS_STATUS & (1u << 1)) == 0u) {
    }

    // Read 32-byte PTFW header at 0x0C0000
    ptfw_header_t hdr;
    uint8_t *hdr_bytes = (uint8_t *)&hdr;

    spi_begin_read(PTFW_FLASH_OFFSET);
    for (uint32_t i = 0; i < sizeof(hdr); i++) {
        hdr_bytes[i] = spi_xfer8(0xFFu);
    }
    spi_end();

    if (hdr.magic != PTFW_MAGIC || hdr.version != PTFW_VERSION) {
        fallback_heartbeat(hdr.magic);
    }

    if (crc32_ieee(hdr_bytes, sizeof(hdr) - 4u) != hdr.header_crc32) {
        halt_error("HDR ERR\n");
    }

    if (hdr.comp_size == 0u ||
        (sizeof(hdr) + hdr.comp_size) > PTFW_MAX_SLOT ||
        hdr.uncomp_size == 0u ||
        hdr.uncomp_size > 0x00100000u ||
        (hdr.load_addr & 3u) != 0u ||
        hdr.load_addr < LPDDR_CACHED_BASE ||
        hdr.load_addr > (LPDDR_CACHED_BASE + 0x000FFFFCu) ||
        hdr.entry_addr < hdr.load_addr ||
        hdr.entry_addr >= (hdr.load_addr + hdr.uncomp_size)) {
        halt_error("HDR ERR\n");
    }

    // Stream payload directly into destination memory (via D-cache or uncached alias)
    uint8_t *dst = (uint8_t *)hdr.load_addr;
    spi_begin_read(PTFW_FLASH_OFFSET + sizeof(hdr));
    if (hdr.flags & PTFW_FLAG_LZ4) {
        int out_len = lz4_decompress_stream(spi_stream_byte, 0,
                                            hdr.comp_size, dst, hdr.uncomp_size);
        spi_end();
        if (out_len < 0 || (uint32_t)out_len != hdr.uncomp_size) {
            halt_error("LZ4 ERR\n");
        }
    } else {
        for (uint32_t i = 0; i < hdr.uncomp_size; i++) {
            dst[i] = spi_xfer8(0xFFu);
        }
        spi_end();
    }

    if (crc32_ieee(dst, hdr.uncomp_size) != hdr.payload_crc32) {
        halt_error("CRC ERR\n");
    }

    // Flush I-cache & D-cache before jumping into loaded image
    REG_CACHE_CTRL = CACHE_FLUSH_I | CACHE_FLUSH_D;
    __asm__ volatile ("fence.i");

    REG_GPIO_OUT = LED_GREEN_BIT;
    uart_puts("BOOT OK\n");
    uart_flush();

    typedef void (*entry_fn_t)(void);
    entry_fn_t entry = (entry_fn_t)hdr.entry_addr;
    entry();

    halt_error("RET ERR\n");
}
