// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 19 Host Unit Tests:
// SHA-256 NIST Vectors, SemVer, manifest.json, PTX8 PTCF 480B Flash Paging,
// /pmods vs /pmods-disabled Diff + SPIFS Mirror, Digest Rejection & 30s Idle Auto-Apply

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panotune_regs.h"
#include "spi_flash.h"
#include "clock_cron.h"
#include "fat32.h"
#include "vfs.h"
#include "pmod_loader.h"
#include "pmod_usb_mgr.h"
#include "ota_mgr.h"

_Static_assert(sizeof(panotune_cfg_t) == 480u, "panotune_cfg_t must be 480B");

/* ------------------------------------------------------------------------- */
/* 4 MB Mock SPI NOR Flash with 256B page wrap & 1->0 AND semantics          */
/* ------------------------------------------------------------------------- */
#define MOCK_FLASH_SIZE (4u * 1024u * 1024u)

static uint8_t  g_flash[MOCK_FLASH_SIZE];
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
    if (g_cmd == 0xABu) return (p == 4u) ? 0x15u : 0xFFu;
    if (g_cmd == 0x9Fu) {
        if (p == 1u) return 0xEFu;
        if (p == 2u) return 0x40u;
        if (p == 3u) return 0x16u; /* Winbond W25Q32 (4 MB) */
        return 0xFFu;
    }
    if (g_cmd == 0x05u) return g_wel ? 0x02u : 0x00u;
    if (g_cmd == 0x03u) {
        if (p <= 3u) { g_addr = (g_addr << 8) | v; return 0xFFu; }
        uint8_t out = g_flash[g_addr % MOCK_FLASH_SIZE];
        g_addr++;
        return out;
    }
    if (g_cmd == 0x20u && p <= 3u) { /* 4KB Sector Erase */
        g_addr = (g_addr << 8) | v;
        if (p == 3u && g_wel) {
            uint32_t base = g_addr & ~0xFFFu;
            if (base + 4096u <= MOCK_FLASH_SIZE)
                memset(&g_flash[base], 0xFF, 4096u);
        }
        return 0xFFu;
    }
    if (g_cmd == 0xD8u && p <= 3u) { /* 64KB Block Erase */
        g_addr = (g_addr << 8) | v;
        if (p == 3u && g_wel) {
            uint32_t base = g_addr & ~0xFFFFu;
            if (base + 0x10000u <= MOCK_FLASH_SIZE)
                memset(&g_flash[base], 0xFF, 0x10000u);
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
        if (g_wel && g_page_base < MOCK_FLASH_SIZE) {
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
static int mock_spi_erase_4k(void *ctx, uint32_t off)
{
    (void)ctx;
    return spi_flash_region_erase_4k(off);
}

/* ------------------------------------------------------------------------- */
/* RAM FAT32 USB Disk                                                        */
/* ------------------------------------------------------------------------- */
#define TEST_PART_LBA   2048u
#define TEST_TOT_SECS   67584u
#define TEST_DISK_SECS  (TEST_PART_LBA + TEST_TOT_SECS)
#define TEST_FAT_SECS   520u
#define TEST_RSVD_SECS  32u

typedef struct { uint8_t *img; uint32_t total_secs; } ram_disk_t;

static void wr16le(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static int ram_read(void *ctx, uint32_t lba, uint32_t count, void *buf)
{
    ram_disk_t *d = (ram_disk_t *)ctx;
    memcpy(buf, d->img + (size_t)lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ram_write(void *ctx, uint32_t lba, uint32_t count, const void *buf)
{
    ram_disk_t *d = (ram_disk_t *)ctx;
    memcpy(d->img + (size_t)lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static void format_fat32_ram(ram_disk_t *d)
{
    memset(d->img, 0, (size_t)d->total_secs * 512u);
    uint8_t *mbr = d->img;
    mbr[450] = 0x0Cu;
    wr32le(mbr + 454, TEST_PART_LBA);
    wr32le(mbr + 458, TEST_TOT_SECS);
    mbr[510] = 0x55u; mbr[511] = 0xAAu;

    uint8_t *vbr = d->img + (size_t)TEST_PART_LBA * 512u;
    vbr[0] = 0xEBu; vbr[1] = 0x58u; vbr[2] = 0x90u;
    memcpy(vbr + 3, "PANOTUNE", 8);
    wr16le(vbr + 11, 512u); vbr[13] = 1u; wr16le(vbr + 14, TEST_RSVD_SECS);
    vbr[16] = 2u; vbr[21] = 0xF8u; wr32le(vbr + 32, TEST_TOT_SECS);
    wr32le(vbr + 36, TEST_FAT_SECS); wr32le(vbr + 44, 2u);
    wr16le(vbr + 48, 1u); wr16le(vbr + 50, 6u); vbr[66] = 0x29u;
    memcpy(vbr + 82, "FAT32   ", 8);
    vbr[510] = 0x55u; vbr[511] = 0xAAu;

    for (uint32_t f = 0u; f < 2u; f++) {
        uint8_t *fat = d->img + (size_t)(TEST_PART_LBA + TEST_RSVD_SECS + f * TEST_FAT_SECS) * 512u;
        wr32le(fat + 0u, 0x0FFFFFF8u);
        wr32le(fat + 4u, 0x0FFFFFFFu);
        wr32le(fat + 8u, 0x0FFFFFFFu);
    }
}

/* ------------------------------------------------------------------------- */
/* Mock HTTP/HTTPS Blob Store & OTA Callbacks                                */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *url;
    const uint8_t *data;
    uint32_t len;
} mock_blob_t;

static mock_blob_t g_blobs[12];
static int         g_blob_cnt = 0;
static uint32_t    g_now_ms = 1000u;
static int         g_idle = 1;
static int         g_stop_calls = 0;
static uint32_t    g_reboot_delay = 0u;
static uint32_t    g_gw_rev = 0x11111111u;
static const char *g_fw_ver = "0.8.0";
static uint8_t     g_stage_buf[1024u * 1024u];
static uint8_t     g_pmod_stage[128u * 1024u];
static int         g_temp_load_calls = 0;
static char        g_last_loaded[64];

static const mock_blob_t *find_blob(const char *url)
{
    for (int i = 0; i < g_blob_cnt; i++) {
        if (strcmp(g_blobs[i].url, url) == 0)
            return &g_blobs[i];
    }
    return 0;
}

static uint32_t m_now_ms(void) { return g_now_ms; }
static int      m_net_ready(void) { return 1; }
static int      m_stream_idle(void) { return g_idle; }
static void     m_stop_pb(void) { g_stop_calls++; g_idle = 1; }
static uint32_t m_get_gw_rev(void) { return g_gw_rev; }
static const char *m_get_fw_ver(void) { return g_fw_ver; }
static int      m_read_flash(uint32_t off, void *dst, uint32_t len)
{
    spi_flash_read(off, (uint8_t *)dst, len);
    return 0;
}
static int      m_write_flash(uint32_t off, const uint8_t *data, uint32_t len)
{
    return spi_flash_write_image(off, data, len);
}
static int m_fetch_url(const char *url, uint8_t *out, uint32_t cap, https_fetch_res_t *res)
{
    memset(res, 0, sizeof(*res));
    const mock_blob_t *b = find_blob(url);
    if (!b || b->len > cap) {
        res->err_code = -404;
        snprintf(res->error, sizeof(res->error), "not_found");
        return -1;
    }
    memcpy(out, b->data, b->len);
    res->ok = 1;
    res->http_status = 200;
    res->bytes_received = b->len;
    return 0;
}
static int m_fetch_stream(const char *url, https_sink_cb_t cb, void *user, https_fetch_res_t *res)
{
    memset(res, 0, sizeof(*res));
    const mock_blob_t *b = find_blob(url);
    if (!b) {
        res->err_code = -404;
        snprintf(res->error, sizeof(res->error), "not_found");
        return -1;
    }
    uint32_t off = 0u;
    while (off < b->len) {
        uint32_t c = ((b->len - off) > 1000u) ? 1000u : (b->len - off);
        if (cb(b->data + off, c, user) != 0) {
            res->err_code = -15;
            snprintf(res->error, sizeof(res->error), "sink_err");
            return -15;
        }
        off += c;
    }
    res->ok = 1;
    res->http_status = 200;
    res->bytes_received = b->len;
    return 0;
}
static int m_save_gw_pending(int pending, uint32_t prev_rev)
{
    panotune_cfg_t cfg;
    assert(ptcf_load(&cfg) == 0);
    cfg.ota_gw_reboot_pending = pending ? 1u : 0u;
    cfg.ota_gw_prev_rev = prev_rev;
    return ptcf_save(&cfg, 0);
}
static void m_sched_reboot(uint32_t delay_ms) { g_reboot_delay = delay_ms; }

static int mock_pmod_load_cb(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len)
{
    (void)mgr; (void)img; (void)img_len;
    g_temp_load_calls++;
    snprintf(g_last_loaded, sizeof(g_last_loaded), "%s", name);
    return 0;
}

static void build_fake_ptfw(uint8_t *buf, uint32_t payload_len)
{
    ptfw_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = PTFW_MAGIC;
    hdr.version = PTFW_VERSION;
    hdr.flags = 0u;
    hdr.load_addr = LPDDR_CACHED_BASE;
    hdr.entry_addr = LPDDR_CACHED_BASE;
    hdr.uncomp_size = payload_len;
    hdr.comp_size = payload_len;
    for (uint32_t i = 0u; i < payload_len; i++)
        buf[sizeof(hdr) + i] = (uint8_t)((i * 37u + 5u) & 0xFFu);
    hdr.payload_crc32 = spi_flash_crc32(buf + sizeof(hdr), payload_len);
    memcpy(buf, &hdr, sizeof(hdr));
    hdr.header_crc32 = spi_flash_crc32(buf, (uint32_t)(sizeof(hdr) - 4u));
    memcpy(buf, &hdr, sizeof(hdr));
}

static void build_fake_gw(uint8_t *buf, uint32_t len, uint8_t seed)
{
    memset(buf, seed, len);
    /* Xilinx Spartan-3E sync word AA 99 55 66 */
    buf[16] = 0xAAu; buf[17] = 0x99u; buf[18] = 0x55u; buf[19] = 0x66u;
}

static void write_vfs_bytes(vfs_fs_t *vfs, int force_spi, const char *path, const uint8_t *data, uint32_t len)
{
    vfs_file_t f;
    assert((force_spi ? vfs_spi_create(vfs, path, &f) : vfs_create(vfs, path, &f)) == 0);
    assert(vfs_write(vfs, &f, data, len) == (int)len);
    assert(vfs_close(vfs, &f) == 0);
}

/* ------------------------------------------------------------------------- */
/* 1. SHA-256 NIST Vectors & SemVer                                          */
/* ------------------------------------------------------------------------- */
static void test_sha256_and_semver(void)
{
    char hex[65];
    ota_sha256_hex((const uint8_t *)"", 0u, hex);
    assert(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    ota_sha256_hex((const uint8_t *)"abc", 3u, hex);
    assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    const char *v2 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    ota_sha256_hex((const uint8_t *)v2, (uint32_t)strlen(v2), hex);
    assert(strcmp(hex, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1") == 0);

    assert(ota_semver_cmp("0.8.1", "0.8.0") > 0);
    assert(ota_semver_cmp("v0.10.0", "0.9.9") > 0);
    assert(ota_semver_cmp("0.8.0", "0.8.0") == 0);
    assert(ota_semver_cmp("0.8.1-rc1", "0.8.1") < 0);
    assert(ota_semver_cmp("0.8.0", "0.8.1") < 0);
}

/* ------------------------------------------------------------------------- */
/* 2. PTX8 Multi-Page Persistence & PTX7->PTX8 Migration                     */
/* ------------------------------------------------------------------------- */
static void test_ptx8_persistence_and_migration(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    panotune_cfg_t c7, out;
    memset(&c7, 0, sizeof(c7));
    memcpy(c7.mac, "\x00\x1C\x02\xBE\xEF\x98", 6);
    c7.ext7_magic = PTCF_EXT7_MAGIC;
    c7.ntp_enabled = 1u;
    c7.ntp_hour = 3u;
    snprintf(c7.ntp_server, sizeof(c7.ntp_server), "time.nist.gov");
    /* Simulate old PTX7 sector by clearing PTX8 magic byte on flash after save */
    assert(ptcf_save(&c7, 0) == 0);
    g_flash[PTCF_FLASH_OFFSET + PTCF_V7_SIZE] = 0xFFu;
    assert(ptcf_load(&out) == 0);
    assert(out.ext7_magic == PTCF_EXT7_MAGIC && strcmp(out.ntp_server, "time.nist.gov") == 0);
    assert(out.ext8_magic == 0u);
    assert(out.ota_mode == OTA_MODE_DISABLED);
    assert(out.ota_hour == 4u && out.ota_minute == 0u);
    assert(out.ota_url[0] == 0);

    out.ota_mode = OTA_MODE_APPLY;
    out.ota_hour = 5u;
    out.ota_minute = 30u;
    out.vga_show_dev_name = 1u;
    out.ota_gw_reboot_pending = 1u;
    out.ota_gw_prev_rev = 0xCAFEBABEu;
    snprintf(out.ota_url, sizeof(out.ota_url), "https://mirror.example.org/manifest.json");
    assert(ptcf_save(&out, 0) == 0);

    memset(&out, 0, sizeof(out));
    assert(ptcf_load(&out) == 0);
    assert(out.ext8_magic == PTCF_EXT8_MAGIC);
    assert(out.ota_mode == OTA_MODE_APPLY && out.ota_hour == 5u && out.ota_minute == 30u);
    assert(out.vga_show_dev_name == 1u);
    assert(out.ota_gw_reboot_pending == 1u && out.ota_gw_prev_rev == 0xCAFEBABEu);
    assert(strcmp(out.ota_url, "https://mirror.example.org/manifest.json") == 0);
}

/* ------------------------------------------------------------------------- */
/* 3. Full OTA Pipeline (Check, Stage, Tamper Reject, .pmod Diff, Flash)     */
/* ------------------------------------------------------------------------- */
static void test_ota_pipeline(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    uint8_t old_gw[256], new_gw[256], ptfw_blob[sizeof(ptfw_header_t) + 512u];
    build_fake_gw(old_gw, sizeof(old_gw), 0x11u);
    build_fake_gw(new_gw, sizeof(new_gw), 0x22u);
    assert(spi_flash_write_image(GATEWARE_FLASH_OFFSET, old_gw, sizeof(old_gw)) == 0);
    build_fake_ptfw(ptfw_blob, 512u);

    panotune_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.mac, "\x00\x1C\x02\xBE\xEF\x98", 6);
    assert(ptcf_save(&cfg, 0) == 0);

    static uint8_t usb_img[TEST_DISK_SECS * 512u];
    ram_disk_t disk = { usb_img, TEST_DISK_SECS };
    format_fat32_ram(&disk);
    fat32_fs_t fat;
    assert(fat32_mount(&fat, ram_read, &disk) == 0);
    fat32_set_write_fn(&fat, ram_write);

    vfs_fs_t vfs;
    vfs_init(&vfs, &fat);
    vfs_spi_ops_t sops = { mock_spi_rdid, mock_spi_rdsr, mock_spi_read, mock_spi_prog, mock_spi_erase_4k, 0 };
    assert(vfs_spi_init(&vfs, &sops) == 0);
    assert(vfs.spi_mounted == 1u);
    vfs_refresh_active(&vfs);
    assert(vfs.active_backend == VFS_USB);

    /* Existing /pmods/flac.pmod (enabled), /pmods-disabled/mp3.pmod (disabled), /pmods/tls.pmod */
    uint8_t old_mod[64], new_flac[80], new_mp3[72], new_vorbis[60], new_tls[96];
    memset(old_mod, 0x33u, sizeof(old_mod));
    memset(new_flac, 0x44u, sizeof(new_flac));
    memset(new_mp3, 0x55u, sizeof(new_mp3));
    memset(new_vorbis, 0x66u, sizeof(new_vorbis));
    memset(new_tls, 0x77u, sizeof(new_tls));

    assert(vfs_mkdir(&vfs, "/pmods") == 0);
    assert(vfs_mkdir(&vfs, "/pmods-disabled") == 0);
    write_vfs_bytes(&vfs, 0, "/pmods/flac.pmod", old_mod, sizeof(old_mod));
    write_vfs_bytes(&vfs, 0, "/pmods-disabled/mp3.pmod", old_mod, sizeof(old_mod));
    write_vfs_bytes(&vfs, 0, "/pmods/tls.pmod", old_mod, sizeof(old_mod));

    pmod_mgr_t pmod;
    pmod_mgr_init(&pmod, 0);
    pmod.slots[0].active = 1u; snprintf(pmod.slots[0].name, sizeof(pmod.slots[0].name), "flac.pmod");
    pmod.slots[1].active = 1u; snprintf(pmod.slots[1].name, sizeof(pmod.slots[1].name), "tls.pmod");
    pmod.tls_active = 1u; pmod.tls_slot_idx = 1u;

    pmod_usb_ctx_t pmod_usb;
    memset(&pmod_usb, 0, sizeof(pmod_usb));
    pmod_usb.mgr = &pmod; pmod_usb.fs = &vfs;
    pmod_usb.stage_buf = g_pmod_stage; pmod_usb.stage_cap = sizeof(g_pmod_stage);
    pmod_usb.load_fn = mock_pmod_load_cb;

    char sha_gw_old[65], sha_gw_new[65], sha_fw[65], sha_flac[65], sha_mp3[65], sha_vorbis[65], sha_tls[65];
    ota_sha256_hex(old_gw, sizeof(old_gw), sha_gw_old);
    ota_sha256_hex(new_gw, sizeof(new_gw), sha_gw_new);
    ota_sha256_hex(ptfw_blob, sizeof(ptfw_blob), sha_fw);
    ota_sha256_hex(new_flac, sizeof(new_flac), sha_flac);
    ota_sha256_hex(new_mp3, sizeof(new_mp3), sha_mp3);
    ota_sha256_hex(new_vorbis, sizeof(new_vorbis), sha_vorbis);
    ota_sha256_hex(new_tls, sizeof(new_tls), sha_tls);

    static char man_json[4096];
    snprintf(man_json, sizeof(man_json),
             "{"
             "\"schema_version\":1,\"target\":\"panologic-g1\",\"version\":\"0.8.1\",\"git_rev\":\"deadbeef\",\"dirty\":false,"
             "\"gateware\":{\"filename\":\"gateware.bin\",\"size\":%u,\"crc32\":\"00000000\",\"sha256\":\"%s\",\"url\":\"https://ex/gateware.bin\"},"
             "\"firmware\":{\"filename\":\"net_app.ptfw\",\"size\":%u,\"crc32\":\"00000000\",\"sha256\":\"%s\",\"url\":\"https://ex/net_app.ptfw\"},"
             "\"pmods\":["
             "{\"name\":\"tls\",\"filename\":\"tls.pmod\",\"size\":%u,\"sha256\":\"%s\",\"url\":\"https://ex/tls.pmod\"},"
             "{\"name\":\"flac\",\"filename\":\"flac.pmod\",\"size\":%u,\"sha256\":\"%s\",\"url\":\"https://ex/flac.pmod\"},"
             "{\"name\":\"mp3\",\"filename\":\"mp3.pmod\",\"size\":%u,\"sha256\":\"%s\",\"url\":\"https://ex/mp3.pmod\"},"
             "{\"name\":\"vorbis\",\"filename\":\"vorbis.pmod\",\"size\":%u,\"sha256\":\"%s\",\"url\":\"https://ex/vorbis.pmod\"}"
             "]}",
             (unsigned)sizeof(old_gw), sha_gw_old,
             (unsigned)sizeof(ptfw_blob), sha_fw,
             (unsigned)sizeof(new_tls), sha_tls,
             (unsigned)sizeof(new_flac), sha_flac,
             (unsigned)sizeof(new_mp3), sha_mp3,
             (unsigned)sizeof(new_vorbis), sha_vorbis);

    g_blob_cnt = 0;
    g_blobs[g_blob_cnt++] = (mock_blob_t){ "https://ex/manifest.json", (const uint8_t *)man_json, (uint32_t)strlen(man_json) };
    g_blobs[g_blob_cnt++] = (mock_blob_t){ "https://ex/net_app.ptfw", ptfw_blob, sizeof(ptfw_blob) };
    g_blobs[g_blob_cnt++] = (mock_blob_t){ "https://ex/tls.pmod", new_tls, sizeof(new_tls) };
    g_blobs[g_blob_cnt++] = (mock_blob_t){ "https://ex/flac.pmod", new_flac, sizeof(new_flac) };
    g_blobs[g_blob_cnt++] = (mock_blob_t){ "https://ex/mp3.pmod", new_mp3, sizeof(new_mp3) };
    g_blobs[g_blob_cnt++] = (mock_blob_t){ "https://ex/vorbis.pmod", new_vorbis, sizeof(new_vorbis) };
    g_blobs[g_blob_cnt++] = (mock_blob_t){ "https://ex/gateware.bin", new_gw, sizeof(new_gw) };

    ota_ops_t ops = {
        .now_ms = m_now_ms, .net_ready = m_net_ready, .stream_is_idle_or_standby = m_stream_idle,
        .stop_playback = m_stop_pb, .get_gw_rev = m_get_gw_rev, .get_fw_version = m_get_fw_ver,
        .read_flash = m_read_flash, .write_flash_image = m_write_flash,
        .https_fetch_url = m_fetch_url, .https_fetch_stream = m_fetch_stream,
        .save_cfg_gw_pending = m_save_gw_pending, .schedule_reboot = m_sched_reboot,
        .vfs = &vfs, .pmod = &pmod, .pmod_usb = &pmod_usb,
        .stage_buf = g_stage_buf, .stage_cap = sizeof(g_stage_buf)
    };
    ota_mgr_init(&ops);
    ota_mgr_apply_cfg(OTA_MODE_APPLY, 4u, 0u, "https://ex/manifest.json", 0u, 0u);

    /* Case A: Gateware identical -> need_update=0, fw=1, 4 pmods */
    assert(ota_mgr_check(0) == 0);
    const ota_status_t *st = ota_mgr_status();
    assert(st->update_available == 1u);
    assert(st->manifest.firmware.need_update == 1u);
    assert(st->manifest.gateware.need_update == 0u);
    assert(st->manifest.pmod_count == 4u && st->updates_needed == 5u);

    /* Case B: Tampered blob digest rejection */
    new_flac[0] ^= 0xFFu;
    assert(ota_mgr_download() != 0);
    assert(strcmp(ota_mgr_status()->error, "sha256_mismatch") == 0);
    new_flac[0] ^= 0xFFu;

    /* Case C: Valid download & staging to /updates */
    assert(ota_mgr_download() == 0);
    assert(ota_mgr_status()->all_staged == 1u);
    assert(ota_mgr_status()->state == OTA_ST_DOWNLOADED);

    /* Case D: 30s Idle/Standby gate before auto-apply */
    g_idle = 0;
    g_now_ms = 70000u;
    ota_mgr_poll(g_now_ms);
    assert(ota_mgr_status()->fw_applied == 0u);

    g_idle = 1;
    g_now_ms = 71000u;
    ota_mgr_poll(g_now_ms);
    g_now_ms = 100999u;
    ota_mgr_poll(g_now_ms);
    assert(ota_mgr_status()->fw_applied == 0u);

    /* Advance past 30s -> triggers apply automatically */
    g_now_ms = 101000u;
    ota_mgr_poll(g_now_ms);
    st = ota_mgr_status();
    assert(st->fw_applied == 1u && st->gw_applied == 0u);
    assert(st->state == OTA_ST_REBOOTING && g_reboot_delay == 1200u);
    assert(memcmp(&g_flash[PTFW_FLASH_OFFSET], ptfw_blob, sizeof(ptfw_blob)) == 0);

    /* tls.pmod was updated LAST among pmods */
    assert(g_temp_load_calls == 2);
    assert(strcmp(g_last_loaded, "tls.pmod") == 0);

    /* Verify enabled vs disabled preserved + new pmod in /pmods-disabled + SPIFS mirror */
    uint8_t rd_buf[128];
    uint32_t sz = 0u;
    uint8_t is_d = 0u;
    char sha_chk[65];
    assert(ota_sha256_vfs(&vfs, "/pmods/flac.pmod", sha_chk, &sz) == 0 && strcmp(sha_chk, sha_flac) == 0);
    assert(ota_sha256_vfs(&vfs, "/pmods-disabled/mp3.pmod", sha_chk, &sz) == 0 && strcmp(sha_chk, sha_mp3) == 0);
    assert(ota_sha256_vfs(&vfs, "/pmods-disabled/vorbis.pmod", sha_chk, &sz) == 0 && strcmp(sha_chk, sha_vorbis) == 0);
    assert(vfs_stat(&vfs, "/pmods/vorbis.pmod", &is_d, 0) != 0);
    assert(vfs_spi_read_file(&vfs, "/pmods/flac.pmod", rd_buf, sizeof(rd_buf)) == (int)sizeof(new_flac));
    assert(memcmp(rd_buf, new_flac, sizeof(new_flac)) == 0);
    assert(vfs_spi_read_file(&vfs, "/pmods-disabled/vorbis.pmod", rd_buf, sizeof(rd_buf)) == (int)sizeof(new_vorbis));
    assert(memcmp(rd_buf, new_vorbis, sizeof(new_vorbis)) == 0);

    /* Case E: Gateware update sets gw_reboot_pending in PTCF */
    snprintf(man_json, sizeof(man_json),
             "{\"schema_version\":1,\"target\":\"panologic-g1\",\"version\":\"0.8.2\",\"git_rev\":\"feedcafe\",\"dirty\":true,"
             "\"gateware\":{\"filename\":\"gateware.bin\",\"size\":%u,\"sha256\":\"%s\",\"url\":\"https://ex/gateware.bin\"},"
             "\"firmware\":{\"filename\":\"net_app.ptfw\",\"size\":%u,\"sha256\":\"%s\",\"url\":\"https://ex/net_app.ptfw\"},"
             "\"pmods\":[]}",
             (unsigned)sizeof(new_gw), sha_gw_new, (unsigned)sizeof(ptfw_blob), sha_fw);
    g_blobs[0].len = (uint32_t)strlen(man_json);
    g_reboot_delay = 0u;
    assert(ota_mgr_check(0) == 0);
    assert(ota_mgr_status()->manifest.gateware.need_update == 1u);
    assert(ota_mgr_apply(1) == 0);
    assert(ota_mgr_status()->gw_applied == 1u && ota_mgr_status()->gw_reboot_pending == 1u);
    assert(ota_mgr_status()->state == OTA_ST_DONE && g_reboot_delay == 0u);
    assert(memcmp(&g_flash[GATEWARE_FLASH_OFFSET], new_gw, sizeof(new_gw)) == 0);
    assert(ptcf_load(&cfg) == 0 && cfg.ota_gw_reboot_pending == 1u && cfg.ota_gw_prev_rev == 0x11111111u);
}

int main(void)
{
    test_sha256_and_semver();
    test_ptx8_persistence_and_migration();
    test_ota_pipeline();
    printf("PASS: M19 host unit tests (SHA-256 + SemVer + PTX8 + OTA /pmods/SPIFS/flash/idle)\n");
    return 0;
}
