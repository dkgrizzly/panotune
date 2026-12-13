// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune M25P80 SPI Flash Driver & Sector-Locked PTCF Config Writer (0x0F0000)

#include <stddef.h>
#include "spi_flash.h"

#ifdef SPI_FLASH_HOST_MOCK
extern uint8_t host_spi_xfer(uint8_t v);
extern void    host_spi_cs(int assert);

static inline uint8_t flash_xfer8(uint8_t v)
{
    return host_spi_xfer(v);
}

static inline uint32_t flash_now_us(void)
{
    return 0u;
}

static inline void flash_delay_us(uint32_t us)
{
    (void)us;
}

static inline void flash_cs(int assert)
{
    host_spi_cs(assert);
}
#else
static inline uint8_t flash_xfer8(uint8_t v)
{
    REG_SPI_TXRX = (uint32_t)v;
    while (REG_SPI_STATUS & SPI_BUSY) {
    }
    return (uint8_t)REG_SPI_TXRX;
}

static inline uint32_t flash_now_us(void)
{
    return REG_TIME_US_LO;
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
#endif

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

uint32_t spi_flash_detect_bytes(uint32_t rdid)
{
    if (rdid == 0u || rdid == 0xFFFFFFu)
        return 0u;
    uint32_t cap = rdid & 0xFFu;
    if (cap >= 0x10u && cap <= 0x18u)
        return 1u << cap;
    return 0u;
}

const char *spi_flash_chip_name(uint32_t rdid)
{
    if (rdid == 0xC22016u) return "Macronix MX25L32 (4 MB)";
    if (rdid == 0xEF4016u) return "Winbond W25Q32 (4 MB)";
    if (rdid == 0xC84016u) return "GigaDevice GD25Q32 (4 MB)";
    if (rdid == 0x202014u) return "ST/Micron M25P80 (1 MB)";
    if (rdid == 0xC22014u) return "Macronix MX25L80 (1 MB)";
    uint32_t cap = rdid & 0xFFu;
    if (cap == 0x16u) return "SPI NOR 32 Mbit (4 MB)";
    if (cap == 0x15u) return "SPI NOR 16 Mbit (2 MB)";
    if (cap == 0x14u) return "SPI NOR 8 Mbit (1 MB)";
    return "Unknown SPI NOR";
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
    uint32_t t0 = flash_now_us();
    for (;;) {
        if ((flash_rdsr() & 0x01u) == 0u)
            return 0;
        if ((flash_now_us() - t0) > timeout_us)
            return -1;
    }
}

static int flash_clear_bp(void)
{
    if ((spi_flash_rdsr() & 0x3Cu) == 0u)
        return 0;
    flash_wren();
    flash_cs(1);
    (void)flash_xfer8(0x01u); // WRSR: clear BP3..BP0 block protect bits
    (void)flash_xfer8(0x00u);
    flash_cs(0);
    if (flash_wait_ready(50000u) != 0 || (spi_flash_rdsr() & 0x3Cu) != 0u)
        return -1;
    return 0;
}

static int flash_erase_sector_4k(uint32_t addr)
{
    flash_wren();
    flash_cs(1);
    (void)flash_xfer8(0x20u);
    (void)flash_xfer8((uint8_t)(addr >> 16));
    (void)flash_xfer8((uint8_t)(addr >> 8));
    (void)flash_xfer8((uint8_t)addr);
    flash_cs(0);
    return flash_wait_ready(1000000u);
}

static int flash_erase_sector_64k(uint32_t addr)
{
    flash_wren();
    flash_cs(1);
    (void)flash_xfer8(0xD8u);
    (void)flash_xfer8((uint8_t)(addr >> 16));
    (void)flash_xfer8((uint8_t)(addr >> 8));
    (void)flash_xfer8((uint8_t)addr);
    flash_cs(0);
    return flash_wait_ready(4000000u);
}

static int flash_program_page(uint32_t addr, const uint8_t *src, uint32_t len)
{
    flash_wren();
    flash_cs(1);
    (void)flash_xfer8(0x02u);
    (void)flash_xfer8((uint8_t)(addr >> 16));
    (void)flash_xfer8((uint8_t)(addr >> 8));
    (void)flash_xfer8((uint8_t)addr);
    for (uint32_t i = 0u; i < len; i++)
        (void)flash_xfer8(src[i]);
    flash_cs(0);
    return flash_wait_ready(50000u);
}

static int has_xilinx_sync(const uint8_t *data, uint32_t len)
{
    uint32_t lim = (len < 256u) ? len : 256u;
    for (uint32_t i = 0u; i + 4u <= lim; i++) {
        if (data[i] == 0xAAu && data[i + 1u] == 0x99u &&
            data[i + 2u] == 0x55u && data[i + 3u] == 0x66u)
            return 1;
    }
    return 0;
}

int spi_flash_write_image(uint32_t flash_off, const uint8_t *data, uint32_t len)
{
    if (!data || len == 0u)
        return -1;

    if (flash_off == GATEWARE_FLASH_OFFSET) {
        if (len < 64u || len > GATEWARE_MAX_SLOT || !has_xilinx_sync(data, len))
            return -2;
    } else if (flash_off == PTFW_FLASH_OFFSET) {
        if (len < (uint32_t)sizeof(ptfw_header_t) || len > PTFW_MAX_SLOT)
            return -3;
        ptfw_header_t hdr;
        uint8_t *hd = (uint8_t *)(void *)&hdr;
        for (uint32_t i = 0u; i < (uint32_t)sizeof(hdr); i++)
            hd[i] = data[i];
        if (hdr.magic != PTFW_MAGIC || hdr.version != PTFW_VERSION)
            return -3;
        if (spi_flash_crc32(data, (uint32_t)(sizeof(hdr) - 4u)) != hdr.header_crc32)
            return -3;
        if (hdr.comp_size == 0u || ((uint32_t)sizeof(hdr) + hdr.comp_size) != len ||
            hdr.uncomp_size == 0u || hdr.uncomp_size > 0x00100000u ||
            (hdr.load_addr & 3u) != 0u || hdr.load_addr < LPDDR_CACHED_BASE ||
            hdr.load_addr > (LPDDR_CACHED_BASE + 0x000FFFFCu) ||
            hdr.entry_addr < hdr.load_addr || hdr.entry_addr >= (hdr.load_addr + hdr.uncomp_size))
            return -3;
        if ((hdr.flags & PTFW_FLAG_LZ4) == 0u) {
            if (hdr.comp_size != hdr.uncomp_size ||
                spi_flash_crc32(data + sizeof(hdr), hdr.uncomp_size) != hdr.payload_crc32)
                return -3;
        }
    } else {
        return -4; // Hard-locked: only gateware (0x000000) and app (0x0C0000) slots permitted
    }

    if ((flash_off + len) > PTCF_FLASH_OFFSET)
        return -4;

    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    uint32_t rdid = spi_flash_rdid();
    if (rdid == 0u || rdid == 0xFFFFFFu)
        return -5;
    if (flash_clear_bp() != 0)
        return -6;

    for (uint32_t sec = flash_off; sec < (flash_off + len); sec += 0x10000u) {
        if (sec >= PTCF_FLASH_OFFSET)
            return -4;
        if (flash_erase_sector_64k(sec) != 0)
            return -7;
    }

    uint32_t off = 0u;
    while (off < len) {
        uint32_t addr = flash_off + off;
        uint32_t page_rem = 256u - (addr & 0xFFu);
        uint32_t chunk = len - off;
        if (chunk > page_rem)
            chunk = page_rem;
        if (flash_program_page(addr, data + off, chunk) != 0)
            return -8;
        off += chunk;
    }

    uint8_t rbuf[256];
    off = 0u;
    while (off < len) {
        uint32_t chunk = len - off;
        if (chunk > sizeof(rbuf))
            chunk = (uint32_t)sizeof(rbuf);
        spi_flash_read(flash_off + off, rbuf, chunk);
        for (uint32_t i = 0u; i < chunk; i++) {
            if (rbuf[i] != data[off + i])
                return -9;
        }
        off += chunk;
    }
    return 0;
}

static int spifs_ensure_4mb_ready(void)
{
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    if (spi_flash_detect_bytes(spi_flash_rdid()) < (SPIFS_FLASH_OFFSET + SPIFS_FLASH_SIZE))
        return -1;
    return flash_clear_bp();
}

int spi_flash_region_read(uint32_t off, void *dst, uint32_t len)
{
    if (!dst || off > SPIFS_FLASH_SIZE || len > (SPIFS_FLASH_SIZE - off))
        return -1;
    if (len == 0u)
        return 0;
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    if (spi_flash_detect_bytes(spi_flash_rdid()) < (SPIFS_FLASH_OFFSET + SPIFS_FLASH_SIZE))
        return -2;
    spi_flash_read(SPIFS_FLASH_OFFSET + off, (uint8_t *)dst, len);
    return 0;
}

int spi_flash_region_prog(uint32_t off, const void *src, uint32_t len)
{
    if (!src || off > SPIFS_FLASH_SIZE || len > (SPIFS_FLASH_SIZE - off))
        return -1;
    if (len == 0u)
        return 0;
    if (spifs_ensure_4mb_ready() != 0)
        return -2;
    const uint8_t *p = (const uint8_t *)src;
    uint32_t done = 0u;
    while (done < len) {
        uint32_t addr = SPIFS_FLASH_OFFSET + off + done;
        uint32_t page_rem = 256u - (addr & 0xFFu);
        uint32_t chunk = len - done;
        if (chunk > page_rem)
            chunk = page_rem;
        if (flash_program_page(addr, p + done, chunk) != 0)
            return -3;
        done += chunk;
    }
    return 0;
}

int spi_flash_region_erase_4k(uint32_t off)
{
    if ((off & (SPIFS_SECTOR_SIZE - 1u)) != 0u || off >= SPIFS_FLASH_SIZE)
        return -1;
    if (spifs_ensure_4mb_ready() != 0)
        return -2;
    return flash_erase_sector_4k(SPIFS_FLASH_OFFSET + off);
}

_Static_assert(offsetof(panotune_cfg_t, ext_crc32) == 88u, "panotune_cfg_t v2 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext3_magic) == 92u, "panotune_cfg_t ext3 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext3_crc32) == 176u, "panotune_cfg_t v3 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext4_magic) == 180u, "panotune_cfg_t ext4 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext5_magic) == 192u, "panotune_cfg_t ext5 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext5_crc32) == 204u, "panotune_cfg_t v5 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext6_magic) == 208u, "panotune_cfg_t ext6 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext6_crc32) == 216u, "panotune_cfg_t v6 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext7_magic) == 220u, "panotune_cfg_t ext7 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ntp_server) == 232u, "panotune_cfg_t ntp_server offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext7_crc32) == 296u, "panotune_cfg_t v7 crc offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext8_magic) == 300u, "panotune_cfg_t ext8 offset mismatch");
_Static_assert(offsetof(panotune_cfg_t, ext8_crc32) == 476u, "panotune_cfg_t v8 crc offset mismatch");
_Static_assert(sizeof(panotune_cfg_t) == 480u, "panotune_cfg_t size mismatch");

static void ptcf_set_ext7_defaults(panotune_cfg_t *c)
{
    static const char def_srv[] = "pool.ntp.org";
    uint8_t *bytes = (uint8_t *)c;
    for (uint32_t i = PTCF_V6_SIZE; i < PTCF_V7_SIZE; i++)
        bytes[i] = 0u;
    c->ntp_enabled   = 0u;
    c->ntp_hour      = 3u;
    c->ntp_minute    = 0u;
    c->vga_clock_en  = 0u;
    c->vga_clock_24h = 1u;
    c->tz_offset_min = 0;
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(def_srv)); i++)
        c->ntp_server[i] = def_srv[i];
}

static void ptcf_set_ext8_defaults(panotune_cfg_t *c)
{
    uint8_t *bytes = (uint8_t *)c;
    for (uint32_t i = PTCF_V7_SIZE; i < (uint32_t)sizeof(*c); i++)
        bytes[i] = 0u;
    c->ota_mode   = 0u;
    c->ota_hour   = 4u;
    c->ota_minute = 0u;
}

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
         cfg->ext_size != (uint16_t)PTCF_V6_SIZE &&
         cfg->ext_size != (uint16_t)PTCF_V7_SIZE &&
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

    uint32_t ext6_len = PTCF_V6_SIZE - PTCF_V5_SIZE - 4u;
    if (cfg->ext6_magic != PTCF_EXT6_MAGIC ||
        spi_flash_crc32(bytes + PTCF_V5_SIZE, ext6_len) != cfg->ext6_crc32) {
        for (uint32_t i = PTCF_V5_SIZE; i < PTCF_V6_SIZE; i++)
            bytes[i] = 0u;
    }
    if (cfg->vga_ui_theme >= 4u)
        cfg->vga_ui_theme = 0u;

    uint32_t ext7_len = PTCF_V7_SIZE - PTCF_V6_SIZE - 4u;
    if (cfg->ext7_magic != PTCF_EXT7_MAGIC ||
        spi_flash_crc32(bytes + PTCF_V6_SIZE, ext7_len) != cfg->ext7_crc32) {
        ptcf_set_ext7_defaults(cfg);
    }
    cfg->ntp_enabled   = cfg->ntp_enabled ? 1u : 0u;
    if (cfg->ntp_hour > 23u)
        cfg->ntp_hour = 3u;
    if (cfg->ntp_minute > 59u)
        cfg->ntp_minute = 0u;
    cfg->vga_clock_en  = cfg->vga_clock_en ? 1u : 0u;
    cfg->vga_clock_24h = cfg->vga_clock_24h ? 1u : 0u;
    if (cfg->tz_offset_min < -720 || cfg->tz_offset_min > 840)
        cfg->tz_offset_min = 0;
    cfg->ntp_server[PTCF_NTP_SRV_MAX - 1u] = 0;
    if (cfg->ntp_server[0] == 0) {
        static const char def_srv[] = "pool.ntp.org";
        for (uint32_t i = 0u; i < (uint32_t)sizeof(def_srv); i++)
            cfg->ntp_server[i] = def_srv[i];
    }

    uint32_t ext8_len = (uint32_t)sizeof(*cfg) - PTCF_V7_SIZE - 4u;
    if (cfg->ext8_magic != PTCF_EXT8_MAGIC ||
        spi_flash_crc32(bytes + PTCF_V7_SIZE, ext8_len) != cfg->ext8_crc32) {
        ptcf_set_ext8_defaults(cfg);
    }
    if (cfg->ota_mode > 3u)
        cfg->ota_mode = 0u;
    if (cfg->ota_hour > 23u)
        cfg->ota_hour = 4u;
    if (cfg->ota_minute > 59u)
        cfg->ota_minute = 0u;
    cfg->vga_show_dev_name     = cfg->vga_show_dev_name ? 1u : 0u;
    cfg->ota_gw_reboot_pending = cfg->ota_gw_reboot_pending ? 1u : 0u;
    cfg->ota_url[PTCF_OTA_URL_MAX - 1u] = 0;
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
                                     PTCF_V6_SIZE - PTCF_V5_SIZE - 4u);
    c.ext7_magic   = PTCF_EXT7_MAGIC;
    c.ntp_enabled  = c.ntp_enabled ? 1u : 0u;
    if (c.ntp_hour > 23u)
        c.ntp_hour = 3u;
    if (c.ntp_minute > 59u)
        c.ntp_minute = 0u;
    c.vga_clock_en  = c.vga_clock_en ? 1u : 0u;
    c.vga_clock_24h = c.vga_clock_24h ? 1u : 0u;
    c.ext7_rsv0     = 0u;
    if (c.tz_offset_min < -720 || c.tz_offset_min > 840)
        c.tz_offset_min = 0;
    c.ntp_server[PTCF_NTP_SRV_MAX - 1u] = 0;
    if (c.ntp_server[0] == 0) {
        static const char def_srv[] = "pool.ntp.org";
        for (uint32_t i = 0u; i < (uint32_t)sizeof(def_srv); i++)
            c.ntp_server[i] = def_srv[i];
    } else {
        uint32_t z = 0u;
        while (z < PTCF_NTP_SRV_MAX && c.ntp_server[z] != 0)
            z++;
        while (z < PTCF_NTP_SRV_MAX)
            c.ntp_server[z++] = 0;
    }
    c.ext7_crc32 = spi_flash_crc32(((const uint8_t *)&c) + PTCF_V6_SIZE,
                                   PTCF_V7_SIZE - PTCF_V6_SIZE - 4u);
    c.ext8_magic = PTCF_EXT8_MAGIC;
    if (c.ota_mode > 3u)
        c.ota_mode = 0u;
    if (c.ota_hour > 23u)
        c.ota_hour = 4u;
    if (c.ota_minute > 59u)
        c.ota_minute = 0u;
    c.vga_show_dev_name     = c.vga_show_dev_name ? 1u : 0u;
    c.ota_gw_reboot_pending = c.ota_gw_reboot_pending ? 1u : 0u;
    c.ext8_rsv[0] = 0u;
    c.ext8_rsv[1] = 0u;
    c.ext8_rsv[2] = 0u;
    c.ota_url[PTCF_OTA_URL_MAX - 1u] = 0;
    {
        uint32_t z = 0u;
        while (z < PTCF_OTA_URL_MAX && c.ota_url[z] != 0)
            z++;
        while (z < PTCF_OTA_URL_MAX)
            c.ota_url[z++] = 0;
    }
    c.ext8_crc32 = spi_flash_crc32(((const uint8_t *)&c) + PTCF_V7_SIZE,
                                   (uint32_t)sizeof(c) - PTCF_V7_SIZE - 4u);

    if (dry_run)
        return 0;

    // Hard-locked solely to PTCF_FLASH_OFFSET (0x0F0000); bitstream/fw sectors are untouched.
    const uint32_t addr = PTCF_FLASH_OFFSET;

    if (flash_clear_bp() != 0)
        return -6;

    if (flash_erase_sector_64k(addr) != 0)
        return -2;

    const uint8_t *src = (const uint8_t *)&c;
    uint32_t done = 0u;
    const uint32_t total = (uint32_t)sizeof(c);
    while (done < total) {
        uint32_t cur = addr + done;
        uint32_t page_rem = 256u - (cur & 0xFFu);
        uint32_t chunk = total - done;
        if (chunk > page_rem)
            chunk = page_rem;
        if (flash_program_page(cur, src + done, chunk) != 0)
            return -3;
        done += chunk;
    }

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
