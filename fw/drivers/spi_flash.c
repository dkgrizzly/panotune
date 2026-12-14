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
#ifdef SIM_M5B_SELFTEST
    REG_SPI_CTRL = (0u << 8) | (assert ? SPI_CS_ASSERT : 0u);
#else
    REG_SPI_CTRL = (2u << 8) | (assert ? SPI_CS_ASSERT : 0u);
#endif
    if (!assert)
        flash_delay_us(1u);
}
#endif

static int                  g_flash_woken = 0;
static spi_flash_yield_fn_t g_flash_yield_fn = 0;
static int                  g_flash_in_yield = 0;

void spi_flash_set_yield_fn(spi_flash_yield_fn_t fn)
{
    g_flash_yield_fn = fn;
}

static inline void flash_call_yield(void)
{
    if (g_flash_yield_fn && !g_flash_in_yield) {
        g_flash_in_yield = 1;
        g_flash_yield_fn();
        g_flash_in_yield = 0;
    }
}

int ptcf_save_async_flush(void);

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

static void spi_flash_read_raw(uint32_t addr, uint8_t *dst, uint32_t len)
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

void spi_flash_read(uint32_t addr, uint8_t *dst, uint32_t len)
{
    (void)ptcf_save_async_flush();
    spi_flash_read_raw(addr, dst, len);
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
    (void)ptcf_save_async_flush();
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
    if (rdid == 0x202018u) return "Micron M25P128 (16 MB)";
    if (rdid == 0xC22016u) return "Macronix MX25L32 (4 MB)";
    if (rdid == 0xEF4016u) return "Winbond W25Q32 (4 MB)";
    if (rdid == 0xC84016u) return "GigaDevice GD25Q32 (4 MB)";
    if (rdid == 0x202014u) return "ST/Micron M25P80 (1 MB)";
    if (rdid == 0xC22014u) return "Macronix MX25L80 (1 MB)";
    uint32_t cap = rdid & 0xFFu;
    if (cap == 0x18u) return "SPI NOR 128 Mbit (16 MB)";
    if (cap == 0x17u) return "SPI NOR 64 Mbit (8 MB)";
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
        flash_call_yield();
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

static void flash_erase_sector_64k_start(uint32_t addr)
{
    flash_wren();
    flash_cs(1);
    (void)flash_xfer8(0xD8u);
    (void)flash_xfer8((uint8_t)(addr >> 16));
    (void)flash_xfer8((uint8_t)(addr >> 8));
    (void)flash_xfer8((uint8_t)addr);
    flash_cs(0);
}

static int flash_erase_sector_64k(uint32_t addr)
{
    flash_erase_sector_64k_start(addr);
    return flash_wait_ready(4000000u);
}

static void flash_program_page_start(uint32_t addr, const uint8_t *src, uint32_t len)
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
}

static int flash_program_page(uint32_t addr, const uint8_t *src, uint32_t len)
{
    flash_program_page_start(addr, src, len);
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

    uint32_t gw_off   = gateware_flash_offset();
    uint32_t gw_max   = gateware_max_slot();
    uint32_t fw_off   = ptfw_flash_offset();
    uint32_t fw_max   = ptfw_max_slot();
    uint32_t cf_off   = ptcf_flash_offset();
    uint32_t sec_step = flash_sector_size();

    if (flash_off == gw_off) {
        if (len < 64u || len > gw_max || !has_xilinx_sync(data, len))
            return -2;
    } else if (flash_off == fw_off) {
        if (len < (uint32_t)sizeof(ptfw_header_t) || len > fw_max)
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
        return -4; // Hard-locked: only gateware and app slots permitted (Golden/MAC untouched)
    }

    if (BOARD_IS_G2C()) {
        if (flash_off == gw_off && (flash_off + len) > (G2C_GATEWARE_FLASH_OFFSET + G2C_GATEWARE_MAX_SLOT))
            return -4;
        if (flash_off == fw_off && (flash_off + len) > cf_off)
            return -4;
    } else if (BOARD_IS_G2()) {
        if (flash_off == gw_off && (flash_off + len) > 0x008C0000u)
            return -4;
        if (flash_off == fw_off && (flash_off + len) > cf_off)
            return -4;
    } else if ((flash_off + len) > cf_off) {
        return -4;
    }

    (void)ptcf_save_async_flush();
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    uint32_t rdid = spi_flash_rdid();
    if (rdid == 0u || rdid == 0xFFFFFFu)
        return -5;
    if (flash_clear_bp() != 0)
        return -6;

    for (uint32_t sec = flash_off; sec < (flash_off + len); sec += sec_step) {
        if (sec >= cf_off)
            return -4;
        if (BOARD_IS_G2C()) {
            if (sec < G2C_GATEWARE_FLASH_OFFSET ||
                (sec >= (G2C_GATEWARE_FLASH_OFFSET + G2C_GATEWARE_MAX_SLOT) && sec < fw_off))
                return -4;
        } else if (BOARD_IS_G2()) {
            if (sec < G2_GATEWARE_FLASH_OFFSET ||
                (sec >= 0x008C0000u && sec < G2_PTFW_FLASH_OFFSET))
                return -4;
        }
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
        spi_flash_read_raw(flash_off + off, rbuf, chunk);
        for (uint32_t i = 0u; i < chunk; i++) {
            if (rbuf[i] != data[off + i])
                return -9;
        }
        off += chunk;
    }
    return 0;
}

static inline uint32_t spifs_base(void)
{
    if (BOARD_IS_G2C()) return G2C_SPIFS_FLASH_OFFSET;
    if (BOARD_IS_G2())  return G2_SPIFS_FLASH_OFFSET;
    return SPIFS_FLASH_OFFSET;
}

static inline uint32_t spifs_size(void)
{
    if (BOARD_IS_G2C()) return G2C_SPIFS_FLASH_SIZE;
    if (BOARD_IS_G2())  return G2_SPIFS_FLASH_SIZE;
    return SPIFS_FLASH_SIZE;
}

static inline uint32_t spifs_phys_sector_bytes(void)
{
    return BOARD_IS_G2() ? flash_sector_size() : SPIFS_SECTOR_SIZE;
}

#ifdef SPI_FLASH_HOST_MOCK
static uint8_t g_sc_buf_host[G2_FLASH_SECTOR_SIZE];
static inline uint8_t *sc_buf(void) { return g_sc_buf_host; }
#else
static inline uint8_t *sc_buf(void) { return (uint8_t *)(uintptr_t)SPIFS_SECTOR_CACHE_ADDR; }
#endif

static uint8_t  g_sc_valid = 0u;
static uint8_t  g_sc_dirty = 0u;
static uint8_t  g_sc_needs_erase = 0u;
static uint32_t g_sc_sec_off = 0u;
static uint32_t g_sc_psec = 0u;
static uint8_t  g_sc_pg_dirty[128];

static int spifs_ensure_ready(void)
{
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    uint32_t min_end = spifs_base() + spifs_size() + (BOARD_IS_G2() ? flash_sector_size() : 0u);
    if (spi_flash_detect_bytes(spi_flash_rdid()) < min_end)
        return -1;
    return flash_clear_bp();
}

static __attribute__((unused)) int sc_page_has_non_ff(const uint8_t *p)
{
    for (uint32_t i = 0u; i < 256u; i++) {
        if (p[i] != 0xFFu)
            return 1;
    }
    return 0;
}

static __attribute__((unused)) int sc_flush(void)
{
    if (!g_sc_valid || !g_sc_dirty)
        return 0;
    uint32_t sz = spifs_size();
    if (g_sc_psec == 0u || (g_sc_sec_off + g_sc_psec) > sz)
        return -4;
    if (spifs_ensure_ready() != 0)
        return -2;
    uint32_t phys_base = spifs_base() + g_sc_sec_off;
    uint8_t *buf = sc_buf();
    uint32_t npages = g_sc_psec >> 8;

    if (g_sc_needs_erase) {
        if (flash_erase_sector_64k(phys_base) != 0)
            return -5;
        for (uint32_t pg = 0u; pg < npages; pg++) {
            const uint8_t *p = buf + (pg << 8);
            if (sc_page_has_non_ff(p)) {
                if (flash_program_page(phys_base + (pg << 8), p, 256u) != 0)
                    return -3;
            }
        }
    } else {
        for (uint32_t pg = 0u; pg < npages; pg++) {
            if ((g_sc_pg_dirty[pg >> 3] & (uint8_t)(1u << (pg & 7u))) != 0u) {
                if (flash_program_page(phys_base + (pg << 8), buf + (pg << 8), 256u) != 0)
                    return -3;
            }
        }
    }

    g_sc_dirty = 0u;
    g_sc_needs_erase = 0u;
    for (uint32_t i = 0u; i < sizeof(g_sc_pg_dirty); i++)
        g_sc_pg_dirty[i] = 0u;
    return 0;
}

static __attribute__((unused)) int sc_load(uint32_t sec_off)
{
    uint32_t psec = spifs_phys_sector_bytes();
    if (g_sc_valid && g_sc_sec_off == sec_off && g_sc_psec == psec)
        return 0;
    if (g_sc_valid && g_sc_dirty) {
        int rc = sc_flush();
        if (rc != 0)
            return rc;
    }
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    uint32_t base = spifs_base();
    uint32_t min_end = base + spifs_size() + flash_sector_size();
    if (spi_flash_detect_bytes(spi_flash_rdid()) < min_end)
        return -2;
    spi_flash_read(base + sec_off, sc_buf(), psec);
    g_sc_valid = 1u;
    g_sc_dirty = 0u;
    g_sc_needs_erase = 0u;
    g_sc_sec_off = sec_off;
    g_sc_psec = psec;
    for (uint32_t i = 0u; i < sizeof(g_sc_pg_dirty); i++)
        g_sc_pg_dirty[i] = 0u;
    return 0;
}

void spi_flash_region_reset_cache(void)
{
    g_sc_valid = 0u;
    g_sc_dirty = 0u;
    g_sc_needs_erase = 0u;
    g_sc_sec_off = 0u;
    g_sc_psec = 0u;
    for (uint32_t i = 0u; i < sizeof(g_sc_pg_dirty); i++)
        g_sc_pg_dirty[i] = 0u;
}

#ifdef SIM_M5B_SELFTEST
#define SPIFS_USE_SECTOR_CACHE() (0)
#else
#define SPIFS_USE_SECTOR_CACHE() (BOARD_IS_G2())
#endif

int spi_flash_region_sync(void)
{
    (void)ptcf_save_async_flush();
    if (!SPIFS_USE_SECTOR_CACHE())
        return 0;
    return sc_flush();
}

int spi_flash_region_read(uint32_t off, void *dst, uint32_t len)
{
    (void)ptcf_save_async_flush();
    uint32_t sz = spifs_size();
    if (!dst || off > sz || len > (sz - off))
        return -1;
    if (len == 0u)
        return 0;
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    uint32_t base = spifs_base();
    uint32_t min_end = base + sz + (BOARD_IS_G2() ? flash_sector_size() : 0u);
    if (spi_flash_detect_bytes(spi_flash_rdid()) < min_end)
        return -2;
    if (!SPIFS_USE_SECTOR_CACHE()) {
        spi_flash_read(base + off, (uint8_t *)dst, len);
        return 0;
    }

    uint32_t psec = spifs_phys_sector_bytes();
    uint8_t *out = (uint8_t *)dst;
    uint32_t done = 0u;
    while (done < len) {
        uint32_t cur = off + done;
        uint32_t sec_off = cur & ~(psec - 1u);
        uint32_t in_sec = cur - sec_off;
        uint32_t chunk = psec - in_sec;
        if (chunk > (len - done))
            chunk = len - done;
        if (g_sc_valid && g_sc_sec_off == sec_off && g_sc_psec == psec) {
            const uint8_t *sb = sc_buf() + in_sec;
            for (uint32_t i = 0u; i < chunk; i++)
                out[done + i] = sb[i];
        } else {
            spi_flash_read(base + cur, out + done, chunk);
        }
        done += chunk;
    }
    return 0;
}

int spi_flash_region_prog(uint32_t off, const void *src, uint32_t len)
{
    (void)ptcf_save_async_flush();
    uint32_t sz = spifs_size();
    if (!src || off > sz || len > (sz - off))
        return -1;
    if (len == 0u)
        return 0;
    if (!SPIFS_USE_SECTOR_CACHE()) {
        if (spifs_ensure_ready() != 0)
            return -2;
        uint32_t base = spifs_base();
        const uint8_t *p = (const uint8_t *)src;
        uint32_t done = 0u;
        while (done < len) {
            uint32_t addr = base + off + done;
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

    uint32_t psec = spifs_phys_sector_bytes();
    const uint8_t *p = (const uint8_t *)src;
    uint32_t done = 0u;
    while (done < len) {
        uint32_t cur = off + done;
        uint32_t sec_off = cur & ~(psec - 1u);
        uint32_t in_sec = cur - sec_off;
        uint32_t chunk = psec - in_sec;
        if (chunk > (len - done))
            chunk = len - done;
        if (sc_load(sec_off) != 0)
            return -2;
        uint8_t *sb = sc_buf();
        for (uint32_t i = 0u; i < chunk; i++) {
            uint32_t pos = in_sec + i;
            uint8_t old_v = sb[pos];
            uint8_t new_v = p[done + i];
            if (old_v != new_v) {
                if ((old_v & new_v) != new_v)
                    g_sc_needs_erase = 1u;
                sb[pos] = new_v;
                uint32_t pg = pos >> 8;
                g_sc_pg_dirty[pg >> 3] |= (uint8_t)(1u << (pg & 7u));
                g_sc_dirty = 1u;
            }
        }
        done += chunk;
    }
    return 0;
}

int spi_flash_region_erase_4k(uint32_t off)
{
    (void)ptcf_save_async_flush();
    uint32_t sz = spifs_size();
    if ((off & (SPIFS_SECTOR_SIZE - 1u)) != 0u || off >= sz)
        return -1;
    if (!SPIFS_USE_SECTOR_CACHE()) {
        if (spifs_ensure_ready() != 0)
            return -2;
        return flash_erase_sector_4k(spifs_base() + off);
    }

    uint32_t psec = spifs_phys_sector_bytes();
    uint32_t sec_off = off & ~(psec - 1u);
    uint32_t in_sec = off - sec_off;
    if (sc_load(sec_off) != 0)
        return -2;
    uint8_t *sb = sc_buf() + in_sec;
    int any_non_ff = 0;
    for (uint32_t i = 0u; i < SPIFS_SECTOR_SIZE; i++) {
        if (sb[i] != 0xFFu) {
            any_non_ff = 1;
            sb[i] = 0xFFu;
        }
    }
    if (any_non_ff) {
        g_sc_dirty = 1u;
        g_sc_needs_erase = 1u;
    }
    return 0;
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

static int ptcf_load_raw(panotune_cfg_t *cfg)
{
    if (!cfg)
        return -1;
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    uint8_t *bytes = (uint8_t *)cfg;
    spi_flash_read_raw(ptcf_flash_offset(), bytes, (uint32_t)sizeof(*cfg));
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

int ptcf_load(panotune_cfg_t *cfg)
{
    (void)ptcf_save_async_flush();
    return ptcf_load_raw(cfg);
}

static void ptcf_prepare_cfg(panotune_cfg_t *c_out, const panotune_cfg_t *cfg_in)
{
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
    *c_out = c;
}

typedef enum {
    PTCF_AS_IDLE = 0,
    PTCF_AS_ERASING,
    PTCF_AS_PROG
} ptcf_async_state_t;

static ptcf_async_state_t g_ptcf_async_state = PTCF_AS_IDLE;
static panotune_cfg_t     g_ptcf_async_cfg;
static panotune_cfg_t     g_ptcf_async_next;
static int                g_ptcf_async_requeue = 0;
static uint32_t           g_ptcf_async_off = 0u;
static uint32_t           g_ptcf_async_t0_us = 0u;
static int                g_ptcf_async_last_rc = 0;

static int ptcf_async_begin_erase(void)
{
    if (!g_flash_woken)
        (void)spi_flash_wakeup();
    if (flash_clear_bp() != 0)
        return -6;
    g_ptcf_async_off = 0u;
    flash_erase_sector_64k_start(ptcf_flash_offset());
    g_ptcf_async_t0_us = flash_now_us();
    g_ptcf_async_state = PTCF_AS_ERASING;
    return 0;
}

static int ptcf_async_issue_next_page(void)
{
    const uint32_t total = (uint32_t)sizeof(g_ptcf_async_cfg);
    if (g_ptcf_async_off >= total) {
        panotune_cfg_t rb;
        int vrc = 0;
        if (ptcf_load_raw(&rb) != 0) {
            vrc = -4;
        } else {
            const uint8_t *pa = (const uint8_t *)&g_ptcf_async_cfg;
            const uint8_t *pb = (const uint8_t *)&rb;
            for (uint32_t i = 0u; i < total; i++) {
                if (pa[i] != pb[i]) {
                    vrc = -5;
                    break;
                }
            }
        }
        g_ptcf_async_last_rc = vrc;
        if (g_ptcf_async_requeue) {
            g_ptcf_async_cfg = g_ptcf_async_next;
            g_ptcf_async_requeue = 0;
            int erc = ptcf_async_begin_erase();
            if (erc != 0) {
                g_ptcf_async_last_rc = erc;
                g_ptcf_async_state = PTCF_AS_IDLE;
                return erc;
            }
            return 0;
        }
        g_ptcf_async_state = PTCF_AS_IDLE;
        return vrc;
    }

    uint32_t cur = ptcf_flash_offset() + g_ptcf_async_off;
    uint32_t page_rem = 256u - (cur & 0xFFu);
    uint32_t chunk = total - g_ptcf_async_off;
    if (chunk > page_rem)
        chunk = page_rem;
    const uint8_t *src = (const uint8_t *)&g_ptcf_async_cfg;
    flash_program_page_start(cur, src + g_ptcf_async_off, chunk);
    g_ptcf_async_off += chunk;
    g_ptcf_async_t0_us = flash_now_us();
    g_ptcf_async_state = PTCF_AS_PROG;
    return 0;
}

int ptcf_save_async_busy(void)
{
    return (g_ptcf_async_state != PTCF_AS_IDLE) ? 1 : 0;
}

int ptcf_save_async_start(const panotune_cfg_t *cfg_in)
{
    if (!cfg_in || !ptcf_validate_mac(cfg_in->mac))
        return -1;

    panotune_cfg_t prep;
    ptcf_prepare_cfg(&prep, cfg_in);

    if (g_ptcf_async_state != PTCF_AS_IDLE) {
        g_ptcf_async_next = prep;
        g_ptcf_async_requeue = 1;
        return 0;
    }

    g_ptcf_async_cfg = prep;
    g_ptcf_async_requeue = 0;
    g_ptcf_async_last_rc = 0;
    int rc = ptcf_async_begin_erase();
    if (rc != 0) {
        g_ptcf_async_last_rc = rc;
        g_ptcf_async_state = PTCF_AS_IDLE;
    }
    return rc;
}

int ptcf_save_async_poll(void)
{
    if (g_ptcf_async_state == PTCF_AS_IDLE)
        return 0;
    if (g_ptcf_async_state == PTCF_AS_ERASING) {
        if ((flash_rdsr() & 0x01u) == 0u)
            return ptcf_async_issue_next_page();
        if ((flash_now_us() - g_ptcf_async_t0_us) > 4000000u) {
            g_ptcf_async_requeue = 0;
            g_ptcf_async_last_rc = -2;
            g_ptcf_async_state = PTCF_AS_IDLE;
            return -2;
        }
        return 0;
    }
    if (g_ptcf_async_state == PTCF_AS_PROG) {
        if ((flash_rdsr() & 0x01u) == 0u)
            return ptcf_async_issue_next_page();
        if ((flash_now_us() - g_ptcf_async_t0_us) > 50000u) {
            g_ptcf_async_requeue = 0;
            g_ptcf_async_last_rc = -3;
            g_ptcf_async_state = PTCF_AS_IDLE;
            return -3;
        }
        return 0;
    }
    return 0;
}

int ptcf_save_async_flush(void)
{
    int rc = 0;
    while (ptcf_save_async_busy()) {
        int prc = ptcf_save_async_poll();
        if (prc != 0)
            rc = prc;
        if (ptcf_save_async_busy())
            flash_call_yield();
    }
    return (rc != 0) ? rc : g_ptcf_async_last_rc;
}

int ptcf_save(const panotune_cfg_t *cfg_in, int dry_run)
{
    if (!cfg_in || !ptcf_validate_mac(cfg_in->mac))
        return -1;

    panotune_cfg_t c;
    ptcf_prepare_cfg(&c, cfg_in);

    if (dry_run)
        return 0;

    (void)ptcf_save_async_flush();

    // Hard-locked solely to ptcf_flash_offset() (G1: 0x0F0000, G2: 0x940000); bitstream/fw sectors are untouched.
    const uint32_t addr = ptcf_flash_offset();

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
    if (ptcf_load_raw(&rb) != 0)
        return -4;
    const uint8_t *pa = (const uint8_t *)&c;
    const uint8_t *pb = (const uint8_t *)&rb;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(c); i++) {
        if (pa[i] != pb[i])
            return -5;
    }
    return 0;
}
