// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 17 Host Unit Tests: PTX7 >256B Flash Paging, SNTPv4, Calendar & Cron

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panotune_regs.h"
#include "spi_flash.h"
#include "clock_cron.h"

_Static_assert(sizeof(panotune_cfg_t) == 300u, "panotune_cfg_t size must be 300B");

/* ------------------------------------------------------------------------- */
/* 1 MB Mock SPI NOR Flash with authentic 256-byte page wrap & 1->0 AND      */
/* ------------------------------------------------------------------------- */
#define MOCK_FLASH_SIZE (1024u * 1024u)

static uint8_t  g_flash[MOCK_FLASH_SIZE];
static int      g_cs = 0;
static int      g_wel = 0;
static uint8_t  g_cmd = 0;
static uint32_t g_cmd_pos = 0;
static uint32_t g_addr = 0;
static uint32_t g_page_base = 0;
static uint8_t  g_page_off = 0;
static uint32_t g_page_program_calls = 0;
static int      g_wrapped_bug = 0;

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
    if (!g_cs)
        return 0xFFu;
    if (g_cmd_pos == 0u) {
        g_cmd = v;
        g_cmd_pos = 1u;
        g_addr = 0u;
        if (g_cmd == 0x06u) {
            g_wel = 1;
        } else if (g_cmd == 0x04u) {
            g_wel = 0;
        } else if (g_cmd == 0x02u) {
            g_page_program_calls++;
        }
        return 0xFFu;
    }

    uint32_t p = g_cmd_pos++;
    if (g_cmd == 0xABu) { /* Wakeup */
        return (p == 4u) ? 0x13u : 0xFFu;
    }
    if (g_cmd == 0x9Fu) { /* RDID */
        if (p == 1u) return 0x20u;
        if (p == 2u) return 0x20u;
        if (p == 3u) return 0x14u;
        return 0xFFu;
    }
    if (g_cmd == 0x05u) { /* RDSR */
        return g_wel ? 0x02u : 0x00u;
    }
    if (g_cmd == 0x03u) { /* READ */
        if (p <= 3u) {
            g_addr = (g_addr << 8) | v;
            return 0xFFu;
        }
        uint8_t out = g_flash[g_addr % MOCK_FLASH_SIZE];
        g_addr++;
        return out;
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
    if (g_cmd == 0x02u) { /* Page Program with 256-byte wraparound */
        if (p <= 3u) {
            g_addr = (g_addr << 8) | v;
            if (p == 3u) {
                g_page_base = g_addr & ~0xFFu;
                g_page_off  = (uint8_t)(g_addr & 0xFFu);
            }
            return 0xFFu;
        }
        if (g_wel && g_page_base < MOCK_FLASH_SIZE) {
            uint32_t a = g_page_base | (uint32_t)g_page_off;
            g_flash[a] &= v;
            uint8_t next_off = (uint8_t)(g_page_off + 1u);
            if (next_off == 0u && (p > 4u)) {
                /* Only flag wraparound if more bytes arrive after wrapping; checked on next byte */
            }
            if (p - 4u >= 256u)
                g_wrapped_bug = 1;
            g_page_off = next_off;
        }
        return 0xFFu;
    }
    return 0xFFu;
}

static void test_ptcf_multipage_and_legacy(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    g_wrapped_bug = 0;
    g_page_program_calls = 0;

    /* 1. Write a legacy 220-byte V6 PTCF config directly into flash */
    panotune_cfg_t v6;
    memset(&v6, 0, sizeof(v6));
    uint8_t mac[6] = {0x00, 0x1C, 0x02, 0x11, 0x22, 0x33};
    memcpy(v6.mac, mac, 6);
    v6.magic       = PTCF_MAGIC;
    v6.version     = PTCF_VERSION;
    v6.static_ip   = 0xC0000232u;
    v6.static_mask = 0xFFFFFF00u;
    v6.static_gw   = 0xC0000201u;
    v6.flags       = 1u;
    v6.crc32       = spi_flash_crc32((const uint8_t *)&v6, PTCF_V1_SIZE - 4u);
    v6.ext_magic   = PTCF_EXT_MAGIC;
    v6.ext_size    = PTCF_V2_SIZE;
    v6.ext_flags   = PTCF_EXT_F_LED;
    v6.led_states[0].preset = 2u;
    v6.led_states[0].r      = 0xAAu;
    v6.led_states[0].speed  = 140u;
    v6.ext_crc32   = spi_flash_crc32(((const uint8_t *)&v6) + PTCF_V1_SIZE,
                                     PTCF_V2_SIZE - PTCF_V1_SIZE - 4u);
    v6.ext3_magic  = PTCF_EXT3_MAGIC;
    strcpy(v6.device_name, "Living Room");
    strcpy(v6.hostname, "livingroom");
    v6.ext3_crc32  = spi_flash_crc32(((const uint8_t *)&v6) + PTCF_V2_SIZE,
                                     PTCF_V3_SIZE - PTCF_V2_SIZE - 4u);
    v6.ext4_magic  = PTCF_EXT4_MAGIC;
    v6.vga_vu_mode = 1u;
    v6.ext4_crc32  = spi_flash_crc32(((const uint8_t *)&v6) + PTCF_V3_SIZE,
                                     PTCF_V4_SIZE - PTCF_V3_SIZE - 4u);
    v6.ext5_magic  = PTCF_EXT5_MAGIC;
    v6.vga_vu_theme = 5u;
    v6.ext5_crc32  = spi_flash_crc32(((const uint8_t *)&v6) + PTCF_V4_SIZE,
                                     PTCF_V5_SIZE - PTCF_V4_SIZE - 4u);
    v6.ext6_magic  = PTCF_EXT6_MAGIC;
    v6.vga_ui_theme = 2u;
    v6.ext6_crc32  = spi_flash_crc32(((const uint8_t *)&v6) + PTCF_V5_SIZE,
                                     PTCF_V6_SIZE - PTCF_V5_SIZE - 4u);
    memcpy(&g_flash[PTCF_FLASH_OFFSET], &v6, PTCF_V6_SIZE);

    panotune_cfg_t loaded;
    memset(&loaded, 0x55, sizeof(loaded));
    assert(ptcf_load(&loaded) == 0);
    assert(memcmp(loaded.mac, mac, 6) == 0);
    assert(strcmp(loaded.device_name, "Living Room") == 0);
    assert(loaded.vga_ui_theme == 2u);
    assert(loaded.vga_vu_theme == 5u);
    /* Legacy upgrade must yield M17 defaults: auto-sync disabled, pool.ntp.org */
    assert(loaded.ntp_enabled == 0u);
    assert(loaded.ntp_hour == 3u);
    assert(loaded.ntp_minute == 0u);
    assert(loaded.vga_clock_en == 0u);
    assert(loaded.vga_clock_24h == 1u);
    assert(loaded.tz_offset_min == 0);
    assert(strcmp(loaded.ntp_server, "pool.ntp.org") == 0);

    /* 2. Save 300-byte V7 config spanning two 256-byte pages */
    loaded.ntp_enabled   = 1u;
    loaded.ntp_hour      = 19u;
    loaded.ntp_minute    = 45u;
    loaded.vga_clock_en  = 1u;
    loaded.vga_clock_24h = 0u;
    loaded.tz_offset_min = -300;
    strcpy(loaded.ntp_server, "time.nist.gov");

    assert(ptcf_save(&loaded, 0) == 0);
    assert(g_wrapped_bug == 0);
    assert(g_page_program_calls == 2u); /* 256B + 44B */

    panotune_cfg_t rdback;
    memset(&rdback, 0, sizeof(rdback));
    assert(ptcf_load(&rdback) == 0);
    assert(memcmp(rdback.mac, mac, 6) == 0);
    assert(strcmp(rdback.device_name, "Living Room") == 0);
    assert(rdback.vga_ui_theme == 2u);
    assert(rdback.ntp_enabled == 1u);
    assert(rdback.ntp_hour == 19u);
    assert(rdback.ntp_minute == 45u);
    assert(rdback.vga_clock_en == 1u);
    assert(rdback.vga_clock_24h == 0u);
    assert(rdback.tz_offset_min == -300);
    assert(strcmp(rdback.ntp_server, "time.nist.gov") == 0);
}

static void test_sntp_codec(void)
{
    uint8_t req[48];
    const uint32_t tx_s = 0xEC12B910u;
    sntp_build_request(req, tx_s, 0x12345678u);
    assert(req[0] == 0x23u);
    assert(req[40] == 0xECu && req[41] == 0x12u && req[42] == 0xB9u && req[43] == 0x10u);
    assert(req[44] == 0x12u && req[47] == 0x78u);

    uint8_t rsp[48];
    memset(rsp, 0, sizeof(rsp));
    rsp[0] = 0x24u; /* LI=0, VN=4, Mode=4 (Server) */
    rsp[1] = 2u;    /* Stratum 2 */
    memcpy(rsp + 24, req + 40, 8); /* Originate = client tx */
    uint32_t tx_ntp = 1751654100u + CLOCK_NTP_EPOCH_OFFSET; /* 2025-07-04 18:35:00 UTC */
    rsp[40] = (uint8_t)(tx_ntp >> 24);
    rsp[41] = (uint8_t)(tx_ntp >> 16);
    rsp[42] = (uint8_t)(tx_ntp >> 8);
    rsp[43] = (uint8_t)tx_ntp;
    rsp[44] = 0x80u; /* 0.5 s */

    uint64_t utc = 0;
    uint32_t fms = 0;
    assert(sntp_parse_response(rsp, sizeof(rsp), tx_s, 0x12345678u, &utc, &fms) == 0);
    assert(utc == 1751654100ull);
    assert(fms == 500u);

    /* Rejections */
    assert(sntp_parse_response(rsp, 47u, tx_s, 0x12345678u, &utc, &fms) < 0);
    assert(sntp_parse_response(rsp, 48u, tx_s, 0x11111111u, &utc, &fms) < 0);
    rsp[1] = 0u; /* Kiss-o'-Death */
    assert(sntp_parse_response(rsp, 48u, tx_s, 0x12345678u, &utc, &fms) < 0);
    rsp[1] = 2u; rsp[0] = 0xE4u; /* LI=3 unsynced */
    assert(sntp_parse_response(rsp, 48u, tx_s, 0x12345678u, &utc, &fms) < 0);
    rsp[0] = 0x23u; /* Wrong mode */
    assert(sntp_parse_response(rsp, 48u, tx_s, 0x12345678u, &utc, &fms) < 0);
}

static void test_calendar_and_vga_format(void)
{
    clock_tm_t tm;
    char iso[26], vga[12];

    clock_epoch_to_tm(0, &tm);
    assert(tm.year == 1970 && tm.month == 1 && tm.day == 1 && tm.dow == 4);
    assert(tm.hour == 0 && tm.minute == 0 && tm.second == 0);

    clock_epoch_to_tm(1709164800LL, &tm); /* 2024-02-29 leap day, Thu */
    assert(tm.year == 2024 && tm.month == 2 && tm.day == 29 && tm.dow == 4);

    clock_epoch_to_tm(4107542400LL, &tm); /* 2100-03-01 (non-leap century), Mon */
    assert(tm.year == 2100 && tm.month == 3 && tm.day == 1 && tm.dow == 1);

    /* 2025-07-04 18:35:00 UTC + EST (-5h) = 13:35 / 1:35 PM */
    clock_format_iso(1751654100LL, -300, 1, iso);
    assert(strcmp(iso, "2025-07-04T18:35:00Z") == 0);
    clock_format_iso(1751654100LL, -300, 0, iso);
    assert(strcmp(iso, "2025-07-04 13:35:00") == 0);
    clock_format_vga(1751654100LL, -300, 1, vga);
    assert(strcmp(vga, "13:35") == 0);
    clock_format_vga(1751654100LL, -300, 0, vga);
    assert(strcmp(vga, "1:35 PM") == 0);

    /* Negative TZ wrapping across year boundary */
    clock_format_iso(1735693200LL, -300, 0, iso); /* 2025-01-01 01:00Z - 5h -> 2024-12-31 20:00 */
    assert(strcmp(iso, "2024-12-31 20:00:00") == 0);
    clock_format_vga(1735693200LL, -300, 0, vga);
    assert(strcmp(vga, "8:00 PM") == 0);

    /* Midnight & Noon 12h formatting */
    clock_format_vga(0LL, 0, 0, vga);
    assert(strcmp(vga, "12:00 AM") == 0);
    clock_format_vga(43200LL, 0, 0, vga);
    assert(strcmp(vga, "12:00 PM") == 0);
}

static int g_job_a_hits = 0;
static int g_job_b_hits = 0;
static void job_a_cb(void *ctx) { (void)ctx; g_job_a_hits++; }
static void job_b_cb(void *ctx) { (void)ctx; g_job_b_hits++; }

static void test_cron_and_wallclock(void)
{
    clock_cron_init(0xFFFFFF00u);
    /* Verify default disabled NTP config */
    assert(clock_is_ntp_enabled() == 0);
    assert(strcmp(clock_get_server(), "pool.ntp.org") == 0);
    assert(clock_is_synced() == 0);

    /* Advance past 32-bit ms wraparound */
    clock_set_utc(1000ull, 500u, 0xFFFFFF00u);
    assert(clock_is_synced() == 1);
    assert(clock_now_utc(0x000003E8u) == 1001ull); /* +1256 ms + 500 ms = 1756 ms -> +1s */

    cron_init();
    g_job_a_hits = 0;
    g_job_b_hits = 0;
    int id_a = cron_register("daily_3am", 0, 3, -1, -1, -1, 1, job_a_cb, 0);
    int id_b = cron_register("disabled", 0, 3, -1, -1, -1, 0, job_b_cb, 0);
    int id_c = cron_register("friday_1835", 35, 18, 4, 7, 5, 1, job_b_cb, 0); /* 2025-07-04 is Fri(5) */
    assert(id_a == 0 && id_b == 1 && id_c == 2);
    assert(cron_task_count() == 3);

    /* Non-matching minute */
    cron_tick(1751654040ull); /* 2025-07-04 18:34:00Z */
    assert(g_job_a_hits == 0 && g_job_b_hits == 0);

    /* Exact Friday 18:35:00Z called repeatedly within same minute -> runs ONCE */
    cron_tick(1751654100ull);
    cron_tick(1751654115ull);
    cron_tick(1751654159ull);
    assert(g_job_b_hits == 1);

    /* 03:00Z daily */
    cron_tick(1751598000ull); /* 2025-07-04 03:00:00Z */
    cron_tick(1751598030ull);
    assert(g_job_a_hits == 1);
    cron_tick(1751684400ull); /* 2025-07-05 03:00:00Z (24h later) */
    assert(g_job_a_hits == 2);

    /* Fill remaining slots and check capacity limit */
    for (int i = 3; i < (int)CRON_MAX_TASKS; i++)
        assert(cron_register("pad", -1, -1, -1, -1, -1, 0, job_a_cb, 0) == i);
    assert(cron_register("overflow", -1, -1, -1, -1, -1, 0, job_a_cb, 0) == -1);
}

int main(void)
{
    test_ptcf_multipage_and_legacy();
    test_sntp_codec();
    test_calendar_and_vga_format();
    test_cron_and_wallclock();
    printf("PASS: M17 host unit tests (PTX7 256B paging + SNTPv4 + calendar + cron)\n");
    return 0;
}
