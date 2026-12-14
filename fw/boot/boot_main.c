// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune 8 KB BRAM Bootloader: SPI M25P80 / PTCF Config -> LPDDR Calibrate -> Netboot or PTFW

#include <stdint.h>
#include "panotune_regs.h"
#include "boot_internal.h"

extern int lz4_decompress_stream(uint8_t (*read_byte)(void *), void *ctx,
                                 uint32_t comp_size, uint8_t *dst, uint32_t max_uncomp);

uint32_t g_gpio_rst_mask = 0u;

void set_leds(uint32_t led_bits)
{
    uint32_t cur = REG_GPIO_OUT & (GPIO_USB_RST_N | GPIO_UHUB_RST_N);
    REG_GPIO_OUT = g_gpio_rst_mask | cur | (led_bits & 7u);
}

void uart_putc(char c)
{
    while (REG_UART_STATUS & UART_TX_FULL) {
    }
    REG_UART_DATA = (uint32_t)(uint8_t)c;
}

void uart_puts(const char *s)
{
    while (*s) {
        uart_putc(*s++);
    }
}

void uart_puthex(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        uint32_t n = (v >> i) & 0xFu;
        uart_putc((char)(n < 10u ? ('0' + n) : ('A' + n - 10u)));
    }
}

void uart_flush(void)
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
    REG_SPI_CTRL = (1u << 8) | SPI_CS_ASSERT; // 12.5 MHz @ 25 MHz? Wait: div=1 gives 6.25 MHz @ 25 MHz
    (void)spi_xfer8(0x03u);
    (void)spi_xfer8((uint8_t)(flash_addr >> 16));
    (void)spi_xfer8((uint8_t)(flash_addr >> 8));
    (void)spi_xfer8((uint8_t)flash_addr);
}

static void spi_end(void)
{
    REG_SPI_CTRL = (1u << 8);
}

static void spi_wakeup(void)
{
    REG_SPI_CTRL = (1u << 8) | SPI_CS_ASSERT;
    (void)spi_xfer8(0xFFu);
    spi_end();
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < 10u) {
    }
    REG_SPI_CTRL = (1u << 8) | SPI_CS_ASSERT;
    (void)spi_xfer8(0xABu);
    (void)spi_xfer8(0x00u);
    (void)spi_xfer8(0x00u);
    (void)spi_xfer8(0x00u);
    (void)spi_xfer8(0xFFu);
    spi_end();
    t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < 100u) {
    }
}

static void spi_read_buf(uint32_t flash_addr, uint8_t *dst, uint32_t len)
{
    spi_begin_read(flash_addr);
    for (uint32_t i = 0; i < len; i++) {
        dst[i] = spi_xfer8(0xFFu);
    }
    spi_end();
}

static uint8_t spi_stream_byte(void *ctx)
{
    (void)ctx;
    return spi_xfer8(0xFFu);
}

uint32_t crc32_ieee(const uint8_t *data, uint32_t len)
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
    set_leds(LED_RED_BIT);
    uart_puts(msg);
    uart_flush();
    for (;;) {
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
            set_leds(LED_RED_BIT);
        } else {
            uint32_t slot = (REG_TIME_US_LO >> 18) & 0x7u;
            uint32_t leds = (got == 0u || got == 0xFFFFFFFFu) ? LED_BLUE_BIT : 0u;
            if (slot < (stage * 2u) && (slot & 1u) == 0u)
                leds |= LED_GREEN_BIT;
            set_leds(leds);
        }
    }
}

int lpddr_hw_selftest_ex(int halt_on_fail, uint32_t *fail_info)
{
    uint32_t stage = 1u;
    uint32_t f_addr = 0u, f_exp = 0u, f_got = 0u;

    for (uint32_t b = 0; b < 4u; b++) {
        for (uint32_t rs = 0; rs < 64u; rs++) {
            uint32_t off = (b << 23) | (rs << 17) | ((rs & 0x7u) << 4);
            REG32(LPDDR_UNCACHED_BASE + off) = 0xA55A0001u ^ (b << 24) ^ (rs << 12) ^ off;
        }
    }
    for (uint32_t b = 0; b < 4u; b++) {
        for (uint32_t rs = 0; rs < 64u; rs++) {
            uint32_t off = (b << 23) | (rs << 17) | ((rs & 0x7u) << 4);
            uint32_t exp = 0xA55A0001u ^ (b << 24) ^ (rs << 12) ^ off;
            uint32_t got = REG32(LPDDR_UNCACHED_BASE + off);
            if (got != exp) {
                f_addr = LPDDR_UNCACHED_BASE + off; f_exp = exp; f_got = got;
                goto fail;
            }
        }
    }

    stage = 2u;
    volatile uint32_t *u32 = (volatile uint32_t *)(LPDDR_UNCACHED_BASE + 0x2000u);
    volatile uint8_t  *u8  = (volatile uint8_t  *)(LPDDR_UNCACHED_BASE + 0x2000u);
    volatile uint16_t *u16 = (volatile uint16_t *)(LPDDR_UNCACHED_BASE + 0x2000u);
    *u32 = 0x11223344u;
    u8[0] = 0xAAu;
    u8[1] = 0xBBu;
    u8[2] = 0xCCu;
    u8[3] = 0xDDu;
    if (*u32 != 0xDDCCBBAAu) {
        f_addr = LPDDR_UNCACHED_BASE + 0x2000u; f_exp = 0xDDCCBBAAu; f_got = *u32;
        goto fail;
    }
    u16[0] = 0xBEEFu;
    u16[1] = 0xCAFEu;
    REG_CACHE_CTRL = CACHE_FLUSH_D;
    uint32_t cval = REG32(LPDDR_CACHED_BASE + 0x2000u);
    if (cval != 0xCAFEBEEFu) {
        f_addr = LPDDR_CACHED_BASE + 0x2000u; f_exp = 0xCAFEBEEFu; f_got = cval;
        goto fail;
    }

    stage = 3u;
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < 20000u) {
    }
    for (uint32_t b = 0; b < 4u; b++) {
        uint32_t off = (b << 23);
        uint32_t exp = 0xA55A0001u ^ (b << 24) ^ off;
        uint32_t got = REG32(LPDDR_UNCACHED_BASE + off);
        if (got != exp) {
            f_addr = LPDDR_UNCACHED_BASE + off; f_exp = exp; f_got = got;
            goto fail;
        }
    }

    uart_puts("LPDDR OK\n");
    uart_flush();
    return 0;

fail:
    if (fail_info) {
        fail_info[0] = stage;
        fail_info[1] = f_addr;
        fail_info[2] = f_exp;
        fail_info[3] = f_got;
    }
    if (halt_on_fail) {
        lpddr_fail(stage, f_addr, f_exp, f_got);
    }
    return -1;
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

    for (uint32_t t = 0; t < 7u; t++) {
        uint32_t tap = taps[t];
        REG_LPDDR_CAL = tap;

        int ok = 1;
        for (uint32_t i = 0; i < 4u; i++) {
            if (REG32(LPDDR_UNCACHED_BASE + (i * 4u)) != pat[i] ||
                REG32(LPDDR_UNCACHED_BASE + 16u + (i * 4u)) != ~pat[i]) {
                ok = 0;
                break;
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

    halt_error("CAL FAIL\n");
}

static void load_mac_from_flash(uint8_t mac[6])
{
    panotune_cfg_t cfg;
    uint8_t *bytes = (uint8_t *)&cfg;
    spi_read_buf(ptcf_flash_offset(), bytes, PTCF_V1_SIZE);

    if (cfg.magic == PTCF_MAGIC &&
        cfg.version == PTCF_VERSION &&
        crc32_ieee(bytes, PTCF_V1_SIZE - 4u) == cfg.crc32) {
        for (uint32_t i = 0; i < 6u; i++)
            mac[i] = cfg.mac[i];
        return;
    }

    if (BOARD_IS_G2C()) {
        uint8_t fac[3];
        spi_read_buf(G2C_FACTORY_MAC_OFFSET_A, fac, 3u);
        if ((fac[0] | fac[1] | fac[2]) == 0u || (fac[0] & fac[1] & fac[2]) == 0xFFu)
            spi_read_buf(G2C_FACTORY_MAC_OFFSET_B, fac, 3u);
        if ((fac[0] | fac[1] | fac[2]) != 0u && (fac[0] & fac[1] & fac[2]) != 0xFFu) {
            mac[0] = 0x00u; mac[1] = 0x1Cu; mac[2] = 0x02u;
            mac[3] = fac[0]; mac[4] = fac[1]; mac[5] = fac[2];
            return;
        }
    } else if (BOARD_IS_G2()) {
        uint8_t fac[3];
        spi_read_buf(G2_FACTORY_MAC_OFFSET, fac, 3u);
        if ((fac[0] | fac[1] | fac[2]) != 0u && (fac[0] & fac[1] & fac[2]) != 0xFFu) {
            mac[0] = 0x00u; mac[1] = 0x1Cu; mac[2] = 0x02u;
            mac[3] = fac[0]; mac[4] = fac[1]; mac[5] = fac[2];
            return;
        }
    }

    mac[0] = 0x00u; mac[1] = 0x1Cu; mac[2] = 0x02u;
    mac[3] = 0xBEu; mac[4] = 0xEFu; mac[5] = 0x99u;
}

void boot_main(void)
{
    set_leds(LED_BLUE_BIT);

    // Wait for Mobile LPDDR JEDEC initialization before accessing SDRAM
    while ((REG_SYS_STATUS & (1u << 1)) == 0u) {
    }

    lpddr_calibrate();
    spi_wakeup();

    uint8_t mac[6];
    load_mac_from_flash(mac);

    // Read 32-byte PTFW header (G1: 0x0C0000, G2: 0x900000)
    ptfw_header_t hdr;
    uint8_t *hdr_bytes = (uint8_t *)&hdr;
    spi_read_buf(ptfw_flash_offset(), hdr_bytes, sizeof(hdr));

    // Enter Ethernet netboot monitor if button is held or no valid PTFW image in flash
    if ((REG_GPIO_IN & 1u) != 0u || hdr.magic != PTFW_MAGIC || hdr.version != PTFW_VERSION) {
        eth_netboot_main(mac);
    }

    if (crc32_ieee(hdr_bytes, sizeof(hdr) - 4u) != hdr.header_crc32) {
        halt_error("HDR ERR\n");
    }

    if (hdr.comp_size == 0u ||
        (sizeof(hdr) + hdr.comp_size) > ptfw_max_slot() ||
        hdr.uncomp_size == 0u ||
        hdr.uncomp_size > 0x00100000u ||
        (hdr.load_addr & 3u) != 0u ||
        hdr.load_addr < LPDDR_CACHED_BASE ||
        hdr.load_addr > (LPDDR_CACHED_BASE + 0x000FFFFCu) ||
        hdr.entry_addr < hdr.load_addr ||
        hdr.entry_addr >= (hdr.load_addr + hdr.uncomp_size)) {
        halt_error("HDR ERR\n");
    }

    // Stream payload directly into destination memory (via D-cache)
    uint8_t *dst = (uint8_t *)hdr.load_addr;
    spi_begin_read(ptfw_flash_offset() + sizeof(hdr));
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

    set_leds(LED_GREEN_BIT);
    uart_puts("BOOT OK\n");
    uart_flush();

    typedef void (*entry_fn_t)(void);
    entry_fn_t entry = (entry_fn_t)hdr.entry_addr;
    entry();

    halt_error("RET ERR\n");
}
