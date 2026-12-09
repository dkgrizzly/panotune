// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune M25P80 SPI Flash Driver & Sector-Locked PTCF Config Writer (0x0F0000)

#include <stddef.h>
#include "spi_flash.h"

static inline uint8_t flash_xfer8(uint8_t v)
{
    REG_SPI_TXRX = (uint32_t)v;
    while (REG_SPI_STATUS & SPI_BUSY) {
    }
    return (uint8_t)REG_SPI_TXRX;
}

static inline void flash_delay_us(uint32_t us)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < us) {
    }
}

static inline void flash_cs(int assert)
{
    REG_SPI_CTRL = (2u << 8) | (assert ? SPI_CS_ASSERT : 0u);
    if (!assert)
        flash_delay_us(1u);
}

static int g_flash_woken = 0;

uint8_t spi_flash_wakeup(void)
{
    flash_cs(1);
    (void)flash_xfer8(0xFFu);
    flash_cs(0);
    flash_delay_us(10u);

    flash_cs(1);
    (void)flash_xfer8(0xABu); // Release from Deep Power-Down / Read Electronic Signature
    (void)flash_xfer8(0x00u);
    (void)flash_xfer8(0x00u);
    (void)flash_xfer8(0x00u);
    uint8_t sig = flash_xfer8(0xFFu);
    flash_cs(0);
    flash_delay_us(100u);
    g_flash_woken = 1;
    return sig;
}

uint32_t spi_flash_crc32(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

int ptcf_validate_mac(const uint8_t mac[6])
{
    if ((mac[0] & 0x01u) != 0u)
        return 0; // multicast/broadcast bit set
    uint32_t any = 0u;
    for (int i = 0; i < 6; i++)
        any |= mac[i];
    return any != 0u;
}

void spi_flash_read(uint32_t addr, uint8_t *dst, uint32_t len)
{
    flash_cs(1);
    (void)flash_xfer8(0x03u);
    (void)flash_xfer8((uint8_t)(addr >> 16));
    (void)flash_xfer8((uint8_t)(addr >> 8));
    (void)flash_xfer8((uint8_t)addr);
    for (uint32_t i = 0u; i < len; i++)
        dst[i] = flash_xfer8(0xFFu);
    flash_cs(0);
}

uint8_t spi_flash_rdsr(void)
{
    flash_cs(1);
    (void)flash_xfer8(0x05u);
    uint8_t sr = flash_xfer8(0xFFu);
    flash_cs(0);
    return sr;
}

uint32_t spi_flash_rdid(void)
{
    flash_cs(1);
    (void)flash_xfer8(0x9Fu);
    uint8_t b0 = flash_xfer8(0xFFu);
    uint8_t b1 = flash_xfer8(0xFFu);
    uint8_t b2 = flash_xfer8(0xFFu);
    flash_cs(0);
    return ((uint32_t)b0 << 16) | ((uint32_t)b1 << 8) | b2;
}

static uint8_t flash_rdsr(void)
{
    return spi_flash_rdsr();
}

static void flash_wren(void)
{
    flash_cs(1);
    (void)flash_xfer8(0x06u);
    flash_cs(0);
}

static int flash_wait_ready(uint32_t timeout_us)
{
    uint32_t t0 = REG_TIME_US_LO;
    for (;;) {
        if ((flash_rdsr() & 0x01u) == 0u)
            return 0;
        if ((REG_TIME_US_LO - t0) > timeout_us)
            return -1;
    }
}

_Static_assert(offsetof(panotune_cfg_t, ext_crc32) == 88u, "panotune_cfg_t v2 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext3_magic) == 92u, "panotune_cfg_t ext3 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext3_crc32) == 176u, "panotune_cfg_t v3 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext4_magic) == 180u, "panotune_cfg_t ext4 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext5_magic) == 192u, "panotune_cfg_t ext5 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext5_crc32) == 204u, "panotune_cfg_t v5 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext6_magic) == 208u, "panotune_cfg_t ext6 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext6_crc32) == 216u, "panotune_cfg_t v6 crc offset mismatch");
_Static_assert(sizeof(panotune_cfg_t) == 220u, "panotune_cfg_t size mismatch");

int ptcf_load(panotune_cfg_t *cfg)
{
    if (!cfg)
        return -1;
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    uint8_t *bytes = (uint8_t *)cfg;
    spi_flash_read(PTCF_FLASH_OFFSET, bytes, (uint32_t)sizeof(*cfg));
    if (cfg->magic != PTCF_MAGIC || cfg->version != PTCF_VERSION)
        return -2;
    uint32_t c = spi_flash_crc32(bytes, PTCF_V1_SIZE - 4u);
    if (c != cfg->crc32)
        return -3;
    if (!ptcf_validate_mac(cfg->mac))
        return -4;

    uint32_t ext2_len = PTCF_V2_SIZE - PTCF_V1_SIZE - 4u;
    if (cfg->ext_magic != PTCF_EXT_MAGIC ||
        (cfg->ext_size != (uint16_t)PTCF_V2_SIZE &&
         cfg->ext_size != (uint16_t)PTCF_V3_SIZE &&
         cfg->ext_size != (uint16_t)PTCF_V4_SIZE &&
         cfg->ext_size != (uint16_t)PTCF_V5_SIZE &&
         cfg->ext_size != (uint16_t)sizeof(*cfg)) ||
        spi_flash_crc32(bytes + PTCF_V1_SIZE, ext2_len) != cfg->ext_crc32) {
        for (uint32_t i = PTCF_V1_SIZE; i < PTCF_V2_SIZE; i++)
            bytes[i] = 0u;
    }

    uint32_t ext3_len = PTCF_V3_SIZE - PTCF_V2_SIZE - 4u;
    if (cfg->ext3_magic != PTCF_EXT3_MAGIC ||
        spi_flash_crc32(bytes + PTCF_V2_SIZE, ext3_len) != cfg->ext3_crc32) {
        for (uint32_t i = PTCF_V2_SIZE; i < PTCF_V3_SIZE; i++)
            bytes[i] = 0u;
    }
    cfg->device_name[PTCF_DEV_NAME_MAX - 1u] = 0;
    cfg->hostname[PTCF_HOST_NAME_MAX - 1u]    = 0;

    uint32_t ext4_len = PTCF_V4_SIZE - PTCF_V3_SIZE - 4u;
    if (cfg->ext4_magic != PTCF_EXT4_MAGIC ||
        spi_flash_crc32(bytes + PTCF_V3_SIZE, ext4_len) != cfg->ext4_crc32) {
        for (uint32_t i = PTCF_V3_SIZE; i < PTCF_V4_SIZE; i++)
            bytes[i] = 0u;
    }
    if (cfg->vga_vu_mode > 2u)
        cfg->vga_vu_mode = 0u;
    cfg->vga_led_theme = cfg->vga_led_theme ? 1u : 0u;

    uint32_t ext5_len = PTCF_V5_SIZE - PTCF_V4_SIZE - 4u;
    if (cfg->ext5_magic != PTCF_EXT5_MAGIC ||
        spi_flash_crc32(bytes + PTCF_V4_SIZE, ext5_len) != cfg->ext5_crc32) {
        for (uint32_t i = PTCF_V4_SIZE; i < PTCF_V5_SIZE; i++)
            bytes[i] = 0u;
    }
    if (cfg->vga_vu_style > 3u)
        cfg->vga_vu_style = 0u;
    if (cfg->vga_vu_theme > 11u)
        cfg->vga_vu_theme = 0u;
    cfg->vga_vu_led_theme = cfg->vga_vu_led_theme ? 1u : 0u;

    uint32_t ext6_len = (uint32_t)sizeof(*cfg) - PTCF_V5_SIZE - 4u;
    if (cfg->ext6_magic != PTCF_EXT6_MAGIC ||
        spi_flash_crc32(bytes + PTCF_V5_SIZE, ext6_len) != cfg->ext6_crc32) {
        for (uint32_t i = PTCF_V5_SIZE; i < (uint32_t)sizeof(*cfg); i++)
            bytes[i] = 0u;
    }
    if (cfg->vga_ui_theme >= 4u)
        cfg->vga_ui_theme = 0u;
    return 0;
}

int ptcf_save(const panotune_cfg_t *cfg_in, int dry_run)
{
    if (!cfg_in || !ptcf_validate_mac(cfg_in->mac))
        return -1;

    panotune_cfg_t c = *cfg_in;
    c.magic     = PTCF_MAGIC;
    c.version   = PTCF_VERSION;
    c.reserved0 = 0u;
    c.crc32     = spi_flash_crc32((const uint8_t *)&c, PTCF_V1_SIZE - 4u);
    c.ext_magic = PTCF_EXT_MAGIC;
    c.ext_size  = (uint16_t)PTCF_V2_SIZE;
    for (uint32_t i = 0u; i < LED_STATE_COUNT; i++) {
        if (c.led_states[i].speed == 0u)
            c.led_states[i].speed = 128u;
        c.led_states[i].rsv = 0u;
    }
    c.ext_crc32 = spi_flash_crc32(((const uint8_t *)&c) + PTCF_V1_SIZE,
                                  PTCF_V2_SIZE - PTCF_V1_SIZE - 4u);
    c.device_name[PTCF_DEV_NAME_MAX - 1u] = 0;
    c.hostname[PTCF_HOST_NAME_MAX - 1u]    = 0;
    c.ext3_magic = PTCF_EXT3_MAGIC;
    c.ext3_crc32 = spi_flash_crc32(((const uint8_t *)&c) + PTCF_V2_SIZE,
                                   PTCF_V3_SIZE - PTCF_V2_SIZE - 4u);
    c.ext4_magic = PTCF_EXT4_MAGIC;
    c.vga_vu_mode = (c.vga_vu_mode > 2u) ? 0u : c.vga_vu_mode;
    c.vga_led_theme = c.vga_led_theme ? 1u : 0u;
    c.ext4_rsv[0] = 0u;
    c.ext4_rsv[1] = 0u;
    c.ext4_crc32 = spi_flash_crc32(((const uint8_t *)&c) + PTCF_V3_SIZE,
                                   PTCF_V4_SIZE - PTCF_V3_SIZE - 4u);
    c.ext5_magic = PTCF_EXT5_MAGIC;
    c.vga_vu_style = (c.vga_vu_style > 3u) ? 0u : c.vga_vu_style;
    c.vga_vu_theme = (c.vga_vu_theme > 11u) ? 0u : c.vga_vu_theme;
    c.vga_vu_led_theme = c.vga_vu_led_theme ? 1u : 0u;
    for (uint32_t i = 0u; i < 4u; i++)
        c.ext5_rsv[i] = 0u;
    c.ext5_crc32 = spi_flash_crc32(((const uint8_t *)&c) + PTCF_V4_SIZE,
                                   PTCF_V5_SIZE - PTCF_V4_SIZE - 4u);
    c.ext6_magic   = PTCF_EXT6_MAGIC;
    c.vga_ui_theme = (c.vga_ui_theme >= 4u) ? 0u : c.vga_ui_theme;
    c.ext6_rsv[0]  = 0u;
    c.ext6_rsv[1]  = 0u;
    c.ext6_rsv[2]  = 0u;
    c.ext6_crc32   = spi_flash_crc32(((const uint8_t *)&c) + PTCF_V5_SIZE,
                                     (uint32_t)sizeof(c) - PTCF_V5_SIZE - 4u);

    if (dry_run)
        return 0;

    // Hard-locked solely to PTCF_FLASH_OFFSET (0x0F0000); bitstream/fw sectors are untouched.
    const uint32_t addr = PTCF_FLASH_OFFSET;

    if ((spi_flash_rdsr() & 0x1Cu) != 0u) {
        flash_wren();
        flash_cs(1);
        (void)flash_xfer8(0x01u); // WRSR: clear BP2..BP0 block protect bits
        (void)flash_xfer8(0x00u);
        flash_cs(0);
        if (flash_wait_ready(50000u) != 0 || (spi_flash_rdsr() & 0x1Cu) != 0u)
            return -6;
    }

    flash_wren();
    flash_cs(1);
    (void)flash_xfer8(0xD8u); // 64 KB Sector Erase
    (void)flash_xfer8((uint8_t)(addr >> 16));
    (void)flash_xfer8((uint8_t)(addr >> 8));
    (void)flash_xfer8((uint8_t)addr);
    flash_cs(0);
    if (flash_wait_ready(4000000u) != 0)
        return -2;

    flash_wren();
    flash_cs(1);
    (void)flash_xfer8(0x02u); // Page Program (32 bytes)
    (void)flash_xfer8((uint8_t)(addr >> 16));
    (void)flash_xfer8((uint8_t)(addr >> 8));
    (void)flash_xfer8((uint8_t)addr);
    const uint8_t *p = (const uint8_t *)&c;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(c); i++)
        (void)flash_xfer8(p[i]);
    flash_cs(0);
    if (flash_wait_ready(50000u) != 0)
        return -3;

    panotune_cfg_t rb;
    if (ptcf_load(&rb) != 0)
        return -4;
    const uint8_t *pa = (const uint8_t *)&c;
    const uint8_t *pb = (const uint8_t *)&rb;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(c); i++) {
        if (pa[i] != pb[i])
            return -5;
    }
    return 0;
}
