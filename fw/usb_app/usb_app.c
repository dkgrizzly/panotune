// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 4 Application: USB2513 + ISP1761 Host, FAT32, HID, Standalone UI & .pmod Loader

#include <stdint.h>
#include <stddef.h>
#include "panotune_regs.h"

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++)
        d[i] = (uint8_t)c;
    return dst;
}
#include "usb_isp1760.h"
#include "usb_msc.h"
#include "fat32.h"
#include "usb_hid.h"
#include "standalone_ui.h"
#include "pmod_loader.h"

static usb_bus_state_t g_usb;
static usb_msc_t       g_msc;
static fat32_fs_t      g_fs;
static usb_hid_t       g_hid;
static standalone_ui_t g_ui;
static pmod_mgr_t      g_pmods;

static uint8_t  g_file_buf[65536];
static char     g_logbuf[4096];
static uint32_t g_log_wr = 0u;

static void uart_putc(char c)
{
    while (REG_UART_STATUS & UART_TX_FULL) {
    }
    REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_flush(void)
{
    while (!(REG_UART_STATUS & UART_TX_EMPTY)) {
    }
}

static void app_log(const char *s)
{
    while (*s) {
        char c = *s++;
        uart_putc(c);
        g_logbuf[g_log_wr & 4095u] = c;
        g_log_wr++;
    }
}

static uint32_t crc32_calc(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t m = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & m);
        }
    }
    return ~crc;
}

static int fat_read_msc(void *ctx, uint32_t lba, uint32_t count, void *buf)
{
    return usb_msc_read_sectors((usb_msc_t *)ctx, lba, count, buf);
}

static int s_len(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    return n;
}

#ifndef SIM_M4_SELFTEST
static int s_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) { a++; b++; }
    return (*a == 0 && *b == 0);
}

static int s_starts(const char *s, const char *pfx)
{
    while (*pfx) {
        if (*s++ != *pfx++) return 0;
    }
    return 1;
}
#endif

static int ends_with_ci(const char *s, const char *sfx)
{
    int ls = s_len(s), lf = s_len(sfx);
    if (ls < lf) return 0;
    for (int i = 0; i < lf; i++) {
        char a = s[ls - lf + i], b = sfx[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) return 0;
    }
    return 1;
}

static uint32_t out_str(char *dst, uint32_t pos, uint32_t max, const char *s)
{
    while (*s && (pos + 1u) < max)
        dst[pos++] = *s++;
    dst[pos] = 0;
    return pos;
}

#ifndef SIM_M4_SELFTEST
static uint32_t out_hex(char *dst, uint32_t pos, uint32_t max, uint32_t v)
{
    char b[9];
    for (int i = 0; i < 8; i++) {
        uint32_t n = (v >> ((7 - i) * 4)) & 0xFu;
        b[i] = (char)(n < 10u ? ('0' + n) : ('A' + n - 10u));
    }
    b[8] = 0;
    return out_str(dst, pos, max, b);
}

static uint32_t out_dec(char *dst, uint32_t pos, uint32_t max, uint32_t v)
{
    char tmp[12];
    int n = 0;
    if (v == 0u) tmp[n++] = '0';
    while (v > 0u) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0 && (pos + 1u) < max)
        dst[pos++] = tmp[--n];
    dst[pos] = 0;
    return pos;
}
#endif

typedef struct {
    uint16_t tracks;
    uint8_t  saw_lfn;
} scan_root_ctx_t;

static int count_tracks_cb(const fat32_dirent_t *ent, void *user)
{
    scan_root_ctx_t *sc = (scan_root_ctx_t *)user;
    if ((ent->attr & 0x10u) == 0u) {
        if (ends_with_ci(ent->name, ".wav") ||
            ends_with_ci(ent->name, ".flac") ||
            ends_with_ci(ent->name, ".mp3"))
            sc->tracks++;
        if (s_len(ent->name) > 12)
            sc->saw_lfn = 1u;
    }
    return 0;
}

static int load_mods_cb(const fat32_dirent_t *ent, void *user)
{
    (void)user;
    if ((ent->attr & 0x10u) == 0u && ends_with_ci(ent->name, ".pmod")) {
        char path[160];
        uint32_t p = out_str(path, 0u, sizeof(path), "/panotune/modules/");
        (void)out_str(path, p, sizeof(path), ent->name);

        fat32_file_t f;
        if (fat32_open(&g_fs, path, &f) == 0 && f.size <= sizeof(g_file_buf)) {
            int n = fat32_read(&g_fs, &f, g_file_buf, f.size);
            if (n > 0) {
                int sl = pmod_load(&g_pmods, ent->name, g_file_buf, (uint32_t)n);
                app_log("PMOD ");
                app_log(ent->name);
                app_log(sl >= 0 ? " OK\n" : " ERR\n");
            }
        }
    }
    return 0;
}

static void log_hex32_tag(const char *tag, uint32_t v)
{
    char b[9];
    for (int i = 0; i < 8; i++) {
        uint32_t n = (v >> ((7 - i) * 4)) & 0xFu;
        b[i] = (char)(n < 10u ? ('0' + n) : ('A' + n - 10u));
    }
    b[8] = 0;
    app_log(tag);
    app_log(b);
    app_log("\n");
}

static void bringup_storage_and_hid(void)
{
    uint16_t tracks = 0u;
    g_usb.msc_idx = -1;
    g_msc.ready = 0u;
    g_fs.mounted = 0u;
    for (uint8_t di = 0u; di < g_usb.dev_count && di < USB_MAX_DEVS; di++) {
        usb_device_t *dev = &g_usb.devs[di];
        if (!dev->has_msc)
            continue;
        int mrc = usb_msc_init(&g_msc, dev);
        if (mrc != 0) {
            log_hex32_tag("MSC INIT FAIL rc=0x", (uint32_t)mrc);
            g_msc.ready = 0u;
            continue;
        }
        log_hex32_tag("MSC READY blocks=0x", g_msc.block_count);
        int frc = fat32_mount(&g_fs, fat_read_msc, &g_msc);
        if (frc != 0) {
            log_hex32_tag("FAT32 MOUNT FAIL rc=0x", (uint32_t)frc);
            g_fs.mounted = 0u;
            g_msc.ready = 0u;
            continue;
        }
        g_usb.msc_idx = (int8_t)di;
        scan_root_ctx_t sc = { 0u, 0u };
        (void)fat32_list_dir(&g_fs, "/", count_tracks_cb, &sc);
        tracks = sc.tracks;
        app_log("FAT32 MOUNT OK\n");
        (void)fat32_list_dir(&g_fs, "/panotune/modules", load_mods_cb, 0);
        break;
    }
    ui_on_usb_mount(&g_ui, tracks);

    if (g_usb.hid_idx >= 0) {
        if (usb_hid_init(&g_hid, &g_usb.devs[g_usb.hid_idx]) == 0)
            app_log("USB HID READY\n");
    }
}

// -----------------------------------------------------------------------------
// Lightweight Network Keep-Alive & Two-Way UDP/5054 Console (M5a Protocol)
// -----------------------------------------------------------------------------
#ifndef SIM_M4_SELFTEST
static uint8_t  g_mac[6];
static uint32_t g_ip   = 0u;
static uint32_t g_mask = 0xFFFFFF00u;
static uint32_t g_gw   = 0u;

static inline uint16_t rd16be(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static inline uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr16be(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline void wr32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void mem_cpy(uint8_t *d, const uint8_t *s, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) d[i] = s[i];
}

static uint16_t ip_csum(const uint8_t *b, uint32_t len)
{
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i + 1u < len; i += 2u)
        sum += rd16be(b + i);
    if (len & 1u)
        sum += ((uint32_t)b[len - 1u] << 8);
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum & 0xFFFFu);
}

static void net_tx(const uint8_t *f, uint32_t len)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_ETH_STATUS & ETH_STAT_TX_READY) == 0u) {
        if ((REG_TIME_US_LO - t0) > 100000u)
            return;
    }
    uint32_t words = (len + 3u) >> 2;
    volatile uint32_t *dst = ETH_BUF_PTR;
    for (uint32_t i = 0u; i < words; i++)
        dst[i] = rd32le(f + i * 4u);
    REG_ETH_TX_PUSH = len;
}

typedef struct {
    char    *buf;
    uint32_t pos;
    uint32_t max;
} ls_ctx_t;

static int ls_cb(const fat32_dirent_t *ent, void *user)
{
    ls_ctx_t *lc = (ls_ctx_t *)user;
    if ((ent->attr & 0x10u))
        lc->pos = out_str(lc->buf, lc->pos, lc->max, "[DIR]  ");
    else
        lc->pos = out_str(lc->buf, lc->pos, lc->max, "[FILE] ");
    lc->pos = out_str(lc->buf, lc->pos, lc->max, ent->name);
    if ((ent->attr & 0x10u) == 0u) {
        lc->pos = out_str(lc->buf, lc->pos, lc->max, " (");
        lc->pos = out_dec(lc->buf, lc->pos, lc->max, ent->size);
        lc->pos = out_str(lc->buf, lc->pos, lc->max, " B)");
    }
    lc->pos = out_str(lc->buf, lc->pos, lc->max, "\n");
    return (lc->pos + 40u >= lc->max) ? 1 : 0;
}

static uint32_t run_console_cmd(const char *cmd, char *out, uint32_t max_out)
{
    uint32_t p = 0u;
    if (s_eq(cmd, "help")) {
        return out_str(out, 0u, max_out,
                       "help | usb status | usb log | usb rescan | usb ls [path] | usb cat <path> | pmod list | ui status | reboot\n");
    }
    if (s_eq(cmd, "usb log")) {
        uint32_t avail = (g_log_wr > 4096u) ? 4096u : g_log_wr;
        uint32_t take  = (avail > (max_out - 2u)) ? (max_out - 2u) : avail;
        uint32_t start = g_log_wr - take;
        for (uint32_t i = 0u; i < take; i++)
            out[i] = g_logbuf[(start + i) & 4095u];
        out[take] = 0;
        return take;
    }
    if (s_eq(cmd, "usb status")) {
        p = out_str(out, p, max_out, "dcm="); p = out_dec(out, p, max_out, g_usb.dcm_locked);
        p = out_str(out, p, max_out, " uhub_ack="); p = out_dec(out, p, max_out, g_usb.uhub_i2c_ack);
        p = out_str(out, p, max_out, " chip_id=0x"); p = out_hex(out, p, max_out, g_usb.chip_id);
        p = out_str(out, p, max_out, " portsc1=0x"); p = out_hex(out, p, max_out, g_usb.portsc1);
        p = out_str(out, p, max_out, "\ndevs="); p = out_dec(out, p, max_out, g_usb.dev_count);
        p = out_str(out, p, max_out, " msc="); p = out_dec(out, p, max_out, g_msc.ready);
        if (g_msc.ready) {
            p = out_str(out, p, max_out, " (blocks=");
            p = out_dec(out, p, max_out, g_msc.block_count);
            p = out_str(out, p, max_out, ", ");
            p = out_str(out, p, max_out, g_msc.vendor);
            p = out_str(out, p, max_out, ")");
        }
        p = out_str(out, p, max_out, " fat="); p = out_dec(out, p, max_out, g_fs.mounted);
        p = out_str(out, p, max_out, " hid="); p = out_dec(out, p, max_out, g_hid.ready);
        p = out_str(out, p, max_out, "\n");
        for (uint8_t i = 0u; i < g_usb.dev_count; i++) {
            const usb_device_t *d = &g_usb.devs[i];
            p = out_str(out, p, max_out, "  dev "); p = out_dec(out, p, max_out, d->addr);
            p = out_str(out, p, max_out, " vid:pid=0x"); p = out_hex(out, p, max_out, ((uint32_t)d->vid << 16) | d->pid);
            p = out_str(out, p, max_out, " spd="); p = out_dec(out, p, max_out, d->speed);
            p = out_str(out, p, max_out, " p="); p = out_dec(out, p, max_out, d->parent_addr);
            p = out_str(out, p, max_out, ":"); p = out_dec(out, p, max_out, d->parent_port);
            p = out_str(out, p, max_out, "\n");
        }
        return p;
    }
    if (s_eq(cmd, "usb rescan")) {
        (void)usb_scan_bus(&g_usb);
        bringup_storage_and_hid();
        return out_str(out, 0u, max_out, "USB RESCAN OK\n");
    }
    if (s_eq(cmd, "usb ls") || s_starts(cmd, "usb ls ")) {
        const char *path = s_eq(cmd, "usb ls") ? "/" : (cmd + 7);
        if (!g_fs.mounted)
            return out_str(out, 0u, max_out, "FAT32 not mounted\n");
        ls_ctx_t lc = { out, 0u, max_out };
        int rc = fat32_list_dir(&g_fs, path, ls_cb, &lc);
        if (rc < 0)
            return out_str(out, 0u, max_out, "DIR ERR\n");
        return lc.pos ? lc.pos : out_str(out, 0u, max_out, "(empty)\n");
    }
    if (s_starts(cmd, "usb cat ")) {
        if (!g_fs.mounted)
            return out_str(out, 0u, max_out, "FAT32 not mounted\n");
        fat32_file_t f;
        if (fat32_open(&g_fs, cmd + 8, &f) < 0)
            return out_str(out, 0u, max_out, "OPEN ERR\n");
        uint32_t to_rd = (f.size < sizeof(g_file_buf)) ? f.size : sizeof(g_file_buf);
        int n = fat32_read(&g_fs, &f, g_file_buf, to_rd);
        uint32_t crc = (n > 0) ? crc32_calc(g_file_buf, (uint32_t)n) : 0u;
        p = out_str(out, p, max_out, "size="); p = out_dec(out, p, max_out, f.size);
        p = out_str(out, p, max_out, " crc32=0x"); p = out_hex(out, p, max_out, crc);
        p = out_str(out, p, max_out, "\n");
        return p;
    }
    if (s_eq(cmd, "pmod list")) {
        p = out_str(out, p, max_out, "codec=");
        p = out_str(out, p, max_out, g_pmods.codec_name[0] ? g_pmods.codec_name : "(none)");
        p = out_str(out, p, max_out, " overrides=");
        p = out_dec(out, p, max_out, g_pmods.codec_overrides);
        p = out_str(out, p, max_out, "\n");
        for (uint32_t i = 0u; i < PMOD_MAX_SLOTS; i++) {
            if (g_pmods.slots[i].active) {
                p = out_str(out, p, max_out, "  slot "); p = out_dec(out, p, max_out, i);
                p = out_str(out, p, max_out, ": "); p = out_str(out, p, max_out, g_pmods.slots[i].name);
                p = out_str(out, p, max_out, " @ 0x"); p = out_hex(out, p, max_out, g_pmods.slots[i].base_addr);
                p = out_str(out, p, max_out, "\n");
            }
        }
        return p;
    }
    if (s_eq(cmd, "ui status")) {
        p = out_str(out, p, max_out, "mode="); p = out_dec(out, p, max_out, g_ui.mode);
        p = out_str(out, p, max_out, " play="); p = out_dec(out, p, max_out, g_ui.play_state);
        p = out_str(out, p, max_out, " track="); p = out_dec(out, p, max_out, g_ui.track_idx);
        p = out_str(out, p, max_out, "/"); p = out_dec(out, p, max_out, g_ui.track_count);
        p = out_str(out, p, max_out, " vol="); p = out_dec(out, p, max_out, g_ui.volume);
        p = out_str(out, p, max_out, "\n");
        return p;
    }
    if (s_eq(cmd, "reboot")) {
        REG_SOFT_RESET = 0x52535401u;
        return 0u;
    }
    return out_str(out, 0u, max_out, "ERR unknown cmd (try 'help')\n");
}

static void net_poll(void)
{
    if (g_ip == 0u || (REG_ETH_STATUS & ETH_STAT_RX_AVAIL) == 0u)
        return;

    uint32_t len = REG_ETH_RX_LEN & 0x7FFu;
    if (len < 14u || len > 1536u) {
        REG_ETH_RX_POP = 1u;
        return;
    }
    uint8_t *rx = (uint8_t *)NETBOOT_SCRATCH_RX;
    volatile uint32_t *src = ETH_BUF_PTR;
    for (uint32_t i = 0u; i < ((len + 3u) >> 2); i++)
        wr32le(rx + i * 4u, src[i]);
    REG_ETH_RX_POP = 1u;

    uint16_t etype = rd16be(rx + 12);
    uint8_t *tx = (uint8_t *)NETBOOT_SCRATCH_TX;
    if (etype == 0x0806u && len >= 42u && rd16be(rx + 20) == 1u && rd32be(rx + 38) == g_ip) {
        mem_cpy(tx + 0, rx + 6, 6u); mem_cpy(tx + 6, g_mac, 6u); wr16be(tx + 12, 0x0806u);
        wr16be(tx + 14, 1u); wr16be(tx + 16, 0x0800u); tx[18] = 6u; tx[19] = 4u; wr16be(tx + 20, 2u);
        mem_cpy(tx + 22, g_mac, 6u); wr32be(tx + 28, g_ip);
        mem_cpy(tx + 32, rx + 22, 6u); wr32be(tx + 38, rd32be(rx + 28));
        net_tx(tx, 42u);
        return;
    }
    if (etype != 0x0800u || (rx[14] & 0xF0u) != 0x40u)
        return;
    uint32_t ihl = (uint32_t)(rx[14] & 0x0Fu) * 4u;
    if (ihl < 20u || (14u + ihl) > len)
        return;
    uint32_t src_ip = rd32be(rx + 26), dst_ip = rd32be(rx + 30);
    if (rx[23] == 1u && dst_ip == g_ip && (14u + ihl + 8u) <= len) {
        uint32_t icmp_len = rd16be(rx + 16) - ihl;
        if (rx[14u + ihl] == 8u && (14u + ihl + icmp_len) <= len) {
            mem_cpy(tx, rx, 14u + ihl + icmp_len);
            mem_cpy(tx + 0, rx + 6, 6u); mem_cpy(tx + 6, g_mac, 6u);
            wr32be(tx + 26, g_ip); wr32be(tx + 30, src_ip);
            wr16be(tx + 24, 0u); wr16be(tx + 24, ip_csum(tx + 14, ihl));
            tx[14u + ihl] = 0u;
            wr16be(tx + 14u + ihl + 2u, 0u);
            wr16be(tx + 14u + ihl + 2u, ip_csum(tx + 14u + ihl, icmp_len));
            net_tx(tx, 14u + ihl + icmp_len);
        }
        return;
    }
    if (rx[23] != 17u || ihl != 20u || len < 58u)
        return;
    uint16_t sport = rd16be(rx + 34), dport = rd16be(rx + 36);
    uint16_t ulen  = rd16be(rx + 38);
    if (dport != 5054u || ulen < 24u || (34u + ulen) > len)
        return;
    if (dst_ip != g_ip && dst_ip != 0xFFFFFFFFu)
        return;
    const uint8_t *req = rx + 42;
    if (req[0] != 'P' || req[1] != 'T')
        return;

    uint8_t cmd = req[2];
    uint32_t seq = rd32le(req + 4), arg0 = rd32le(req + 8), arg1 = rd32le(req + 12);
    uint8_t *rsp = tx + 42;
    rsp[0] = 'p'; rsp[1] = 't'; rsp[2] = cmd; rsp[3] = 0u;
    wr32le(rsp + 4, seq); wr32le(rsp + 8, arg0); wr32le(rsp + 12, arg1);
    uint32_t tpay = 0u;

    if (cmd == 0x01u) {
        mem_cpy(rsp + 16, g_mac, 6u);
        rsp[22] = (uint8_t)(REG_LPDDR_CAL & 7u);
        rsp[23] = (uint8_t)((REG_ETH_STATUS >> 3) & 1u);
        wr32le(rsp + 24, g_ip); wr32le(rsp + 28, g_mask); wr32le(rsp + 32, g_gw);
        wr32le(rsp + 36, REG_TIME_US_LO);
        wr32le(rsp + 40, REG_ETH_RX_COUNT); wr32le(rsp + 44, REG_ETH_TX_COUNT);
        wr32le(rsp + 8, 32u); wr32le(rsp + 12, 1u);
        tpay = 32u;
    } else if (cmd == 0x02u) {
        uint32_t cnt = (arg1 == 0u) ? 1u : (arg1 > 128u ? 128u : arg1);
        for (uint32_t i = 0u; i < cnt; i++)
            wr32le(rsp + 16 + i * 4u, REG32((arg0 & ~3u) + i * 4u));
        tpay = cnt * 4u;
    } else if (cmd == 0x03u) {
        REG32(arg0 & ~3u) = arg1;
    } else if (cmd == 0x20u) {
        uint32_t rlen = (uint32_t)ulen - 24u;
        char cbuf[128];
        uint32_t cl = (arg0 < rlen) ? arg0 : rlen;
        if (cl >= sizeof(cbuf)) cl = sizeof(cbuf) - 1u;
        mem_cpy((uint8_t *)cbuf, req + 16, cl);
        cbuf[cl] = 0;
        while (cl > 0u && (cbuf[cl - 1u] == '\n' || cbuf[cl - 1u] == '\r'))
            cbuf[--cl] = 0;
        tpay = run_console_cmd(cbuf, (char *)(rsp + 16), 1024u);
    } else {
        rsp[3] = 2u;
    }

    mem_cpy(tx + 0, rx + 6, 6u); mem_cpy(tx + 6, g_mac, 6u); wr16be(tx + 12, 0x0800u);
    uint8_t *ip = tx + 14;
    ip[0] = 0x45u; ip[1] = 0u; wr16be(ip + 2, (uint16_t)(28u + 16u + tpay));
    wr16be(ip + 4, 0u); wr16be(ip + 6, 0x4000u); ip[8] = 64u; ip[9] = 17u; wr16be(ip + 10, 0u);
    wr32be(ip + 12, g_ip); wr32be(ip + 16, src_ip);
    wr16be(ip + 10, ip_csum(ip, 20u));
    wr16be(tx + 34, 5054u); wr16be(tx + 36, sport);
    wr16be(tx + 38, (uint16_t)(8u + 16u + tpay)); wr16be(tx + 40, 0u);
    net_tx(tx, 42u + 16u + tpay);
}
#endif // !SIM_M4_SELFTEST

void app_trap_handler(void)
{
    app_log("USB_APP TRAP\n");
    uart_flush();
    for (;;) {
        REG_GPIO_OUT = GPIO_ETH_RST_N | GPIO_USB_RST_N | GPIO_UHUB_RST_N | LED_RED_BIT;
    }
}

void app_main(void)
{
#ifndef SIM_M4_SELFTEST
    const boot_info_t *bi = (const boot_info_t *)BOOT_INFO_UNCACHED;
    if (bi->magic == BOOT_INFO_MAGIC && bi->version == BOOT_INFO_VERSION && bi->ip_addr != 0u) {
        for (int i = 0; i < 6; i++) g_mac[i] = bi->mac[i];
        g_ip   = bi->ip_addr;
        g_mask = bi->netmask;
        g_gw   = bi->gateway;
    }
#endif

    ui_init(&g_ui);
    pmod_mgr_init(&g_pmods, app_log);

    app_log("PANOTUNE M4 USB HOST START\n");
    (void)usb_host_init(&g_usb, app_log);
    bringup_storage_and_hid();

#ifdef SIM_M4_SELFTEST
    int sim_ok = 1;
    if (!g_fs.mounted || g_ui.track_count != 2u || g_ui.play_state != UI_PLAY_PLAYING)
        sim_ok = 0;
    fat32_file_t tf;
    if (fat32_open(&g_fs, "/test_track1.wav", &tf) != 0 || tf.size != 256u)
        sim_ok = 0;
    else if (fat32_read(&g_fs, &tf, g_file_buf, 256u) != 256 || crc32_calc(g_file_buf, 256u) == 0u)
        sim_ok = 0;
    if (fat32_open(&g_fs, "/Long Track Name Two.flac", &tf) != 0 || tf.size < 16u)
        sim_ok = 0;
    if (g_pmods.codec_overrides == 0u || pmod_unload(&g_pmods, "sample.pmod") != 0)
        sim_ok = 0;
    if (!g_hid.ready)
        sim_ok = 0;

    uint32_t t0 = REG_TIME_US_LO;
    uint8_t saw_hid = 0u, saw_btn = 0u, saw_btn_down = 0u;
    while ((REG_TIME_US_LO - t0) < 2000000u && !(saw_hid && saw_btn)) {
        uint32_t now = REG_TIME_US_LO;
        hid_event_t ev = usb_hid_poll(&g_hid);
        if (ev == HID_EV_NEXT) {
            ui_on_hid_event(&g_ui, ev);
            if (g_ui.track_idx == 1u)
                saw_hid = 1u;
        }
        ui_poll_button(&g_ui, (uint8_t)(REG_GPIO_IN & 1u), now);
        if (g_ui.btn_stable)
            saw_btn_down = 1u;
        if (saw_btn_down && g_ui.play_state == UI_PLAY_PAUSED)
            saw_btn = 1u;
        REG_GPIO_OUT = GPIO_ETH_RST_N | GPIO_USB_RST_N | GPIO_UHUB_RST_N | ui_compute_leds(&g_ui, now);
    }
    if (sim_ok && saw_hid && saw_btn) {
        app_log("PANOTUNE M4 USB APP PASS\n");
    } else {
        app_log("PANOTUNE M4 USB APP FAIL\n");
    }
    uart_flush();
    for (;;) {
        REG_GPIO_OUT = GPIO_ETH_RST_N | GPIO_USB_RST_N | GPIO_UHUB_RST_N |
                       ui_compute_leds(&g_ui, REG_TIME_US_LO);
    }
#else
    uart_flush();
    for (;;) {
        uint32_t now = REG_TIME_US_LO;
        net_poll();
        hid_event_t ev = usb_hid_poll(&g_hid);
        if (ev != HID_EV_NONE)
            ui_on_hid_event(&g_ui, ev);
        ui_poll_button(&g_ui, (uint8_t)(REG_GPIO_IN & 1u), now);
        REG_GPIO_OUT = GPIO_ETH_RST_N | GPIO_USB_RST_N | GPIO_UHUB_RST_N | ui_compute_leds(&g_ui, now);
    }
#endif
}
