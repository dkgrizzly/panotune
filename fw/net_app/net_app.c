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
#include "pmod_loader.h"
#include "net_stack.h"
#include "http_server.h"
#include "stream_engine.h"
#include "proto_http_stream.h"
#include "proto_slimproto.h"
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
static panotune_cfg_t g_cfg;
static int            g_cfg_valid = 0;
static int            g_wm_ok     = 0;

static uint8_t        g_vol       = 85u;
static int8_t         g_bass      = 0;
static int8_t         g_treble    = 0;
static int            g_mute      = 0;
static char           g_route[12] = "both";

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

static uint32_t ji32(char *dst, uint32_t pos, uint32_t max, int32_t v)
{
    char tmp[16];
    int n = 0;
    if (v < 0 && pos + 1u < max) {
        dst[pos++] = '-';
        v = -v;
    }
    uint32_t uv = (uint32_t)v;
    if (uv == 0u) tmp[n++] = '0';
    while (uv > 0u) {
        tmp[n++] = (char)('0' + (uv % 10u));
        uv /= 10u;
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

static int parse_mac(const char *s, uint8_t out[6])
{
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
    return (idx == 6 && *s == 0) ? 0 : -1;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) { a++; b++; }
    return (*a == 0 && *b == 0);
}

static int get_status_json(char *out, uint32_t max_len, void *ctx)
{
    (void)ctx;
    uint8_t mac[6];
    net_get_mac(mac);
    uint16_t pl = 0u, pr = 0u;
    audio_dma_get_peaks(&pl, &pr, 0);

    uint32_t p = 0u;
    p = jstr(out, p, max_len, "{\"ip\":\""); p = jip(out, p, max_len, net_get_ip());
    p = jstr(out, p, max_len, "\",\"mac\":\""); p = jmac(out, p, max_len, mac);
    p = jstr(out, p, max_len, "\",\"wm_ok\":"); p = ji32(out, p, max_len, g_wm_ok);
    p = jstr(out, p, max_len, ",\"state\":\""); p = jstr(out, p, max_len, stream_state_name());
    p = jstr(out, p, max_len, "\",\"proto\":\""); p = jesc(out, p, max_len, stream_get_proto());
    p = jstr(out, p, max_len, "\",\"codec\":\""); p = jstr(out, p, max_len, stream_codec_name());
    p = jstr(out, p, max_len, "\",\"rate\":"); p = ji32(out, p, max_len, (int32_t)stream_get_rate());
    p = jstr(out, p, max_len, ",\"title\":\""); p = jesc(out, p, max_len, stream_get_title());
    p = jstr(out, p, max_len, "\",\"url\":\""); p = jesc(out, p, max_len, stream_get_url());
    p = jstr(out, p, max_len, "\",\"vol\":"); p = ji32(out, p, max_len, wm8750_get_volume());
    p = jstr(out, p, max_len, ",\"mute\":"); p = ji32(out, p, max_len, wm8750_get_mute());
    p = jstr(out, p, max_len, ",\"bass\":"); p = ji32(out, p, max_len, g_bass);
    p = jstr(out, p, max_len, ",\"treble\":"); p = ji32(out, p, max_len, g_treble);
    p = jstr(out, p, max_len, ",\"route\":\""); p = jstr(out, p, max_len, g_route);
    p = jstr(out, p, max_len, "\",\"peak_l\":"); p = ji32(out, p, max_len, pl);
    p = jstr(out, p, max_len, ",\"peak_r\":"); p = ji32(out, p, max_len, pr);
    p = jstr(out, p, max_len, ",\"frames\":"); p = ji32(out, p, max_len, (int32_t)stream_get_frames_decoded());
    p = jstr(out, p, max_len, ",\"bytes_in\":"); p = ji32(out, p, max_len, (int32_t)stream_get_bytes_in());
    p = jstr(out, p, max_len, ",\"underruns\":"); p = ji32(out, p, max_len, (int32_t)REG_AUD_UNDERRUNS);
    p = jstr(out, p, max_len, "}");
    return (int)p;
}

static void stop_active_streams(void)
{
    proto_http_stop();
    proto_slim_stop();
    stream_stop();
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

    if (str_eq(method, "GET") && str_eq(path, "/api/usb/files"))
        return (int)jstr(json_out, 0u, max_json, "{\"mounted\":false,\"files\":[]}");

    if (str_eq(method, "POST") && str_eq(path, "/api/usb/play")) {
        stop_active_streams();
        (void)stream_play_clip("builtin");
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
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
            if (str_eq(rt, "hp")) {
                (void)wm8750_set_route(WM8750_ROUTE_HEADPHONE);
                (void)jstr(g_route, 0u, sizeof(g_route), "hp");
            } else if (str_eq(rt, "spk")) {
                (void)wm8750_set_route(WM8750_ROUTE_SPEAKER);
                (void)jstr(g_route, 0u, sizeof(g_route), "spk");
            } else {
                (void)wm8750_set_route(WM8750_ROUTE_BOTH);
                (void)jstr(g_route, 0u, sizeof(g_route), "both");
            }
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/http")) {
        char url[160];
        if (http_json_get_str(jb, "url", url, sizeof(url)) < 8) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"error\":\"bad_url\"}");
        }
        stop_active_streams();
        if (proto_http_start(url) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"error\":\"connect_failed\"}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/stream/slim")) {
        char host[96];
        int32_t port = 3483;
        if (http_json_get_str(jb, "host", host, sizeof(host)) < 1) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"error\":\"bad_host\"}");
        }
        (void)http_json_get_int(jb, "port", &port);
        stop_active_streams();
        if (proto_slim_connect(host, (uint16_t)port) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"error\":\"connect_failed\"}");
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
        p = jstr(json_out, p, max_json, "],\"codec\":\"");
        p = jesc(json_out, p, max_json, g_pmod.codec_name);
        p = jstr(json_out, p, max_json, "\",\"overrides\":");
        p = ji32(json_out, p, max_json, (int32_t)g_pmod.codec_overrides);
        p = jstr(json_out, p, max_json, "}");
        return (int)p;
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/modules/upload")) {
        char mname[24] = "upload.pmod";
        (void)http_query_get_param(query, "name", mname, sizeof(mname));
        int rc = pmod_load(&g_pmod, mname, body, body_len);
        if (rc != 0) {
            *status_code_out = 400;
            uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":false,\"rc\":");
            p = ji32(json_out, p, max_json, rc);
            return (int)jstr(json_out, p, max_json, "}");
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"name\":\"");
        p = jesc(json_out, p, max_json, mname);
        return (int)jstr(json_out, p, max_json, "\"}");
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/modules/unload")) {
        char mname[24];
        if (http_json_get_str(jb, "name", mname, sizeof(mname)) < 1 || pmod_unload(&g_pmod, mname) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false}");
        }
        return (int)jstr(json_out, 0u, max_json, "{\"ok\":true}");
    }

    if (str_eq(method, "GET") && str_eq(path, "/api/config")) {
        uint8_t cur_mac[6];
        net_get_mac(cur_mac);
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
        p = jstr(json_out, p, max_json, "\"}");
        return (int)p;
    }

    if (str_eq(method, "POST") && str_eq(path, "/api/config/factory")) {
        char dry_s[8] = "";
        int dry = (http_query_get_param(query, "dry_run", dry_s, sizeof(dry_s)) >= 0 && dry_s[0] == '1');
        panotune_cfg_t nc;
        memset(&nc, 0, sizeof(nc));
        net_get_mac(nc.mac);
        char sbuf[32];
        if (http_json_get_str(jb, "mac", sbuf, sizeof(sbuf)) >= 11 && parse_mac(sbuf, nc.mac) != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"bad_mac\"}");
        }
        int32_t fl = 0;
        if (http_json_get_int(jb, "flags", &fl) == 0) nc.flags = (uint16_t)fl;
        uint32_t ipv = 0u;
        if (http_json_get_str(jb, "ip", sbuf, sizeof(sbuf)) >= 7 && net_parse_ipv4(sbuf, &ipv) == 0)
            nc.static_ip = ipv;
        if (http_json_get_str(jb, "mask", sbuf, sizeof(sbuf)) >= 7 && net_parse_ipv4(sbuf, &ipv) == 0)
            nc.static_mask = ipv;
        if (http_json_get_str(jb, "gw", sbuf, sizeof(sbuf)) >= 7 && net_parse_ipv4(sbuf, &ipv) == 0)
            nc.static_gw = ipv;
        int rc = ptcf_save(&nc, dry);
        if (rc != 0) {
            *status_code_out = 400;
            return (int)jstr(json_out, 0u, max_json, "{\"ok\":false,\"error\":\"flash_err\"}");
        }
        if (!dry) {
            if (ptcf_load(&g_cfg) == 0)
                g_cfg_valid = 1;
        }
        uint32_t p = jstr(json_out, 0u, max_json, "{\"ok\":true,\"dry_run\":");
        p = jstr(json_out, p, max_json, dry ? "true" : "false");
        return (int)jstr(json_out, p, max_json, "}");
    }

    return 0;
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
        rsp[23] = (uint8_t)((REG_ETH_STATUS & ETH_STAT_PHY_LINK) ? 1u : 0u);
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
            } else {
                tpay = jstr((char *)(rsp + 16), 0u, sizeof(rsp) - 16u, "ok\n");
            }
        }
    } else {
        rsp[3] = 2u;
    }
    (void)net_udp_send(src_ip, 5054u, src_port, rsp, 16u + tpay);
}

void app_trap_handler(void)
{
    app_log("NET_APP TRAP\n");
    for (;;)
        REG_GPIO_OUT = GPIO_BASE_RST_MASK | LED_RED_BIT;
}

void app_main(void)
{
    __asm__ volatile("csrw 0x320, zero");
    REG_GPIO_OUT = GPIO_BASE_RST_MASK | LED_BLUE_BIT;

    app_log("PANOTUNE M5b NET RECEIVER START\n");

    pmod_mgr_init(&g_pmod, app_log);
    (void)idt_set_rate_family(0);
    (void)idt_wait_lock(12288u, 300u);
    g_wm_ok = (wm8750_init(48000u, 0) == 0);
    if (g_wm_ok) {
        (void)wm8750_set_route(WM8750_ROUTE_BOTH);
        (void)wm8750_set_volume(g_vol);
        (void)wm8750_set_mute(0);
    }
    stream_init();

    static const uint8_t default_mac[6] = {0x00u, 0x1Cu, 0x02u, 0xBEu, 0xEFu, 0x99u};
    uint8_t mac[6];
    memcpy(mac, default_mac, 6u);
    uint32_t ip = 0u, mask = 0xFFFFFF00u, gw = 0u;

    g_cfg_valid = (ptcf_load(&g_cfg) == 0);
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
        memcpy(mac, bi->mac, 6u);
        ip   = bi->ip_addr;
        mask = bi->netmask;
        gw   = bi->gateway;
    }

    net_init(mac, ip, mask, gw, gw);
    (void)net_udp_bind(5054u, on_udp_ctrl, 0);

    http_app_ops_t hops = {
        .get_status_json = get_status_json,
        .handle_api      = handle_api,
        .index_gz        = g_webui_index_gz,
        .index_gz_len    = g_webui_index_gz_len,
        .ctx             = 0
    };
    http_server_init(&hops);

    int announced_ip = 0;
    for (;;) {
        net_poll();
        if (!announced_ip && net_is_ready()) {
            char line[48];
            uint32_t p = jstr(line, 0u, sizeof(line), "NET READY ");
            p = jip(line, p, sizeof(line), net_get_ip());
            (void)jstr(line, p, sizeof(line), "\n");
            app_log(line);
            announced_ip = 1;
        }
        http_server_poll();
        proto_http_poll();
        proto_slim_poll();
        stream_pump();

        uint32_t now = REG_TIME_US_LO;
        uint32_t led = net_is_ready()
                       ? (((now >> 19) & 1u) ? LED_GREEN_BIT : 0u)
                       : (((now >> 18) & 1u) ? LED_BLUE_BIT : 0u);
        REG_GPIO_OUT = GPIO_BASE_RST_MASK | led;
    }
}
