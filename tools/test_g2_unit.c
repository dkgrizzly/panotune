// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 20 G2 Host Unit + Sanitizer Tests:
// 16 MB Micron M25P128 (0x202018, 256 KB 0xD8 sectors), Golden & Factory-MAC Protection,
// 0x480000 Gateware / 0x900000 PTFW / 0x940000 PTCF Roundtrip,
// 0x980000 (26 x 256 KB = 6.5 MB) LittleFS Mount/RW/Remount, and OTA Target Validation.

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panotune_regs.h"
#include "spi_flash.h"
#include "fat32.h"
#include "vfs.h"
#include "clock_cron.h"
#include "ota_mgr.h"

_Static_assert(sizeof(panotune_cfg_t) == 480u, "panotune_cfg_t must be 480B");

static int g_is_g2 = 1;
int panotune_host_is_g2(void)
{
    return g_is_g2;
}

/* ------------------------------------------------------------------------- */
/* 16 MB Mock Micron M25P128 SPI NOR Flash (256 KB 0xD8 Sector Erase ONLY)   */
/* ------------------------------------------------------------------------- */
#define MOCK_G2_FLASH_SIZE (16u * 1024u * 1024u)
#define MOCK_G2_SECTOR     (256u * 1024u)

static uint8_t  g_flash[MOCK_G2_FLASH_SIZE];
static int      g_cs = 0;
static int      g_wel = 0;
static uint8_t  g_cmd = 0;
static uint32_t g_cmd_pos = 0;
static uint32_t g_addr = 0;
static uint32_t g_page_base = 0;
static uint8_t  g_page_off = 0;

void host_spi_cs(int assert)
{
    if (!assert && g_cs) {
        if (g_cmd == 0x02u || g_cmd == 0xD8u || g_cmd == 0x20u || g_cmd == 0x01u)
            g_wel = 0;
        g_cmd = 0;
        g_cmd_pos = 0;
    }
    g_cs = assert ? 1 : 0;
}

uint8_t host_spi_xfer(uint8_t v)
{
    if (!g_cs) return 0xFFu;
    if (g_cmd_pos == 0u) {
        g_cmd = v;
        g_cmd_pos = 1u;
        g_addr = 0u;
        if (g_cmd == 0x06u) g_wel = 1;
        else if (g_cmd == 0x04u) g_wel = 0;
        return 0xFFu;
    }
    uint32_t p = g_cmd_pos++;
    if (g_cmd == 0xABu) return (p == 4u) ? 0x17u : 0xFFu;
    if (g_cmd == 0x9Fu) {
        if (p == 1u) return 0x20u;
        if (p == 2u) return 0x20u;
        if (p == 3u) return (g_is_g2 == 1) ? 0x18u : ((g_is_g2 == 2) ? 0x17u : 0x16u); /* 16MB M25P128 vs 8MB M25P64 vs 4MB */
        return 0xFFu;
    }
    if (g_cmd == 0x05u) return g_wel ? 0x02u : 0x00u;
    if (g_cmd == 0x03u) {
        if (p <= 3u) { g_addr = (g_addr << 8) | v; return 0xFFu; }
        uint8_t out = g_flash[g_addr % MOCK_G2_FLASH_SIZE];
        g_addr++;
        return out;
    }
    if (g_cmd == 0x20u && p <= 3u) {
        g_addr = (g_addr << 8) | v;
        /* M25P128 does NOT support 4KB 0x20 erase; enforce G2 uses 0xD8 only */
        if (p == 3u && g_is_g2) {
            fprintf(stderr, "ERROR: M25P128 G2 must not issue 4KB 0x20 erase @ 0x%06x\n", g_addr);
            abort();
        }
        return 0xFFu;
    }
    if (g_cmd == 0xD8u && p <= 3u) {
        g_addr = (g_addr << 8) | v;
        if (p == 3u && g_wel) {
            uint32_t sec_sz = (g_is_g2 == 1) ? MOCK_G2_SECTOR : 0x10000u;
            uint32_t base = g_addr & ~(sec_sz - 1u);
            if (base + sec_sz <= MOCK_G2_FLASH_SIZE)
                memset(&g_flash[base], 0xFF, sec_sz);
        }
        return 0xFFu;
    }
    if (g_cmd == 0x02u) {
        if (p <= 3u) {
            g_addr = (g_addr << 8) | v;
            if (p == 3u) {
                g_page_base = g_addr & ~0xFFu;
                g_page_off  = (uint8_t)(g_addr & 0xFFu);
            }
            return 0xFFu;
        }
        if (g_wel && g_page_base < MOCK_G2_FLASH_SIZE) {
            g_flash[g_page_base + g_page_off] &= v;
            g_page_off++;
        }
        return 0xFFu;
    }
    return 0xFFu;
}

static uint32_t mock_spi_rdid(void *ctx) { (void)ctx; return spi_flash_rdid(); }
static uint8_t  mock_spi_rdsr(void *ctx) { (void)ctx; return spi_flash_rdsr(); }
static int mock_spi_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
    (void)ctx;
    return spi_flash_region_read(off, dst, len);
}
static int mock_spi_prog(void *ctx, uint32_t off, const void *src, uint32_t len)
{
    (void)ctx;
    return spi_flash_region_prog(off, src, len);
}
static int mock_spi_erase(void *ctx, uint32_t off)
{
    (void)ctx;
    return spi_flash_region_erase_4k(off);
}
static int mock_spi_sync(void *ctx)
{
    (void)ctx;
    return spi_flash_region_sync();
}

static uint32_t test_crc32(const uint8_t *data, uint32_t len)
{
    return spi_flash_crc32(data, len);
}

static const char *g_test_manifest = NULL;
static uint32_t mock_now_ms(void) { return 1000u; }
static int mock_net_ready(void) { return 1; }
static int mock_stream_idle(void) { return 1; }
static void mock_stop_pb(void) {}
static uint32_t mock_gw_rev(void) { return 0x0938dba9u; }
static const char *mock_fw_ver(void) { return "0.8.2"; }
static int mock_read_flash(uint32_t off, void *dst, uint32_t len)
{
    spi_flash_read(off, (uint8_t *)dst, len);
    return 0;
}
static int mock_write_flash(uint32_t off, const uint8_t *src, uint32_t len)
{
    return spi_flash_write_image(off, src, len);
}
static int mock_https_fetch(const char *url, uint8_t *out, uint32_t cap,
                            https_fetch_res_t *res_out)
{
    (void)url;
    if (!g_test_manifest) return -1;
    uint32_t n = (uint32_t)strlen(g_test_manifest);
    if (n > cap) return -2;
    memcpy(out, g_test_manifest, n);
    if (res_out) {
        memset(res_out, 0, sizeof(*res_out));
        res_out->ok             = 1;
        res_out->http_status    = 200;
        res_out->bytes_received = n;
        res_out->content_length = n;
    }
    return 0;
}

static uint8_t g_ota_stage[64u * 1024u];

static void build_valid_ptfw(uint8_t *out, uint32_t *out_len, const uint8_t *payload, uint32_t plen)
{
    ptfw_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic         = PTFW_MAGIC;
    hdr.version       = PTFW_VERSION;
    hdr.flags         = 0u;
    hdr.comp_size     = plen;
    hdr.uncomp_size   = plen;
    hdr.load_addr     = LPDDR_CACHED_BASE;
    hdr.entry_addr    = LPDDR_CACHED_BASE;
    hdr.payload_crc32 = test_crc32(payload, plen);
    hdr.header_crc32  = test_crc32((const uint8_t *)&hdr, (uint32_t)(sizeof(hdr) - 4u));
    memcpy(out, &hdr, sizeof(hdr));
    memcpy(out + sizeof(hdr), payload, plen);
    *out_len = (uint32_t)sizeof(hdr) + plen;
}

int main(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    /* Populate G2 Golden MultiBoot (0x000000..0x47FFFF), Factory MAC (0x8C000D),
       and panog2_ldr Settings (0xFC0000..0xFFFFFF) sentinels */
    for (uint32_t i = 0u; i < 64u; i++) {
        g_flash[i] = 0xA5u;
        g_flash[0x47FF00u + i] = 0x5Au;
        g_flash[0xFC0000u + i] = 0x3Cu;
    }
    g_flash[0x8C000Du] = 0x44u;
    g_flash[0x8C000Eu] = 0x55u;
    g_flash[0x8C000Fu] = 0x66u;

    g_is_g2 = 1;
    assert(BOARD_IS_G2() == 1);
    assert(gateware_flash_offset() == 0x00480000u);
    assert(gateware_max_slot() == 0x00440000u);
    assert(ptfw_flash_offset() == 0x00900000u);
    assert(ptfw_max_slot() == 0x00040000u);
    assert(ptcf_flash_offset() == 0x00940000u);
    assert(flash_sector_size() == 0x00040000u);

    uint32_t rdid = spi_flash_rdid();
    assert(rdid == 0x202018u);
    assert(spi_flash_detect_bytes(rdid) == MOCK_G2_FLASH_SIZE);
    assert(strcmp(spi_flash_chip_name(rdid), "Micron M25P128 (16 MB)") == 0);

    /* Protected slot guards: Golden (0x000000) & Factory MAC (0x8C0000) must be rejected */
    uint8_t dummy_gw[128];
    memset(dummy_gw, 0xFF, sizeof(dummy_gw));
    dummy_gw[16] = 0xAAu; dummy_gw[17] = 0x99u; dummy_gw[18] = 0x55u; dummy_gw[19] = 0x66u;
    assert(spi_flash_write_image(0x000000u, dummy_gw, sizeof(dummy_gw)) == -4);
    assert(spi_flash_write_image(0x8C0000u, dummy_gw, sizeof(dummy_gw)) == -4);
    assert(spi_flash_write_image(0x0C0000u, dummy_gw, sizeof(dummy_gw)) == -4); /* G1 PTFW rejected on G2 */

    /* G2 MultiBoot gateware write @ 0x480000 */
    assert(spi_flash_write_image(0x480000u, dummy_gw, sizeof(dummy_gw)) == 0);
    assert(memcmp(&g_flash[0x480000u], dummy_gw, sizeof(dummy_gw)) == 0);

    /* G2 PTFW write @ 0x900000 */
    uint8_t payload[512];
    for (uint32_t i = 0u; i < sizeof(payload); i++)
        payload[i] = (uint8_t)(i ^ 0x5Cu);
    uint8_t ptfw_buf[600];
    uint32_t ptfw_len = 0u;
    build_valid_ptfw(ptfw_buf, &ptfw_len, payload, sizeof(payload));
    assert(spi_flash_write_image(0x900000u, ptfw_buf, ptfw_len) == 0);
    assert(memcmp(&g_flash[0x900000u], ptfw_buf, ptfw_len) == 0);

    /* G2 PTCF save/load @ 0x940000 */
    panotune_cfg_t cfg, cfg_rb;
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = PTCF_MAGIC;
    cfg.version = PTCF_VERSION;
    cfg.mac[0] = 0x00u; cfg.mac[1] = 0x1Cu; cfg.mac[2] = 0x02u;
    cfg.mac[3] = 0x44u; cfg.mac[4] = 0x55u; cfg.mac[5] = 0x66u;
    cfg.ota_mode = 2u;
    cfg.ota_hour = 5u;
    cfg.ota_minute = 30u;
    cfg.vga_show_dev_name = 1u;
    strcpy(cfg.device_name, "Living Room G2");
    assert(ptcf_save(&cfg, 0) == 0);
    assert(ptcf_load(&cfg_rb) == 0);
    assert(memcmp(cfg_rb.mac, cfg.mac, 6) == 0);
    assert(cfg_rb.ota_mode == 2u && cfg_rb.ota_minute == 30u);
    assert(strcmp(cfg_rb.device_name, "Living Room G2") == 0);
    assert(cfg_rb.vga_show_dev_name == 1u);

    /* Verify Golden MultiBoot and Factory MAC remained 100% untouched */
    for (uint32_t i = 0u; i < 64u; i++) {
        assert(g_flash[i] == 0xA5u);
        assert(g_flash[0x47FF00u + i] == 0x5Au);
    }
    assert(g_flash[0x8C000Du] == 0x44u && g_flash[0x8C000Eu] == 0x55u && g_flash[0x8C000Fu] == 0x66u);

    /* G2 Rev B 6.25 MB (1600 x 4 KB cached blocks on 256 KB sectors) LittleFS mount / RW / remount */
    spi_flash_region_reset_cache();
    vfs_fs_t vfs;
    vfs_init(&vfs, NULL);
    vfs_spi_ops_t ops = {
        .rdid     = mock_spi_rdid,
        .rdsr     = mock_spi_rdsr,
        .read     = mock_spi_read,
        .prog     = mock_spi_prog,
        .erase_4k = mock_spi_erase,
        .sync     = mock_spi_sync,
        .ctx      = NULL
    };
    assert(vfs_spi_init(&vfs, &ops) == 0);
    assert(vfs.spi_present == 1u);
    assert(vfs.spi_mounted == 1u);
    assert(vfs.spifs_offset == 0x980000u);
    assert(vfs.spifs_size == 0x640000u);
    assert(vfs.spifs_block_size == 4096u);
    assert(vfs.spifs_block_count == 1600u);
    uint32_t sp_tot = 0u, sp_used = 0u, sp_free = 0u;
    assert(vfs_spi_stats(&vfs, &sp_tot, &sp_used, &sp_free) == 0);
    assert(sp_tot == 0x640000u);

    vfs_file_t f;
    static const struct { const char *path; uint32_t sz; uint8_t seed; } test_files[15] = {
        { "/pmods/icecast.pmod", 12000u, 0x11u },
        { "/pmods/tls.pmod", 324000u, 0x22u },
        { "/pmods/mp3.pmod", 43000u, 0x33u },
        { "/pmods/flac.pmod", 18000u, 0x44u },
        { "/pmods/opus.pmod", 129000u, 0x55u },
        { "/pmods/vorbis.pmod", 92000u, 0x66u },
        { "/pmods/maxmod.pmod", 55000u, 0x77u },
        { "/pmods/jpeg.pmod", 12040u, 0x88u },
        { "/pmods/png.pmod", 11180u, 0x99u },
        { "/pmods/sendspin.pmod", 50000u, 0xAAu },
        { "/pmods-disabled/slimproto.pmod", 12000u, 0xBBu },
        { "/pmods-disabled/snapcast.pmod", 13000u, 0xCCu },
        { "/pmods-disabled/mpd.pmod", 27000u, 0xDDu },
        { "/pmods-disabled/rtp_udp.pmod", 5200u, 0xEEu },
        { "/ssl/ca-certificates.crt", 222000u, 0x17u }
    };
    uint8_t *wbuf = (uint8_t *)malloc(330000u);
    assert(wbuf != NULL);
    for (uint32_t fi = 0u; fi < 15u; fi++) {
        for (uint32_t b = 0u; b < test_files[fi].sz; b++)
            wbuf[b] = (uint8_t)(b ^ test_files[fi].seed ^ (b >> 8));
        assert(vfs_create(&vfs, test_files[fi].path, &f) == 0);
        assert(vfs_write(&vfs, &f, wbuf, test_files[fi].sz) == (int)test_files[fi].sz);
        assert(vfs_close(&vfs, &f) == 0);
    }

    assert(vfs_spi_stats(&vfs, &sp_tot, &sp_used, &sp_free) == 0);
    assert(sp_used < (1500u * 1024u) && sp_free > (4500u * 1024u));

    /* Remount cleanly (must reset software cache & read from actual mock flash!) */
    spi_flash_region_reset_cache();
    assert(vfs_spi_init(&vfs, &ops) == 0);
    assert(vfs.spi_mounted == 1u);
    for (uint32_t fi = 0u; fi < 15u; fi++) {
        assert(vfs_open(&vfs, test_files[fi].path, &f) == 0);
        assert(f.size == test_files[fi].sz);
        assert(vfs_read(&vfs, &f, wbuf, test_files[fi].sz) == (int)test_files[fi].sz);
        assert(vfs_close(&vfs, &f) == 0);
        for (uint32_t b = 0u; b < test_files[fi].sz; b++)
            assert(wbuf[b] == (uint8_t)(b ^ test_files[fi].seed ^ (b >> 8)));
    }
    free(wbuf);

    /* Verify Golden MultiBoot, Factory MAC, and panog2_ldr Settings remained 100% untouched */
    for (uint32_t i = 0u; i < 64u; i++) {
        assert(g_flash[i] == 0xA5u);
        assert(g_flash[0x47FF00u + i] == 0x5Au);
        assert(g_flash[0xFC0000u + i] == 0x3Cu);
    }
    assert(g_flash[0x8C000Du] == 0x44u && g_flash[0x8C000Eu] == 0x55u && g_flash[0x8C000Fu] == 0x66u);

    /* OTA target validation: reject panologic-g1 on G2, accept panologic-g2 */
    ota_ops_t ota_ops;
    memset(&ota_ops, 0, sizeof(ota_ops));
    ota_ops.now_ms                    = mock_now_ms;
    ota_ops.net_ready                 = mock_net_ready;
    ota_ops.stream_is_idle_or_standby = mock_stream_idle;
    ota_ops.stop_playback             = mock_stop_pb;
    ota_ops.get_gw_rev                = mock_gw_rev;
    ota_ops.get_fw_version            = mock_fw_ver;
    ota_ops.read_flash                = mock_read_flash;
    ota_ops.write_flash_image         = mock_write_flash;
    ota_ops.https_fetch_url           = mock_https_fetch;
    ota_ops.vfs                       = &vfs;
    ota_ops.stage_buf                 = g_ota_stage;
    ota_ops.stage_cap                 = sizeof(g_ota_stage);
    ota_mgr_init(&ota_ops);
    ota_mgr_apply_cfg(OTA_MODE_CHECK, 4u, 0u, "https://example.test/manifest.json", 0u, 0u);

    g_test_manifest =
        "{\"schema\":1,\"version\":\"99.9.9\",\"target\":\"panologic-g1\","
        "\"firmware\":{\"url\":\"https://example.test/fw.ptfw\",\"size\":1024,"
        "\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}}";
    assert(ota_mgr_check(0) != 0);

    g_test_manifest =
        "{\"schema\":1,\"version\":\"99.9.9\",\"target\":\"panologic-g2\","
        "\"firmware\":{\"url\":\"https://example.test/fw.ptfw\",\"size\":1024,"
        "\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}}";
    assert(ota_mgr_check(0) == 0);
    assert(ota_mgr_status()->update_available == 1u);

    /* G2 Rev C (XC6SLX100-3, 8 MB M25P64 RDID=0x202017, 64 KB sectors, 1.125 MB SPIFS) */
    g_is_g2 = 2;
    assert(BOARD_IS_G2() == 1 && BOARD_IS_G2C() == 1);
    assert(gateware_flash_offset() == 0x00280000u);
    assert(gateware_max_slot() == 0x00330000u);
    assert(ptfw_flash_offset() == 0x005B0000u);
    assert(ptcf_flash_offset() == 0x005F0000u);
    assert(flash_sector_size() == 0x00010000u);

    memset(g_flash, 0xFF, 0x800000u);
    for (uint32_t i = 0u; i < 64u; i++) {
        g_flash[i] = 0x71u;
        g_flash[0x27FF00u + i] = 0x72u;
        g_flash[0x6B0000u + i] = 0x73u;
        g_flash[0x6C0000u + i] = 0x74u;
        g_flash[0x7F0000u + i] = 0x75u;
    }
    assert(spi_flash_write_image(0x000000u, dummy_gw, sizeof(dummy_gw)) == -4);
    assert(spi_flash_write_image(0x6B0000u, dummy_gw, sizeof(dummy_gw)) == -4);
    assert(spi_flash_write_image(0x6C0000u, dummy_gw, sizeof(dummy_gw)) == -4);
    assert(spi_flash_write_image(0x7F0000u, dummy_gw, sizeof(dummy_gw)) == -4);
    assert(spi_flash_write_image(0x280000u, dummy_gw, sizeof(dummy_gw)) == 0);

    spi_flash_region_reset_cache();
    assert(vfs_spi_init(&vfs, &ops) == 0);
    assert(vfs.spifs_offset == 0x6D0000u && vfs.spifs_size == 0x120000u);
    assert(vfs.spifs_block_size == 4096u && vfs.spifs_block_count == 288u);
    const char *cmsg = "Panologic G2 Rev C 1.125MB LittleFS check";
    assert(vfs_create(&vfs, "/pmods/g2c.txt", &f) == 0);
    assert(vfs_write(&vfs, &f, cmsg, (uint32_t)strlen(cmsg)) == (int)strlen(cmsg));
    assert(vfs_close(&vfs, &f) == 0);
    spi_flash_region_reset_cache();
    assert(vfs_spi_init(&vfs, &ops) == 0);
    char crdbuf[64] = "";
    assert(vfs_open(&vfs, "/pmods/g2c.txt", &f) == 0);
    assert(vfs_read(&vfs, &f, crdbuf, sizeof(crdbuf) - 1u) == (int)strlen(cmsg));
    assert(vfs_close(&vfs, &f) == 0);
    assert(strcmp(crdbuf, cmsg) == 0);
    for (uint32_t i = 0u; i < 64u; i++) {
        assert(g_flash[i] == 0x71u && g_flash[0x27FF00u + i] == 0x72u);
        assert(g_flash[0x6B0000u + i] == 0x73u && g_flash[0x6C0000u + i] == 0x74u);
        assert(g_flash[0x7F0000u + i] == 0x75u);
    }

    /* Async PTCF save & requeue while busy (prevents CPU spikes during UI/VU theme switches) */
    cfg.vga_ui_theme = 1u;
    cfg.vga_vu_mode  = 1u;
    cfg.vga_vu_style = 2u;
    cfg.vga_vu_theme = 5u;
    assert(ptcf_save_async_start(&cfg) == 0);
    assert(ptcf_save_async_busy() == 1);
    assert(ptcf_save_async_poll() == 0);
    assert(ptcf_save_async_busy() == 1);
    cfg.vga_ui_theme = 3u;
    cfg.vga_vu_mode  = 2u;
    cfg.vga_vu_style = 3u;
    cfg.vga_vu_theme = 11u;
    assert(ptcf_save_async_start(&cfg) == 0); /* requeues while first save is still in progress */
    assert(ptcf_save_async_flush() == 0);
    assert(ptcf_save_async_busy() == 0);
    assert(ptcf_load(&cfg_rb) == 0);
    assert(cfg_rb.vga_ui_theme == 3u && cfg_rb.vga_vu_mode == 2u &&
           cfg_rb.vga_vu_style == 3u && cfg_rb.vga_vu_theme == 11u);

    /* Ensure G1 mode still switches back cleanly when g_is_g2 == 0 */
    g_is_g2 = 0;
    assert(BOARD_IS_G2() == 0 && BOARD_IS_G2C() == 0);
    assert(ptcf_flash_offset() == 0x000F0000u);
    assert(ptfw_flash_offset() == 0x000C0000u);

    printf("PASS test_g2_unit: Rev B 16MB (6.25MB SPIFS) & Rev C 8MB (1.125MB SPIFS), 4KB sector cache & panog2_ldr guards verified!\n");
    return 0;
}
