// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 5b Integrated Network Audio Receiver Application
// (TCP/IP, mDNS panotune.local, Gzipped Web UI, REST/SSE, HTTP/Icecast, SlimProto, PTCF, .pmod)

#include <stdint.h>
#include <stddef.h>
#include "panotune_regs.h"
#include "idt_ics307.h"
#include "wm8750.h"
#include "audio_dma.h"
#include "spi_flash.h"
#include "usb_isp1760.h"
#include "usb_ulpi.h"
#include "usb_msc.h"
#include "fat32.h"
#include "vfs.h"
#include "usb_hid.h"
#include "pmod_loader.h"
#include "pmod_usb_mgr.h"
#include "playlist.h"
#include "vga_console.h"
#include "led_fx.h"
#include "net_stack.h"
#include "http_server.h"
#include "http_chunk.h"
#include "https_client.h"
#include "ota_mgr.h"
#include "clock_cron.h"
#include "stream_engine.h"
#include "webui_assets.h"

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) d[i] = (uint8_t)c;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}

#define GPIO_BASE_RST_MASK (GPIO_ETH_RST_N | GPIO_USB_RST_N | GPIO_UHUB_RST_N)

static pmod_mgr_t     g_pmod;
static pmod_usb_ctx_t g_pmod_usb;
static panotune_cfg_t g_cfg;
static int            g_cfg_valid = 0;
static int            g_wm_ok     = 0;

static usb_bus_state_t g_usb;
static usb_msc_t       g_msc;
static fat32_fs_t      g_fs;
static vfs_fs_t        g_vfs;
static usb_hid_t       g_hid;
static int             g_usb_inited  = 0;
static vfs_file_t      g_usb_file;
static int             g_usb_playing = 0;
static uint8_t         g_usb_chunk[4096];
static uint8_t         g_sync_buf[4096];
static pl_mgr_t        g_pl;
static pl_doc_t        g_pl_scratch;
static uint8_t         g_pl_io_buf[PLAYLIST_IO_BUF_SIZE];
static uint32_t        g_reboot_at_ms = 0u;
static uint32_t        g_hid_next_ms  = 0u;

static int             g_fl_active    = 0;
static uint32_t        g_fl_off       = 0u;
static uint32_t        g_fl_size      = 0u;
static uint32_t        g_fl_crc       = 0u;
static uint32_t        g_fl_rcvd      = 0u;
static uint32_t        g_fl_last_ms   = 0u;
static uint8_t         g_fl_rd_buf[4096];

static int             g_up_active    = 0;
static int             g_up_conn      = -1;
static int             g_up_kind      = 0; // 1=usb, 2=pmod
static int             g_up_finishing = 0;
static char            g_up_path[160];
static char            g_up_name[64];
static uint32_t        g_up_total     = 0u;
static uint32_t        g_up_written   = 0u;
static uint8_t         g_up_buf[4096];
static vfs_file_t      g_up_file;
static uint32_t        g_up_pend_len  = 0u;
static uint32_t        g_up_pend_off  = 0u;

static uint8_t        g_vol       = 85u;
static int8_t         g_bass      = 0;
static int8_t         g_treble    = 0;
static int            g_mute      = 0;
static char           g_route[12] = "auto";
static int            g_force_mono = 0;
#ifdef SIM_M5B_SELFTEST
static int            g_hp_present = 1;
#else
static int            g_hp_present = 0;
#endif
static int            g_hp_inited = 0;
static uint8_t        g_hp_deb_cnt = 0u;
static int            g_hp_sense_active = 0;

#define HP_ADC_THRESH_IN  5000
#define HP_ADC_THRESH_OUT 1000
static char           g_dev_name_cfg[PTCF_DEV_NAME_MAX]  = "";
static char           g_host_cfg[PTCF_HOST_NAME_MAX]     = "";
static char           g_dev_name_eff[PTCF_DEV_NAME_MAX]  = "PanoTune";
static char           g_host_eff[PTCF_HOST_NAME_MAX]     = "panotune";
static uint8_t        g_vga_show_dev_name                = 0u;

static char           g_logbuf[2048];
static uint32_t       g_log_wr    = 0u;

static void app_log(const char *s)
{
    while (*s) {
        char c = *s++;
        while (REG_UART_STATUS & UART_TX_FULL) {
        }
        REG_UART_DATA = (uint32_t)(uint8_t)c;
        g_logbuf[g_log_wr & 2047u] = c;
        g_log_wr++;
    }
}

static uint32_t jstr(char *dst, uint32_t pos, uint32_t max, const char *s)
{
    while (*s && pos + 1u < max) dst[pos++] = *s++;
    dst[pos] = 0;
    return pos;
}

static uint32_t jesc(char *dst, uint32_t pos, uint32_t max, const char *s)
{
    while (*s && pos + 2u < max) {
        char c = *s++;
        if (c == '"' || c == '\\') dst[pos++] = '\\';
        else if ((uint8_t)c < 0x20u) c = ' ';
        dst[pos++] = c;
    }
    dst[pos] = 0;
    return pos;
}

static uint32_t ju32(char *dst, uint32_t pos, uint32_t max, uint32_t v)
{
    char tmp[16];
    int n = 0;
    if (v == 0u) tmp[n++] = '0';
    while (v > 0u) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0 && pos + 1u < max)
        dst[pos++] = tmp[--n];
    dst[pos] = 0;
    return pos;
}

static uint32_t ji32(char *dst, uint32_t pos, uint32_t max, int32_t v)
{
    if (v < 0 && pos + 1u < max) {
        dst[pos++] = '-';
        v = -v;
    }
    return ju32(dst, pos, max, (uint32_t)v);
}

static uint64_t na_div_u64(uint64_t num, uint64_t den)
{
    if (den == 0u)
        return 0u;
    uint64_t q = 0u, r = 0u;
    for (int i = 0; i < 64; i++) {
        uint64_t bit = (num >> 63) & 1u;
        num <<= 1;
        r = (r << 1) | bit;
        q <<= 1;
        if (r >= den) {
            r -= den;
            q |= 1u;
        }
    }
    return q;
}

static uint32_t ji64(char *dst, uint32_t pos, uint32_t max, int64_t v)
{
    char tmp[24];
    int n = 0;
    uint64_t uv;
    if (v < 0) {
        if (pos + 1u < max) dst[pos++] = '-';
        uv = (uint64_t)(-(v + 1)) + 1ULL;
    } else {
        uv = (uint64_t)v;
    }
    if (uv == 0u) tmp[n++] = '0';
    while (uv > 0u && n < 24) {
        uint64_t q = na_div_u64(uv, 10u);
        tmp[n++] = (char)('0' + (int)(uv - q * 10u));
        uv = q;
    }
    while (n > 0 && pos + 1u < max)
        dst[pos++] = tmp[--n];
    dst[pos] = 0;
    return pos;
}

static uint32_t jip(char *dst, uint32_t pos, uint32_t max, uint32_t ip)
{
    for (int s = 24; s >= 0; s -= 8) {
        pos = ji32(dst, pos, max, (int32_t)((ip >> s) & 0xFFu));
        if (s > 0) pos = jstr(dst, pos, max, ".");
    }
    return pos;
}

static uint32_t jmac(char *dst, uint32_t pos, uint32_t max, const uint8_t m[6])
{
    static const char hx[] = "0123456789ABCDEF";
    for (int i = 0; i < 6 && pos + 3u < max; i++) {
        dst[pos++] = hx[(m[i] >> 4) & 0xFu];
        dst[pos++] = hx[m[i] & 0xFu];
        if (i < 5) dst[pos++] = ':';
    }
    dst[pos] = 0;
    return pos;
}

static uint32_t jhex(char *dst, uint32_t pos, uint32_t max, uint32_t v, int digits)
{
    static const char hx[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0 && pos + 1u < max; i--)
        dst[pos++] = hx[(v >> (i * 4)) & 0xFu];
    dst[pos] = 0;
    return pos;
}

static int parse_mac(const char *s, uint8_t out[6])
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    int idx = 0;
    while (*s && idx < 6) {
        uint8_t v = 0u;
        for (int d = 0; d < 2; d++) {
            char c = *s++;
            uint8_t n = 0u;
            if (c >= '0' && c <= '9') n = (uint8_t)(c - '0');
            else if (c >= 'a' && c <= 'f') n = (uint8_t)(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') n = (uint8_t)(10 + c - 'A');
            else return -1;
            v = (uint8_t)((v << 4) | n);
        }
        out[idx++] = v;
        if (*s == ':' || *s == '-') s++;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    return (idx == 6 && *s == 0) ? 0 : -1;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) { a++; b++; }
    return (*a == 0 && *b == 0);
}

static int parse_u32_str(const char *s, uint32_t *out, int force_hex)
{
    if (!s || !*s || !out)
        return -1;
    int hex = force_hex;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        hex = 1;
        s += 2;
    }
    if (!*s)
        return -1;
    uint32_t v = 0u;
    int cnt = 0;
    while (*s) {
        char c = *s++;
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (hex && c >= 'a' && c <= 'f') d = (uint32_t)(10 + c - 'a');
        else if (hex && c >= 'A' && c <= 'F') d = (uint32_t)(10 + c - 'A');
        else return -1;
        v = (hex ? (v << 4) : (v * 10u)) + d;
        cnt++;
        if (cnt > (hex ? 8 : 10))
            return -1;
    }
    *out = v;
    return 0;
}

static int flash_slot_bounds(const char *slot, uint32_t *off_out, uint32_t *max_out)
{
    if (str_eq(slot, "gateware")) {
        *off_out = gateware_flash_offset();
        *max_out = gateware_max_slot();
        return 0;
    }
    if (str_eq(slot, "app")) {
        *off_out = ptfw_flash_offset();
        *max_out = ptfw_max_slot();
        return 0;
    }
    return -1;
}

static int is_internal_spk_active(void)
{
    return (str_eq(g_route, "spk") || (str_eq(g_route, "auto") && !g_hp_present)) ? 1 : 0;
}

static const char *active_route_name(void)
{
    if (str_eq(g_route, "auto"))
        return g_hp_present ? "hp" : "spk";
    return g_route;
}

static void sync_mono_mode(void)
{
    stream_set_mono_mode((g_force_mono || is_internal_spk_active()) ? 1 : 0);
}

static void apply_audio_route(void)
{
    if (g_wm_ok) {
        wm8750_route_t hw_rt = WM8750_ROUTE_BOTH;
        if (str_eq(g_route, "hp") || (str_eq(g_route, "auto") && g_hp_present))
            hw_rt = WM8750_ROUTE_HEADPHONE;
        else if (str_eq(g_route, "spk") || (str_eq(g_route, "auto") && !g_hp_present))
            hw_rt = WM8750_ROUTE_SPEAKER;
        (void)wm8750_set_route(hw_rt);
    }
    sync_mono_mode();
}

static void poll_hp_detect(void)
{
    if (!g_wm_ok || !g_hp_sense_active || audio_dma_adc_frames() < 512u)
        return;

    int16_t al = 0, ar = 0;
    audio_dma_get_adc_lr(&al, &ar);
    (void)al;

    if (!g_hp_inited) {
        g_hp_inited = 1;
        g_hp_present = (ar > HP_ADC_THRESH_IN) ? 1 : 0;
        g_hp_deb_cnt = 0u;
        apply_audio_route();
        return;
    }

    int want = g_hp_present;
    if (!g_hp_present && ar > HP_ADC_THRESH_IN)
        want = 1;
    else if (g_hp_present && ar < HP_ADC_THRESH_OUT)
        want = 0;

    if (want != g_hp_present) {
        if (++g_hp_deb_cnt >= 3u) {
            g_hp_present = want;
            g_hp_deb_cnt = 0u;
            if (str_eq(g_route, "auto"))
                apply_audio_route();
        }
    } else {
        g_hp_deb_cnt = 0u;
    }
}

static int str_starts(const char *s, const char *pfx)
{
    while (*pfx) {
        if (*s++ != *pfx++) return 0;
    }
    return 1;
}

static const char *path_basename(const char *p)
{
    const char *base = p;
    for (const char *q = p; *q; q++) {
        if (*q == '/') base = q + 1;
    }
    return (*base) ? base : p;
}

static int fat_read_msc(void *ctx, uint32_t lba, uint32_t count, void *buf)
{
    return usb_msc_read_sectors((usb_msc_t *)ctx, lba, count, buf);
}

static int fat_write_msc(void *ctx, uint32_t lba, uint32_t count, const void *buf)
{
    return usb_msc_write_sectors((usb_msc_t *)ctx, lba, count, buf);
}

static void on_hid_report_log(uint8_t slot_id, uint8_t iface, uint8_t mode,
                              const uint8_t *rep, int len, hid_event_t ev)
{
    if (!rep || len <= 0 || slot_id >= HID_MAX_SLOTS)
        return;

    const hid_slot_t *s = &g_hid.slots[slot_id];
    int start_byte = 0;
    if (mode == HID_MODE_CONSUMER && s->has_report_id) {
        int rid_ok = 0;
        for (uint8_t k = 0u; k < s->map_count; k++) {
            if (s->maps[k].report_id == rep[0]) {
                rid_ok = 1;
                break;
            }
        }
        if (!rid_ok)
            return;
        start_byte = 1;
    }

    if (ev == HID_EV_NONE) {
        int nz = 0;
        for (int i = start_byte; i < len; i++) {
            if (rep[i] != 0u) {
                nz = 1;
                break;
            }
        }
        if (!nz)
            return;
    }

    char line[96];
    uint32_t p = jstr(line, 0u, sizeof(line), "HID s");
    p = ji32(line, p, sizeof(line), (int32_t)slot_id);
    p = jstr(line, p, sizeof(line), " if=");
    p = ji32(line, p, sizeof(line), (int32_t)iface);
    p = jstr(line, p, sizeof(line), " mode=");
    p = ji32(line, p, sizeof(line), (int32_t)mode);
    p = jstr(line, p, sizeof(line), " len=");
    p = ji32(line, p, sizeof(line), len);
    p = jstr(line, p, sizeof(line), " raw=");
    int nraw = (len > 8) ? 8 : len;
    for (int i = 0; i < nraw; i++)
        p = jhex(line, p, sizeof(line), rep[i], 2);
    p = jstr(line, p, sizeof(line), " ev=");
    p = jstr(line, p, sizeof(line), hid_event_name(ev));
    (void)jstr(line, p, sizeof(line), "\n");
    app_log(line);
}

static uint32_t spi_vfs_rdid_cb(void *ctx)
{
    (void)ctx;
    (void)spi_flash_wakeup();
    return spi_flash_rdid();
}

static uint8_t spi_vfs_rdsr_cb(void *ctx)
{
    (void)ctx;
    return spi_flash_rdsr();
}

static int spi_vfs_read_cb(void *ctx, uint32_t off, void *dst, uint32_t len)
{
    (void)ctx;
    return spi_flash_region_read(off, dst, len);
}

static int spi_vfs_prog_cb(void *ctx, uint32_t off, const void *src, uint32_t len)
{
    (void)ctx;
    return spi_flash_region_prog(off, src, len);
}

static int spi_vfs_erase_cb(void *ctx, uint32_t off)
{
    (void)ctx;
    return spi_flash_region_erase_4k(off);
}

static int spi_vfs_sync_cb(void *ctx)
{
    (void)ctx;
    return spi_flash_region_sync();
}

static const vfs_spi_ops_t g_spi_vfs_ops = {
    .rdid     = spi_vfs_rdid_cb,
    .rdsr     = spi_vfs_rdsr_cb,
    .read     = spi_vfs_read_cb,
    .prog     = spi_vfs_prog_cb,
    .erase_4k = spi_vfs_erase_cb,
    .sync     = spi_vfs_sync_cb,
    .ctx      = 0
};

static void usb_mount_storage_and_hid(void)
{
    if (g_usb_file.open && !g_usb_file.is_lfs)
        g_usb_file.open = 0u;
    memset(&g_msc, 0, sizeof(g_msc));
    memset(&g_fs, 0, sizeof(g_fs));
    memset(&g_hid, 0, sizeof(g_hid));

    g_usb.msc_idx = -1;
    for (uint8_t di = 0u; di < g_usb.dev_count && di < USB_MAX_DEVS; di++) {
        usb_device_t *dev = &g_usb.devs[di];
        if (!dev->has_msc)
            continue;
        int mrc = usb_msc_init(&g_msc, dev);
        if (mrc == 0) {
            char mline[64];
            uint32_t mp = jstr(mline, 0u, sizeof(mline), "USB MSC OK a=");
            mp = ji32(mline, mp, sizeof(mline), (int32_t)dev->addr);
            mp = jstr(mline, mp, sizeof(mline), " blks=");
            mp = ju32(mline, mp, sizeof(mline), g_msc.block_count);
            mp = jstr(mline, mp, sizeof(mline), " v=");
            mp = jstr(mline, mp, sizeof(mline), g_msc.vendor);
            (void)jstr(mline, mp, sizeof(mline), "\n");
            app_log(mline);

            int frc = fat32_mount(&g_fs, fat_read_msc, &g_msc);
            if (frc == 0) {
                fat32_set_write_fn(&g_fs, fat_write_msc);
                g_usb.msc_idx = (int8_t)di;
                app_log("USB FAT32 MOUNT OK\n");
                break;
            }
            uint8_t sec[512];
            int r0 = fat_read_msc(&g_msc, 0u, 1u, sec);
            char fline[160];
            uint32_t fp = jstr(fline, 0u, sizeof(fline), "USB FAT32 FAIL rc=");
            fp = ji32(fline, fp, sizeof(fline), (int32_t)frc);
            fp = jstr(fline, fp, sizeof(fline), " r0=");
            fp = ji32(fline, fp, sizeof(fline), (int32_t)r0);
            if (r0 == 0) {
                uint32_t s03 = ((uint32_t)sec[0] << 24) | ((uint32_t)sec[1] << 16) |
                               ((uint32_t)sec[2] << 8)  | (uint32_t)sec[3];
                uint32_t lba0 = (uint32_t)sec[454] | ((uint32_t)sec[455] << 8) |
                                ((uint32_t)sec[456] << 16) | ((uint32_t)sec[457] << 24);
                uint32_t sig = ((uint32_t)sec[510] << 8) | (uint32_t)sec[511];
                fp = jstr(fline, fp, sizeof(fline), " sec=");
                fp = jhex(fline, fp, sizeof(fline), s03, 8);
                fp = jstr(fline, fp, sizeof(fline), " pt0=");
                fp = jhex(fline, fp, sizeof(fline), sec[450], 2);
                fp = jstr(fline, fp, sizeof(fline), " lba0=");
                fp = jhex(fline, fp, sizeof(fline), lba0, 8);
                fp = jstr(fline, fp, sizeof(fline), " sig=");
                fp = jhex(fline, fp, sizeof(fline), sig, 4);
            } else {
                ulpi_err_info_t ue;
                usb_ulpi_get_last_err(&ue);
                fp = jstr(fline, fp, sizeof(fline), " stg=");
                fp = ji32(fline, fp, sizeof(fline), (int32_t)g_msc.dbg_stage);
                fp = jstr(fline, fp, sizeof(fline), " drc=");
                fp = ji32(fline, fp, sizeof(fline), g_msc.dbg_rc);
                fp = jstr(fline, fp, sizeof(fline), " done=");
                fp = ji32(fline, fp, sizeof(fline), (int32_t)ue.done);
                fp = jstr(fline, fp, sizeof(fline), " tmo=");
                fp = ji32(fline, fp, sizeof(fline), (int32_t)ue.tmo_cnt);
                fp = jstr(fline, fp, sizeof(fline), " crc=");
                fp = ji32(fline, fp, sizeof(fline), (int32_t)ue.crc_cnt);
                fp = jstr(fline, fp, sizeof(fline), " nak=");
                fp = ji32(fline, fp, sizeof(fline), (int32_t)ue.nak_cnt);
                fp = jstr(fline, fp, sizeof(fline), " dte=");
                fp = ji32(fline, fp, sizeof(fline), (int32_t)ue.dte_cnt);
                fp = jstr(fline, fp, sizeof(fline), " gp=");
                fp = jhex(fline, fp, sizeof(fline), ue.got_pid, 1);
                fp = jstr(fline, fp, sizeof(fline), " dt=");
                fp = ji32(fline, fp, sizeof(fline), (int32_t)ue.exp_dt);
                fp = jstr(fline, fp, sizeof(fline), " st=");
                fp = jhex(fline, fp, sizeof(fline), ue.stat, 8);
                fp = jstr(fline, fp, sizeof(fline), " phy=");
                fp = jhex(fline, fp, sizeof(fline), ue.phy, 8);
            }
            (void)jstr(fline, fp, sizeof(fline), "\n");
            app_log(fline);
            memset(&g_fs, 0, sizeof(g_fs));
            memset(&g_msc, 0, sizeof(g_msc));
        } else {
            char line[48];
            uint32_t p = jstr(line, 0u, sizeof(line), "USB MSC INIT FAIL a=");
            p = ji32(line, p, sizeof(line), (int32_t)dev->addr);
            p = jstr(line, p, sizeof(line), " rc=");
            p = ji32(line, p, sizeof(line), (int32_t)mrc);
            (void)jstr(line, p, sizeof(line), "\n");
            app_log(line);
            memset(&g_msc, 0, sizeof(g_msc));
        }
    }
    vfs_refresh_active(&g_vfs);
    if (usb_hid_init_bus(&g_hid, &g_usb) == 0) {
        usb_hid_set_report_cb(&g_hid, on_hid_report_log);
        app_log("USB HID READY\n");
    }
}

static void usb_bringup(int full_init)
{
    if (full_init || !g_usb_inited) {
        int rc = usb_host_init(&g_usb, app_log);
        uint16_t id16 = (uint16_t)(g_usb.chip_id & 0xFFFFu);
        g_usb_inited = (rc >= 0 || id16 == 0x1760u || id16 == 0x1761u ||
                        g_usb.chip_id == ULPI_ID_MAGIC);
    } else {
        (void)usb_scan_bus(&g_usb);
    }
    usb_mount_storage_and_hid();
    if (vfs_is_mounted(&g_vfs)) {
        (void)vfs_mkdir(&g_vfs, "/media");
        if (full_init)
            pmod_usb_autoload(&g_pmod_usb);
    }
}

static int usb_stream_pump(void)
{
    if (!g_usb_playing || !vfs_is_mounted(&g_vfs))
        return 0;
    if (stream_in_free() < sizeof(g_usb_chunk))
        return 0;
    int n = vfs_read(&g_vfs, &g_usb_file, g_usb_chunk, sizeof(g_usb_chunk));
    if (n > 0)
        (void)stream_push_bytes(g_usb_chunk, (uint32_t)n);
    if (n <= 0 || g_usb_file.pos >= g_usb_file.size) {
        (void)vfs_close(&g_vfs, &g_usb_file);
        g_usb_playing = 0;
        stream_set_eos();
    }
    return 1;
}

static void stop_active_streams(void);

static int usb_hid_service(void)
{
    if (!g_hid.ready)
        return 0;
    uint32_t now = net_now_ms();
    if ((int32_t)(now - g_hid_next_ms) < 0)
        return 0;
    g_hid_next_ms = now + 20u;
    hid_event_t ev = usb_hid_poll(&g_hid);
    if (ev == HID_EV_PLAY_PAUSE) {
        stream_state_t st = stream_get_state();
        if (st == STREAM_PAUSED) stream_pause(0);
        else if (st == STREAM_PLAYING || st == STREAM_BUFFERING) stream_pause(1);
    } else if (ev == HID_EV_PLAY) {
        if (stream_get_state() == STREAM_PAUSED) stream_pause(0);
    } else if (ev == HID_EV_PAUSE) {
        stream_state_t st = stream_get_state();
        if (st == STREAM_PLAYING || st == STREAM_BUFFERING) stream_pause(1);
    } else if (ev == HID_EV_STOP) {
        stop_active_streams();
    } else if (ev == HID_EV_VOL_UP) {
        g_vol = (g_vol <= 95u) ? (uint8_t)(g_vol + 5u) : 100u;
        (void)wm8750_set_volume(g_vol);
    } else if (ev == HID_EV_VOL_DOWN) {
        g_vol = (g_vol >= 5u) ? (uint8_t)(g_vol - 5u) : 0u;
        (void)wm8750_set_volume(g_vol);
    } else if (ev == HID_EV_MUTE) {
        g_mute = !g_mute;
        (void)wm8750_set_mute(g_mute);
    } else if (ev == HID_EV_NEXT) {
        if (g_pl.active) (void)pl_next(&g_pl, 0);
    } else if (ev == HID_EV_PREV) {
        if (g_pl.active) (void)pl_prev(&g_pl);
    }
    if (ev != HID_EV_NONE) {
        char line[72];
        uint32_t p = jstr(line, 0u, sizeof(line), "HID ACT ");
        p = jstr(line, p, sizeof(line), hid_event_name(ev));
        p = jstr(line, p, sizeof(line), " st=");
        p = ji32(line, p, sizeof(line), (int32_t)stream_get_state());
        p = jstr(line, p, sizeof(line), " vol=");
        p = ji32(line, p, sizeof(line), (int32_t)g_vol);
        p = jstr(line, p, sizeof(line), " mute=");
        p = ji32(line, p, sizeof(line), (int32_t)g_mute);
        (void)jstr(line, p, sizeof(line), "\n");
        app_log(line);
    }
    return 1;
}

static uint16_t g_vu_l = 0u, g_vu_r = 0u;
static uint16_t g_vu_bass_l = 0u, g_vu_bass_r = 0u;
static uint16_t g_vu_treb_l = 0u, g_vu_treb_r = 0u;

#define CPU_HIST_LEN 150u
static uint8_t  g_cpu_hist_tot[CPU_HIST_LEN];
static uint8_t  g_cpu_hist_aud[CPU_HIST_LEN];
static uint16_t g_cpu_hist_wr  = 0u;
static uint16_t g_cpu_hist_cnt = 0u;
static uint8_t  g_cpu_tot_pct  = 0u;
static uint8_t  g_cpu_aud_pct  = 0u;

static void apply_device_identity(const char *raw_name, const char *raw_host, int announce_mdns)
{
    uint32_t np = 0u;
    if (raw_name) {
        const char *s = raw_name;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        for (; *s && np + 1u < sizeof(g_dev_name_cfg); s++) {
            uint8_t ch = (uint8_t)*s;
            if (ch < 0x20u || ch == 0x7Fu) continue;
            g_dev_name_cfg[np++] = (char)ch;
        }
        while (np > 0u && g_dev_name_cfg[np - 1u] == ' ')
            np--;
    }
    g_dev_name_cfg[np] = 0;
    (void)jstr(g_dev_name_eff, 0u, sizeof(g_dev_name_eff), g_dev_name_cfg[0] ? g_dev_name_cfg : "PanoTune");

    char htmp[PTCF_HOST_NAME_MAX];
    uint32_t hp = 0u;
    if (raw_host) {
        const char *s = raw_host;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        uint32_t rlen = 0u;
        while (s[rlen]) rlen++;
        while (rlen > 0u && (s[rlen - 1u] == ' ' || s[rlen - 1u] == '\t' || s[rlen - 1u] == '\r' || s[rlen - 1u] == '\n'))
            rlen--;
        if (rlen >= 6u) {
            static const char loc[6] = ".local";
            int is_loc = 1;
            for (uint32_t i = 0u; i < 6u; i++) {
                char c = s[rlen - 6u + i];
                if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
                if (c != loc[i]) { is_loc = 0; break; }
            }
            if (is_loc) rlen -= 6u;
        }
        for (uint32_t i = 0u; i < rlen && hp + 1u < sizeof(htmp); i++) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')
                htmp[hp++] = c;
        }
        while (hp > 0u && htmp[hp - 1u] == '-') hp--;
        uint32_t lead = 0u;
        while (lead < hp && htmp[lead] == '-') lead++;
        if (lead > 0u) {
            for (uint32_t i = lead; i < hp; i++) htmp[i - lead] = htmp[i];
            hp -= lead;
        }
    }
    htmp[hp] = 0;
    (void)jstr(g_host_cfg, 0u, sizeof(g_host_cfg), htmp);

    if (g_host_cfg[0]) {
        (void)jstr(g_host_eff, 0u, sizeof(g_host_eff), g_host_cfg);
    } else {
        uint32_t ap = 0u;
        for (uint32_t i = 0u; g_dev_name_eff[i] && ap + 1u < sizeof(g_host_eff); i++) {
            char c = g_dev_name_eff[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
                g_host_eff[ap++] = c;
        }
        g_host_eff[ap] = 0;
        if (ap == 0u)
            (void)jstr(g_host_eff, 0u, sizeof(g_host_eff), "panotune");
    }

    if (announce_mdns)
        net_mdns_set_identity(g_host_eff, g_dev_name_eff);
}

static void fill_cfg_common(panotune_cfg_t *nc)
{
    if (g_cfg_valid) {
        *nc = g_cfg;
    } else {
        memset(nc, 0, sizeof(*nc));
        net_get_mac(nc->mac);
    }
    led_fx_get_states(nc->led_states);
    nc->ext_flags |= PTCF_EXT_F_LED;
    nc->ext3_magic = PTCF_EXT3_MAGIC;
    (void)jstr(nc->device_name, 0u, sizeof(nc->device_name), g_dev_name_cfg);
    (void)jstr(nc->hostname, 0u, sizeof(nc->hostname), g_host_cfg);
    nc->ext4_magic       = PTCF_EXT4_MAGIC;
    nc->vga_vu_mode      = (uint8_t)vga_get_vu_mode();
    nc->vga_led_theme    = (uint8_t)vga_get_led_theme();
    nc->ext5_magic       = PTCF_EXT5_MAGIC;
    nc->vga_vu_style     = (uint8_t)vga_get_vu_style();
    nc->vga_vu_theme     = (uint8_t)vga_get_vu_theme();
    nc->vga_vu_hue       = vga_get_vu_hue();
    nc->vga_vu_led_theme = (uint8_t)vga_get_vu_led_theme();
    nc->ext6_magic       = PTCF_EXT6_MAGIC;
    nc->vga_ui_theme     = (uint8_t)vga_get_ui_theme();
    nc->ext7_magic       = PTCF_EXT7_MAGIC;
    nc->ntp_enabled      = (uint8_t)clock_is_ntp_enabled();
    nc->ntp_hour         = clock_get_sched_hour();
    nc->ntp_minute       = clock_get_sched_minute();
    nc->vga_clock_en     = (uint8_t)clock_vga_enabled();
    nc->vga_clock_24h    = (uint8_t)clock_vga_24h();
    nc->ext7_rsv0        = 0u;
    nc->tz_offset_min    = clock_get_tz_offset_min();
    (void)jstr(nc->ntp_server, 0u, sizeof(nc->ntp_server), clock_get_server());
    const ota_status_t *os = ota_mgr_status();
    nc->ext8_magic            = PTCF_EXT8_MAGIC;
    nc->ota_mode              = os->mode;
    nc->ota_hour              = os->sched_hour;
    nc->ota_minute            = os->sched_minute;
    nc->vga_show_dev_name     = g_vga_show_dev_name ? 1u : 0u;
    nc->ota_gw_reboot_pending = os->gw_reboot_pending;
    nc->ext8_rsv[0]           = 0u;
    nc->ext8_rsv[1]           = 0u;
    nc->ext8_rsv[2]           = 0u;
    nc->ota_gw_prev_rev       = os->gw_prev_rev;
    (void)jstr(nc->ota_url, 0u, sizeof(nc->ota_url), os->manifest_url);
}

static int      g_ptcf_defer_dirty  = 0;
static uint32_t g_ptcf_defer_due_ms = 0u;

static void flush_deferred_ptcf_save(void)
{
    if (g_ptcf_defer_dirty) {
        g_ptcf_defer_dirty = 0;
        (void)ptcf_save_async_start(&g_cfg);
    }
    (void)ptcf_save_async_flush();
}

static void spi_flash_audio_yield(void)
{
    if (g_fl_active)
        return;
    stream_pump();
    if (g_usb_playing && !g_usb_file.is_lfs)
        (void)usb_stream_pump();
}

static const char *k_device_get_name(void)
{
    return g_dev_name_eff;
}

static const char *k_device_get_hostname(void)
{
    return g_host_eff;
}

static int get_device_json(char *out, uint32_t max_len, int saved_flag, int flash_rc)
{
    uint32_t p = jstr(out, 0u, max_len, "{\"ok\":true,\"name\":\"");
    p = jesc(out, p, max_len, g_dev_name_cfg);
    p = jstr(out, p, max_len, "\",\"hostname\":\"");
    p = jesc(out, p, max_len, g_host_cfg);
    p = jstr(out, p, max_len, "\",\"effective_name\":\"");
    p = jesc(out, p, max_len, g_dev_name_eff);
    p = jstr(out, p, max_len, "\",\"effective_hostname\":\"");
    p = jesc(out, p, max_len, g_host_eff);
    p = jstr(out, p, max_len, "\",\"vga_show_dev_name\":");
    p = jstr(out, p, max_len, g_vga_show_dev_name ? "true" : "false");
    if (saved_flag >= 0) {
        p = jstr(out, p, max_len, ",\"saved\":");
        p = jstr(out, p, max_len, saved_flag ? "true" : "false");
        if (!saved_flag) {
            p = jstr(out, p, max_len, ",\"flash_rc\":");
            p = ji32(out, p, max_len, (int32_t)flash_rc);
        }
    }
    return (int)jstr(out, p, max_len, "}");
}

static int get_status_json(char *out, uint32_t max_len, void *ctx)
{
    (void)ctx;
    uint8_t mac[6];
    net_get_mac(mac);

    uint32_t p = 0u;
    p = jstr(out, p, max_len, "{\"ip\":\""); p = jip(out, p, max_len, net_get_ip());
    p = jstr(out, p, max_len, "\",\"mac\":\""); p = jmac(out, p, max_len, mac);
    p = jstr(out, p, max_len, "\",\"wm_ok\":"); p = ji32(out, p, max_len, g_wm_ok);
    p = jstr(out, p, max_len, ",\"state\":\""); p = jstr(out, p, max_len, stream_state_name());
    p = jstr(out, p, max_len, "\",\"proto\":\""); p = jesc(out, p, max_len, stream_get_proto());
    p = jstr(out, p, max_len, "\",\"codec\":\""); p = jstr(out, p, max_len, stream_codec_name());
    p = jstr(out, p, max_len, "\",\"rate\":"); p = ji32(out, p, max_len, (int32_t)stream_get_rate());
    p = jstr(out, p, max_len, ",\"title\":\""); p = jesc(out, p, max_len, stream_get_title());
    p = jstr(out, p, max_len, "\",\"artist\":\""); p = jesc(out, p, max_len, stream_get_artist());
    p = jstr(out, p, max_len, "\",\"album\":\""); p = jesc(out, p, max_len, stream_get_album());
    p = jstr(out, p, max_len, "\",\"url\":\""); p = jesc(out, p, max_len, stream_get_url());
    p = jstr(out, p, max_len, "\",\"vol\":"); p = ji32(out, p, max_len, wm8750_get_volume());
    p = jstr(out, p, max_len, ",\"mute\":"); p = ji32(out, p, max_len, wm8750_get_mute());
    p = jstr(out, p, max_len, ",\"bass\":"); p = ji32(out, p, max_len, g_bass);
    p = jstr(out, p, max_len, ",\"treble\":"); p = ji32(out, p, max_len, g_treble);
    p = jstr(out, p, max_len, ",\"route\":\""); p = jstr(out, p, max_len, g_route);
    p = jstr(out, p, max_len, "\",\"route_active\":\""); p = jstr(out, p, max_len, active_route_name());
    p = jstr(out, p, max_len, "\",\"hp_detected\":"); p = jstr(out, p, max_len, g_hp_present ? "true" : "false");
    p = jstr(out, p, max_len, ",\"mono\":"); p = jstr(out, p, max_len, stream_get_mono_mode() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"force_mono\":"); p = jstr(out, p, max_len, g_force_mono ? "true" : "false");
    p = jstr(out, p, max_len, ",\"peak_l\":"); p = ji32(out, p, max_len, g_vu_l);
    p = jstr(out, p, max_len, ",\"peak_r\":"); p = ji32(out, p, max_len, g_vu_r);
    p = jstr(out, p, max_len, ",\"peak_bass_l\":"); p = ji32(out, p, max_len, g_vu_bass_l);
    p = jstr(out, p, max_len, ",\"peak_bass_r\":"); p = ji32(out, p, max_len, g_vu_bass_r);
    p = jstr(out, p, max_len, ",\"peak_treb_l\":"); p = ji32(out, p, max_len, g_vu_treb_l);
    p = jstr(out, p, max_len, ",\"peak_treb_r\":"); p = ji32(out, p, max_len, g_vu_treb_r);
    p = jstr(out, p, max_len, ",\"vu_mode\":\""); p = jstr(out, p, max_len, vga_vu_mode_name(vga_get_vu_mode()));
    p = jstr(out, p, max_len, "\",\"frames\":"); p = ji32(out, p, max_len, (int32_t)stream_get_frames_decoded());
    p = jstr(out, p, max_len, ",\"bytes_in\":"); p = ji32(out, p, max_len, (int32_t)stream_get_bytes_in());
    p = jstr(out, p, max_len, ",\"underruns\":"); p = ji32(out, p, max_len, (int32_t)REG_AUD_UNDERRUNS);
    p = jstr(out, p, max_len, ",\"rx_drops\":"); p = ji32(out, p, max_len, (int32_t)REG_ETH_RX_DROPS);
    p = jstr(out, p, max_len, ",\"art_rev\":"); p = ji32(out, p, max_len, (int32_t)vga_get_art_rev());
    p = jstr(out, p, max_len, ",\"device_name\":\""); p = jesc(out, p, max_len, g_dev_name_eff);
    p = jstr(out, p, max_len, "\",\"hostname\":\""); p = jesc(out, p, max_len, g_host_eff);
    p = jstr(out, p, max_len, "\",\"cpu_pct\":"); p = ji32(out, p, max_len, g_cpu_tot_pct);
    p = jstr(out, p, max_len, ",\"cpu_audio\":"); p = ji32(out, p, max_len, g_cpu_aud_pct);
    p = jstr(out, p, max_len, ",\"pl_active\":"); p = jstr(out, p, max_len, g_pl.active ? "true" : "false");
    p = jstr(out, p, max_len, ",\"pl_name\":\""); p = jesc(out, p, max_len, g_pl.active ? g_pl.doc.name : "");
    p = jstr(out, p, max_len, "\",\"pl_idx\":"); p = ji32(out, p, max_len, g_pl.active ? (int32_t)g_pl.cur_entry : 0);
    p = jstr(out, p, max_len, ",\"pl_cnt\":"); p = ji32(out, p, max_len, g_pl.active ? (int32_t)g_pl.doc.count : 0);
    p = jstr(out, p, max_len, ",\"pl_rep\":\""); p = jstr(out, p, max_len, pl_repeat_name(g_pl.repeat));
    p = jstr(out, p, max_len, "\",\"pl_shuf\":"); p = jstr(out, p, max_len, g_pl.shuffle ? "true" : "false");
    p = jstr(out, p, max_len, ",\"gw_reboot_pending\":"); p = jstr(out, p, max_len, ota_mgr_status()->gw_reboot_pending ? "true" : "false");
    p = jstr(out, p, max_len, "}");
    return (int)p;
}

static uint32_t j_cpu_arr(char *out, uint32_t p, uint32_t max_len, const uint8_t *ring,
                          uint16_t start_idx, uint16_t cnt)
{
    p = jstr(out, p, max_len, "[");
    for (uint16_t i = 0u; i < cnt; i++) {
        if (i > 0u) p = jstr(out, p, max_len, ",");
        uint16_t idx = (uint16_t)((start_idx + i) % CPU_HIST_LEN);
        p = ji32(out, p, max_len, ring[idx]);
    }
    return jstr(out, p, max_len, "]");
}

static int get_diag_cpu_json(char *out, uint32_t max_len)
{
    uint16_t cnt   = g_cpu_hist_cnt;
    uint16_t start = (cnt >= CPU_HIST_LEN) ? g_cpu_hist_wr : 0u;
    uint32_t p = jstr(out, 0u, max_len, "{\"ok\":true,\"step_ms\":200,\"total\":");
    p = j_cpu_arr(out, p, max_len, g_cpu_hist_tot, start, cnt);
    p = jstr(out, p, max_len, ",\"audio\":");
    p = j_cpu_arr(out, p, max_len, g_cpu_hist_aud, start, cnt);
    return (int)jstr(out, p, max_len, "}");
}

static int get_diag_sync_json(char *out, uint32_t max_len)
{
    stream_sync_diag_t sd;
    stream_get_sync_diag(&sd);
    uint32_t scnt = REG_AUD_SLIP_COUNT;
    uint32_t p = jstr(out, 0u, max_len, "{\"ok\":true,\"rate\":");
    p = ju32(out, p, max_len, stream_get_rate());
    p = jstr(out, p, max_len, ",\"codec\":\"");      p = jstr(out, p, max_len, stream_codec_name());
    p = jstr(out, p, max_len, "\",\"state\":\"");    p = jstr(out, p, max_len, stream_state_name());
    p = jstr(out, p, max_len, "\",\"dma_frames\":"); p = ju32(out, p, max_len, stream_get_dma_fill() >> 2);
    p = jstr(out, p, max_len, ",\"cdc_frames\":");  p = ju32(out, p, max_len, audio_dma_fifo_level());
    p = jstr(out, p, max_len, ",\"in_frames\":");   p = ju32(out, p, max_len, stream_get_in_frames());
    p = jstr(out, p, max_len, ",\"pad_frames\":");  p = ju32(out, p, max_len, stream_get_pad_frames());
    p = jstr(out, p, max_len, ",\"drop_frames\":"); p = ju32(out, p, max_len, stream_get_drop_frames());
    p = jstr(out, p, max_len, ",\"hw_pipe_frames\":"); p = ju32(out, p, max_len, stream_get_hw_pipe_frames());
    p = jstr(out, p, max_len, ",\"pipe_frames\":"); p = ju32(out, p, max_len, stream_get_pipeline_frames());
    p = jstr(out, p, max_len, ",\"slip_dup\":");    p = ju32(out, p, max_len, scnt >> 16);
    p = jstr(out, p, max_len, ",\"slip_drop\":");   p = ju32(out, p, max_len, scnt & 0xFFFFu);
    p = jstr(out, p, max_len, ",\"underruns\":");   p = ju32(out, p, max_len, REG_AUD_UNDERRUNS);
    p = jstr(out, p, max_len, ",\"kalman_cnt\":");  p = ji32(out, p, max_len, sd.kalman_cnt);
    p = jstr(out, p, max_len, ",\"offset_us\":");   p = ji64(out, p, max_len, sd.offset_us);
    p = jstr(out, p, max_len, ",\"drift_ppm_x10\":"); p = ji32(out, p, max_len, sd.drift_ppm_x10);
    p = jstr(out, p, max_len, ",\"min_rtt_us\":");  p = ji32(out, p, max_len, sd.min_rtt_us);
    p = jstr(out, p, max_len, ",\"phase_err_us\":"); p = ji32(out, p, max_len, sd.phase_err_us);
    p = jstr(out, p, max_len, ",\"sync_state\":");  p = ji32(out, p, max_len, sd.sync_state);
    p = jstr(out, p, max_len, ",\"resyncs\":");     p = ju32(out, p, max_len, sd.resyncs);
    p = jstr(out, p, max_len, ",\"buffer_capacity\":"); p = ju32(out, p, max_len, sd.buf_cap);
    return (int)jstr(out, p, max_len, "}");
}

static void stop_active_streams_keep_pl(void)
{
    g_usb_playing = 0;
    (void)vfs_close(&g_vfs, &g_usb_file);
    pmod_proto_stop_all(&g_pmod);
    stream_stop();
}

static void stop_active_streams(void)
{
    pl_deactivate(&g_pl);
    stop_active_streams_keep_pl();
}

static int pl_play_local_cb(const char *path, const char *title, void *user)
{
    (void)user;
    if (!vfs_is_mounted(&g_vfs))
        return -1;
    uint8_t is_dir = 0u;
    if (vfs_stat(&g_vfs, path, &is_dir, 0) < 0 || is_dir)
        return -2;
    stop_active_streams_keep_pl();
    if (vfs_open(&g_vfs, path, &g_usb_file) < 0)
        return -2;
    stream_reset("usb", path);
    stream_set_title((title && title[0]) ? title : path_basename(path));
    g_usb_playing = 1;
    return 0;
}

static int pl_play_http_cb(const char *url, const char *title, void *user)
{
    (void)user;
    if (!pmod_has_proto(&g_pmod, "icecast"))
        return -10;
    stop_active_streams_keep_pl();
    int rc = pmod_proto_start(&g_pmod, "icecast", url);
    if (rc != 0)
        return rc;
    if (title && title[0])
        stream_set_title(title);
    return 0;
}

static void pl_stop_cb(void *user)
{
    (void)user;
    stop_active_streams_keep_pl();
}

static int str_eq_ci_local(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb)
            return 0;
    }
    return (*a == 0 && *b == 0);
}

static uint32_t append_pl_active_json(char *out, uint32_t p, uint32_t max_len)
{
    p = jstr(out, p, max_len, "{\"playing\":");
    p = jstr(out, p, max_len, g_pl.active ? "true" : "false");
    p = jstr(out, p, max_len, ",\"name\":\"");
    p = jesc(out, p, max_len, g_pl.active ? g_pl.doc.name : "");
    p = jstr(out, p, max_len, "\",\"index\":");
    p = ji32(out, p, max_len, g_pl.active ? (int32_t)g_pl.cur_entry : 0);
    p = jstr(out, p, max_len, ",\"pos\":");
    p = ji32(out, p, max_len, g_pl.active ? (int32_t)g_pl.cur_pos : 0);
    p = jstr(out, p, max_len, ",\"count\":");
    p = ji32(out, p, max_len, g_pl.active ? (int32_t)g_pl.doc.count : 0);
    p = jstr(out, p, max_len, ",\"repeat\":\"");
    p = jstr(out, p, max_len, pl_repeat_name(g_pl.repeat));
    p = jstr(out, p, max_len, "\",\"shuffle\":");
    p = jstr(out, p, max_len, g_pl.shuffle ? "true" : "false");
    p = jstr(out, p, max_len, ",\"error\":\"");
    p = jesc(out, p, max_len, g_pl.last_error);
    return jstr(out, p, max_len, "\"}");
}

static uint64_t k_time_us64(void)
{
    uint32_t lo = REG_TIME_US_LO;
    uint32_t hi = REG_TIME_US_HI;
    return ((uint64_t)hi << 32) | lo;
}

static int k_tcp_state(int sock_id)
{
    return (int)net_tcp_state(sock_id);
}

static void k_stream_hint(int codec, uint32_t sample_rate, uint8_t bits, uint8_t channels, uint8_t big_endian)
{
    stream_set_hint((stream_codec_t)codec, sample_rate, bits, channels, big_endian);
}

static int k_wm8750_set_volume(uint8_t pct)
{
    if (pct > 100u)
        pct = 100u;
    g_vol = pct;
    return g_wm_ok ? wm8750_set_volume(pct) : 0;
}

static int k_wm8750_set_mute(int mute)
{
    g_mute = mute ? 1 : 0;
    return g_wm_ok ? wm8750_set_mute(g_mute) : 0;
}

static int k_player_get_info(pmod_player_info_t *out)
{
    if (!out)
        return -1;
    out->state         = (int)stream_get_state();
    out->vol           = wm8750_get_volume();
    out->mute          = (uint8_t)wm8750_get_mute();
    out->usb_mounted   = (uint8_t)(vfs_is_mounted(&g_vfs) ? 1u : 0u);
    out->bits          = 16u;
    out->channels      = 2u;
    out->sample_rate   = stream_get_rate();
    out->frames_played = stream_get_frames_decoded();
    (void)jstr(out->title, 0u, sizeof(out->title), stream_get_title());
    (void)jstr(out->url, 0u, sizeof(out->url), stream_get_url());
    (void)jstr(out->proto, 0u, sizeof(out->proto), stream_get_proto());
    return 0;
}

static int k_player_play_uri(const char *uri)
{
    if (!uri || !uri[0] || str_eq(uri, "builtin")) {
        stop_active_streams();
        return stream_play_clip("builtin");
    }
    if (http_chk_ci_starts(uri, "http://") || http_chk_ci_starts(uri, "https://")) {
        if (!pmod_has_proto(&g_pmod, "icecast"))
            return -1;
        stop_active_streams();
        return pmod_proto_start(&g_pmod, "icecast", uri);
    }
    if (!vfs_is_mounted(&g_vfs))
        return -1;
    char fpath[160];
    uint32_t p = 0u;
    if (uri[0] != '/')
        p = jstr(fpath, 0u, sizeof(fpath), "/");
    (void)jstr(fpath, p, sizeof(fpath), uri);
    uint8_t is_dir = 0u;
    if (vfs_stat(&g_vfs, fpath, &is_dir, 0) < 0 || is_dir)
        return -2;
    stop_active_streams();
    if (vfs_open(&g_vfs, fpath, &g_usb_file) < 0)
        return -2;
    stream_reset("usb", fpath);
    stream_set_title(path_basename(fpath));
    g_usb_playing = 1;
    return 0;
}

static void k_player_pause(int pause)
{
    if (pause < 0) {
        stream_state_t st = stream_get_state();
        if (st == STREAM_PAUSED)
            stream_pause(0);
        else if (st == STREAM_PLAYING || st == STREAM_BUFFERING)
            stream_pause(1);
    } else {
        stream_pause(pause != 0);
    }
}

static void k_player_stop(void)
{
    stop_active_streams();
}

typedef struct {
    void (*cb)(const char *name, uint32_t size, int is_dir, void *user);
    void *user;
} k_usb_dir_ctx_t;

static int k_usb_dir_cb(const vfs_dirent_t *ent, void *user)
{
    k_usb_dir_ctx_t *dc = (k_usb_dir_ctx_t *)user;
    if (str_eq(ent->name, ".") || str_eq(ent->name, ".."))
        return 0;
    if (dc && dc->cb)
        dc->cb(ent->name, ent->size, (ent->attr & 0x10u) ? 1 : 0, dc->user);
    return 0;
}

static int k_usb_list_dir(const char *path, void (*cb)(const char *name, uint32_t size, int is_dir, void *user), void *user)
{
    if (!vfs_is_mounted(&g_vfs) || !cb)
        return -1;
    k_usb_dir_ctx_t dc = { .cb = cb, .user = user };
    return vfs_list_dir(&g_vfs, (path && path[0]) ? path : "/", k_usb_dir_cb, &dc);
}

static int k_codec_has(const char *name_or_fourcc)
{
    return pmod_has_codec(&g_pmod, name_or_fourcc);
}

static uint32_t k_codec_list_exts(char *out, uint32_t max_len)
{
    return pmod_codec_list_exts(&g_pmod, out, max_len);
}

#define CODEC_SCRATCH_ADDR 0x40480000u
#define CODEC_SCRATCH_SIZE (8u * 1024u * 1024u)
#define IMG_SCRATCH_ADDR   0x40C80000u
#define IMG_SCRATCH_SIZE   (2u * 1024u * 1024u)
#define ART_OUT_ADDR       IMG_SCRATCH_ADDR
#define ART_OUT_BYTES      131072u
#define ART_STAGE_ADDR     (IMG_SCRATCH_ADDR + ART_OUT_BYTES)
#define ART_STAGE_MAX      262144u
#define ART_WORK_ADDR      (ART_STAGE_ADDR + ART_STAGE_MAX)
#define ART_WORK_SIZE      (IMG_SCRATCH_SIZE - ART_OUT_BYTES - ART_STAGE_MAX)

enum {
    ART_JOB_IDLE    = 0,
    ART_JOB_PENDING = 1,
    ART_JOB_DECODE  = 2,
    ART_JOB_BLIT    = 3
};

static struct {
    uint8_t                 state;
    uint8_t                 reblit_only;
    uint32_t                len;
    uint32_t                crc;
    const pmod_image_ops_t *ops;
    uint32_t                blit_word;
    uint32_t                next_ms;
} g_art_job;

static uint8_t  g_art_cur_valid  = 0u;
static uint8_t  g_art_is_default = 1u;
static uint32_t g_art_cur_len    = 0u;
static uint32_t g_art_cur_crc    = 0u;
static int      g_art_last_err   = 0;

static uint32_t art_crc32(const uint8_t *p, uint32_t n)
{
    static const uint32_t tbl[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
    };
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < n; i++) {
        crc = tbl[(crc ^ p[i]) & 0x0Fu] ^ (crc >> 4);
        crc = tbl[(crc ^ (p[i] >> 4)) & 0x0Fu] ^ (crc >> 4);
    }
    return crc ^ 0xFFFFFFFFu;
}

static void art_fast_copy(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    if (n >= 16u) {
        while (((uintptr_t)dst & 3u) != 0u) {
            *dst++ = *src++;
            n--;
        }
        typedef uint32_t __attribute__((may_alias)) art_u32_a_t;
        art_u32_a_t *dw = (art_u32_a_t *)dst;
        uint32_t s_off = (uint32_t)((uintptr_t)src & 3u);
        if (s_off == 0u) {
            const art_u32_a_t *sw = (const art_u32_a_t *)src;
            while (n >= 4u) {
                *dw++ = *sw++;
                n -= 4u;
            }
            src = (const uint8_t *)sw;
        } else {
            uint32_t lead = 4u - s_off;
            uint32_t w0 = 0u;
            for (uint32_t k = 0u; k < lead; k++)
                w0 |= ((uint32_t)src[k]) << ((s_off + k) * 8u);
            const art_u32_a_t *sw = (const art_u32_a_t *)(src + lead);
            uint32_t sbits = s_off * 8u;
            uint32_t lbits = 32u - sbits;
            while (n >= 8u) {
                uint32_t w1 = *sw++;
                *dw++ = (w0 >> sbits) | (w1 << lbits);
                w0 = w1;
                src += 4u;
                n -= 4u;
            }
        }
        dst = (uint8_t *)dw;
    }
    while (n > 0u) {
        *dst++ = *src++;
        n--;
    }
}

static int k_image_has(const char *name)
{
    return pmod_image_has(&g_pmod, name);
}

static int k_art_decode(const uint8_t *data, uint32_t len)
{
    if (!data || len == 0u) {
        g_art_job.state       = ART_JOB_IDLE;
        g_art_job.reblit_only = 0u;
        g_art_last_err        = 0;
        if (!g_art_is_default) {
            vga_render_default_art();
            g_art_is_default = 1u;
            g_art_cur_valid  = 0u;
        }
        return 0;
    }
    if (len > ART_STAGE_MAX)
        return -1;
    if (!pmod_image_find(&g_pmod, data, len))
        return -2;

    uint32_t crc = art_crc32(data, len);
    if (g_art_cur_valid && !g_art_is_default && g_art_cur_len == len && g_art_cur_crc == crc) {
        g_art_job.state       = ART_JOB_IDLE;
        g_art_job.reblit_only = 0u;
        g_art_last_err        = 0;
        return 0;
    }
    if (g_art_job.state != ART_JOB_IDLE && !g_art_job.reblit_only &&
        g_art_job.len == len && g_art_job.crc == crc)
        return 0;

    art_fast_copy((uint8_t *)ART_STAGE_ADDR, data, len);
    g_art_job.state       = ART_JOB_PENDING;
    g_art_job.reblit_only = 0u;
    g_art_job.len         = len;
    g_art_job.crc         = crc;
    g_art_job.ops         = 0;
    g_art_job.blit_word   = 0u;
    g_art_job.next_ms     = 0u;
    g_art_last_err        = 0;
    return 0;
}

static void art_request_reblit(int sync_if_idle)
{
    if (g_art_job.state == ART_JOB_PENDING || g_art_job.state == ART_JOB_DECODE)
        return;
    if (g_art_job.state == ART_JOB_BLIT) {
        g_art_job.blit_word = 0u;
        return;
    }
    stream_state_t sst = stream_get_state();
    if (sync_if_idle && sst != STREAM_PLAYING && !(sst == STREAM_BUFFERING && stream_in_avail() > 0u)) {
        vga_reblit_art_sync();
        return;
    }
    g_art_job.state       = ART_JOB_BLIT;
    g_art_job.reblit_only = 1u;
    g_art_job.blit_word   = 0u;
    g_art_job.next_ms     = 0u;
}

static int art_service_pump(int force_now)
{
    if (g_art_job.state == ART_JOB_IDLE)
        return 0;

    stream_state_t st = stream_get_state();
    if (!force_now) {
        if (st == STREAM_BUFFERING && stream_in_avail() > 0u)
            return 0;
        if (st == STREAM_PLAYING) {
            uint32_t dsz = stream_get_dma_size();
            if (dsz > 0u && stream_get_dma_fill() < (dsz >> 2))
                return 0;
            uint32_t now = net_now_ms();
            if (g_art_job.next_ms != 0u && (int32_t)(now - g_art_job.next_ms) < 0)
                return 0;
        }
    }

    uint32_t step_t0 = REG_TIME_US_LO;
    if (g_art_job.state == ART_JOB_PENDING) {
        int rc = pmod_image_begin(&g_pmod, (const uint8_t *)ART_STAGE_ADDR, g_art_job.len,
                                  (uint16_t *)ART_OUT_ADDR, 256u, 256u,
                                  (void *)ART_WORK_ADDR, ART_WORK_SIZE, &g_art_job.ops);
        if (rc < 0) {
            g_art_last_err  = rc;
            g_art_job.state = ART_JOB_IDLE;
        } else if (rc == 0) {
            g_art_job.blit_word = 0u;
            g_art_job.state     = ART_JOB_BLIT;
        } else {
            g_art_job.state = ART_JOB_DECODE;
        }
    } else if (g_art_job.state == ART_JOB_DECODE) {
        int rc = pmod_image_step(&g_pmod, g_art_job.ops, (void *)ART_WORK_ADDR);
        if (rc < 0) {
            g_art_last_err  = rc;
            g_art_job.state = ART_JOB_IDLE;
        } else if (rc == 0) {
            g_art_job.blit_word = 0u;
            g_art_job.state     = ART_JOB_BLIT;
        }
    } else if (g_art_job.state == ART_JOB_BLIT) {
        uint32_t words_total = (g_art_job.reblit_only && vga_is_spr_2x())
                               ? 8192u : (ART_OUT_BYTES >> 2);
        uint32_t rem = (g_art_job.blit_word < words_total) ? (words_total - g_art_job.blit_word) : 0u;
        uint32_t chunk = (rem > 1024u) ? 1024u : rem;
        while (chunk > 0u) {
            uint32_t sub = (chunk > 256u) ? 256u : chunk;
            vga_write_art_words(g_art_job.blit_word,
                                ((const uint32_t *)ART_OUT_ADDR) + g_art_job.blit_word,
                                sub);
            g_art_job.blit_word += sub;
            chunk -= sub;
            net_poll_rx();
        }
        if (g_art_job.blit_word >= words_total) {
            if (!g_art_job.reblit_only) {
                vga_commit_art_rgb565(0);
                g_art_cur_valid  = 1u;
                g_art_is_default = 0u;
                g_art_cur_len    = g_art_job.len;
                g_art_cur_crc    = g_art_job.crc;
                g_art_last_err   = 0;
            }
            g_art_job.reblit_only = 0u;
            g_art_job.state       = ART_JOB_IDLE;
        }
    } else {
        g_art_job.state = ART_JOB_IDLE;
        return 0;
    }

    if (!force_now && g_art_job.state != ART_JOB_IDLE && st == STREAM_PLAYING) {
        uint32_t step_us = REG_TIME_US_LO - step_t0;
        uint32_t cool_ms = (step_us * 2u) / 1000u;
        if (cool_ms < 15u)  cool_ms = 15u;
        if (cool_ms > 100u) cool_ms = 100u;
        g_art_job.next_ms = net_now_ms() + cool_ms;
    }
    return 1;
}

#define TLS_SCRATCH_ADDR   0x41100000u
#define TLS_SCRATCH_SIZE   (2u * 1024u * 1024u)
#define SSL_CA_STAGE_ADDR  0x41300000u
#define SSL_CA_STAGE_MAX   (512u * 1024u)

typedef struct {
    int      (*cb)(const char *name, const uint8_t *data, uint32_t len, void *user);
    void      *user;
    uint32_t   count;
    int        use_spi_direct;
} ssl_ca_enum_ctx_t;

static int ssl_has_ca_ext(const char *name)
{
    if (!name) return 0;
    uint32_t l = 0u;
    while (name[l]) l++;
    if (l < 4u) return 0;
    const char *e = name + l - 4u;
    return (str_eq_ci_local(e, ".pem") || str_eq_ci_local(e, ".crt") ||
            str_eq_ci_local(e, ".cer") || str_eq_ci_local(e, ".der"));
}

static int ssl_enum_dir_cb(const vfs_dirent_t *ent, void *user)
{
    ssl_ca_enum_ctx_t *ec = (ssl_ca_enum_ctx_t *)user;
    if (!ec || !ent || (ent->attr & 0x10u) != 0u || !ssl_has_ca_ext(ent->name))
        return 0;
    if (ent->size == 0u || ent->size > SSL_CA_STAGE_MAX)
        return 0;

    char path[128];
    uint32_t p = jstr(path, 0u, sizeof(path), "/ssl/");
    (void)jstr(path, p, sizeof(path), ent->name);

    uint8_t *stage = (uint8_t *)(uintptr_t)SSL_CA_STAGE_ADDR;
    uint32_t got   = 0u;
    if (ec->use_spi_direct) {
        int r = vfs_spi_read_file(&g_vfs, path, stage, SSL_CA_STAGE_MAX);
        if (r <= 0)
            return 0;
        got = (uint32_t)r;
    } else {
        vfs_file_t f;
        if (vfs_open(&g_vfs, path, &f) != 0)
            return 0;
        while (got < f.size && got < SSL_CA_STAGE_MAX) {
            uint32_t want = f.size - got;
            if (want > SSL_CA_STAGE_MAX - got)
                want = SSL_CA_STAGE_MAX - got;
            int n = vfs_read(&g_vfs, &f, stage + got, want);
            if (n <= 0)
                break;
            got += (uint32_t)n;
        }
        (void)vfs_close(&g_vfs, &f);
        if (got == 0u)
            return 0;
    }

    if (ec->cb(ent->name, stage, got, ec->user) == 0)
        ec->count++;
    return 0;
}

static uint64_t k_clock_now_utc(void)
{
    return clock_is_synced() ? clock_now_utc(net_now_ms()) : 0ull;
}

static int k_ssl_enum_ca_files(int (*cb)(const char *name, const uint8_t *data, uint32_t len, void *user), void *user)
{
    if (!cb)
        return -1;
    ssl_ca_enum_ctx_t ec = { .cb = cb, .user = user, .count = 0u, .use_spi_direct = 0 };
    if (vfs_is_mounted(&g_vfs))
        (void)vfs_list_dir(&g_vfs, "/ssl", ssl_enum_dir_cb, &ec);
    if (ec.count == 0u && g_vfs.spi_mounted && g_vfs.active_backend != VFS_SPI) {
        ec.use_spi_direct = 1;
        (void)vfs_spi_list_dir(&g_vfs, "/ssl", ssl_enum_dir_cb, &ec);
    }
    return (int)ec.count;
}

static uint32_t detect_hw_crypto_caps(void)
{
    if ((REG_SYS_STATUS & SYS_STAT_CRYPTO_PRESENT) && REG_CRYPTO_ID == CRYPTO_ID_MAGIC)
        return REG_CRYPTO_CAP;
    return 0u;
}

static void init_pmod_net_api(void)
{
    pmod_kernel_api_t ext;
    memset(&ext, 0, sizeof(ext));
    ext.time_us64               = k_time_us64;
    ext.net_now_ms              = net_now_ms;
    ext.net_get_mac             = net_get_mac;
    ext.net_parse_ipv4          = net_parse_ipv4;
    ext.net_dns_resolve         = net_dns_resolve;
    ext.net_udp_bind            = net_udp_bind;
    ext.net_udp_unbind          = net_udp_unbind;
    ext.net_udp_send            = net_udp_send;
    ext.net_tcp_connect         = net_tcp_connect;
    ext.net_tcp_listen          = net_tcp_listen;
    ext.net_tcp_send            = net_tcp_send;
    ext.net_tcp_recv            = net_tcp_recv;
    ext.net_tcp_peek            = net_tcp_peek;
    ext.net_tcp_avail           = net_tcp_avail;
    ext.net_tcp_tx_free         = net_tcp_tx_free;
    ext.net_tcp_state           = k_tcp_state;
    ext.net_tcp_close           = net_tcp_close;
    ext.net_tcp_abort           = net_tcp_abort;
    ext.stream_reset            = stream_reset;
    ext.stream_set_title        = stream_set_title;
    ext.stream_set_hint         = k_stream_hint;
    ext.stream_push_bytes       = stream_push_bytes;
    ext.stream_in_free          = stream_in_free;
    ext.stream_stop             = stream_stop;
    ext.stream_get_dma_fill     = stream_get_dma_fill;
    ext.stream_get_dma_size     = stream_get_dma_size;
    ext.audio_dma_slip          = audio_dma_slip;
    ext.audio_dma_frames_played = audio_dma_frames_played;
    ext.wm8750_set_volume       = k_wm8750_set_volume;
    ext.wm8750_set_mute         = k_wm8750_set_mute;
    ext.net_tcp_unlisten        = net_tcp_unlisten;
    ext.player_get_info         = k_player_get_info;
    ext.player_play_uri         = k_player_play_uri;
    ext.player_pause            = k_player_pause;
    ext.player_stop             = k_player_stop;
    ext.usb_list_dir            = k_usb_list_dir;
    ext.stream_set_eos          = stream_set_eos;
    ext.stream_in_avail         = stream_in_avail;
    ext.stream_get_bytes_in     = stream_get_bytes_in;
    ext.net_get_ip              = net_get_ip;
    ext.net_mdns_register_svc   = net_mdns_register_svc;
    ext.stream_set_hint_name    = stream_set_hint_name;
    ext.codec_has               = k_codec_has;
    ext.codec_list_exts         = k_codec_list_exts;
    ext.net_poll_rx             = net_poll_rx;
    ext.codec_scratch           = (void *)CODEC_SCRATCH_ADDR;
    ext.codec_scratch_size      = CODEC_SCRATCH_SIZE;
    ext.stream_get_mono_mode    = stream_get_mono_mode;
    ext.stream_set_artist       = stream_set_artist;
    ext.stream_set_album        = stream_set_album;
    ext.device_get_name         = k_device_get_name;
    ext.device_get_hostname     = k_device_get_hostname;
    ext.image_has               = k_image_has;
    ext.art_decode              = k_art_decode;
    ext.img_scratch             = (void *)IMG_SCRATCH_ADDR;
    ext.img_scratch_size        = IMG_SCRATCH_SIZE;
    ext.clock_now_utc           = k_clock_now_utc;
    ext.ssl_enum_ca_files       = k_ssl_enum_ca_files;
    ext.tls_scratch                = (void *)TLS_SCRATCH_ADDR;
    ext.tls_scratch_size           = TLS_SCRATCH_SIZE;
    ext.hw_crypto_caps             = detect_hw_crypto_caps();
    ext.stream_set_start_hold      = stream_set_start_hold;
    ext.stream_sync_adjust         = stream_sync_adjust;
    ext.stream_get_pipeline_frames = stream_get_pipeline_frames;
    ext.audio_dma_fifo_level       = audio_dma_fifo_level;
    ext.stream_prepare_audio       = stream_prepare_audio;
    ext.stream_tag_timestamp       = stream_tag_timestamp;
    ext.stream_get_sync_anchor     = stream_get_sync_anchor;
    ext.stream_report_sync_diag    = stream_report_sync_diag;
    pmod_mgr_set_net_api(&g_pmod, &ext);
}

typedef struct {
    char       *buf;
    uint32_t    pos;
    uint32_t    max;
    const char *dir_path;
    int         first;
    int         entries_mode;
} usb_json_ctx_t;

static void build_child_path(char *out, uint32_t max_len, const char *dir_path, const char *name)
{
    uint32_t p = 0u;
    if (str_eq(dir_path, "/")) {
        p = jstr(out, 0u, max_len, "/");
    } else {
        p = jstr(out, 0u, max_len, dir_path);
        if (p == 0u || out[p - 1u] != '/')
            p = jstr(out, p, max_len, "/");
    }
    (void)jstr(out, p, max_len, name);
}

static int path_has_dotdot(const char *p)
{
    if (!p)
        return 1;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *seg = p;
        while (*p && *p != '/') p++;
        if ((p - seg) == 2 && seg[0] == '.' && seg[1] == '.')
            return 1;
    }
    return 0;
}

static int usb_json_list_cb(const vfs_dirent_t *ent, void *user)
{
    usb_json_ctx_t *jc = (usb_json_ctx_t *)user;
    if (str_eq(ent->name, ".") || str_eq(ent->name, ".."))
        return 0;
    if (jc->pos + 220u >= jc->max)
        return 1;

    char full_path[160];
    build_child_path(full_path, sizeof(full_path), jc->dir_path, ent->name);

    if (jc->entries_mode) {
        if (!jc->first) jc->pos = jstr(jc->buf, jc->pos, jc->max, ",");
        jc->pos = jstr(jc->buf, jc->pos, jc->max, "{\"name\":\"");
        jc->pos = jesc(jc->buf, jc->pos, jc->max, ent->name);
        jc->pos = jstr(jc->buf, jc->pos, jc->max, "\",\"path\":\"");
        jc->pos = jesc(jc->buf, jc->pos, jc->max, full_path);
        jc->pos = jstr(jc->buf, jc->pos, jc->max, "\",\"size\":");
        jc->pos = ji32(jc->buf, jc->pos, jc->max, (int32_t)ent->size);
        jc->pos = jstr(jc->buf, jc->pos, jc->max, ",\"dir\":");
        jc->pos = jstr(jc->buf, jc->pos, jc->max, (ent->attr & 0x10u) ? "true}" : "false}");
        jc->first = 0;
    } else if ((ent->attr & 0x10u) == 0u) {
        if (!jc->first) jc->pos = jstr(jc->buf, jc->pos, jc->max, ",");
        jc->pos = jstr(jc->buf, jc->pos, jc->max, "\"");
        jc->pos = jesc(jc->buf, jc->pos, jc->max, full_path);
        jc->pos = jstr(jc->buf, jc->pos, jc->max, "\"");
        jc->first = 0;
    }
    return 0;
}

static int api_start_host_port_proto(const char *jb, const char *pname, int32_t def_port,
                                     int *status_code_out, char *json_out, uint32_t max_json)
{
    char host[96] = "";
    int32_t port = def_port;
    if (http_json_get_str(jb, "host", host, sizeof(host)) < 1) {
        *status_code_out = 400;
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_host\"}");
    }
    (void)http_json_get_int(jb, "port", &port);
    if (port <= 0 || port > 65535) port = def_port;
    if (!pmod_has_proto(&g_pmod, pname)) {
        *status_code_out = 400;
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"proto_not_loaded\"}");
    }
    char arg[112];
    uint32_t ap = jstr(arg, 0u, sizeof(arg), host);
    int has_colon = 0;
    for (uint32_t i = 0u; host[i]; i++) {
        if (host[i] == ':') { has_colon = 1; break; }
    }
    if (!has_colon) {
        ap = jstr(arg, ap, sizeof(arg), ":");
        (void)ji32(arg, ap, sizeof(arg), port);
    }
    stop_active_streams();
    int rc = pmod_proto_start(&g_pmod, pname, arg);
    if (rc != 0) {
        *status_code_out = 400;
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"connect_failed\",\"rc\":");
        p = ji32(json_out, p, max_json, rc);
        return (int)jstr(json_out, p, max_json, "}");
    }
    return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
}

static int      g_eth_link_up          = 0;
static uint8_t  g_eth_phy_addr         = 0xFFu;
static uint32_t g_eth_last_ip          = 0u;
static int      g_vga_net_info_vis     = 0;
static uint32_t g_vga_net_info_until   = 0u;
static uint32_t g_eth_link_next_ms     = 0u;
static int      g_usb_last_mounted     = 0;
static int      g_vga_usb_info_vis     = 1;
static uint32_t g_vga_usb_info_until   = 0u;

static uint16_t eth_mdio_read_reg(uint32_t phy, uint32_t reg)
{
    uint32_t w = 0u;
    while ((REG_ETH_STATUS & ETH_STAT_MDIO_BSY) && w < 100000u)
        w++;
    REG_ETH_MDIO_CMD = ((phy & 0x1Fu) << 5) | (reg & 0x1Fu) | ETH_MDIO_READ;
    (void)REG_ETH_STATUS; /* advance past same-cycle AHB address phase before polling BSY */
    w = 0u;
    while ((REG_ETH_STATUS & ETH_STAT_MDIO_BSY) && w < 100000u)
        w++;
    return (uint16_t)(REG_ETH_MDIO_DATA & 0xFFFFu);
}

static void eth_phy_detect(void)
{
    for (uint32_t a = 1u; a <= 32u; a++) {
        uint32_t p = a & 31u;
        uint16_t id1 = eth_mdio_read_reg(p, 2u);
        if (id1 != 0xFFFFu && id1 != 0x0000u) {
            uint16_t bmsr = eth_mdio_read_reg(p, 1u);
            if (bmsr != 0xFFFFu && bmsr != 0x0000u) {
                g_eth_phy_addr = (uint8_t)p;
                return;
            }
        }
    }
    g_eth_phy_addr = 0xFFu;
}

static int eth_phy_link_up(void)
{
    if (g_eth_phy_addr == 0xFFu)
        eth_phy_detect();
    if (g_eth_phy_addr == 0xFFu)
        return net_is_ready();
    (void)eth_mdio_read_reg((uint32_t)g_eth_phy_addr, 1u);
    uint16_t bmsr = eth_mdio_read_reg((uint32_t)g_eth_phy_addr, 1u);
    if (bmsr == 0xFFFFu)
        return net_is_ready();
    int up = (bmsr & (1u << 2)) ? 1 : 0;
    if (up && BOARD_IS_G2()) {
        if (eth_mdio_read_reg((uint32_t)g_eth_phy_addr, 2u) == 0x0141u) {
            uint16_t ssr = eth_mdio_read_reg((uint32_t)g_eth_phy_addr, 17u);
            uint32_t ctrl = REG_ETH_CTRL;
            if (((ssr >> 14) & 3u) == 2u)
                ctrl |= ETH_CTRL_GMII;
            else
                ctrl &= ~ETH_CTRL_GMII;
            REG_ETH_CTRL = ctrl;
        }
    }
    return up;
}

#ifdef SIM_M17_FAST_BANNER
#define VGA_STATUS_BANNER_MS 120u
#else
#define VGA_STATUS_BANNER_MS 15000u
#endif

static void build_vga_clock_text(uint32_t ms_now, char out[12])
{
    out[0] = 0;
    if (clock_vga_enabled() && clock_is_synced() && !g_vga_net_info_vis && !g_vga_usb_info_vis)
        clock_format_vga((int64_t)clock_now_utc(ms_now), clock_get_tz_offset_min(), clock_vga_24h(), out);
}

static void poll_eth_net_info(uint32_t ms_now, int force)
{
    if (force || (int32_t)(ms_now - g_eth_link_next_ms) >= 0) {
        g_eth_link_next_ms = ms_now + 250u;
        int link = eth_phy_link_up();
        if (!g_eth_link_up && link) {
            g_vga_net_info_vis   = 1;
            g_vga_net_info_until = ms_now + VGA_STATUS_BANNER_MS;
        }
        g_eth_link_up = link;
    }

    uint32_t cur_ip = net_get_ip();
    if (cur_ip != g_eth_last_ip) {
        g_eth_last_ip = cur_ip;
        if (cur_ip != 0u) {
            g_vga_net_info_vis   = 1;
            g_vga_net_info_until = ms_now + VGA_STATUS_BANNER_MS;
        }
    }

    if (g_vga_net_info_vis && (int32_t)(ms_now - g_vga_net_info_until) >= 0)
        g_vga_net_info_vis = 0;

    int usb_mnt = g_fs.mounted ? 1 : 0;
    if (!usb_mnt) {
        g_usb_last_mounted = 0;
        g_vga_usb_info_vis = 1;
    } else {
        if (!g_usb_last_mounted) {
            g_usb_last_mounted   = 1;
            g_vga_usb_info_vis   = 1;
            g_vga_usb_info_until = ms_now + VGA_STATUS_BANNER_MS;
        }
        if (g_vga_usb_info_vis && (int32_t)(ms_now - g_vga_usb_info_until) >= 0)
            g_vga_usb_info_vis = 0;
    }
}

static int get_vga_json(char *out, uint32_t max_len)
{
    uint32_t st = REG_VGA_STATUS;
    char clk_s[12];
    build_vga_clock_text(net_now_ms(), clk_s);
    uint32_t p = jstr(out, 0u, max_len, "{\"ok\":true,\"enabled\":");
    p = jstr(out, p, max_len, vga_is_enabled() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"ddc\":");
    p = jstr(out, p, max_len, vga_is_ddc_detected() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"mode\":\"");
    p = jstr(out, p, max_len, vga_mode_name(vga_get_mode()));
    p = jstr(out, p, max_len, "\",\"overrun\":");
    p = jstr(out, p, max_len, (st & VGA_STAT_DMA_OVERRUN) ? "true" : "false");
    p = jstr(out, p, max_len, ",\"sprite\":");
    p = jstr(out, p, max_len, vga_is_spr_enabled() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"spr_2x\":");
    p = jstr(out, p, max_len, vga_is_spr_2x() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"frames\":");
    p = ji32(out, p, max_len, (int32_t)((st >> 24) & 0xFFu));
    p = jstr(out, p, max_len, ",\"art_rev\":");
    p = ji32(out, p, max_len, (int32_t)vga_get_art_rev());
    p = jstr(out, p, max_len, ",\"pal256\":");
    p = jstr(out, p, max_len, vga_has_hw_pal() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"ui_theme\":\"");
    p = jstr(out, p, max_len, vga_ui_theme_name(vga_get_ui_theme()));
    p = jstr(out, p, max_len, "\",\"eth_link\":");
    p = jstr(out, p, max_len, g_eth_link_up ? "true" : "false");
    p = jstr(out, p, max_len, ",\"net_info_visible\":");
    p = jstr(out, p, max_len, g_vga_net_info_vis ? "true" : "false");
    p = jstr(out, p, max_len, ",\"usb_info_visible\":");
    p = jstr(out, p, max_len, g_vga_usb_info_vis ? "true" : "false");
    p = jstr(out, p, max_len, ",\"vga_clock_visible\":");
    p = jstr(out, p, max_len, (clk_s[0] != 0) ? "true" : "false");
    p = jstr(out, p, max_len, ",\"phy_addr\":");
    p = ji32(out, p, max_len, (g_eth_phy_addr == 0xFFu) ? -1 : (int32_t)g_eth_phy_addr);
    p = jstr(out, p, max_len, ",\"vu_mode\":\"");
    p = jstr(out, p, max_len, vga_vu_mode_name(vga_get_vu_mode()));
    p = jstr(out, p, max_len, "\",\"vu_style\":");
    p = ji32(out, p, max_len, vga_get_vu_style());
    p = jstr(out, p, max_len, ",\"vu_theme\":\"");
    p = jstr(out, p, max_len, vga_vu_theme_name(vga_get_vu_theme()));
    p = jstr(out, p, max_len, "\",\"vu_hue\":");
    p = ji32(out, p, max_len, (int32_t)vga_get_vu_hue());
    if (BOARD_IS_G2()) {
        uint8_t lines = 0u, d0 = 0u, d1 = 0u, vid = 0u, did = 0u, pm = 0u, dc = 0u, tpcp = 0u;
        vga_get_ch7301_diag(&lines, &d0, &vid, &did, &pm, &dc, &tpcp, &d1);
        p = jstr(out, p, max_len, ",\"ch7301\":{\"lines\":");
        p = ji32(out, p, max_len, (int32_t)lines);
        p = jstr(out, p, max_len, ",\"dvi0_ok\":");
        p = jstr(out, p, max_len, d0 ? "true" : "false");
        p = jstr(out, p, max_len, ",\"dvi1_ok\":");
        p = jstr(out, p, max_len, d1 ? "true" : "false");
        p = jstr(out, p, max_len, ",\"vid\":");
        p = ji32(out, p, max_len, (int32_t)vid);
        p = jstr(out, p, max_len, ",\"did\":");
        p = ji32(out, p, max_len, (int32_t)did);
        p = jstr(out, p, max_len, ",\"pm\":");
        p = ji32(out, p, max_len, (int32_t)pm);
        p = jstr(out, p, max_len, ",\"dc\":");
        p = ji32(out, p, max_len, (int32_t)dc);
        p = jstr(out, p, max_len, ",\"tpcp\":");
        p = ji32(out, p, max_len, (int32_t)tpcp);
        p = jstr(out, p, max_len, "}");
    }
    return (int)jstr(out, p, max_len, "}");
}

static int get_clock_json(char *out, uint32_t max_len, int saved_flag, int flash_rc)
{
    uint32_t now_ms = net_now_ms();
    int synced = clock_is_synced();
    uint64_t utc = synced ? clock_now_utc(now_ms) : 0ull;
    char utc_iso[26] = "";
    char loc_iso[26] = "";
    char clk_s[12]   = "";
    if (synced) {
        clock_format_iso((int64_t)utc, 0, 1, utc_iso);
        clock_format_iso((int64_t)utc, clock_get_tz_offset_min(), 0, loc_iso);
    }
    build_vga_clock_text(now_ms, clk_s);

    uint32_t p = jstr(out, 0u, max_len, "{\"ok\":true,\"synced\":");
    p = jstr(out, p, max_len, synced ? "true" : "false");
    p = jstr(out, p, max_len, ",\"utc_epoch\":");
    p = ju32(out, p, max_len, (uint32_t)utc);
    p = jstr(out, p, max_len, ",\"utc_iso\":\"");
    p = jesc(out, p, max_len, utc_iso);
    p = jstr(out, p, max_len, "\",\"local_iso\":\"");
    p = jesc(out, p, max_len, loc_iso);
    p = jstr(out, p, max_len, "\",\"enabled\":");
    p = jstr(out, p, max_len, clock_is_ntp_enabled() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"server\":\"");
    p = jesc(out, p, max_len, clock_get_server());
    p = jstr(out, p, max_len, "\",\"hour\":");
    p = ji32(out, p, max_len, (int32_t)clock_get_sched_hour());
    p = jstr(out, p, max_len, ",\"minute\":");
    p = ji32(out, p, max_len, (int32_t)clock_get_sched_minute());
    p = jstr(out, p, max_len, ",\"tz_offset_min\":");
    p = ji32(out, p, max_len, (int32_t)clock_get_tz_offset_min());
    p = jstr(out, p, max_len, ",\"vga_clock_en\":");
    p = jstr(out, p, max_len, clock_vga_enabled() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"vga_clock_24h\":");
    p = jstr(out, p, max_len, clock_vga_24h() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"vga_clock_visible\":");
    p = jstr(out, p, max_len, (clk_s[0] != 0) ? "true" : "false");
    p = jstr(out, p, max_len, ",\"vga_clock_text\":\"");
    p = jesc(out, p, max_len, clk_s);
    p = jstr(out, p, max_len, "\",\"sync_state\":\"");
    p = jstr(out, p, max_len, clock_sync_state_name(clock_sync_state()));
    p = jstr(out, p, max_len, "\",\"sync_count\":");
    p = ju32(out, p, max_len, clock_sync_count());
    p = jstr(out, p, max_len, ",\"last_sync_ago_s\":");
    p = ji32(out, p, max_len, clock_last_sync_ago_s(now_ms));
    p = jstr(out, p, max_len, ",\"tasks\":[");
    int first = 1;
    for (uint32_t i = 0u; i < CRON_MAX_TASKS; i++) {
        const cron_task_t *t = cron_task_get((int)i);
        if (!t) continue;
        if (!first) p = jstr(out, p, max_len, ",");
        first = 0;
        p = jstr(out, p, max_len, "{\"name\":\"");
        p = jesc(out, p, max_len, t->name);
        p = jstr(out, p, max_len, "\",\"enabled\":");
        p = jstr(out, p, max_len, t->enabled ? "true" : "false");
        p = jstr(out, p, max_len, ",\"minute\":");
        p = ji32(out, p, max_len, (int32_t)t->minute);
        p = jstr(out, p, max_len, ",\"hour\":");
        p = ji32(out, p, max_len, (int32_t)t->hour);
        p = jstr(out, p, max_len, ",\"runs\":");
        p = ju32(out, p, max_len, t->run_count);
        p = jstr(out, p, max_len, "}");
    }
    p = jstr(out, p, max_len, "]");
    if (saved_flag >= 0) {
        p = jstr(out, p, max_len, ",\"saved\":");
        p = jstr(out, p, max_len, saved_flag ? "true" : "false");
        if (!saved_flag) {
            p = jstr(out, p, max_len, ",\"flash_rc\":");
            p = ji32(out, p, max_len, (int32_t)flash_rc);
        }
    }
    return (int)jstr(out, p, max_len, "}");
}

static void sync_vga_led_palette_now(void)
{
    uint16_t lh = 0u;
    int lh_ok = led_fx_get_cur_hue(&lh);
    vga_sync_led_palette(lh, (uint8_t)(lh_ok ? 1u : 0u));
}

static int get_raw_handler(const char *path, const char *query,
                           const uint8_t **data_out, uint32_t *len_out,
                           const char **ctype_out, void *ctx)
{
    (void)ctx;
    if (str_eq(path, "/api/vga/art")) {
        uint32_t art_len = 0u;
        const uint8_t *art_buf = vga_get_art_buf(&art_len, 0);
        if (!art_buf || art_len == 0u)
            return 0;
        *data_out  = art_buf;
        *len_out   = art_len;
        *ctype_out = "application/octet-stream";
        return 1;
    }
    if (str_eq(path, "/api/flash/read")) {
        char off_s[16] = "", len_s[16] = "";
        uint32_t off = 0u, rd_len = 0u;
        if (http_query_get_param(query, "off", off_s, sizeof(off_s)) <= 0 ||
            http_query_get_param(query, "len", len_s, sizeof(len_s)) <= 0 ||
            parse_u32_str(off_s, &off, 0) != 0 ||
            parse_u32_str(len_s, &rd_len, 0) != 0)
            return 0;
        (void)spi_flash_wakeup();
        uint32_t rdid = spi_flash_rdid();
        if (rdid == 0u || rdid == 0xFFFFFFu)
            return 0;
        uint32_t fbytes = spi_flash_detect_bytes(rdid);
        if (fbytes < 0x100000u)
            fbytes = 0x100000u;
        if (off >= fbytes || rd_len == 0u || rd_len > (uint32_t)sizeof(g_fl_rd_buf) ||
            rd_len > (fbytes - off))
            return 0;
        spi_flash_read(off, g_fl_rd_buf, rd_len);
        *data_out  = g_fl_rd_buf;
        *len_out   = rd_len;
        *ctype_out = "application/octet-stream";
        return 1;
    }
    return 0;
}

static void update_vga_display(uint32_t ms_now)
{
    if (!vga_is_enabled() || vga_get_mode() == VGA_MODE_BARS)
        return;
    char ip_s[20], mac_s[20];
    uint8_t mac[6];
    net_get_mac(mac);
    (void)jip(ip_s, 0u, sizeof(ip_s), net_get_ip());
    (void)jmac(mac_s, 0u, sizeof(mac_s), mac);

    vga_ui_state_t vs;
    vs.ip_str      = ip_s;
    vs.mac_str     = mac_s;
    vs.state_str   = stream_state_name();
    vs.proto_str   = stream_get_proto();
    vs.codec_str   = stream_codec_name();
    vs.rate_hz     = stream_get_rate();
    vs.title_str   = stream_get_title();
    vs.artist_str  = stream_get_artist();
    vs.album_str   = stream_get_album();
    vs.url_str     = stream_get_url();
    vs.now_ms      = ms_now;
    vs.vol         = (uint8_t)wm8750_get_volume();
    vs.mute        = (uint8_t)wm8750_get_mute();
    vs.bass        = (int8_t)g_bass;
    vs.treble      = (int8_t)g_treble;
    vs.route_str   = active_route_name();
    vs.peak_l      = g_vu_l;
    vs.peak_r      = g_vu_r;
    vs.peak_bass_l = g_vu_bass_l;
    vs.peak_bass_r = g_vu_bass_r;
    vs.peak_treb_l   = g_vu_treb_l;
    vs.peak_treb_r   = g_vu_treb_r;
    vs.vu_mode       = (uint8_t)vga_get_vu_mode();
    vs.led_hue       = 875u;
    vs.led_hue_valid = (uint8_t)(led_fx_get_cur_hue(&vs.led_hue) ? 1u : 0u);
    vs.frames      = stream_get_frames_decoded();
    vs.underruns   = REG_AUD_UNDERRUNS;
    vs.rx_drops    = REG_ETH_RX_DROPS;
    vs.modules_str = 0;
    vs.codecs_str  = 0;
    vs.exts_str    = 0;
    vs.usb_mounted   = g_fs.mounted ? 1 : 0;
    vs.show_net_info = (uint8_t)(g_vga_net_info_vis ? 1u : 0u);
    vs.show_usb_info = (uint8_t)(g_vga_usb_info_vis ? 1u : 0u);
    vs.show_dev_name = g_vga_show_dev_name ? 1u : 0u;
    vs.dev_name_str  = g_dev_name_eff;
    vs.uptime_s      = ms_now / 1000u;
    char clk_s[12];
    build_vga_clock_text(ms_now, clk_s);
    vs.clock_str     = clk_s;
    vga_render_ui(&vs);
}

static int ls_hex_nib(char c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(10 + c - 'a');
    if (c >= 'A' && c <= 'F') return (int)(10 + c - 'A');
    return -1;
}

static int parse_hex_color(const char *s, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (!s) return -1;
    if (s[0] == '#') s++;
    for (int i = 0; i < 6; i++) {
        if (ls_hex_nib(s[i]) < 0) return -1;
    }
    if (s[6] != 0) return -1;
    *r = (uint8_t)((ls_hex_nib(s[0]) << 4) | ls_hex_nib(s[1]));
    *g = (uint8_t)((ls_hex_nib(s[2]) << 4) | ls_hex_nib(s[3]));
    *b = (uint8_t)((ls_hex_nib(s[4]) << 4) | ls_hex_nib(s[5]));
    return 0;
}

static led_state_t get_cur_led_state(void)
{
    if (!net_is_ready())
        return LED_STATE_NET_DOWN;
    if (!g_wm_ok)
        return LED_STATE_ERROR;
    stream_state_t st = stream_get_state();
    if (st == STREAM_PLAYING)   return LED_STATE_PLAYING;
    if (st == STREAM_BUFFERING) return LED_STATE_BUFFERING;
    if (st == STREAM_PAUSED)    return LED_STATE_PAUSED;
    return LED_STATE_IDLE;
}

static int get_lightshow_json(char *out, uint32_t max_len, int saved_flag)
{
    led_state_cfg_t st[LED_STATE_COUNT];
    led_fx_get_states(st);
    uint32_t now_ms = net_now_ms();
    int prev = led_fx_get_preview_state(now_ms);
    uint32_t p = jstr(out, 0u, max_len, "{\"ok\":true,\"hw_pwm\":");
    p = jstr(out, p, max_len, led_fx_has_hw_pwm() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"vga_led_theme\":");
    p = jstr(out, p, max_len, vga_get_led_theme() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"vga_vu_led_theme\":");
    p = jstr(out, p, max_len, vga_get_vu_led_theme() ? "true" : "false");
    p = jstr(out, p, max_len, ",\"active_state\":\"");
    p = jstr(out, p, max_len, led_fx_state_name(get_cur_led_state()));
    p = jstr(out, p, max_len, "\",\"preview\":\"");
    p = jstr(out, p, max_len, (prev >= 0) ? led_fx_state_name((led_state_t)prev) : "");
    if (saved_flag >= 0) {
        p = jstr(out, p, max_len, "\",\"saved\":");
        p = jstr(out, p, max_len, saved_flag ? "true" : "false");
    } else {
        p = jstr(out, p, max_len, "\"");
    }
    p = jstr(out, p, max_len, ",\"presets\":[");
    for (uint32_t i = 0u; i < LED_PRESET_COUNT; i++) {
        if (i) p = jstr(out, p, max_len, ",");
        p = jstr(out, p, max_len, "\"");
        p = jstr(out, p, max_len, led_fx_preset_name((led_preset_t)i));
        p = jstr(out, p, max_len, "\"");
    }
    p = jstr(out, p, max_len, "],\"states\":[");
    for (uint32_t i = 0u; i < LED_STATE_COUNT; i++) {
        if (i) p = jstr(out, p, max_len, ",");
        p = jstr(out, p, max_len, "{\"name\":\"");
        p = jstr(out, p, max_len, led_fx_state_name((led_state_t)i));
        p = jstr(out, p, max_len, "\",\"preset\":\"");
        p = jstr(out, p, max_len, led_fx_preset_name((led_preset_t)st[i].preset));
        p = jstr(out, p, max_len, "\",\"color\":\"#");
        p = jhex(out, p, max_len, st[i].r, 2);
        p = jhex(out, p, max_len, st[i].g, 2);
        p = jhex(out, p, max_len, st[i].b, 2);
        p = jstr(out, p, max_len, "\",\"r\":"); p = ji32(out, p, max_len, st[i].r);
        p = jstr(out, p, max_len, ",\"g\":"); p = ji32(out, p, max_len, st[i].g);
        p = jstr(out, p, max_len, ",\"b\":"); p = ji32(out, p, max_len, st[i].b);
        p = jstr(out, p, max_len, ",\"scale\":"); p = ji32(out, p, max_len, st[i].scale);
        p = jstr(out, p, max_len, ",\"bright\":"); p = ji32(out, p, max_len, st[i].bright);
        p = jstr(out, p, max_len, ",\"speed\":"); p = ji32(out, p, max_len, st[i].speed ? st[i].speed : 128);
        p = jstr(out, p, max_len, "}");
    }
    return (int)jstr(out, p, max_len, "]}");
}

static int parse_json_bool_field(const char *jb, const char *key, int32_t *out)
{
    if (!jb || !key || !out)
        return -1;
    if (http_json_get_int(jb, key, out) == 0)
        return 0;
    uint32_t kl = 0u;
    while (key[kl]) kl++;
    for (const char *q = jb; *q; q++) {
        if (*q == '"' && str_starts(q + 1, key) && q[1u + kl] == '"') {
            const char *c = q + 2u + kl;
            while (*c == ' ' || *c == '\t') c++;
            if (*c != ':') continue;
            c++;
            while (*c == ' ' || *c == '\t') c++;
            if (str_starts(c, "true"))  { *out = 1; return 0; }
            if (str_starts(c, "false")) { *out = 0; return 0; }
        }
    }
    return -1;
}

#define OTA_STAGE_ADDR 0x41400000u
#define OTA_STAGE_SIZE (1024u * 1024u)

static uint32_t ota_now_ms_cb(void) { return net_now_ms(); }
static int ota_net_ready_cb(void) { return net_is_ready(); }
static int ota_stream_idle_cb(void)
{
    stream_state_t st = stream_get_state();
    return (st == STREAM_IDLE || st == STREAM_STANDBY) ? 1 : 0;
}
static void ota_stop_playback_cb(void) { stop_active_streams(); }
static uint32_t ota_get_gw_rev_cb(void) { return REG_GW_GIT_REV; }
static const char *ota_get_fw_ver_cb(void) { return PT_FW_VERSION; }
static int ota_read_flash_cb(uint32_t off, void *dst, uint32_t len)
{
    spi_flash_read(off, (uint8_t *)dst, len);
    return 0;
}
static int ota_write_flash_cb(uint32_t flash_off, const uint8_t *data, uint32_t len)
{
    return spi_flash_write_image(flash_off, data, len);
}
static void ota_yield_cb(void)
{
    (void)usb_stream_pump();
    stream_pump();
}
static int ota_https_fetch_url_cb(const char *url, uint8_t *out, uint32_t cap, https_fetch_res_t *res_out)
{
    return https_fetch_url(&g_pmod, url, out, cap, 20000u, ota_yield_cb, res_out);
}
static int ota_https_fetch_stream_cb(const char *url, https_sink_cb_t cb, void *user, https_fetch_res_t *res_out)
{
    return https_fetch_stream(&g_pmod, url, cb, user, 30000u, ota_yield_cb, res_out);
}
static int ota_save_cfg_gw_pending_cb(int pending, uint32_t prev_rev)
{
    panotune_cfg_t nc;
    fill_cfg_common(&nc);
    nc.ota_gw_reboot_pending = pending ? 1u : 0u;
    nc.ota_gw_prev_rev       = prev_rev;
    g_ptcf_defer_dirty = 0;
    int rc = ptcf_save(&nc, 0);
    if (rc == 0 && ptcf_load(&g_cfg) == 0)
        g_cfg_valid = 1;
    return rc;
}
static void ota_schedule_reboot_cb(uint32_t delay_ms)
{
    uint32_t t = net_now_ms() + delay_ms;
    g_reboot_at_ms = t ? t : 1u;
}

static int ota_parse_mode_str(const char *s)
{
    if (!s || !s[0]) return -1;
    if (str_eq(s, "disabled") || str_eq(s, "0")) return OTA_MODE_DISABLED;
    if (str_eq(s, "check")    || str_eq(s, "1")) return OTA_MODE_CHECK;
    if (str_eq(s, "download") || str_eq(s, "2")) return OTA_MODE_DOWNLOAD;
    if (str_eq(s, "apply")    || str_eq(s, "3")) return OTA_MODE_APPLY;
    return -1;
}

static int handle_api(const char *method, const char *path, const char *query,
                      const uint8_t *body, uint32_t body_len,
                      int *status_code_out, char *json_out, uint32_t max_json, void *ctx)
{
    (void)ctx;
    const char *jb = (const char *)body;
    *status_code_out = 200;

    if (str_eq(method, "GET") && str_eq(path, "/api/status"))
        return get_status_json(json_out, max_json, 0);

    if (str_eq(method, "GET") && str_eq(path, "/api/usb/files")) {
        char rescan_s[8] = "";
        char dir_path[128] = "/";
        if (http_query_get_param(query, "rescan", rescan_s, sizeof(rescan_s)) > 0 && rescan_s[0] == '1') {
            if (g_usb_playing)
                stop_active_streams();
            usb_bringup(0);
        }
        if (http_query_get_param(query, "path", dir_path, sizeof(dir_path)) <= 0 || dir_path[0] != '/') {
            dir_path[0] = '/';
            dir_path[1] = 0;
        }
        if (vfs_is_mounted(&g_vfs) && str_eq(dir_path, "/media"))
            (void)vfs_mkdir(&g_vfs, "/media");
        uint32_t p = 0u;
        p = jstr(json_out, p, max_json, "{\"mounted\":");
        p = jstr(json_out, p, max_json, vfs_is_mounted(&g_vfs) ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"backend\":\"");
        p = jstr(json_out, p, max_json, vfs_backend_name(&g_vfs));
        p = jstr(json_out, p, max_json, "\",\"usb_mounted\":");
        p = jstr(json_out, p, max_json, g_fs.mounted ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"spi_mounted\":");
        p = jstr(json_out, p, max_json, g_vfs.spi_mounted ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"devs\":");
        p = ji32(json_out, p, max_json, (int32_t)g_usb.dev_count);
        p = jstr(json_out, p, max_json, ",\"blocks\":");
        p = ji32(json_out, p, max_json, g_msc.ready ? (int32_t)g_msc.block_count : 0);
        p = jstr(json_out, p, max_json, ",\"vendor\":\"");
        p = jesc(json_out, p, max_json, g_msc.ready ? g_msc.vendor : "");
        p = jstr(json_out, p, max_json, "\",\"path\":\"");
        p = jesc(json_out, p, max_json, dir_path);
        p = jstr(json_out, p, max_json, "\",\"entries\":[");
        if (vfs_is_mounted(&g_vfs)) {
            usb_json_ctx_t jc = { json_out, p, max_json - 128u, dir_path, 1, 1 };
            (void)vfs_list_dir(&g_vfs, dir_path, usb_json_list_cb, &jc);
            p = jc.pos;
        }
        p = jstr(json_out, p, max_json, "],\"files\":[");
        if (vfs_is_mounted(&g_vfs)) {
            usb_json_ctx_t jc = { json_out, p, max_json - 16u, dir_path, 1, 0 };
            (void)vfs_list_dir(&g_vfs, dir_path, usb_json_list_cb, &jc);
            p = jc.pos;
        }
        p = jstr(json_out, p, max_json, "]}");
        return (int)p;
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/usb/play")) {
        char tpath[160] = "";
        (void)http_json_get_str(jb, "path", tpath, sizeof(tpath));
        if (tpath[0] == 0 || str_eq(tpath, "builtin")) {
            stop_active_streams();
            (void)stream_play_clip("builtin");
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":true,\"path\":\"builtin\"}");
        }
        if (!vfs_is_mounted(&g_vfs)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"usb_not_mounted\"}");
        }
        uint8_t is_dir = 0u;
        if (vfs_stat(&g_vfs, tpath, &is_dir, 0) < 0 || is_dir) {
            *status_code_out = 404;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"open_failed\"}");
        }
        stop_active_streams();
        if (vfs_open(&g_vfs, tpath, &g_usb_file) < 0) {
            *status_code_out = 404;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"open_failed\"}");
        }
        stream_reset("usb", tpath);
        stream_set_title(path_basename(tpath));
        g_usb_playing = 1;
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"path\":\"");
        p = jesc(json_out, p, max_json, tpath);
        p = jstr(json_out, p, max_json, "\",\"size\":");
        p = ji32(json_out, p, max_json, (int32_t)g_usb_file.size);
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/usb/delete")) {
        char tpath[160] = "";
        if (http_json_get_str(jb, "path", tpath, sizeof(tpath)) <= 0 || tpath[0] == 0 || str_eq(tpath, "/")) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_path\"}");
        }
        if (!vfs_is_mounted(&g_vfs)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"usb_not_mounted\"}");
        }
        if (g_usb_playing)
            stop_active_streams();
        int rc = vfs_delete_recursive(&g_vfs, tpath);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"delete_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"path\":\"");
        p = jesc(json_out, p, max_json, tpath);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/transport")) {
        char act[24];
        if (http_json_get_str(jb, "action", act, sizeof(act)) < 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"error\":\"action\"}");
        }
        if (str_eq(act, "pause")) stream_pause(1);
        else if (str_eq(act, "play")) {
            if (stream_get_state() == STREAM_IDLE) (void)stream_play_clip("builtin");
            else stream_pause(0);
        } else if (str_eq(act, "stop")) {
            stop_active_streams();
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/audio")) {
        int32_t v = 0;
        if (http_json_get_int(jb, "volume", &v) == 0 && v >= 0 && v <= 100) {
            g_vol = (uint8_t)v;
            (void)wm8750_set_volume(g_vol);
        }
        if (http_json_get_int(jb, "mute", &v) == 0) {
            g_mute = (v != 0);
            (void)wm8750_set_mute(g_mute);
        }
        int32_t b = g_bass, t = g_treble;
        int eq_chg = 0;
        if (http_json_get_int(jb, "bass", &b) == 0) eq_chg = 1;
        if (http_json_get_int(jb, "treble", &t) == 0) eq_chg = 1;
        if (eq_chg) {
            if (b < -6) b = -6;
            if (b > 6)  b = 6;
            if (t < -6) t = -6;
            if (t > 6)  t = 6;
            g_bass = (int8_t)b;
            g_treble = (int8_t)t;
            (void)wm8750_set_eq(g_bass, g_treble);
        }
        char rt[16];
        if (http_json_get_str(jb, "route", rt, sizeof(rt)) >= 0) {
            if (str_eq(rt, "auto")) {
                (void)jstr(g_route, 0u, sizeof(g_route), "auto");
            } else if (str_eq(rt, "hp")) {
                (void)jstr(g_route, 0u, sizeof(g_route), "hp");
            } else if (str_eq(rt, "spk")) {
                (void)jstr(g_route, 0u, sizeof(g_route), "spk");
            } else {
                (void)jstr(g_route, 0u, sizeof(g_route), "both");
            }
            apply_audio_route();
        }
        if (http_json_get_int(jb, "force_mono", &v) == 0) {
            g_force_mono = (v != 0) ? 1 : 0;
            sync_mono_mode();
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"route\":\"");
        p = jstr(json_out, p, max_json, g_route);
        p = jstr(json_out, p, max_json, "\",\"route_active\":\"");
        p = jstr(json_out, p, max_json, active_route_name());
        p = jstr(json_out, p, max_json, "\",\"hp_detected\":");
        p = jstr(json_out, p, max_json, g_hp_present ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"mono\":");
        p = jstr(json_out, p, max_json, stream_get_mono_mode() ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"force_mono\":");
        p = jstr(json_out, p, max_json, g_force_mono ? "true" : "false");
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/http")) {
        char url[160];
        if (http_json_get_str(jb, "url", url, sizeof(url)) < 8) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_url\"}");
        }
        if (!pmod_has_proto(&g_pmod, "icecast")) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"proto_not_loaded\"}");
        }
        stop_active_streams();
        int rc = pmod_proto_start(&g_pmod, "icecast", url);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"connect_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/slim"))
        return api_start_host_port_proto(jb, "slimproto", 3483, status_code_out, json_out, max_json);

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/proto")) {
        char pname[24] = "";
        char parg[128] = "";
        if (http_json_get_str(jb, "proto", pname, sizeof(pname)) < 1) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_proto\"}");
        }
        (void)http_json_get_str(jb, "arg", parg, sizeof(parg));
        if (!pmod_has_proto(&g_pmod, pname)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"proto_not_loaded\"}");
        }
        stop_active_streams();
        int rc = pmod_proto_start(&g_pmod, pname, parg);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"start_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/snapcast"))
        return api_start_host_port_proto(jb, "snapcast", 1704, status_code_out, json_out, max_json);

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/rtp")) {
        int32_t port = 5004, rate = 48000, bits = 16, raw = 0;
        (void)http_json_get_int(jb, "port", &port);
        (void)http_json_get_int(jb, "rate", &rate);
        (void)http_json_get_int(jb, "bits", &bits);
        (void)http_json_get_int(jb, "raw",  &raw);
        if (!pmod_has_proto(&g_pmod, "rtp_udp")) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"proto_not_loaded\"}");
        }
        char arg[48];
        uint32_t ap = ji32(arg, 0u, sizeof(arg), port);
        ap = jstr(arg, ap, sizeof(arg), ":");
        ap = ji32(arg, ap, sizeof(arg), rate);
        ap = jstr(arg, ap, sizeof(arg), ":");
        ap = ji32(arg, ap, sizeof(arg), bits);
        if (raw) (void)jstr(arg, ap, sizeof(arg), ":raw");
        stop_active_streams();
        int rc = pmod_proto_start(&g_pmod, "rtp_udp", arg);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bind_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/sendspin")) {
        if (!pmod_has_proto(&g_pmod, "sendspin")) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"proto_not_loaded\"}");
        }
        char host[96] = "", spath[48] = "/sendspin", psk[72] = "", srvpk[72] = "";
        int32_t port = 8927;
        (void)http_json_get_str(jb, "host", host, sizeof(host));
        (void)http_json_get_int(jb, "port", &port);
        (void)http_json_get_str(jb, "path", spath, sizeof(spath));
        (void)http_json_get_str(jb, "psk", psk, sizeof(psk));
        (void)http_json_get_str(jb, "server_pk", srvpk, sizeof(srvpk));
        if (port <= 0 || port > 65535)
            port = 8927;
        char arg[256];
        uint32_t ap = 0u;
        ap = jstr(arg, ap, sizeof(arg), host);
        ap = jstr(arg, ap, sizeof(arg), ":");
        ap = ji32(arg, ap, sizeof(arg), port);
        if (spath[0]) {
            ap = jstr(arg, ap, sizeof(arg), "|path=");
            ap = jstr(arg, ap, sizeof(arg), spath);
        }
        if (psk[0]) {
            ap = jstr(arg, ap, sizeof(arg), "|psk=");
            ap = jstr(arg, ap, sizeof(arg), psk);
        }
        if (srvpk[0]) {
            ap = jstr(arg, ap, sizeof(arg), "|srvpk=");
            (void)jstr(arg, ap, sizeof(arg), srvpk);
        }
        stop_active_streams();
        int rc = pmod_proto_start(&g_pmod, "sendspin", arg);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"start_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/modules")) {
        uint32_t p = 0u;
        p = jstr(json_out, p, max_json, "{\"modules\":[");
        int first = 1;
        for (uint32_t i = 0u; i < PMOD_MAX_SLOTS; i++) {
            if (!g_pmod.slots[i].active) continue;
            if (!first) p = jstr(json_out, p, max_json, ",");
            p = jstr(json_out, p, max_json, "\"");
            p = jesc(json_out, p, max_json, g_pmod.slots[i].name);
            p = jstr(json_out, p, max_json, "\"");
            first = 0;
        }
        p = jstr(json_out, p, max_json, "],\"protos\":[");
        first = 1;
        for (uint32_t i = 0u; i < PMOD_MAX_PROTOS; i++) {
            if (!g_pmod.protos[i].active || !g_pmod.protos[i].ops || !g_pmod.protos[i].ops->name) continue;
            if (!first) p = jstr(json_out, p, max_json, ",");
            p = jstr(json_out, p, max_json, "\"");
            p = jesc(json_out, p, max_json, g_pmod.protos[i].ops->name);
            p = jstr(json_out, p, max_json, "\"");
            first = 0;
        }
        p = jstr(json_out, p, max_json, "],\"codecs\":[");
        first = 1;
        for (uint32_t i = 0u; i < PMOD_MAX_CODECS; i++) {
            const pmod_codec_ops_t *co = g_pmod.codecs[i].ops;
            if (!g_pmod.codecs[i].active || !co || !co->name) continue;
            if (!first) p = jstr(json_out, p, max_json, ",");
            p = jstr(json_out, p, max_json, "{\"name\":\"");
            p = jesc(json_out, p, max_json, co->name);
            p = jstr(json_out, p, max_json, "\",\"exts\":\"");
            p = jesc(json_out, p, max_json, co->exts ? co->exts : "");
            p = jstr(json_out, p, max_json, "\",\"fourccs\":\"");
            p = jesc(json_out, p, max_json, co->fourccs ? co->fourccs : "");
            p = jstr(json_out, p, max_json, "\"}");
            first = 0;
        }
        p = jstr(json_out, p, max_json, "],\"exts\":[\"wav\",\"pcm\"");
        char ext_csv[256];
        (void)pmod_codec_list_exts(&g_pmod, ext_csv, sizeof(ext_csv));
        const char *ep = ext_csv;
        while (*ep) {
            while (*ep == ',' || *ep == ' ') ep++;
            if (!*ep) break;
            char et[24];
            uint32_t el = 0u;
            while (*ep && *ep != ',' && *ep != ' ' && el + 1u < sizeof(et))
                et[el++] = *ep++;
            et[el] = 0;
            if (!el || str_eq(et, "wav") || str_eq(et, "pcm"))
                continue;
            p = jstr(json_out, p, max_json, ",\"");
            p = jesc(json_out, p, max_json, et);
            p = jstr(json_out, p, max_json, "\"");
        }
        p = jstr(json_out, p, max_json, "],\"codec\":\"");
        p = jesc(json_out, p, max_json, g_pmod.codec_name);
        p = jstr(json_out, p, max_json, "\",\"overrides\":");
        p = ji32(json_out, p, max_json, (int32_t)g_pmod.codec_overrides);
        p = jstr(json_out, p, max_json, ",\"usb_mounted\":");
        p = jstr(json_out, p, max_json, vfs_is_mounted(&g_vfs) ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"storage\":\"");
        p = jstr(json_out, p, max_json, vfs_backend_name(&g_vfs));
        p = jstr(json_out, p, max_json, "\",\"items\":[");
        pmod_usb_item_t items[PMOD_USB_MAX_LIST];
        uint32_t icnt = pmod_usb_list(&g_pmod_usb, items, PMOD_USB_MAX_LIST);
        for (uint32_t i = 0u; i < icnt; i++) {
            if (p + 200u >= max_json)
                break;
            if (i) p = jstr(json_out, p, max_json, ",");
            const char *kstr = (items[i].kind == PMOD_KIND_SPEAKER)  ? "speaker"  :
                               (items[i].kind == PMOD_KIND_STREAM)   ? "stream"   :
                               (items[i].kind == PMOD_KIND_CODEC)    ? "codec"    :
                               (items[i].kind == PMOD_KIND_ARTWORK)  ? "artwork"  :
                               (items[i].kind == PMOD_KIND_SECURITY) ? "security" : "other";
            p = jstr(json_out, p, max_json, "{\"name\":\"");
            p = jesc(json_out, p, max_json, items[i].name);
            p = jstr(json_out, p, max_json, "\",\"loaded\":");
            p = jstr(json_out, p, max_json, items[i].loaded ? "true" : "false");
            p = jstr(json_out, p, max_json, ",\"enabled\":");
            p = jstr(json_out, p, max_json, items[i].enabled ? "true" : "false");
            p = jstr(json_out, p, max_json, ",\"on_usb\":");
            p = jstr(json_out, p, max_json, items[i].on_usb ? "true" : "false");
            p = jstr(json_out, p, max_json, ",\"speaker_proto\":");
            p = jstr(json_out, p, max_json, items[i].speaker_proto ? "true" : "false");
            p = jstr(json_out, p, max_json, ",\"kind\":\"");
            p = jstr(json_out, p, max_json, kstr);
            p = jstr(json_out, p, max_json, "\",\"size\":");
            p = ji32(json_out, p, max_json, (int32_t)items[i].size);
            p = jstr(json_out, p, max_json, "}");
        }
        p = jstr(json_out, p, max_json, "]}");
        return (int)p;
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/modules/upload")) {
        char mname[32] = "upload.pmod";
        (void)http_query_get_param(query, "name", mname, sizeof(mname));
        int rc = pmod_usb_handle_upload(&g_pmod_usb, mname, body, body_len);
        if (rc < 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"name\":\"");
        p = jesc(json_out, p, max_json, mname);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/modules/enable")) {
        char mname[32] = "";
        int32_t en = -1;
        if (http_json_get_str(jb, "name", mname, sizeof(mname)) < 1) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_name\"}");
        }
        if (http_json_get_int(jb, "enable", &en) != 0 && jb) {
            for (const char *q = jb; *q; q++) {
                if (str_starts(q, "\"enable\"")) {
                    const char *c = q + 8;
                    while (*c == ' ' || *c == ':' || *c == '\t') c++;
                    if (str_starts(c, "true")) en = 1;
                    else if (str_starts(c, "false")) en = 0;
                    break;
                }
            }
        }
        if (en < 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_enable\"}");
        }
        int rc = pmod_usb_set_enabled(&g_pmod_usb, mname, en != 0);
        if (rc < 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/modules/load")) {
        char mname[32] = "";
        int rc = (http_json_get_str(jb, "name", mname, sizeof(mname)) < 1)
                 ? -1 : pmod_usb_temp_load(&g_pmod_usb, mname);
        if (rc < 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/modules/unload")) {
        char mname[32];
        if (http_json_get_str(jb, "name", mname, sizeof(mname)) < 1 || pmod_usb_temp_unload(&g_pmod_usb, mname) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/device"))
        return get_device_json(json_out, max_json, -1, 0);

    if (str_eq(method, "POST") && str_eq(path, "/api/device")) {
        char dname[PTCF_DEV_NAME_MAX];
        char dhost[PTCF_HOST_NAME_MAX];
        (void)jstr(dname, 0u, sizeof(dname), g_dev_name_cfg);
        (void)jstr(dhost, 0u, sizeof(dhost), g_host_cfg);
        (void)http_json_get_str(jb, "name", dname, sizeof(dname));
        (void)http_json_get_str(jb, "hostname", dhost, sizeof(dhost));
        int show_vga = (int)g_vga_show_dev_name;
        if (http_json_get_bool(jb, "vga_show_dev_name", &show_vga) == 0)
            g_vga_show_dev_name = show_vga ? 1u : 0u;
        apply_device_identity(dname, dhost, 1);

        panotune_cfg_t nc;
        fill_cfg_common(&nc);
        g_ptcf_defer_dirty = 0;
        int rc = ptcf_save(&nc, 0);
        if (rc == 0 && ptcf_load(&g_cfg) == 0)
            g_cfg_valid = 1;
        update_vga_display(net_now_ms());
        return get_device_json(json_out, max_json, (rc == 0) ? 1 : 0, rc);
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/config")) {
        uint8_t cur_mac[6];
        net_get_mac(cur_mac);
        uint8_t  res  = spi_flash_wakeup();
        uint32_t rdid = spi_flash_rdid();
        uint8_t  rdsr = spi_flash_rdsr();
        uint32_t p = 0u;
        p = jstr(json_out, p, max_json, "{\"valid\":");
        p = jstr(json_out, p, max_json, g_cfg_valid ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"mac\":\"");
        p = jmac(json_out, p, max_json, g_cfg_valid ? g_cfg.mac : cur_mac);
        p = jstr(json_out, p, max_json, "\",\"flags\":");
        p = ji32(json_out, p, max_json, g_cfg_valid ? (int32_t)g_cfg.flags : 0);
        p = jstr(json_out, p, max_json, ",\"ip\":\"");
        p = jip(json_out, p, max_json, g_cfg_valid ? g_cfg.static_ip : 0u);
        p = jstr(json_out, p, max_json, "\",\"mask\":\"");
        p = jip(json_out, p, max_json, g_cfg_valid ? g_cfg.static_mask : 0xFFFFFF00u);
        p = jstr(json_out, p, max_json, "\",\"gw\":\"");
        p = jip(json_out, p, max_json, g_cfg_valid ? g_cfg.static_gw : 0u);
        p = jstr(json_out, p, max_json, "\",\"res\":");
        p = ji32(json_out, p, max_json, (int32_t)res);
        p = jstr(json_out, p, max_json, ",\"rdid\":\"");
        p = jhex(json_out, p, max_json, rdid, 6);
        p = jstr(json_out, p, max_json, "\",\"rdsr\":");
        p = ji32(json_out, p, max_json, (int32_t)rdsr);
        p = jstr(json_out, p, max_json, "}");
        return (int)p;
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/config/factory")) {
        char dry_s[8] = "";
        int dry = (http_query_get_param(query, "dry_run", dry_s, sizeof(dry_s)) >= 0 && dry_s[0] == '1');
        panotune_cfg_t nc;
        fill_cfg_common(&nc);
        char sbuf[32];
        if (http_json_get_str(jb, "mac", sbuf, sizeof(sbuf)) >= 11 && parse_mac(sbuf, nc.mac) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_mac\"}");
        }
        int32_t fl = 0;
        if (http_json_get_int(jb, "flags", &fl) == 0) nc.flags = (uint16_t)fl;
        else nc.flags = 0u;
        uint32_t ipv = 0u;
        if (http_json_get_str(jb, "ip", sbuf, sizeof(sbuf)) >= 7 && net_parse_ipv4(sbuf, &ipv) == 0)
            nc.static_ip = ipv;
        else
            nc.static_ip = 0u;
        if (http_json_get_str(jb, "mask", sbuf, sizeof(sbuf)) >= 7 && net_parse_ipv4(sbuf, &ipv) == 0)
            nc.static_mask = ipv;
        else
            nc.static_mask = 0u;
        if (http_json_get_str(jb, "gw", sbuf, sizeof(sbuf)) >= 7 && net_parse_ipv4(sbuf, &ipv) == 0)
            nc.static_gw = ipv;
        else
            nc.static_gw = 0u;
        if (!dry)
            g_ptcf_defer_dirty = 0;
        int rc = ptcf_save(&nc, dry);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"flash_err\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            p = jstr(json_out, p, max_json, ",\"rdid\":\"");
            p = jhex(json_out, p, max_json, spi_flash_rdid(), 6);
            p = jstr(json_out, p, max_json, "\",\"rdsr\":");
            p = ji32(json_out, p, max_json, (int32_t)spi_flash_rdsr());
            return (int)jstr(json_out, p, max_json, "}");
        }
        if (!dry) {
            if (ptcf_load(&g_cfg) == 0)
                g_cfg_valid = 1;
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"dry_run\":");
        p = jstr(json_out, p, max_json, dry ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"reboot_required\":");
        p = jstr(json_out, p, max_json, dry ? "false" : "true");
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/vga"))
        return get_vga_json(json_out, max_json);

    if (str_eq(method, "POST") && str_eq(path, "/api/vga")) {
        char m[16] = "", vm[24] = "", vt[24] = "", ut[24] = "";
        int32_t s2x = -1, vs = -1, vh = -1, save_v = 1;
        int has_m   = (http_json_get_str(jb, "mode", m, sizeof(m)) >= 1);
        int has_s2x = (http_json_get_int(jb, "spr_2x", &s2x) == 0);
        int has_vm  = (http_json_get_str(jb, "vu_mode", vm, sizeof(vm)) >= 1);
        int has_vs  = (http_json_get_int(jb, "vu_style", &vs) == 0);
        int has_vt  = (http_json_get_str(jb, "vu_theme", vt, sizeof(vt)) >= 1);
        int has_vh  = (http_json_get_int(jb, "vu_hue", &vh) == 0);
        int has_ut  = (http_json_get_str(jb, "ui_theme", ut, sizeof(ut)) >= 1);
        if (http_json_get_int(jb, "save", &save_v) != 0)
            save_v = 1;
        if (!has_m && !has_s2x && !has_vm && !has_vs && !has_vt && !has_vh && !has_ut) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_mode\"}");
        }
        if (has_m) {
            int nm = -1;
            if (str_eq(m, "auto"))      nm = VGA_MODE_AUTO;
            else if (str_eq(m, "on"))   nm = VGA_MODE_ON;
            else if (str_eq(m, "off"))  nm = VGA_MODE_OFF;
            else if (str_eq(m, "bars")) nm = VGA_MODE_BARS;
            if (nm < 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_mode\"}");
            }
            vga_set_mode(nm);
        }
        if (has_s2x)
            vga_set_spr_2x(s2x != 0);
        if (has_vm) {
            int nv = -1;
            if (str_eq(vm, "full"))              nv = VGA_VU_MODE_FULL;
            else if (str_eq(vm, "bass_treble"))  nv = VGA_VU_MODE_SPLIT;
            else if (str_eq(vm, "disabled"))     nv = VGA_VU_MODE_DISABLED;
            if (nv < 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_vu_mode\"}");
            }
            vga_set_vu_mode(nv);
        }
        if (has_vs) {
            if (vs < VGA_VU_STYLE_SOLID || vs > VGA_VU_STYLE_STRIPE) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_vu_style\"}");
            }
            vga_set_vu_style((int)vs);
        }
        if (has_vt) {
            int nt = vga_vu_theme_from_name(vt);
            if (nt < 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_vu_theme\"}");
            }
            vga_set_vu_theme(nt);
        }
        if (has_vh) {
            if (vh < 0 || vh > 255) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_vu_hue\"}");
            }
            vga_set_vu_hue((uint8_t)vh);
        }
        if (has_ut) {
            int nut = vga_ui_theme_from_name(ut);
            if (nut < 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_ui_theme\"}");
            }
            int prev_ut = vga_get_ui_theme();
            vga_set_ui_theme(nut);
            if (nut != prev_ut && (vga_ui_theme_tints_art(nut) || vga_ui_theme_tints_art(prev_ut)))
                art_request_reblit(1);
        }
        if ((has_vm || has_vs || has_vt || has_vh || has_ut) && save_v != 0) {
            panotune_cfg_t nc;
            fill_cfg_common(&nc);
            g_cfg               = nc;
            g_cfg_valid         = 1;
            g_ptcf_defer_dirty  = 1;
            g_ptcf_defer_due_ms = net_now_ms() + 1500u;
        }
        sync_vga_led_palette_now();
        update_vga_display(net_now_ms());
        return get_vga_json(json_out, max_json);
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/vga/art")) {
        uint32_t reported_bytes = body_len;
        int is_jpeg = (body && body_len >= 3u && body[0] == 0xFFu && body[1] == 0xD8u && body[2] == 0xFFu);
        int is_png  = (body && body_len >= 8u && body[0] == 0x89u && body[1] == 0x50u && body[2] == 0x4Eu &&
                       body[3] == 0x47u && body[4] == 0x0Du && body[5] == 0x0Au && body[6] == 0x1Au && body[7] == 0x0Au);
        if (is_jpeg || is_png) {
            if (k_art_decode(body, body_len) != 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"art_decode_failed\"}");
            }
            stream_state_t sst = stream_get_state();
            if (sst != STREAM_PLAYING && !(sst == STREAM_BUFFERING && stream_in_avail() > 0u)) {
                while (g_art_job.state != ART_JOB_IDLE) {
                    net_poll();
                    (void)art_service_pump(1);
                }
                if (g_art_last_err != 0) {
                    *status_code_out = 400;
                    return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"art_decode_failed\"}");
                }
            }
            reported_bytes = 131072u;
        } else {
            g_art_job.state = ART_JOB_IDLE;
            g_art_last_err  = 0;
            if (vga_set_art_rgb565(body, body_len) != 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_art_size\"}");
            }
            g_art_cur_valid  = 0u;
            g_art_is_default = (body_len == 0u) ? 1u : 0u;
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"bytes\":");
        p = ji32(json_out, p, max_json, (int32_t)reported_bytes);
        p = jstr(json_out, p, max_json, ",\"art_rev\":");
        p = ji32(json_out, p, max_json, (int32_t)vga_get_art_rev());
        p = jstr(json_out, p, max_json, ",\"spr_2x\":");
        p = jstr(json_out, p, max_json, vga_is_spr_2x() ? "true" : "false");
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/diag/cpu"))
        return get_diag_cpu_json(json_out, max_json);

    if (str_eq(method, "GET") && str_eq(path, "/api/diag/sync"))
        return get_diag_sync_json(json_out, max_json);

    if (str_eq(method, "GET") && str_eq(path, "/api/lightshow"))
        return get_lightshow_json(json_out, max_json, -1);

    if (str_eq(method, "POST") && str_eq(path, "/api/lightshow")) {
        int32_t v = 0;
        if (http_json_get_int(jb, "reset", &v) == 0 && v != 0) {
            led_fx_reset_defaults();
            vga_set_led_theme(0);
            vga_set_vu_led_theme(0);
        }

        int32_t vlt = -1;
        if (parse_json_bool_field(jb, "vga_led_theme", &vlt) == 0)
            vga_set_led_theme(vlt != 0);
        int32_t vvlt = -1;
        if (parse_json_bool_field(jb, "vga_vu_led_theme", &vvlt) == 0)
            vga_set_vu_led_theme(vvlt != 0);

        char sname[24] = "";
        if (http_json_get_str(jb, "state", sname, sizeof(sname)) > 0) {
            int st_idx = led_fx_parse_state(sname);
            if (st_idx < 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_state\"}");
            }
            led_state_cfg_t cur_st[LED_STATE_COUNT];
            led_fx_get_states(cur_st);
            led_state_cfg_t cfg = cur_st[st_idx];
            char pstr[24] = "";
            if (http_json_get_str(jb, "preset", pstr, sizeof(pstr)) > 0) {
                int pr = led_fx_parse_preset(pstr);
                if (pr < 0) {
                    *status_code_out = 400;
                    return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_preset\"}");
                }
                cfg.preset = (uint8_t)pr;
            } else if (http_json_get_int(jb, "preset", &v) == 0 && v >= 0 && v < (int32_t)LED_PRESET_COUNT) {
                cfg.preset = (uint8_t)v;
            }
            char cstr[16] = "";
            if (http_json_get_str(jb, "color", cstr, sizeof(cstr)) >= 6) {
                uint8_t cr = 0u, cg = 0u, cb = 0u;
                if (parse_hex_color(cstr, &cr, &cg, &cb) == 0) {
                    cfg.r = cr; cfg.g = cg; cfg.b = cb;
                }
            }
            if (http_json_get_int(jb, "r", &v) == 0 && v >= 0 && v <= 255) cfg.r = (uint8_t)v;
            if (http_json_get_int(jb, "g", &v) == 0 && v >= 0 && v <= 255) cfg.g = (uint8_t)v;
            if (http_json_get_int(jb, "b", &v) == 0 && v >= 0 && v <= 255) cfg.b = (uint8_t)v;
            if (http_json_get_int(jb, "scale", &v) == 0 && v >= 0 && v <= 255) cfg.scale = (uint8_t)v;
            if (http_json_get_int(jb, "bright", &v) == 0 && v >= 0 && v <= 255) cfg.bright = (uint8_t)v;
            if (http_json_get_int(jb, "speed", &v) == 0 && v >= 0 && v <= 255)
                cfg.speed = (uint8_t)(v ? v : 128);
            (void)led_fx_set_state((led_state_t)st_idx, &cfg);
        }

        char pv[24] = "";
        if (http_json_get_str(jb, "preview", pv, sizeof(pv)) >= 0) {
            int p_st = (pv[0] == 0 || str_eq(pv, "none") || str_eq(pv, "off")) ? -1 : led_fx_parse_state(pv);
            led_fx_set_preview(p_st, net_now_ms(), 6000u);
        }

        int saved = -1;
        if (http_json_get_int(jb, "save", &v) == 0 && v != 0) {
            panotune_cfg_t nc;
            fill_cfg_common(&nc);
            g_ptcf_defer_dirty = 0;
            int rc = ptcf_save(&nc, 0);
            if (rc != 0) {
                *status_code_out = 400;
                uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"flash_err\",\"rc\":");
                p = ji32(json_out, p, max_json, rc);
                return (int)jstr(json_out, p, max_json, "}");
            }
            if (ptcf_load(&g_cfg) == 0)
                g_cfg_valid = 1;
            saved = 1;
        }
        led_fx_tick(net_now_ms(), get_cur_led_state(), (g_vu_l > g_vu_r) ? g_vu_l : g_vu_r);
        sync_vga_led_palette_now();
        update_vga_display(net_now_ms());
        return get_lightshow_json(json_out, max_json, saved);
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/playlists")) {
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"usb_mounted\":");
        p = jstr(json_out, p, max_json, vfs_is_mounted(&g_vfs) ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"storage\":\"");
        p = jstr(json_out, p, max_json, vfs_backend_name(&g_vfs));
        p = jstr(json_out, p, max_json, "\",\"active\":");
        p = append_pl_active_json(json_out, p, max_json);
        p = jstr(json_out, p, max_json, ",\"playlists\":[");
        if (vfs_is_mounted(&g_vfs)) {
            pl_list_item_t items[PLAYLIST_MAX_LIST];
            uint32_t cnt = pl_list(&g_vfs, items, PLAYLIST_MAX_LIST);
            for (uint32_t i = 0u; i < cnt; i++) {
                if (p + 128u >= max_json)
                    break;
                if (i) p = jstr(json_out, p, max_json, ",");
                p = jstr(json_out, p, max_json, "{\"name\":\"");
                p = jesc(json_out, p, max_json, items[i].name);
                p = jstr(json_out, p, max_json, "\",\"size\":");
                p = ji32(json_out, p, max_json, (int32_t)items[i].size);
                p = jstr(json_out, p, max_json, "}");
            }
        }
        return (int)jstr(json_out, p, max_json, "]}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/playlists/get")) {
        if (!vfs_is_mounted(&g_vfs)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"usb_not_mounted\"}");
        }
        char raw_name[64] = "", clean[PLAYLIST_NAME_MAX];
        if (http_query_get_param(query, "name", raw_name, sizeof(raw_name)) <= 0 ||
            pl_sanitize_name(raw_name, clean, sizeof(clean)) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_name\"}");
        }
        int rc = pl_load(&g_vfs, clean, &g_pl_scratch, g_pl_io_buf, sizeof(g_pl_io_buf));
        if (rc != 0) {
            *status_code_out = (rc == -3) ? 404 : 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"not_found\"}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"name\":\"");
        p = jesc(json_out, p, max_json, g_pl_scratch.name);
        p = jstr(json_out, p, max_json, "\",\"count\":");
        p = ji32(json_out, p, max_json, (int32_t)g_pl_scratch.count);
        p = jstr(json_out, p, max_json, ",\"entries\":[");
        for (uint32_t i = 0u; i < g_pl_scratch.count; i++) {
            if (p + 320u >= max_json)
                break;
            if (i) p = jstr(json_out, p, max_json, ",");
            p = jstr(json_out, p, max_json, "{\"title\":\"");
            p = jesc(json_out, p, max_json, g_pl_scratch.entries[i].title);
            p = jstr(json_out, p, max_json, "\",\"uri\":\"");
            p = jesc(json_out, p, max_json, g_pl_scratch.entries[i].uri);
            p = jstr(json_out, p, max_json, "\"}");
        }
        return (int)jstr(json_out, p, max_json, "]}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/playlists/save")) {
        if (!vfs_is_mounted(&g_vfs)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"usb_not_mounted\"}");
        }
        char raw_name[64] = "", clean[PLAYLIST_NAME_MAX];
        if (http_json_get_str(jb, "name", raw_name, sizeof(raw_name)) <= 0 ||
            pl_sanitize_name(raw_name, clean, sizeof(clean)) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_name\"}");
        }
        char mode[16] = "overwrite", rename_raw[64] = "", rename_clean[PLAYLIST_NAME_MAX] = "";
        (void)http_json_get_str(jb, "mode", mode, sizeof(mode));
        int has_rename = (http_json_get_str(jb, "rename_from", rename_raw, sizeof(rename_raw)) > 0);
        if (has_rename && pl_sanitize_name(rename_raw, rename_clean, sizeof(rename_clean)) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_rename_from\"}");
        }
        int is_append = str_eq_ci_local(mode, "append");

        memset(&g_pl_scratch, 0, sizeof(g_pl_scratch));
        (void)jstr(g_pl_scratch.name, 0u, sizeof(g_pl_scratch.name), clean);

        int added = 0;
        if (has_rename && !is_append && !str_eq_ci_local(rename_clean, clean)) {
            int test_n = pl_parse_json_entries(jb, &g_pl_scratch, 0);
            if (test_n < 0) {
                int rrc = pl_rename(&g_vfs, rename_clean, clean);
                if (rrc != 0) {
                    *status_code_out = (rrc == -3) ? 404 : 400;
                    uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"rename_failed\",\"rc\":");
                    p = ji32(json_out, p, max_json, rrc);
                    return (int)jstr(json_out, p, max_json, "}");
                }
                if (g_pl.active && str_eq_ci_local(g_pl.doc.name, rename_clean))
                    (void)jstr(g_pl.doc.name, 0u, sizeof(g_pl.doc.name), clean);
                uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"name\":\"");
                p = jesc(json_out, p, max_json, clean);
                return (int)jstr(json_out, p, max_json, "\",\"renamed\":true}");
            }
            added = test_n;
        } else {
            if (is_append) {
                const char *src_name = has_rename ? rename_clean : clean;
                int lrc = pl_load(&g_vfs, src_name, &g_pl_scratch, g_pl_io_buf, sizeof(g_pl_io_buf));
                if (lrc != 0 && lrc != -3) {
                    *status_code_out = 400;
                    return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"load_failed\"}");
                }
                (void)jstr(g_pl_scratch.name, 0u, sizeof(g_pl_scratch.name), clean);
            }
            int prs = pl_parse_json_entries(jb, &g_pl_scratch, is_append);
            if (prs < 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_entries\"}");
            }
            added = prs;
        }

        int src_save = pl_save(&g_vfs, clean, &g_pl_scratch, g_pl_io_buf, sizeof(g_pl_io_buf));
        if (src_save != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"save_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, src_save);
            return (int)jstr(json_out, p, max_json, "}");
        }
        if (has_rename && !str_eq_ci_local(rename_clean, clean))
            (void)pl_delete(&g_vfs, rename_clean);

        if (g_pl.active &&
            (str_eq_ci_local(g_pl.doc.name, clean) ||
             (has_rename && str_eq_ci_local(g_pl.doc.name, rename_clean)))) {
            if (is_append && !has_rename) {
                uint32_t old_cnt = g_pl.doc.count;
                g_pl.doc = g_pl_scratch;
                for (uint32_t k = old_cnt; k < g_pl.doc.count; k++)
                    g_pl.order[k] = (uint8_t)k;
            } else if (g_pl.cur_entry < g_pl_scratch.count &&
                       str_eq(g_pl.doc.entries[g_pl.cur_entry].uri,
                              g_pl_scratch.entries[g_pl.cur_entry].uri)) {
                g_pl.doc = g_pl_scratch;
                for (uint32_t k = 0u; k < g_pl.doc.count; k++)
                    g_pl.order[k] = (uint8_t)k;
                if (!g_pl.shuffle)
                    g_pl.cur_pos = g_pl.cur_entry;
            } else {
                (void)jstr(g_pl.doc.name, 0u, sizeof(g_pl.doc.name), clean);
            }
        }

        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"name\":\"");
        p = jesc(json_out, p, max_json, clean);
        p = jstr(json_out, p, max_json, "\",\"count\":");
        p = ji32(json_out, p, max_json, (int32_t)g_pl_scratch.count);
        p = jstr(json_out, p, max_json, ",\"added\":");
        p = ji32(json_out, p, max_json, (int32_t)added);
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/playlists/delete")) {
        if (!vfs_is_mounted(&g_vfs)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"usb_not_mounted\"}");
        }
        char raw_name[64] = "", clean[PLAYLIST_NAME_MAX];
        if (http_json_get_str(jb, "name", raw_name, sizeof(raw_name)) <= 0 ||
            pl_sanitize_name(raw_name, clean, sizeof(clean)) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_name\"}");
        }
        if (g_pl.active && str_eq_ci_local(g_pl.doc.name, clean))
            pl_deactivate(&g_pl);
        int rc = pl_delete(&g_vfs, clean);
        if (rc != 0) {
            *status_code_out = (rc == -3) ? 404 : 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"delete_failed\"}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"name\":\"");
        p = jesc(json_out, p, max_json, clean);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/playlists/play")) {
        char rep_s[16] = "";
        if (http_json_get_str(jb, "repeat", rep_s, sizeof(rep_s)) > 0) {
            pl_repeat_t rep = PL_REPEAT_OFF;
            if (pl_parse_repeat(rep_s, &rep) != 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_repeat\"}");
            }
            pl_set_repeat(&g_pl, rep);
        }
        int32_t shuf_v = -1;
        uint32_t seed = REG_TIME_US_LO ^ net_now_ms();
        if (parse_json_bool_field(jb, "shuffle", &shuf_v) == 0)
            pl_set_shuffle(&g_pl, shuf_v != 0, seed);

        char act[16] = "", pname[64] = "";
        int has_act  = (http_json_get_str(jb, "action", act, sizeof(act)) > 0);
        int has_name = (http_json_get_str(jb, "name", pname, sizeof(pname)) > 0);
        int32_t idx = 0;
        (void)http_json_get_int(jb, "index", &idx);
        if (idx < 0) idx = 0;

        int rc = 0;
        if (has_act && str_eq_ci_local(act, "stop")) {
            stop_active_streams();
        } else if (has_act && str_eq_ci_local(act, "next")) {
            if (!g_pl.active) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"no_active_playlist\"}");
            }
            rc = pl_next(&g_pl, 0);
        } else if (has_act && str_eq_ci_local(act, "prev")) {
            if (!g_pl.active) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"no_active_playlist\"}");
            }
            rc = pl_prev(&g_pl);
        } else if (has_name) {
            rc = pl_start(&g_pl, pname, (uint32_t)idx, seed);
        }

        if (rc != 0) {
            *status_code_out = (rc == -3) ? 404 : 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"");
            p = jesc(json_out, p, max_json, g_pl.last_error[0] ? g_pl.last_error : "play_failed");
            p = jstr(json_out, p, max_json, "\",\"active\":");
            p = append_pl_active_json(json_out, p, max_json);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"active\":");
        p = append_pl_active_json(json_out, p, max_json);
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/flash/info")) {
        uint8_t cur_mac[6];
        net_get_mac(cur_mac);
        (void)spi_flash_wakeup();
        uint32_t rdid = spi_flash_rdid();
        uint8_t  rdsr = spi_flash_rdsr();
        uint32_t fbytes = spi_flash_detect_bytes(rdid);
        uint32_t sp_tot = 0u, sp_used = 0u, sp_free = 0u;
        if (g_vfs.spi_mounted)
            (void)vfs_spi_stats(&g_vfs, &sp_tot, &sp_used, &sp_free);
        else if (g_vfs.spi_present)
            sp_tot = g_vfs.spifs_size ? g_vfs.spifs_size : (BOARD_IS_G2C() ? VFS_SPIFS_G2C_SIZE : (BOARD_IS_G2() ? VFS_SPIFS_G2_SIZE : VFS_SPIFS_SIZE));
        uint32_t gw_ver = REG_GW_VERSION;
        uint32_t gw_git = REG_GW_GIT_REV;
        uint32_t gw_maj = (gw_ver >> 24) & 0xFFu;
        uint32_t gw_min = (gw_ver >> 16) & 0xFFu;
        uint32_t gw_pat = (gw_ver >> 8) & 0xFFu;
        uint32_t gw_drt = (gw_ver & 1u);
        uint32_t p = 0u;
        p = jstr(json_out, p, max_json, "{\"ok\":true,\"proto\":\"panotune-flash-v1\",\"board\":\"");
        p = jstr(json_out, p, max_json, BOARD_IS_G2C() ? "panologic-g2-c" : (BOARD_IS_G2() ? "panologic-g2" : "panologic-g1"));
        p = jstr(json_out, p, max_json, "\",\"rdid\":\"");
        p = jhex(json_out, p, max_json, rdid, 6);
        p = jstr(json_out, p, max_json, "\",\"rdsr\":");
        p = ji32(json_out, p, max_json, (int32_t)rdsr);
        p = jstr(json_out, p, max_json, ",\"chip_name\":\"");
        p = jesc(json_out, p, max_json, spi_flash_chip_name(rdid));
        p = jstr(json_out, p, max_json, "\",\"flash_bytes\":");
        p = ji32(json_out, p, max_json, (int32_t)fbytes);
        p = jstr(json_out, p, max_json, ",\"spifs_supported\":");
        p = jstr(json_out, p, max_json, g_vfs.spi_present ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"spifs_mounted\":");
        p = jstr(json_out, p, max_json, g_vfs.spi_mounted ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"spifs_total\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_tot);
        p = jstr(json_out, p, max_json, ",\"spifs_offset\":");
        p = ju32(json_out, p, max_json, g_vfs.spifs_offset ? g_vfs.spifs_offset : (BOARD_IS_G2C() ? VFS_SPIFS_G2C_OFFSET : (BOARD_IS_G2() ? VFS_SPIFS_G2_OFFSET : VFS_SPIFS_OFFSET)));
        p = jstr(json_out, p, max_json, ",\"spifs_block_size\":");
        p = ju32(json_out, p, max_json, g_vfs.spifs_block_size ? g_vfs.spifs_block_size : VFS_SPIFS_BLOCK_SIZE);
        p = jstr(json_out, p, max_json, ",\"golden_protected\":");
        p = jstr(json_out, p, max_json, BOARD_IS_G2() ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"golden_end\":");
        p = ju32(json_out, p, max_json, BOARD_IS_G2C() ? (G2C_GATEWARE_FLASH_OFFSET - 1u) : (BOARD_IS_G2() ? (G2_GATEWARE_FLASH_OFFSET - 1u) : 0u));
        p = jstr(json_out, p, max_json, ",\"ldr_settings_off\":");
        p = ju32(json_out, p, max_json, BOARD_IS_G2C() ? G2C_LDR_SETTINGS_OFFSET : (BOARD_IS_G2() ? G2_LDR_SETTINGS_OFFSET : 0u));
        p = jstr(json_out, p, max_json, ",\"spifs_used\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_used);
        p = jstr(json_out, p, max_json, ",\"spifs_free\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_free);
        p = jstr(json_out, p, max_json, ",\"usb_mounted\":");
        p = jstr(json_out, p, max_json, g_fs.mounted ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"active_storage\":\"");
        p = jstr(json_out, p, max_json, vfs_backend_name(&g_vfs));
        p = jstr(json_out, p, max_json, "\",\"mac\":\"");
        p = jmac(json_out, p, max_json, g_cfg_valid ? g_cfg.mac : cur_mac);
        p = jstr(json_out, p, max_json, "\",\"gw_version\":\"");
        p = ji32(json_out, p, max_json, (int32_t)gw_maj);
        p = jstr(json_out, p, max_json, ".");
        p = ji32(json_out, p, max_json, (int32_t)gw_min);
        p = jstr(json_out, p, max_json, ".");
        p = ji32(json_out, p, max_json, (int32_t)gw_pat);
        p = jstr(json_out, p, max_json, "\",\"gw_git_rev\":\"");
        p = jhex(json_out, p, max_json, gw_git, 8);
        p = jstr(json_out, p, max_json, "\",\"gw_dirty\":");
        p = ji32(json_out, p, max_json, (int32_t)gw_drt);
        p = jstr(json_out, p, max_json, ",\"fw_version\":\"");
        p = jstr(json_out, p, max_json, PT_FW_VERSION);
        p = jstr(json_out, p, max_json, "\",\"fw_git_rev\":\"");
        p = jstr(json_out, p, max_json, PT_FW_GIT_REV);
        p = jstr(json_out, p, max_json, "\",\"fw_dirty\":");
        p = ji32(json_out, p, max_json, (int32_t)(PT_FW_GIT_DIRTY ? 1 : 0));
        p = jstr(json_out, p, max_json, ",\"slots\":{\"gateware\":{\"off\":");
        p = ji32(json_out, p, max_json, (int32_t)gateware_flash_offset());
        p = jstr(json_out, p, max_json, ",\"max\":");
        p = ji32(json_out, p, max_json, (int32_t)gateware_max_slot());
        p = jstr(json_out, p, max_json, "},\"app\":{\"off\":");
        p = ji32(json_out, p, max_json, (int32_t)ptfw_flash_offset());
        p = jstr(json_out, p, max_json, ",\"max\":");
        p = ji32(json_out, p, max_json, (int32_t)ptfw_max_slot());
        p = jstr(json_out, p, max_json, "},\"config\":{\"off\":");
        p = ji32(json_out, p, max_json, (int32_t)ptcf_flash_offset());
        p = jstr(json_out, p, max_json, ",\"max\":");
        p = ji32(json_out, p, max_json, (int32_t)flash_sector_size());
        p = jstr(json_out, p, max_json, "}}}");
        return (int)p;
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/flash/fs/sync-from-usb")) {
        if (!g_fs.mounted) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"usb_not_mounted\"}");
        }
        if (!g_vfs.spi_mounted) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"spifs_not_mounted\"}");
        }
        vfs_sync_stats_t st;
        int rc = vfs_spi_sync_from_usb(&g_vfs, g_sync_buf, sizeof(g_sync_buf), &st);
        if (rc != 0) {
            *status_code_out = 500;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"sync_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t sp_tot = 0u, sp_used = 0u, sp_free = 0u;
        (void)vfs_spi_stats(&g_vfs, &sp_tot, &sp_used, &sp_free);
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"files_copied\":");
        p = ji32(json_out, p, max_json, (int32_t)st.files_copied);
        p = jstr(json_out, p, max_json, ",\"files_removed\":");
        p = ji32(json_out, p, max_json, (int32_t)st.files_removed);
        p = jstr(json_out, p, max_json, ",\"bytes_copied\":");
        p = ji32(json_out, p, max_json, (int32_t)st.bytes_copied);
        p = jstr(json_out, p, max_json, ",\"pmods\":");
        p = ji32(json_out, p, max_json, (int32_t)st.pmods_count);
        p = jstr(json_out, p, max_json, ",\"pmods_disabled\":");
        p = ji32(json_out, p, max_json, (int32_t)st.pmods_disabled_count);
        p = jstr(json_out, p, max_json, ",\"ssl\":");
        p = ji32(json_out, p, max_json, (int32_t)st.ssl_count);
        p = jstr(json_out, p, max_json, ",\"ssl_present\":");
        p = jstr(json_out, p, max_json, st.ssl_present ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"used\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_used);
        p = jstr(json_out, p, max_json, ",\"free\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_free);
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/flash/fs/files")) {
        char dir_path[128] = "/";
        if (http_query_get_param(query, "path", dir_path, sizeof(dir_path)) <= 0) {
            dir_path[0] = '/';
            dir_path[1] = 0;
        }
        if (dir_path[0] != '/' || path_has_dotdot(dir_path)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_path\"}");
        }
        uint32_t sp_tot = 0u, sp_used = 0u, sp_free = 0u;
        (void)vfs_spi_stats(&g_vfs, &sp_tot, &sp_used, &sp_free);
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"supported\":");
        p = jstr(json_out, p, max_json, g_vfs.spi_present ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"mounted\":");
        p = jstr(json_out, p, max_json, g_vfs.spi_mounted ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"path\":\"");
        p = jesc(json_out, p, max_json, dir_path);
        p = jstr(json_out, p, max_json, "\",\"total\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_tot);
        p = jstr(json_out, p, max_json, ",\"used\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_used);
        p = jstr(json_out, p, max_json, ",\"free\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_free);
        p = jstr(json_out, p, max_json, ",\"entries\":[");
        if (g_vfs.spi_mounted) {
            usb_json_ctx_t jc = { json_out, p, max_json - 32u, dir_path, 1, 1 };
            (void)vfs_spi_list_dir(&g_vfs, dir_path, usb_json_list_cb, &jc);
            p = jc.pos;
        }
        return (int)jstr(json_out, p, max_json, "]}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/flash/fs/mkdir")) {
        char tpath[160] = "";
        if (http_json_get_str(jb, "path", tpath, sizeof(tpath)) <= 1 ||
            tpath[0] != '/' || str_eq(tpath, "/") || path_has_dotdot(tpath)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_path\"}");
        }
        if (!g_vfs.spi_mounted) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"spifs_unavailable\"}");
        }
        int rc = vfs_spi_mkdir(&g_vfs, tpath);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"mkdir_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"path\":\"");
        p = jesc(json_out, p, max_json, tpath);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/flash/fs/delete")) {
        char tpath[160] = "";
        if (http_json_get_str(jb, "path", tpath, sizeof(tpath)) <= 1 ||
            tpath[0] != '/' || str_eq(tpath, "/") || path_has_dotdot(tpath)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_path\"}");
        }
        if (!g_vfs.spi_mounted) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"spifs_unavailable\"}");
        }
        if (g_usb_playing && g_usb_file.open && g_usb_file.is_lfs)
            stop_active_streams();
        int rc = vfs_spi_delete_recursive(&g_vfs, tpath);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"delete_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"path\":\"");
        p = jesc(json_out, p, max_json, tpath);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/flash/fs/format")) {
        int32_t cfm_i = 0;
        int cfm = (http_json_get_int(jb, "confirm", &cfm_i) == 0 && cfm_i == 1);
        if (!cfm && jb) {
            for (const char *s = jb; *s; s++) {
                if (s[0] == '"' && s[1] == 'c' && s[2] == 'o' && s[3] == 'n' &&
                    s[4] == 'f' && s[5] == 'i' && s[6] == 'r' && s[7] == 'm' && s[8] == '"') {
                    const char *q = s + 9;
                    while (*q && *q != ':') q++;
                    if (*q == ':') {
                        q++;
                        while (*q == ' ' || *q == '\t') q++;
                        if (q[0] == 't' && q[1] == 'r' && q[2] == 'u' && q[3] == 'e')
                            cfm = 1;
                    }
                    break;
                }
            }
        }
        if (!cfm) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"confirm_required\"}");
        }
        if (!g_vfs.spi_present) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"spifs_unsupported\"}");
        }
        if (g_usb_playing && g_usb_file.open && g_usb_file.is_lfs)
            stop_active_streams();
        spi_flash_region_reset_cache();
        int rc = vfs_spi_format(&g_vfs);
        if (rc != 0) {
            *status_code_out = 500;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"format_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t sp_tot = 0u, sp_used = 0u, sp_free = 0u;
        (void)vfs_spi_stats(&g_vfs, &sp_tot, &sp_used, &sp_free);
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"spifs_total\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_tot);
        p = jstr(json_out, p, max_json, ",\"spifs_used\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_used);
        p = jstr(json_out, p, max_json, ",\"spifs_free\":");
        p = ji32(json_out, p, max_json, (int32_t)sp_free);
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/flash/begin")) {
        char slot[16] = "", crc_s[16] = "";
        int32_t sz = 0;
        uint32_t off = 0u, max_sz = 0u, crc = 0u;
        if (http_json_get_str(jb, "slot", slot, sizeof(slot)) < 1 ||
            flash_slot_bounds(slot, &off, &max_sz) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_slot\"}");
        }
        if (http_json_get_int(jb, "size", &sz) != 0 || sz < 64 || (uint32_t)sz > max_sz) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_size\"}");
        }
        if (http_json_get_str(jb, "crc32", crc_s, sizeof(crc_s)) < 1 ||
            parse_u32_str(crc_s, &crc, 1) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_crc32\"}");
        }
        stop_active_streams();
        g_fl_active  = 1;
        g_fl_off     = off;
        g_fl_size    = (uint32_t)sz;
        g_fl_crc     = crc;
        g_fl_rcvd    = 0u;
        g_fl_last_ms = net_now_ms();
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"slot\":\"");
        p = jstr(json_out, p, max_json, slot);
        p = jstr(json_out, p, max_json, "\",\"size\":");
        p = ji32(json_out, p, max_json, sz);
        return (int)jstr(json_out, p, max_json, ",\"chunk_max\":65536}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/flash/chunk")) {
        char off_s[16] = "";
        uint32_t off = 0u;
        if (!g_fl_active || stream_get_state() != STREAM_IDLE) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"flash_not_active\"}");
        }
        if (http_query_get_param(query, "off", off_s, sizeof(off_s)) <= 0 ||
            parse_u32_str(off_s, &off, 0) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_offset\"}");
        }
        if (!body || body_len == 0u || body_len > 65536u || off > g_fl_size || body_len > (g_fl_size - off)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_chunk\"}");
        }
        memcpy((uint8_t *)(uintptr_t)CODEC_SCRATCH_ADDR + off, body, body_len);
        g_fl_last_ms = net_now_ms();
        if ((off + body_len) > g_fl_rcvd)
            g_fl_rcvd = off + body_len;
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"off\":");
        p = ji32(json_out, p, max_json, (int32_t)off);
        p = jstr(json_out, p, max_json, ",\"len\":");
        p = ji32(json_out, p, max_json, (int32_t)body_len);
        p = jstr(json_out, p, max_json, ",\"rcvd\":");
        p = ji32(json_out, p, max_json, (int32_t)g_fl_rcvd);
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/flash/commit")) {
        char slot[16] = "", crc_s[16] = "";
        int32_t sz = 0;
        uint32_t off = 0u, max_sz = 0u, crc = 0u;
        if (!g_fl_active || stream_get_state() != STREAM_IDLE) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"flash_not_active\"}");
        }
        if (http_json_get_str(jb, "slot", slot, sizeof(slot)) < 1 ||
            flash_slot_bounds(slot, &off, &max_sz) != 0 || off != g_fl_off ||
            http_json_get_int(jb, "size", &sz) != 0 || (uint32_t)sz != g_fl_size ||
            http_json_get_str(jb, "crc32", crc_s, sizeof(crc_s)) < 1 ||
            parse_u32_str(crc_s, &crc, 1) != 0 || crc != g_fl_crc) {
            g_fl_active = 0;
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"commit_mismatch\"}");
        }
        const uint8_t *stage = (const uint8_t *)(uintptr_t)CODEC_SCRATCH_ADDR;
        if (spi_flash_crc32(stage, g_fl_size) != g_fl_crc) {
            g_fl_active = 0;
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"crc_mismatch\"}");
        }
        int rc = spi_flash_write_image(g_fl_off, stage, g_fl_size);
        g_fl_active = 0;
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"flash_write_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"slot\":\"");
        p = jstr(json_out, p, max_json, slot);
        p = jstr(json_out, p, max_json, "\",\"size\":");
        p = ji32(json_out, p, max_json, (int32_t)g_fl_size);
        p = jstr(json_out, p, max_json, ",\"crc32\":\"");
        p = jhex(json_out, p, max_json, g_fl_crc, 8);
        p = jstr(json_out, p, max_json, "\",\"verified\":true,\"reboot_required\":true,\"power_cycle_required\":");
        p = jstr(json_out, p, max_json, (g_fl_off == gateware_flash_offset()) ? "true" : "false");
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/clock"))
        return get_clock_json(json_out, max_json, -1, 0);

    if (str_eq(method, "POST") && str_eq(path, "/api/clock")) {
        int en = clock_is_ntp_enabled();
        int vga_en = clock_vga_enabled();
        int vga_24 = clock_vga_24h();
        int32_t hr = (int32_t)clock_get_sched_hour();
        int32_t mn = (int32_t)clock_get_sched_minute();
        int32_t tz = (int32_t)clock_get_tz_offset_min();
        char srv[PTCF_NTP_SRV_MAX];
        (void)jstr(srv, 0u, sizeof(srv), clock_get_server());

        (void)http_json_get_bool(jb, "enabled", &en);
        (void)http_json_get_bool(jb, "vga_clock_en", &vga_en);
        (void)http_json_get_bool(jb, "vga_clock_24h", &vga_24);
        if (http_json_get_int(jb, "hour", &hr) == 0 && (hr < 0 || hr > 23)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_hour\"}");
        }
        if (http_json_get_int(jb, "minute", &mn) == 0 && (mn < 0 || mn > 59)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_minute\"}");
        }
        if (http_json_get_int(jb, "tz_offset_min", &tz) == 0 && (tz < -720 || tz > 840)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_tz\"}");
        }
        if (http_json_get_str(jb, "server", srv, sizeof(srv)) >= 0) {
            if (srv[0] == 0)
                (void)jstr(srv, 0u, sizeof(srv), "pool.ntp.org");
        }
        clock_cron_apply_cfg(en, srv, (uint8_t)hr, (uint8_t)mn, (int16_t)tz, vga_en, vga_24);
        int do_sync = 0;
        if (http_json_get_bool(jb, "sync", &do_sync) == 0 && do_sync)
            (void)clock_sntp_sync_now(net_now_ms(), 0);

        panotune_cfg_t nc;
        fill_cfg_common(&nc);
        g_ptcf_defer_dirty = 0;
        int rc = ptcf_save(&nc, 0);
        if (rc == 0 && ptcf_load(&g_cfg) == 0)
            g_cfg_valid = 1;
        update_vga_display(net_now_ms());
        return get_clock_json(json_out, max_json, (rc == 0) ? 1 : 0, rc);
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/clock/sync")) {
        char srv[PTCF_NTP_SRV_MAX] = "";
        (void)http_json_get_str(jb, "server", srv, sizeof(srv));
        int rc = clock_sntp_sync_now(net_now_ms(), srv[0] ? srv : 0);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"sync_failed\",\"rc\":");
            p = ji32(json_out, p, max_json, (int32_t)rc);
            p = jstr(json_out, p, max_json, ",\"sync_state\":\"");
            p = jstr(json_out, p, max_json, clock_sync_state_name(clock_sync_state()));
            return (int)jstr(json_out, p, max_json, "\"}");
        }
        return get_clock_json(json_out, max_json, -1, 0);
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/tls")) {
        pmod_tls_stats_t ts;
        pmod_tls_get_stats(&g_pmod, &ts);
        uint32_t caps = detect_hw_crypto_caps();
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"loaded\":");
        p = jstr(json_out, p, max_json, pmod_has_tls(&g_pmod) ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"hw_caps\":");
        p = ju32(json_out, p, max_json, caps);
        p = jstr(json_out, p, max_json, ",\"hw_aes\":");
        p = jstr(json_out, p, max_json, (caps & CRYPTO_CAP_AES) ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"hw_ghash\":");
        p = jstr(json_out, p, max_json, (caps & CRYPTO_CAP_GHASH) ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"hw_chacha\":");
        p = jstr(json_out, p, max_json, (caps & CRYPTO_CAP_CHACHA) ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"ca_count\":");
        p = ju32(json_out, p, max_json, ts.ca_count);
        p = jstr(json_out, p, max_json, ",\"handshakes_ok\":");
        p = ju32(json_out, p, max_json, ts.handshakes_ok);
        p = jstr(json_out, p, max_json, ",\"handshakes_fail\":");
        p = ju32(json_out, p, max_json, ts.handshakes_fail);
        p = jstr(json_out, p, max_json, ",\"bytes_rx\":");
        p = ju32(json_out, p, max_json, ts.bytes_rx);
        p = jstr(json_out, p, max_json, ",\"bytes_tx\":");
        p = ju32(json_out, p, max_json, ts.bytes_tx);
        p = jstr(json_out, p, max_json, ",\"last_err\":");
        p = ji32(json_out, p, max_json, ts.last_err);
        p = jstr(json_out, p, max_json, ",\"last_cipher\":\"");
        p = jesc(json_out, p, max_json, ts.last_cipher);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/tls/reload")) {
        int rc = pmod_tls_reload_ca(&g_pmod);
        pmod_tls_stats_t ts;
        pmod_tls_get_stats(&g_pmod, &ts);
        if (rc < 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"tls_not_loaded\"}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"ca_count\":");
        p = ju32(json_out, p, max_json, ts.ca_count);
        return (int)jstr(json_out, p, max_json, "}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/tls/fetch")) {
        char url[256] = "";
        int32_t max_b = 512;
        if (http_json_get_str(jb, "url", url, sizeof(url)) < 8) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_url\"}");
        }
        (void)http_json_get_int(jb, "max_bytes", &max_b);
        if (max_b < 0) max_b = 0;
        if (max_b > 512) max_b = 512;
        static uint8_t preview_buf[513];
        https_fetch_res_t fr;
        int rc = https_fetch_url(&g_pmod, url, preview_buf, (uint32_t)max_b, 15000u, stream_pump, &fr);
        uint32_t plen = (fr.bytes_received < (uint32_t)max_b) ? fr.bytes_received : (uint32_t)max_b;
        preview_buf[plen] = 0;
        if (rc != 0)
            *status_code_out = 400;
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":");
        p = jstr(json_out, p, max_json, fr.ok ? "true" : "false");
        p = jstr(json_out, p, max_json, ",\"status\":");
        p = ji32(json_out, p, max_json, fr.http_status);
        p = jstr(json_out, p, max_json, ",\"rc\":");
        p = ji32(json_out, p, max_json, fr.err_code);
        p = jstr(json_out, p, max_json, ",\"bytes\":");
        p = ju32(json_out, p, max_json, fr.bytes_received);
        p = jstr(json_out, p, max_json, ",\"crc32\":\"");
        p = jhex(json_out, p, max_json, fr.crc32, 8);
        p = jstr(json_out, p, max_json, "\",\"cipher\":\"");
        p = jesc(json_out, p, max_json, fr.cipher);
        p = jstr(json_out, p, max_json, "\",\"error\":\"");
        p = jesc(json_out, p, max_json, fr.error);
        p = jstr(json_out, p, max_json, "\",\"preview\":\"");
        p = jesc(json_out, p, max_json, (const char *)preview_buf);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/ota"))
        return ota_mgr_status_json(json_out, max_json, -1, 0);

    if (str_eq(method, "POST") && str_eq(path, "/api/ota")) {
        const ota_status_t *cur = ota_mgr_status();
        uint8_t  mode = cur->mode;
        int32_t  hr   = (int32_t)cur->sched_hour;
        int32_t  mn   = (int32_t)cur->sched_minute;
        char     url[OTA_URL_MAX];
        (void)jstr(url, 0u, sizeof(url), cur->manifest_url);

        char ms_buf[16] = "";
        int32_t mi = -1;
        if (http_json_get_str(jb, "mode", ms_buf, sizeof(ms_buf)) > 0) {
            int pm = ota_parse_mode_str(ms_buf);
            if (pm < 0) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_mode\"}");
            }
            mode = (uint8_t)pm;
        } else if (http_json_get_int(jb, "mode", &mi) == 0 ||
                   http_json_get_int(jb, "mode_id", &mi) == 0) {
            if (mi < 0 || mi > (int32_t)OTA_MODE_APPLY) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_mode\"}");
            }
            mode = (uint8_t)mi;
        }
        if (http_json_get_int(jb, "hour", &hr) == 0 && (hr < 0 || hr > 23)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_hour\"}");
        }
        if (http_json_get_int(jb, "minute", &mn) == 0 && (mn < 0 || mn > 59)) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_minute\"}");
        }
        if (http_json_get_str(jb, "manifest_url", url, sizeof(url)) >= 0) {
            if (url[0] == 0) {
                (void)jstr(url, 0u, sizeof(url), OTA_DEFAULT_URL);
            } else if (!http_chk_ci_starts(url, "https://") &&
                       !http_chk_ci_starts(url, "http://")) {
                *status_code_out = 400;
                return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_url\"}");
            }
        }

        ota_mgr_apply_cfg(mode, (uint8_t)hr, (uint8_t)mn, url,
                          cur->gw_reboot_pending, cur->gw_prev_rev);
        panotune_cfg_t nc;
        fill_cfg_common(&nc);
        g_ptcf_defer_dirty = 0;
        int rc = ptcf_save(&nc, 0);
        if (rc == 0 && ptcf_load(&g_cfg) == 0)
            g_cfg_valid = 1;
        return ota_mgr_status_json(json_out, max_json, (rc == 0) ? 1 : 0, rc);
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/ota/check")) {
        int rc = ota_mgr_check(0);
        if (rc != 0) {
            *status_code_out = 400;
            const ota_status_t *os = ota_mgr_status();
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"rc\":");
            p = ji32(json_out, p, max_json, (int32_t)rc);
            p = jstr(json_out, p, max_json, ",\"error\":\"");
            p = jesc(json_out, p, max_json, os->error);
            return (int)jstr(json_out, p, max_json, "\"}");
        }
        return ota_mgr_status_json(json_out, max_json, -1, 0);
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/ota/download")) {
        int rc = ota_mgr_download();
        if (rc != 0) {
            *status_code_out = 400;
            const ota_status_t *os = ota_mgr_status();
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"rc\":");
            p = ji32(json_out, p, max_json, (int32_t)rc);
            p = jstr(json_out, p, max_json, ",\"error\":\"");
            p = jesc(json_out, p, max_json, os->error);
            return (int)jstr(json_out, p, max_json, "\"}");
        }
        return ota_mgr_status_json(json_out, max_json, -1, 0);
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/ota/apply")) {
        int rc = ota_mgr_apply(1);
        if (rc != 0) {
            *status_code_out = (rc == -30) ? 409 : 400;
            const ota_status_t *os = ota_mgr_status();
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"rc\":");
            p = ji32(json_out, p, max_json, (int32_t)rc);
            p = jstr(json_out, p, max_json, ",\"error\":\"");
            p = jesc(json_out, p, max_json, os->error);
            return (int)jstr(json_out, p, max_json, "\"}");
        }
        return ota_mgr_status_json(json_out, max_json, -1, 0);
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/system/reboot")) {
        uint32_t t = net_now_ms() + 200u;
        g_reboot_at_ms = t ? t : 1u;
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true,\"rebooting\":true}");
    }

    return 0;
}

typedef struct {
    char    *buf;
    uint32_t pos;
    uint32_t max;
} console_ls_ctx_t;

static int console_ls_cb(const vfs_dirent_t *ent, void *user)
{
    console_ls_ctx_t *lc = (console_ls_ctx_t *)user;
    if (str_eq(ent->name, ".") || str_eq(ent->name, ".."))
        return 0;
    lc->pos = jstr(lc->buf, lc->pos, lc->max, (ent->attr & 0x10u) ? "[DIR]  " : "[FILE] ");
    lc->pos = jstr(lc->buf, lc->pos, lc->max, ent->name);
    if ((ent->attr & 0x10u) == 0u) {
        lc->pos = jstr(lc->buf, lc->pos, lc->max, " (");
        lc->pos = ji32(lc->buf, lc->pos, lc->max, (int32_t)ent->size);
        lc->pos = jstr(lc->buf, lc->pos, lc->max, " B)");
    }
    lc->pos = jstr(lc->buf, lc->pos, lc->max, "\n");
    return (lc->pos + 48u >= lc->max) ? 1 : 0;
}

static console_ls_ctx_t g_diag_ctx;
static void console_diag_log(const char *s)
{
    if (g_diag_ctx.buf)
        g_diag_ctx.pos = jstr(g_diag_ctx.buf, g_diag_ctx.pos, g_diag_ctx.max, s);
}

static void on_udp_ctrl(uint32_t src_ip, uint16_t src_port,
                        const uint8_t *data, uint32_t len, void *ctx)
{
    (void)ctx;
    if (len < 16u || data[0] != 'P' || data[1] != 'T')
        return;
    uint8_t cmd = data[2];
    uint8_t rsp[512];
    uint32_t seq = (uint32_t)data[4] | ((uint32_t)data[5] << 8) |
                   ((uint32_t)data[6] << 16) | ((uint32_t)data[7] << 24);
    uint32_t arg0 = (uint32_t)data[8] | ((uint32_t)data[9] << 8) |
                    ((uint32_t)data[10] << 16) | ((uint32_t)data[11] << 24);

    rsp[0] = 'p'; rsp[1] = 't'; rsp[2] = cmd; rsp[3] = 0u;
    memcpy(rsp + 4, &seq, 4u);
    memset(rsp + 8, 0, 8u);
    uint32_t tpay = 0u;

    if (cmd == 0x01u) { // DISCOVER
        uint8_t mac[6];
        net_get_mac(mac);
        uint32_t ip = net_get_ip(), mk = net_get_mask(), gw = net_get_gw(), up = REG_TIME_US_LO;
        uint32_t rx = net_rx_count(), tx = net_tx_count();
        memcpy(rsp + 16, mac, 6u);
        rsp[22] = (uint8_t)(REG_LPDDR_CAL & 7u);
        rsp[23] = (uint8_t)(g_eth_link_up ? 1u : 0u);
        memcpy(rsp + 24, &ip, 4u);
        memcpy(rsp + 28, &mk, 4u);
        memcpy(rsp + 32, &gw, 4u);
        memcpy(rsp + 36, &up, 4u);
        memcpy(rsp + 40, &rx, 4u);
        memcpy(rsp + 44, &tx, 4u);
        tpay = 32u;
    } else if (cmd == 0x20u) { // CONSOLE
        char cbuf[96];
        uint32_t clen = (arg0 < sizeof(cbuf) - 1u) ? arg0 : (sizeof(cbuf) - 1u);
        if (16u + clen <= len) {
            memcpy(cbuf, data + 16, clen);
            cbuf[clen] = 0;
            if (str_eq(cbuf, "reboot")) {
                flush_deferred_ptcf_save();
                REG_SOFT_RESET = 0x52535401u;
                return;
            }
            if (str_eq(cbuf, "status") || str_eq(cbuf, "audio status")) {
                int jl = get_status_json((char *)(rsp + 16), sizeof(rsp) - 18u, 0);
                tpay = (jl > 0) ? (uint32_t)jl : 0u;
                rsp[16u + tpay++] = '\n';
            } else if (str_eq(cbuf, "log")) {
                uint32_t av = (g_log_wr > 2048u) ? 2048u : g_log_wr;
                tpay = (av > sizeof(rsp) - 18u) ? (uint32_t)(sizeof(rsp) - 18u) : av;
                uint32_t st = g_log_wr - tpay;
                for (uint32_t i = 0u; i < tpay; i++)
                    rsp[16u + i] = (uint8_t)g_logbuf[(st + i) & 2047u];
            } else if (str_eq(cbuf, "usb status")) {
                char *o = (char *)(rsp + 16);
                uint32_t mx = sizeof(rsp) - 16u;
                tpay = jstr(o, 0u, mx, "init="); tpay = ji32(o, tpay, mx, g_usb_inited);
                tpay = jstr(o, tpay, mx, " devs="); tpay = ji32(o, tpay, mx, (int32_t)g_usb.dev_count);
                tpay = jstr(o, tpay, mx, " msc="); tpay = ji32(o, tpay, mx, g_msc.ready);
                tpay = jstr(o, tpay, mx, " fat="); tpay = ji32(o, tpay, mx, g_fs.mounted);
                tpay = jstr(o, tpay, mx, " spifs="); tpay = ji32(o, tpay, mx, g_vfs.spi_mounted);
                tpay = jstr(o, tpay, mx, " vfs="); tpay = jstr(o, tpay, mx, vfs_backend_name(&g_vfs));
                tpay = jstr(o, tpay, mx, " hid="); tpay = ji32(o, tpay, mx, g_hid.ready);
                tpay = jstr(o, tpay, mx, " blocks="); tpay = ji32(o, tpay, mx, g_msc.ready ? (int32_t)g_msc.block_count : 0);
                tpay = jstr(o, tpay, mx, "\n");
            } else if (str_eq(cbuf, "usb hid")) {
                char *o = (char *)(rsp + 16);
                uint32_t mx = sizeof(rsp) - 16u;
                uint32_t p = jstr(o, 0u, mx, "slots=");
                p = ji32(o, p, mx, (int32_t)g_hid.slot_count);
                p = jstr(o, p, mx, " evs="); p = ji32(o, p, mx, (int32_t)g_hid.ev_count);
                p = jstr(o, p, mx, " last_ev="); p = ji32(o, p, mx, (int32_t)g_hid.last_ev);
                p = jstr(o, p, mx, "\n");
                for (uint8_t si = 0u; si < g_hid.slot_count; si++) {
                    const hid_slot_t *s = &g_hid.slots[si];
                    const usb_device_t *sd = s->dev;
                    const usb_hid_ep_t *se = (sd && s->ep_idx < sd->hid_ep_count)
                                             ? &sd->hid_eps[s->ep_idx] : 0;
                    p = jstr(o, p, mx, "s"); p = ji32(o, p, mx, (int32_t)si);
                    p = jstr(o, p, mx, " addr="); p = ji32(o, p, mx, sd ? (int32_t)sd->addr : -1);
                    p = jstr(o, p, mx, " vid="); p = jhex(o, p, mx, sd ? sd->vid : 0u, 4);
                    p = jstr(o, p, mx, " pid="); p = jhex(o, p, mx, sd ? sd->pid : 0u, 4);
                    p = jstr(o, p, mx, " if="); p = ji32(o, p, mx, se ? (int32_t)se->iface : -1);
                    p = jstr(o, p, mx, " ep="); p = jhex(o, p, mx, se ? se->ep_in : 0u, 2);
                    p = jstr(o, p, mx, " spd="); p = ji32(o, p, mx, sd ? (int32_t)sd->speed : -1);
                    p = jstr(o, p, mx, " mode="); p = ji32(o, p, mx, (int32_t)s->mode);
                    p = jstr(o, p, mx, " maps="); p = ji32(o, p, mx, (int32_t)s->map_count);
                    p = jstr(o, p, mx, " rx="); p = ji32(o, p, mx, (int32_t)s->rx_count);
                    p = jstr(o, p, mx, " raw=");
                    uint8_t nraw = (s->last_len > 8u) ? 8u : s->last_len;
                    for (uint8_t bi = 0u; bi < nraw; bi++)
                        p = jhex(o, p, mx, s->last_raw[bi], 2);
                    p = jstr(o, p, mx, "\n");
                }
                for (uint8_t di = 0u; di < g_usb.dev_count && di < USB_MAX_DEVS; di++) {
                    const usb_device_t *ud = &g_usb.devs[di];
                    for (uint8_t ei = 0u; ei < ud->hid_ep_count; ei++) {
                        const usb_hid_ep_t *ep = &ud->hid_eps[ei];
                        p = jstr(o, p, mx, "ep_info: d"); p = ji32(o, p, mx, (int32_t)ud->addr);
                        p = jstr(o, p, mx, " if="); p = ji32(o, p, mx, (int32_t)ep->iface);
                        p = jstr(o, p, mx, " sub="); p = ji32(o, p, mx, (int32_t)ep->subclass);
                        p = jstr(o, p, mx, " prt="); p = ji32(o, p, mx, (int32_t)ep->proto);
                        p = jstr(o, p, mx, " ep="); p = jhex(o, p, mx, ep->ep_in, 2);
                        p = jstr(o, p, mx, " mps="); p = ji32(o, p, mx, (int32_t)ep->mps_in);
                        p = jstr(o, p, mx, " rlen="); p = ji32(o, p, mx, (int32_t)ep->rdesc_len);
                        p = jstr(o, p, mx, " rrc="); p = ji32(o, p, mx, (int32_t)ep->rdesc_rc);
                        p = jstr(o, p, mx, "\n");
                    }
                }
                tpay = p;
            } else if (str_eq(cbuf, "usb rescan")) {
                if (g_usb_playing) stop_active_streams();
                usb_bringup(0);
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u,
                            vfs_is_mounted(&g_vfs) ? "USB RESCAN OK (mounted)\n" : "USB RESCAN DONE (not mounted)\n");
            } else if (str_eq(cbuf, "usb reinit")) {
                if (g_usb_playing) stop_active_streams();
                usb_bringup(1);
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u,
                            vfs_is_mounted(&g_vfs) ? "USB REINIT OK (mounted)\n" : "USB REINIT DONE (not mounted)\n");
            } else if (str_eq(cbuf, "usb diag")) {
                if (REG_ULPI_ID == ULPI_ID_MAGIC) {
                    g_diag_ctx.buf = (char *)(rsp + 16);
                    g_diag_ctx.pos = 0u;
                    g_diag_ctx.max = sizeof(rsp) - 16u;
                    usb_ulpi_diag(console_diag_log);
                    tpay = g_diag_ctx.pos;
                    g_diag_ctx.buf = 0;
                } else {
                    tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "Not ULPI G2\n");
                }
            } else if (str_eq(cbuf, "usb trace")) {
                if (REG_ULPI_ID == ULPI_ID_MAGIC) {
                    if (g_usb_playing) stop_active_streams();
                    g_diag_ctx.buf = (char *)(rsp + 16);
                    g_diag_ctx.pos = 0u;
                    g_diag_ctx.max = sizeof(rsp) - 16u;
                    (void)usb_ulpi_host_init(&g_usb, console_diag_log);
                    g_usb_inited = 1;
                    tpay = g_diag_ctx.pos;
                    g_diag_ctx.buf = 0;
                } else {
                    tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "Not ULPI G2\n");
                }
            } else if (str_eq(cbuf, "usb bootlog")) {
                const char *bl = usb_ulpi_get_boot_log();
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, (bl && bl[0]) ? bl : "(empty)\n");
            } else if (str_eq(cbuf, "usb ls") || str_starts(cbuf, "usb ls ")) {
                const char *lpath = str_eq(cbuf, "usb ls") ? "/" : (cbuf + 7);
                if (!vfs_is_mounted(&g_vfs)) {
                    tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "Storage not mounted\n");
                } else {
                    console_ls_ctx_t lc = { (char *)(rsp + 16), 0u, sizeof(rsp) - 16u };
                    (void)vfs_list_dir(&g_vfs, lpath, console_ls_cb, &lc);
                    tpay = lc.pos ? lc.pos : jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "(empty)\n");
                }
            } else if (str_starts(cbuf, "proto snapcast ")) {
                stop_active_streams();
                int rc = pmod_proto_start(&g_pmod, "snapcast", cbuf + 15);
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, rc == 0 ? "SNAPCAST OK\n" : "SNAPCAST ERR\n");
            } else if (str_starts(cbuf, "proto rtp ")) {
                stop_active_streams();
                int rc = pmod_proto_start(&g_pmod, "rtp_udp", cbuf + 10);
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, rc == 0 ? "RTP OK\n" : "RTP ERR\n");
            } else if (str_eq(cbuf, "vga on")) {
                vga_set_mode(VGA_MODE_ON);
                update_vga_display(net_now_ms());
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "VGA ON\n");
            } else if (str_eq(cbuf, "vga off")) {
                vga_set_mode(VGA_MODE_OFF);
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "VGA SLEEP\n");
            } else if (str_eq(cbuf, "vga bars")) {
                vga_set_mode(VGA_MODE_BARS);
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "VGA BARS\n");
            } else if (str_eq(cbuf, "vga auto") || str_eq(cbuf, "vga ddc")) {
                vga_set_mode(VGA_MODE_AUTO);
                update_vga_display(net_now_ms());
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u,
                            vga_is_ddc_detected() ? "VGA DDC=OK ON\n" : "VGA DDC=NONE SLEEP\n");
            } else if (str_eq(cbuf, "vga status")) {
                int jl = get_vga_json((char *)(rsp + 16), sizeof(rsp) - 18u);
                tpay = (jl > 0) ? (uint32_t)jl : 0u;
                rsp[16u + tpay++] = '\n';
            } else if (str_eq(cbuf, "audio adc")) {
                char *o = (char *)(rsp + 16);
                uint32_t mx = sizeof(rsp) - 18u;
                static const char *const tags[4] = { "IN1=", "IN2=", "IN3=", "DCM1=" };
                int32_t avg_l[4] = { 0, 0, 0, 0 };
                int32_t avg_r[4] = { 0, 0, 0, 0 };
                uint32_t cnt_total = 0u;
                audio_dma_set_adc_en(1);
                for (int sel = 0; sel < 4; sel++) {
                    uint8_t inp = (sel == 3) ? 0u : (uint8_t)sel;
                    (void)wm8750_adc_select(inp, inp, sel == 3, 1);
                    uint32_t w0 = REG_TIME_US_LO;
                    while ((REG_TIME_US_LO - w0) < 15000u) {
                    }
                    uint32_t f0 = audio_dma_adc_frames();
                    int32_t sum_l = 0, sum_r = 0;
                    uint32_t got = 0u;
                    uint32_t last_f = f0;
                    uint32_t t_end = REG_TIME_US_LO + 10000u;
                    while (got < 16u && (int32_t)(t_end - REG_TIME_US_LO) > 0) {
                        uint32_t cur_f = audio_dma_adc_frames();
                        if (cur_f != last_f) {
                            int16_t al = 0, ar = 0;
                            audio_dma_get_adc_lr(&al, &ar);
                            sum_l += (int32_t)al;
                            sum_r += (int32_t)ar;
                            last_f = cur_f;
                            got++;
                        }
                    }
                    cnt_total += (audio_dma_adc_frames() - f0);
                    avg_l[sel] = (got > 0u) ? (sum_l / (int32_t)got) : 0;
                    avg_r[sel] = (got > 0u) ? (sum_r / (int32_t)got) : 0;
                }
                if (g_hp_sense_active) {
                    (void)wm8750_hp_sense_enable(1);
                    audio_dma_set_adc_en(1);
                } else {
                    (void)wm8750_adc_select(0u, 0u, 0, 0);
                    audio_dma_set_adc_en(0);
                }
                tpay = jstr(o, 0u, mx, "ADC cnt=");
                tpay = ji32(o, tpay, mx, (int32_t)cnt_total);
                for (int sel = 0; sel < 4; sel++) {
                    tpay = jstr(o, tpay, mx, " ");
                    tpay = jstr(o, tpay, mx, tags[sel]);
                    tpay = ji32(o, tpay, mx, avg_l[sel]);
                    tpay = jstr(o, tpay, mx, ",");
                    tpay = ji32(o, tpay, mx, avg_r[sel]);
                }
                tpay = jstr(o, tpay, mx, " hp=");
                tpay = ji32(o, tpay, mx, g_hp_present);
                tpay = jstr(o, tpay, mx, " route=");
                tpay = jstr(o, tpay, mx, g_route);
                tpay = jstr(o, tpay, mx, "/");
                tpay = jstr(o, tpay, mx, active_route_name());
                tpay = jstr(o, tpay, mx, "\n");
            } else {
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "ok\n");
            }
        }
    } else {
        rsp[3] = 2u;
    }
    (void)net_udp_send(src_ip, 5054u, src_port, rsp, 16u + tpay);
}

static void ws_send_err(int conn_id, const char *err)
{
    char msg[128];
    uint32_t p = jstr(msg, 0u, sizeof(msg), "{\"ok\":false,\"error\":\"");
    p = jesc(msg, p, sizeof(msg), err);
    p = jstr(msg, p, sizeof(msg), "\"}");
    (void)http_ws_send_text(conn_id, msg, p);
}

static void ws_abort_cleanup(void)
{
    if (!g_up_active)
        return;
    if (g_up_kind == 1 && vfs_is_mounted(&g_vfs)) {
        (void)vfs_close(&g_vfs, &g_up_file);
        (void)vfs_delete_recursive(&g_vfs, g_up_path);
    } else if (g_up_kind == 3 && g_vfs.spi_mounted) {
        (void)vfs_close(&g_vfs, &g_up_file);
        (void)vfs_spi_delete_recursive(&g_vfs, g_up_path);
    }
    g_up_active    = 0;
    g_up_kind      = 0;
    g_up_finishing = 0;
    g_up_pend_len  = 0u;
    g_up_pend_off  = 0u;
    g_up_conn      = -1;
}

static void ws_finalize_upload(void)
{
    char msg[256];
    int conn = g_up_conn;
    if (g_up_kind == 1 || g_up_kind == 3) {
        if (vfs_close(&g_vfs, &g_up_file) != 0) {
            ws_abort_cleanup();
            ws_send_err(conn, "close_failed");
            return;
        }
        uint32_t p = jstr(msg, 0u, sizeof(msg), "{\"ok\":true,\"op\":\"done\",\"path\":\"");
        p = jesc(msg, p, sizeof(msg), g_up_path);
        p = jstr(msg, p, sizeof(msg), "\",\"written\":");
        p = ji32(msg, p, sizeof(msg), (int32_t)g_up_written);
        p = jstr(msg, p, sizeof(msg), "}");
        (void)http_ws_send_text(conn, msg, p);
    } else if (g_up_kind == 2) {
        int rc = pmod_usb_handle_upload(&g_pmod_usb, g_up_name, (const uint8_t *)HTTP_STAGING_ADDR, g_up_written);
        if (rc < 0) {
            uint32_t p = jstr(msg, 0u, sizeof(msg), "{\"ok\":false,\"error\":\"pmod_load\",\"rc\":");
            p = ji32(msg, p, sizeof(msg), rc);
            p = jstr(msg, p, sizeof(msg), "}");
            (void)http_ws_send_text(conn, msg, p);
        } else {
            uint32_t p = jstr(msg, 0u, sizeof(msg), "{\"ok\":true,\"op\":\"done\",\"name\":\"");
            p = jesc(msg, p, sizeof(msg), g_up_name);
            p = jstr(msg, p, sizeof(msg), "\",\"written\":");
            p = ji32(msg, p, sizeof(msg), (int32_t)g_up_written);
            p = jstr(msg, p, sizeof(msg), "}");
            (void)http_ws_send_text(conn, msg, p);
        }
    }
    g_up_active    = 0;
    g_up_kind      = 0;
    g_up_finishing = 0;
    g_up_pend_len  = 0u;
    g_up_pend_off  = 0u;
}

static int ws_on_open(int conn_id, const char *path, const char *query, void *ctx)
{
    (void)query;
    (void)ctx;
    if (!str_eq(path, "/ws/upload") || g_up_active)
        return -1;
    g_up_conn      = conn_id;
    g_up_finishing = 0;
    g_up_pend_len  = 0u;
    g_up_pend_off  = 0u;
    return 0;
}

static void ws_on_frame(int conn_id, uint8_t opcode, const uint8_t *payload, uint32_t len, void *ctx)
{
    (void)ctx;
    if (opcode == 0x01u) {
        const char *jb = (const char *)payload;
        char op[24] = "";
        if (http_json_get_str(jb, "op", op, sizeof(op)) <= 0) {
            ws_send_err(conn_id, "bad_op");
            return;
        }
        if (str_eq(op, "start")) {
            char kind[16] = "usb";
            (void)http_json_get_str(jb, "kind", kind, sizeof(kind));
            int32_t sz = 0;
            (void)http_json_get_int(jb, "size", &sz);
            if (sz < 0) sz = 0;
            ws_abort_cleanup();
            g_up_conn    = conn_id;
            g_up_total   = (uint32_t)sz;
            g_up_written = 0u;
            if (str_eq(kind, "pmod")) {
                char nm[64] = "upload.pmod";
                (void)http_json_get_str(jb, "name", nm, sizeof(nm));
                (void)jstr(g_up_name, 0u, sizeof(g_up_name), nm);
                if (g_up_total == 0u || g_up_total > HTTP_MAX_BODY_SIZE) {
                    ws_send_err(conn_id, "too_large");
                    return;
                }
                g_up_kind   = 2;
                g_up_active = 1;
            } else if (str_eq(kind, "spifs")) {
                char upath[160] = "";
                if (http_json_get_str(jb, "path", upath, sizeof(upath)) <= 1 ||
                    upath[0] != '/' || str_eq(upath, "/") || path_has_dotdot(upath)) {
                    ws_send_err(conn_id, "bad_path");
                    return;
                }
                if (!g_vfs.spi_mounted) {
                    ws_send_err(conn_id, "spifs_unavailable");
                    return;
                }
                (void)jstr(g_up_path, 0u, sizeof(g_up_path), upath);
                if (vfs_spi_create(&g_vfs, g_up_path, &g_up_file) != 0) {
                    ws_send_err(conn_id, "create_failed");
                    return;
                }
                g_up_kind   = 3;
                g_up_active = 1;
            } else {
                char upath[160] = "";
                if (http_json_get_str(jb, "path", upath, sizeof(upath)) <= 1 ||
                    upath[0] != '/' || str_eq(upath, "/")) {
                    ws_send_err(conn_id, "bad_path");
                    return;
                }
                if (!vfs_is_mounted(&g_vfs)) {
                    ws_send_err(conn_id, "usb_not_mounted");
                    return;
                }
                (void)jstr(g_up_path, 0u, sizeof(g_up_path), upath);
                if (vfs_create(&g_vfs, g_up_path, &g_up_file) != 0) {
                    ws_send_err(conn_id, "create_failed");
                    return;
                }
                g_up_kind   = 1;
                g_up_active = 1;
            }
            static const char ready_msg[] = "{\"ok\":true,\"op\":\"ready\",\"chunk\":4096}";
            (void)http_ws_send_text(conn_id, ready_msg, (uint32_t)(sizeof(ready_msg) - 1u));
            return;
        }
        if (str_eq(op, "finish")) {
            if (!g_up_active) {
                ws_send_err(conn_id, "not_active");
                return;
            }
            if (g_up_pend_len > 0u)
                g_up_finishing = 1;
            else
                ws_finalize_upload();
            return;
        }
        if (str_eq(op, "cancel")) {
            ws_abort_cleanup();
            static const char can_msg[] = "{\"ok\":true,\"op\":\"cancelled\"}";
            (void)http_ws_send_text(conn_id, can_msg, (uint32_t)(sizeof(can_msg) - 1u));
            return;
        }
        ws_send_err(conn_id, "unknown_op");
        return;
    }

    if (opcode == 0x02u) {
        if (!g_up_active || g_up_finishing || g_up_pend_len != 0u || len > sizeof(g_up_buf)) {
            ws_send_err(conn_id, "bad_chunk");
            return;
        }
        if (g_up_kind == 2 && (g_up_written + len) > HTTP_MAX_BODY_SIZE) {
            ws_abort_cleanup();
            ws_send_err(conn_id, "too_large");
            return;
        }
        memcpy(g_up_buf, payload, len);
        g_up_pend_len = len;
        g_up_pend_off = 0u;
    }
}

static void ws_on_close(int conn_id, void *ctx)
{
    (void)ctx;
    if (conn_id == g_up_conn)
        ws_abort_cleanup();
}

static int upload_service_pump(void)
{
    if (!g_up_active || (g_up_pend_len == 0u && !g_up_finishing))
        return 0;

    // Prioritize uninterrupted real-time audio playback over upload I/O
    stream_state_t st = stream_get_state();
    if (st == STREAM_BUFFERING)
        return 0;
    if (st == STREAM_PLAYING) {
        if (stream_get_dma_fill() < (stream_get_dma_size() / 2u))
            return 0;
        if (g_up_kind == 1 && g_usb_playing && stream_in_avail() < 16384u)
            return 0;
    }

    if (g_up_pend_len > 0u) {
        uint32_t rem  = g_up_pend_len - g_up_pend_off;
        uint32_t cap  = (st == STREAM_PLAYING) ? 512u : 4096u;
        uint32_t take = (rem < cap) ? rem : cap;

        if (g_up_kind == 1 || g_up_kind == 3) {
            int mounted_ok = (g_up_kind == 1) ? vfs_is_mounted(&g_vfs) : (g_vfs.spi_mounted ? 1 : 0);
            if (!mounted_ok || vfs_write(&g_vfs, &g_up_file, g_up_buf + g_up_pend_off, take) < 0) {
                int conn = g_up_conn;
                ws_abort_cleanup();
                ws_send_err(conn, "write_failed");
                return 1;
            }
        } else if (g_up_kind == 2) {
            if ((g_up_written + take) > HTTP_MAX_BODY_SIZE) {
                int conn = g_up_conn;
                ws_abort_cleanup();
                ws_send_err(conn, "too_large");
                return 1;
            }
            memcpy((uint8_t *)HTTP_STAGING_ADDR + g_up_written, g_up_buf + g_up_pend_off, take);
        }

        g_up_pend_off += take;
        g_up_written  += take;
        if (g_up_pend_off >= g_up_pend_len) {
            g_up_pend_len = 0u;
            g_up_pend_off = 0u;
            char ack[128];
            uint32_t p = jstr(ack, 0u, sizeof(ack), "{\"ok\":true,\"op\":\"ack\",\"written\":");
            p = ji32(ack, p, sizeof(ack), (int32_t)g_up_written);
            p = jstr(ack, p, sizeof(ack), ",\"total\":");
            p = ji32(ack, p, sizeof(ack), (int32_t)g_up_total);
            p = jstr(ack, p, sizeof(ack), "}");
            (void)http_ws_send_text(g_up_conn, ack, p);
        }
    }

    if (g_up_pend_len == 0u && g_up_finishing)
        ws_finalize_upload();
    return 1;
}

void app_trap_handler(void)
{
    app_log("NET_APP TRAP\n");
    for (;;)
        REG_GPIO_OUT = GPIO_BASE_RST_MASK | LED_RED_BIT;
}

static void on_before_pmod_unload(const char *slot_name)
{
    int sl = pmod_is_loaded(&g_pmod, slot_name);
    if (sl < 0)
        return;
    if (g_pmod.tls_active && (int)g_pmod.tls_slot_idx == sl) {
        stop_active_streams();
        return;
    }
    for (int p = 0; p < (int)PMOD_MAX_PROTOS; p++) {
        if (g_pmod.protos[p].active && (int)g_pmod.protos[p].slot_idx == sl &&
            g_pmod.protos[p].running) {
            stop_active_streams();
            break;
        }
    }
}

static void init_pmod_usb_mgr(void)
{
    g_pmod_usb.mgr              = &g_pmod;
    g_pmod_usb.fs               = &g_vfs;
    g_pmod_usb.stage_buf        = (uint8_t *)HTTP_STAGING_ADDR;
    g_pmod_usb.stage_cap        = HTTP_MAX_BODY_SIZE;
    g_pmod_usb.load_fn          = pmod_load;
    g_pmod_usb.on_before_unload = on_before_pmod_unload;
    g_pmod_usb.log_fn           = app_log;
}

static void pump_audio_highest_priority(uint32_t *cpu_audio_us, uint32_t *cpu_busy_us)
{
    uint32_t fr0 = stream_get_frames_decoded(), av0 = stream_in_avail();
    uint32_t t0  = REG_TIME_US_LO;
    stream_pump();
    if (g_pl.active && g_pl.awaiting_eos && !g_usb_playing && stream_get_state() == STREAM_IDLE)
        (void)pl_on_track_eos(&g_pl);
    uint32_t dt = REG_TIME_US_LO - t0;
    if (stream_get_frames_decoded() != fr0 || stream_in_avail() != av0 || dt >= 60u) {
        *cpu_audio_us += dt;
        *cpu_busy_us  += dt;
    }
}

void app_main(void)
{
    __asm__ volatile("csrw 0x320, zero");
    REG_GPIO_OUT = GPIO_BASE_RST_MASK | LED_BLUE_BIT;

    app_log("PANOTUNE M5b NET RECEIVER START\n");

    pmod_mgr_init(&g_pmod, app_log);
    vfs_init(&g_vfs, &g_fs);
    init_pmod_usb_mgr();
    pl_mgr_init(&g_pl, &g_vfs, g_pl_io_buf, sizeof(g_pl_io_buf));
    g_pl.play_local_fn = pl_play_local_cb;
    g_pl.play_http_fn  = pl_play_http_cb;
    g_pl.stop_fn       = pl_stop_cb;
    init_pmod_net_api();
    (void)idt_set_rate_family(0);
    (void)idt_wait_lock(12288u, 300u);
    g_wm_ok = (wm8750_init(48000u, 0) == 0);
    if (g_wm_ok) {
        (void)wm8750_set_volume(g_vol);
        (void)wm8750_set_mute(0);
#ifndef SIM_M5B_SELFTEST
        g_hp_sense_active = (wm8750_hp_sense_enable(1) == 0);
        if (g_hp_sense_active)
            audio_dma_set_adc_en(1);
#endif
        apply_audio_route();
    }
    stream_init();
    sync_mono_mode();
    stream_bind_pmod(&g_pmod);

    static const uint8_t default_mac[6] = {0x00u, 0x1Cu, 0x02u, 0xBEu, 0xEFu, 0x99u};
    uint8_t mac[6];
    memcpy(mac, default_mac, 6u);
    uint32_t ip = 0u, mask = 0xFFFFFF00u, gw = 0u;

    (void)spi_flash_wakeup();
    g_cfg_valid = (ptcf_load(&g_cfg) == 0);
    if (!g_cfg_valid && BOARD_IS_G2C()) {
        uint8_t fac[3];
        spi_flash_read(G2C_FACTORY_MAC_OFFSET_A, fac, 3u);
        if ((fac[0] | fac[1] | fac[2]) == 0u || (fac[0] & fac[1] & fac[2]) == 0xFFu)
            spi_flash_read(G2C_FACTORY_MAC_OFFSET_B, fac, 3u);
        if ((fac[0] | fac[1] | fac[2]) != 0u && (fac[0] & fac[1] & fac[2]) != 0xFFu) {
            mac[0] = 0x00u; mac[1] = 0x1Cu; mac[2] = 0x02u;
            mac[3] = fac[0]; mac[4] = fac[1]; mac[5] = fac[2];
        }
    } else if (!g_cfg_valid && BOARD_IS_G2()) {
        uint8_t fac[3];
        spi_flash_read(G2_FACTORY_MAC_OFFSET, fac, 3u);
        if ((fac[0] | fac[1] | fac[2]) != 0u && (fac[0] & fac[1] & fac[2]) != 0xFFu) {
            mac[0] = 0x00u; mac[1] = 0x1Cu; mac[2] = 0x02u;
            mac[3] = fac[0]; mac[4] = fac[1]; mac[5] = fac[2];
        }
    }
    if (vfs_spi_init(&g_vfs, &g_spi_vfs_ops) == 0 && g_vfs.spi_mounted)
        app_log(BOARD_IS_G2C() ? "SPIFS MOUNT OK (1.125 MB)\n" : (BOARD_IS_G2() ? "SPIFS MOUNT OK (6.25 MB)\n" : "SPIFS MOUNT OK (3 MB)\n"));
    else if (!g_vfs.spi_present)
        app_log("SPIFS SKIP (1 MB flash)\n");
    else
        app_log("SPIFS INIT ERR\n");
    led_fx_init((g_cfg_valid && ((g_cfg.ext_flags & PTCF_EXT_F_LED) != 0u)) ? g_cfg.led_states : 0);
    clock_cron_init(net_now_ms());
    if (g_cfg_valid) {
        clock_cron_apply_cfg(g_cfg.ntp_enabled, g_cfg.ntp_server,
                             g_cfg.ntp_hour, g_cfg.ntp_minute,
                             g_cfg.tz_offset_min,
                             g_cfg.vga_clock_en, g_cfg.vga_clock_24h);
    } else {
        clock_cron_apply_cfg(0, "pool.ntp.org", 3u, 0u, 0, 0, 1);
    }
    static const ota_ops_t ota_ops = {
        .now_ms                  = ota_now_ms_cb,
        .net_ready               = ota_net_ready_cb,
        .stream_is_idle_or_standby = ota_stream_idle_cb,
        .stop_playback           = ota_stop_playback_cb,
        .get_gw_rev              = ota_get_gw_rev_cb,
        .get_fw_version          = ota_get_fw_ver_cb,
        .read_flash              = ota_read_flash_cb,
        .write_flash_image       = ota_write_flash_cb,
        .https_fetch_url         = ota_https_fetch_url_cb,
        .https_fetch_stream      = ota_https_fetch_stream_cb,
        .save_cfg_gw_pending     = ota_save_cfg_gw_pending_cb,
        .schedule_reboot         = ota_schedule_reboot_cb,
        .log_fn                  = app_log,
        .vfs                     = &g_vfs,
        .pmod                    = &g_pmod,
        .pmod_usb                = &g_pmod_usb,
        .stage_buf               = (uint8_t *)(uintptr_t)OTA_STAGE_ADDR,
        .stage_cap               = OTA_STAGE_SIZE
    };
    ota_mgr_init(&ota_ops);
    if (g_cfg_valid) {
        if (g_cfg.ota_gw_reboot_pending && REG_GW_GIT_REV != g_cfg.ota_gw_prev_rev) {
            g_cfg.ota_gw_reboot_pending = 0u;
            g_cfg.ota_gw_prev_rev       = 0u;
            (void)ptcf_save(&g_cfg, 0);
        }
        ota_mgr_apply_cfg(g_cfg.ota_mode, g_cfg.ota_hour, g_cfg.ota_minute,
                          g_cfg.ota_url, g_cfg.ota_gw_reboot_pending, g_cfg.ota_gw_prev_rev);
    } else {
        ota_mgr_apply_cfg(OTA_MODE_DISABLED, 4u, 0u, OTA_DEFAULT_URL, 0u, 0u);
    }
    g_vga_show_dev_name = (g_cfg_valid && g_cfg.vga_show_dev_name) ? 1u : 0u;
    apply_device_identity(g_cfg_valid ? g_cfg.device_name : "", g_cfg_valid ? g_cfg.hostname : "", 0);
    if (g_cfg_valid) {
        memcpy(mac, g_cfg.mac, 6u);
        if ((g_cfg.flags & 1u) != 0u && g_cfg.static_ip != 0u) {
            ip   = g_cfg.static_ip;
            mask = g_cfg.static_mask;
            gw   = g_cfg.static_gw;
        }
    }

    const boot_info_t *bi = (const boot_info_t *)BOOT_INFO_UNCACHED;
    if (ip == 0u && bi->magic == BOOT_INFO_MAGIC && bi->version == BOOT_INFO_VERSION && bi->ip_addr != 0u) {
        if (!g_cfg_valid) {
            memcpy(mac, bi->mac, 6u);
            ip   = bi->ip_addr;
            mask = bi->netmask;
            gw   = bi->gateway;
        } else {
            int same_mac = 1;
            for (int i = 0; i < 6; i++) {
                if (bi->mac[i] != g_cfg.mac[i]) {
                    same_mac = 0;
                    break;
                }
            }
            if (same_mac) {
                ip   = bi->ip_addr;
                mask = bi->netmask;
                gw   = bi->gateway;
            }
        }
    }

    if (BOARD_IS_G2()) {
        eth_phy_detect();
        (void)eth_phy_link_up();
    }
    net_init(mac, ip, mask, gw, gw);
    net_mdns_set_identity(g_host_eff, g_dev_name_eff);
    (void)net_udp_bind(5054u, on_udp_ctrl, 0);

    static http_app_ops_t hops = {
        .get_status_json = get_status_json,
        .handle_api      = handle_api,
        .get_raw         = get_raw_handler,
        .ws_on_open      = ws_on_open,
        .ws_on_frame     = ws_on_frame,
        .ws_on_close     = ws_on_close,
        .index_gz        = g_webui_index_gz,
        .index_gz_len    = 0u,
        .ctx             = 0
    };
    hops.index_gz_len = g_webui_index_gz_len;
    http_server_init(&hops);
#if !defined(SIM_M5B_SELFTEST) || defined(SIM_M15_USB)
    usb_bringup(1);
#else
    if (vfs_is_mounted(&g_vfs))
        pmod_usb_autoload(&g_pmod_usb);
#endif
    vga_init();
    eth_phy_detect();
    poll_eth_net_info(net_now_ms(), 1);
    if (g_cfg_valid) {
        vga_set_vu_mode(g_cfg.vga_vu_mode);
        vga_set_led_theme(g_cfg.vga_led_theme);
        vga_set_vu_style(g_cfg.vga_vu_style);
        vga_set_vu_theme(g_cfg.vga_vu_theme);
        vga_set_vu_hue(g_cfg.vga_vu_hue);
        vga_set_vu_led_theme(g_cfg.vga_vu_led_theme);
        vga_set_ui_theme(g_cfg.vga_ui_theme);
        if (vga_ui_theme_tints_art(g_cfg.vga_ui_theme))
            vga_reblit_art_sync();
    }

    spi_flash_set_yield_fn(spi_flash_audio_yield);

    int announced_ip = 0;
    uint32_t next_vu_ms = net_now_ms();
    uint32_t next_led_ms = next_vu_ms;
    uint32_t next_ptcf_ms = next_vu_ms;
    uint32_t cpu_win_t0 = REG_TIME_US_LO;
    uint32_t cpu_busy_us = 0u;
    uint32_t cpu_audio_us = 0u;
    for (;;) {
        if (g_fl_active && (uint32_t)(net_now_ms() - g_fl_last_ms) > 30000u)
            g_fl_active = 0;

        /* Tier 1 (Highest Priority): Audio decode fills DMA output buffer until full or needing input */
        if (!g_fl_active)
            pump_audio_highest_priority(&cpu_audio_us, &cpu_busy_us);

        /* Tier 2: Audio input feeders (Ethernet/protocols/USB) followed immediately by audio decode */
        uint32_t rx0 = net_rx_count(), tx0 = net_tx_count();
        uint32_t loop_rx0 = rx0;
        uint32_t t0 = REG_TIME_US_LO;
        net_poll();
        uint32_t dt = REG_TIME_US_LO - t0;
        if (net_rx_count() != rx0 || net_tx_count() != tx0)
            cpu_busy_us += dt;

        if (!announced_ip && net_is_ready()) {
            poll_eth_net_info(net_now_ms(), 0);
            static char line[48];
            uint32_t p = jstr(line, 0u, sizeof(line), "NET READY ");
            p = jip(line, p, sizeof(line), net_get_ip());
            (void)jstr(line, p, sizeof(line), "\n");
            app_log(line);
            announced_ip = 1;
        }

        if (!g_fl_active) {
            uint32_t av_pre_feed = stream_in_avail();
            uint32_t bi0 = stream_get_bytes_in();
            rx0 = net_rx_count(); tx0 = net_tx_count();
            t0 = REG_TIME_US_LO;
            pmod_proto_poll_all(&g_pmod);
            dt = REG_TIME_US_LO - t0;
            if (stream_get_bytes_in() != bi0 || net_rx_count() != rx0 || net_tx_count() != tx0 || dt >= 60u)
                cpu_busy_us += dt;

            t0 = REG_TIME_US_LO;
            if (usb_stream_pump())
                cpu_busy_us += (REG_TIME_US_LO - t0);

            if (stream_in_avail() != av_pre_feed || stream_get_state() == STREAM_BUFFERING)
                pump_audio_highest_priority(&cpu_audio_us, &cpu_busy_us);
        }

        /* Tier 3: Interactive control, HTTP/WS, HID, VGA/VU, and LED effects */
        t0 = REG_TIME_US_LO;
        if (http_server_poll())
            cpu_busy_us += (REG_TIME_US_LO - t0);

        if (g_reboot_at_ms != 0u && (int32_t)(net_now_ms() - g_reboot_at_ms) >= 0) {
            flush_deferred_ptcf_save();
            REG_SOFT_RESET = 0x52535401u;
        }

        t0 = REG_TIME_US_LO;
        if (usb_hid_service())
            cpu_busy_us += (REG_TIME_US_LO - t0);

        /* Tier 4 (Lowest Priority Background): uploads & artwork slices only when network RX is quiet */
        if (!g_fl_active && net_rx_count() == loop_rx0) {
            t0 = REG_TIME_US_LO;
            if (upload_service_pump())
                cpu_busy_us += (REG_TIME_US_LO - t0);

            t0 = REG_TIME_US_LO;
            if (art_service_pump(0))
                cpu_busy_us += (REG_TIME_US_LO - t0);
        }

        uint32_t ms_now = net_now_ms();
        if ((int32_t)(ms_now - next_vu_ms) >= 0) {
            t0 = REG_TIME_US_LO;
            poll_eth_net_info(ms_now, 0);
            clock_cron_poll(ms_now, net_is_ready());
            ota_mgr_poll(ms_now);
            poll_hp_detect();
            audio_dma_get_peaks_ex(&g_vu_l, &g_vu_r,
                                   &g_vu_bass_l, &g_vu_bass_r,
                                   &g_vu_treb_l, &g_vu_treb_r, 1);
            update_vga_display(ms_now);
            cpu_busy_us += (REG_TIME_US_LO - t0);
            next_vu_ms = ms_now + 100u;
        }
        if ((int32_t)(ms_now - next_led_ms) >= 0) {
            t0 = REG_TIME_US_LO;
            led_fx_tick(ms_now, get_cur_led_state(), (g_vu_l > g_vu_r) ? g_vu_l : g_vu_r);
            sync_vga_led_palette_now();
            cpu_busy_us += (REG_TIME_US_LO - t0);
            next_led_ms = ms_now + 30u;
        }
        if (!g_fl_active && (int32_t)(ms_now - next_ptcf_ms) >= 0) {
            t0 = REG_TIME_US_LO;
            int busy0 = ptcf_save_async_busy();
            if (g_ptcf_defer_dirty && (int32_t)(ms_now - g_ptcf_defer_due_ms) >= 0) {
                g_ptcf_defer_dirty = 0;
                (void)ptcf_save_async_start(&g_cfg);
            }
            (void)ptcf_save_async_poll();
            dt = REG_TIME_US_LO - t0;
            if (busy0 || ptcf_save_async_busy() || dt >= 60u)
                cpu_busy_us += dt;
            next_ptcf_ms = ms_now + 5u;
        }

        uint32_t win_us = REG_TIME_US_LO - cpu_win_t0;
        if (win_us >= 200000u) {
            uint32_t busy = (cpu_busy_us > win_us) ? win_us : cpu_busy_us;
            uint32_t aud_u = (cpu_audio_us > busy) ? busy : cpu_audio_us;
            uint32_t tot_p = (busy * 100u + (win_us >> 1)) / win_us;
            uint32_t aud_p = (aud_u * 100u + (win_us >> 1)) / win_us;
            if (tot_p > 100u) tot_p = 100u;
            if (aud_p > tot_p) aud_p = tot_p;
            g_cpu_tot_pct = (uint8_t)tot_p;
            g_cpu_aud_pct = (uint8_t)aud_p;
            g_cpu_hist_tot[g_cpu_hist_wr] = g_cpu_tot_pct;
            g_cpu_hist_aud[g_cpu_hist_wr] = g_cpu_aud_pct;
            g_cpu_hist_wr = (uint16_t)((g_cpu_hist_wr + 1u) % CPU_HIST_LEN);
            if (g_cpu_hist_cnt < CPU_HIST_LEN)
                g_cpu_hist_cnt++;
            cpu_busy_us  = 0u;
            cpu_audio_us = 0u;
            cpu_win_t0   = REG_TIME_US_LO;
        }
    }
}
