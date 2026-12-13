// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune SNTPv4 Wall-Clock & Generic Cron-Like Task Scheduler (SPEC-015)

#include "clock_cron.h"
#ifndef CLOCK_HOST_TEST
#include "net_stack.h"
#endif

static uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* Freestanding 64-bit / 32-bit unsigned division to avoid libgcc helpers */
static uint64_t divmod_u64_u32(uint64_t n, uint32_t d, uint32_t *rem_out)
{
    uint64_t q = 0u;
    uint64_t r = 0u;
    for (int i = 0; i < 64; i++) {
        uint32_t msb = (uint32_t)((n >> 63) & 1u);
        n <<= 1;
        r = (r << 1) | msb;
        q <<= 1;
        if (r >= (uint64_t)d) {
            r -= (uint64_t)d;
            q |= 1u;
        }
    }
    if (rem_out)
        *rem_out = (uint32_t)r;
    return q;
}

static void put_2d(char *out, uint32_t v)
{
    out[0] = (char)('0' + (v / 10u) % 10u);
    out[1] = (char)('0' + (v % 10u));
}

static void put_4d(char *out, int32_t v)
{
    uint32_t uv = (v < 0) ? 0u : (uint32_t)v;
    out[0] = (char)('0' + (uv / 1000u) % 10u);
    out[1] = (char)('0' + (uv / 100u) % 10u);
    out[2] = (char)('0' + (uv / 10u) % 10u);
    out[3] = (char)('0' + (uv % 10u));
}

static void str_copy_z(char *dst, const char *src, uint32_t max_len)
{
    if (!dst || max_len == 0u)
        return;
    uint32_t i = 0u;
    if (src) {
        while (src[i] && i + 1u < max_len) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = 0;
}

void clock_epoch_to_tm(int64_t epoch_sec, clock_tm_t *out)
{
    if (!out)
        return;

    int32_t days = 0;
    uint32_t sod = 0u;
    if (epoch_sec >= 0) {
        uint64_t d = divmod_u64_u32((uint64_t)epoch_sec, 86400u, &sod);
        days = (int32_t)d;
    } else {
        uint64_t abs_e = (uint64_t)(-(epoch_sec + 1)) + 1ull;
        uint32_t rem = 0u;
        uint64_t d = divmod_u64_u32(abs_e, 86400u, &rem);
        if (rem == 0u) {
            days = -(int32_t)d;
            sod  = 0u;
        } else {
            days = -(int32_t)d - 1;
            sod  = 86400u - rem;
        }
    }

    out->hour   = (uint8_t)(sod / 3600u);
    sod         %= 3600u;
    out->minute = (uint8_t)(sod / 60u);
    out->second = (uint8_t)(sod % 60u);

    /* 1970-01-01 was Thursday (4) */
    int32_t dow = (days + 4) % 7;
    if (dow < 0)
        dow += 7;
    out->dow = (uint8_t)dow;

    /* Howard Hinnant civil-from-days algorithm in 32-bit signed/unsigned math */
    int32_t z   = days + 719468;
    int32_t era = ((z >= 0) ? z : (z - 146096)) / 146097;
    uint32_t doe = (uint32_t)(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int32_t y    = (int32_t)yoe + era * 400;
    uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    uint32_t mp  = (5u * doy + 2u) / 153u;
    uint32_t d   = doy - (153u * mp + 2u) / 5u + 1u;
    uint32_t m   = (mp < 10u) ? (mp + 3u) : (mp - 9u);
    if (m <= 2u)
        y += 1;

    out->year  = y;
    out->month = (uint8_t)m;
    out->day   = (uint8_t)d;
}

void clock_format_iso(int64_t epoch_sec, int16_t tz_offset_min, int utc_z, char out[26])
{
    if (!out)
        return;
    int64_t adj = epoch_sec + (utc_z ? 0 : ((int64_t)tz_offset_min * 60));
    clock_tm_t tm;
    clock_epoch_to_tm(adj, &tm);
    put_4d(out + 0, tm.year);
    out[4] = '-';
    put_2d(out + 5, tm.month);
    out[7] = '-';
    put_2d(out + 8, tm.day);
    out[10] = utc_z ? 'T' : ' ';
    put_2d(out + 11, tm.hour);
    out[13] = ':';
    put_2d(out + 14, tm.minute);
    out[16] = ':';
    put_2d(out + 17, tm.second);
    if (utc_z) {
        out[19] = 'Z';
        out[20] = 0;
    } else {
        out[19] = 0;
    }
}

void clock_format_vga(int64_t epoch_sec, int16_t tz_offset_min, int use_24h, char out[12])
{
    if (!out)
        return;
    clock_tm_t tm;
    clock_epoch_to_tm(epoch_sec + ((int64_t)tz_offset_min * 60), &tm);
    if (use_24h) {
        put_2d(out + 0, tm.hour);
        out[2] = ':';
        put_2d(out + 3, tm.minute);
        out[5] = 0;
        return;
    }

    uint8_t h12 = (uint8_t)(tm.hour % 12u);
    if (h12 == 0u)
        h12 = 12u;
    uint32_t p = 0u;
    if (h12 >= 10u) {
        out[p++] = (char)('0' + (h12 / 10u));
        out[p++] = (char)('0' + (h12 % 10u));
    } else {
        out[p++] = (char)('0' + h12);
    }
    out[p++] = ':';
    put_2d(out + p, tm.minute);
    p += 2u;
    out[p++] = ' ';
    out[p++] = (tm.hour >= 12u) ? 'P' : 'A';
    out[p++] = 'M';
    out[p]   = 0;
}

void sntp_build_request(uint8_t pkt[48], uint32_t tx_sec_ntp, uint32_t tx_frac)
{
    for (uint32_t i = 0u; i < 48u; i++)
        pkt[i] = 0u;
    pkt[0] = 0x23u; /* LI=0, VN=4, Mode=3 (client) */
    wr32be(pkt + 40u, tx_sec_ntp);
    wr32be(pkt + 44u, tx_frac);
}

int sntp_parse_response(const uint8_t *pkt, uint32_t len,
                        uint32_t expect_tx_sec, uint32_t expect_tx_frac,
                        uint64_t *utc_sec_out, uint32_t *frac_ms_out)
{
    if (!pkt || len < 48u || !utc_sec_out)
        return -1;
    uint8_t li   = (uint8_t)((pkt[0] >> 6) & 3u);
    uint8_t mode = (uint8_t)(pkt[0] & 7u);
    uint8_t stratum = pkt[1];
    if (li == 3u || mode != 4u || stratum == 0u)
        return -2;
    if (expect_tx_sec != 0u || expect_tx_frac != 0u) {
        if (rd32be(pkt + 24u) != expect_tx_sec || rd32be(pkt + 28u) != expect_tx_frac)
            return -3;
    }
    uint32_t tx_sec  = rd32be(pkt + 40u);
    uint32_t tx_frac = rd32be(pkt + 44u);
    if (tx_sec < CLOCK_NTP_EPOCH_OFFSET)
        return -4;

    *utc_sec_out = (uint64_t)(tx_sec - CLOCK_NTP_EPOCH_OFFSET);
    if (frac_ms_out)
        *frac_ms_out = (uint32_t)(((uint64_t)tx_frac * 1000u) >> 32);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Generic Cron Scheduler                                                    */
/* ------------------------------------------------------------------------- */
static cron_task_t g_cron_tasks[CRON_MAX_TASKS];

void cron_init(void)
{
    for (uint32_t i = 0u; i < CRON_MAX_TASKS; i++) {
        uint8_t *p = (uint8_t *)&g_cron_tasks[i];
        for (uint32_t b = 0u; b < (uint32_t)sizeof(cron_task_t); b++)
            p[b] = 0u;
    }
}

int cron_register(const char *name, int8_t minute, int8_t hour,
                  int8_t dom, int8_t month, int8_t dow,
                  int enabled, cron_cb_t cb, void *ctx)
{
    if (!cb)
        return -1;
    for (int i = 0; i < (int)CRON_MAX_TASKS; i++) {
        if (!g_cron_tasks[i].used) {
            cron_task_t *t = &g_cron_tasks[i];
            t->used          = 1u;
            t->enabled       = enabled ? 1u : 0u;
            t->has_fired     = 0u;
            t->last_fired_min = 0u;
            t->run_count     = 0u;
            t->minute        = minute;
            t->hour          = hour;
            t->dom           = dom;
            t->month         = month;
            t->dow           = dow;
            t->cb            = cb;
            t->ctx           = ctx;
            str_copy_z(t->name, name ? name : "task", CRON_NAME_MAX);
            return i;
        }
    }
    return -1;
}

int cron_update(int id, int8_t minute, int8_t hour,
                int8_t dom, int8_t month, int8_t dow, int enabled)
{
    if (id < 0 || id >= (int)CRON_MAX_TASKS || !g_cron_tasks[id].used)
        return -1;
    cron_task_t *t = &g_cron_tasks[id];
    t->minute  = minute;
    t->hour    = hour;
    t->dom     = dom;
    t->month   = month;
    t->dow     = dow;
    t->enabled = enabled ? 1u : 0u;
    return 0;
}

int cron_task_count(void)
{
    int cnt = 0;
    for (uint32_t i = 0u; i < CRON_MAX_TASKS; i++) {
        if (g_cron_tasks[i].used)
            cnt++;
    }
    return cnt;
}

const cron_task_t *cron_task_get(int id)
{
    if (id < 0 || id >= (int)CRON_MAX_TASKS || !g_cron_tasks[id].used)
        return 0;
    return &g_cron_tasks[id];
}

void cron_tick(uint64_t utc_epoch)
{
    clock_tm_t tm;
    clock_epoch_to_tm(utc_epoch, &tm);
    uint32_t cur_min = (uint32_t)divmod_u64_u32(utc_epoch, 60u, 0);

    for (uint32_t i = 0u; i < CRON_MAX_TASKS; i++) {
        cron_task_t *t = &g_cron_tasks[i];
        if (!t->used || !t->enabled || !t->cb)
            continue;
        if (t->minute >= 0 && (uint8_t)t->minute != tm.minute)
            continue;
        if (t->hour >= 0 && (uint8_t)t->hour != tm.hour)
            continue;
        if (t->dom >= 0 && (uint8_t)t->dom != tm.day)
            continue;
        if (t->month >= 0 && (uint8_t)t->month != tm.month)
            continue;
        if (t->dow >= 0 && (uint8_t)t->dow != tm.dow)
            continue;
        if (t->has_fired && t->last_fired_min == cur_min)
            continue;
        t->has_fired      = 1u;
        t->last_fired_min = cur_min;
        t->run_count++;
        t->cb(t->ctx);
    }
}

/* ------------------------------------------------------------------------- */
/* Wall-Clock & Non-Blocking SNTPv4 Engine                                   */
/* ------------------------------------------------------------------------- */
static uint8_t  g_clk_synced = 0u;
static uint64_t g_clk_utc_s  = 0u;
static uint32_t g_clk_ms_acc = 0u;
static uint32_t g_clk_last_ms = 0u;

static uint8_t  g_ntp_enabled   = 0u;
static uint8_t  g_ntp_hour      = 3u;
static uint8_t  g_ntp_minute    = 0u;
static uint8_t  g_vga_clk_en    = 0u;
static uint8_t  g_vga_clk_24h   = 1u;
static int16_t  g_tz_offset_min = 0;
static char     g_ntp_server[64] = "pool.ntp.org";

static clock_sync_state_t g_sntp_state = CLOCK_SYNC_IDLE;
#ifndef CLOCK_HOST_TEST
static uint32_t g_sntp_srv_ip     = 0u;
static uint32_t g_sntp_start_ms   = 0u;
static uint32_t g_sntp_retry_ms   = 0u;
static uint8_t  g_sntp_tries      = 0u;
static uint32_t g_sntp_tx_sec     = 0u;
static uint32_t g_sntp_tx_frac    = 0u;
static uint32_t g_sntp_seq        = 1u;
static uint8_t  g_sntp_bound      = 0u;
#endif
static uint32_t g_sntp_sync_count = 0u;
static uint32_t g_sntp_last_ok_ms = 0u;
static uint8_t  g_boot_sync_tried = 0u;
static int      g_ntp_cron_id     = -1;
static char     g_active_server[64] = "pool.ntp.org";

static void clock_advance_ms(uint32_t now_ms)
{
    uint32_t dt = now_ms - g_clk_last_ms;
    g_clk_last_ms = now_ms;
    if (!g_clk_synced || dt == 0u)
        return;
    g_clk_ms_acc += dt;
    while (g_clk_ms_acc >= 1000u) {
        g_clk_ms_acc -= 1000u;
        g_clk_utc_s++;
    }
}

void clock_set_utc(uint64_t utc_sec, uint32_t frac_ms, uint32_t now_ms)
{
    g_clk_utc_s   = utc_sec;
    g_clk_ms_acc  = (frac_ms < 1000u) ? frac_ms : 0u;
    g_clk_last_ms = now_ms;
    g_clk_synced  = 1u;
}

int clock_is_synced(void)
{
    return g_clk_synced ? 1 : 0;
}

uint64_t clock_now_utc(uint32_t now_ms)
{
    clock_advance_ms(now_ms);
    return g_clk_synced ? g_clk_utc_s : 0ull;
}

#ifndef CLOCK_HOST_TEST
static void sntp_unbind(void)
{
    if (g_sntp_bound) {
        net_udp_unbind(CLOCK_SNTP_LOCAL_PORT);
        g_sntp_bound = 0u;
    }
}

static void sntp_send_pkt(uint32_t now_ms)
{
    uint8_t pkt[48];
    g_sntp_seq++;
    uint64_t base_s = g_clk_synced ? clock_now_utc(now_ms) : (uint64_t)(now_ms / 1000u);
    g_sntp_tx_sec  = (uint32_t)(base_s + CLOCK_NTP_EPOCH_OFFSET);
    g_sntp_tx_frac = (now_ms * 2654435761u) ^ (g_sntp_seq * 0x9E3779B9u);
    if (g_sntp_tx_frac == 0u)
        g_sntp_tx_frac = 1u;
    sntp_build_request(pkt, g_sntp_tx_sec, g_sntp_tx_frac);
    (void)net_udp_send(g_sntp_srv_ip, CLOCK_SNTP_LOCAL_PORT, CLOCK_SNTP_PORT, pkt, sizeof(pkt));
}

static void on_sntp_udp_rx(uint32_t src_ip, uint16_t src_port,
                           const uint8_t *data, uint32_t len, void *ctx)
{
    (void)ctx;
    if (g_sntp_state != CLOCK_SYNC_WAIT || src_ip != g_sntp_srv_ip || src_port != CLOCK_SNTP_PORT)
        return;
    uint64_t utc_s = 0ull;
    uint32_t fms   = 0u;
    if (sntp_parse_response(data, len, g_sntp_tx_sec, g_sntp_tx_frac, &utc_s, &fms) == 0) {
        uint32_t now = net_now_ms();
        clock_set_utc(utc_s, fms, now);
        g_sntp_last_ok_ms = now;
        g_sntp_sync_count++;
        g_sntp_state = CLOCK_SYNC_OK;
        sntp_unbind();
    }
}

static int sntp_begin_udp(uint32_t now_ms, uint32_t srv_ip)
{
    sntp_unbind();
    if (net_udp_bind(CLOCK_SNTP_LOCAL_PORT, on_sntp_udp_rx, 0) != 0) {
        g_sntp_state = CLOCK_SYNC_ERR;
        return -1;
    }
    g_sntp_bound    = 1u;
    g_sntp_srv_ip   = srv_ip;
    g_sntp_state    = CLOCK_SYNC_WAIT;
    g_sntp_start_ms = now_ms;
    g_sntp_retry_ms = now_ms + 1500u;
    g_sntp_tries    = 1u;
    sntp_send_pkt(now_ms);
    return 0;
}
#endif

static void cron_ntp_cb(void *ctx)
{
    (void)ctx;
    (void)clock_sntp_sync_now(g_clk_last_ms, 0);
}

void clock_cron_init(uint32_t now_ms)
{
    g_clk_synced      = 0u;
    g_clk_utc_s       = 0ull;
    g_clk_ms_acc      = 0u;
    g_clk_last_ms     = now_ms;
    g_sntp_state      = CLOCK_SYNC_IDLE;
    g_sntp_sync_count = 0u;
    g_sntp_last_ok_ms = 0u;
    g_boot_sync_tried = 0u;
#ifndef CLOCK_HOST_TEST
    sntp_unbind();
#endif
    cron_init();
    g_ntp_cron_id = cron_register("ntp_sync", (int8_t)g_ntp_minute, (int8_t)g_ntp_hour,
                                  -1, -1, -1, g_ntp_enabled ? 1 : 0, cron_ntp_cb, 0);
}

void clock_cron_apply_cfg(int enabled, const char *server,
                          uint8_t hour, uint8_t minute,
                          int16_t tz_offset_min,
                          int vga_en, int vga_24h)
{
    g_ntp_enabled   = enabled ? 1u : 0u;
    g_ntp_hour      = (hour <= 23u) ? hour : 3u;
    g_ntp_minute    = (minute <= 59u) ? minute : 0u;
    g_tz_offset_min = (tz_offset_min >= -720 && tz_offset_min <= 840) ? tz_offset_min : 0;
    g_vga_clk_en    = vga_en ? 1u : 0u;
    g_vga_clk_24h   = vga_24h ? 1u : 0u;
    if (server && server[0])
        str_copy_z(g_ntp_server, server, sizeof(g_ntp_server));
    else
        str_copy_z(g_ntp_server, "pool.ntp.org", sizeof(g_ntp_server));

    if (g_ntp_cron_id >= 0) {
        (void)cron_update(g_ntp_cron_id, (int8_t)g_ntp_minute, (int8_t)g_ntp_hour,
                          -1, -1, -1, g_ntp_enabled ? 1 : 0);
    }
}

int clock_sntp_sync_now(uint32_t now_ms, const char *server_override)
{
    const char *srv = (server_override && server_override[0]) ? server_override : g_ntp_server;
    if (!srv || !srv[0])
        return -1;
    str_copy_z(g_active_server, srv, sizeof(g_active_server));
    g_clk_last_ms = now_ms;
#ifdef CLOCK_HOST_TEST
    (void)now_ms;
    g_sntp_state = CLOCK_SYNC_DNS;
    return 0;
#else
    if (!net_is_ready()) {
        g_sntp_state = CLOCK_SYNC_ERR;
        return -2;
    }
    net_dns_cancel();
    sntp_unbind();

    uint32_t ip = 0u;
    int rc = net_dns_start(g_active_server, &ip);
    if (rc < 0) {
        g_sntp_state = CLOCK_SYNC_ERR;
        return -3;
    }
    if (rc > 0)
        return sntp_begin_udp(now_ms, ip);

    g_sntp_state    = CLOCK_SYNC_DNS;
    g_sntp_start_ms = now_ms;
    g_sntp_retry_ms = now_ms + 800u;
    g_sntp_tries    = 1u;
    return 0;
#endif
}

void clock_cron_poll(uint32_t now_ms, int net_ready)
{
    clock_advance_ms(now_ms);

#ifndef CLOCK_HOST_TEST
    if (g_sntp_state == CLOCK_SYNC_DNS) {
        uint32_t ip = 0u;
        int d = net_dns_poll(&ip);
        if (d > 0) {
            (void)sntp_begin_udp(now_ms, ip);
        } else if (d < 0 || (int32_t)(now_ms - (g_sntp_start_ms + 3200u)) >= 0) {
            net_dns_cancel();
            g_sntp_state = CLOCK_SYNC_ERR;
        } else if ((int32_t)(now_ms - g_sntp_retry_ms) >= 0 && g_sntp_tries < 3u) {
            uint32_t imm = 0u;
            if (net_dns_start(g_active_server, &imm) > 0)
                (void)sntp_begin_udp(now_ms, imm);
            else {
                g_sntp_tries++;
                g_sntp_retry_ms = now_ms + 800u;
            }
        }
    } else if (g_sntp_state == CLOCK_SYNC_WAIT) {
        if ((int32_t)(now_ms - (g_sntp_start_ms + 4600u)) >= 0) {
            sntp_unbind();
            g_sntp_state = CLOCK_SYNC_ERR;
        } else if ((int32_t)(now_ms - g_sntp_retry_ms) >= 0 && g_sntp_tries < 3u) {
            g_sntp_tries++;
            g_sntp_retry_ms = now_ms + 1500u;
            sntp_send_pkt(now_ms);
        }
    }
#endif

    if (g_ntp_enabled && !g_clk_synced && net_ready && !g_boot_sync_tried &&
        g_sntp_state != CLOCK_SYNC_DNS && g_sntp_state != CLOCK_SYNC_WAIT) {
        g_boot_sync_tried = 1u;
        (void)clock_sntp_sync_now(now_ms, 0);
    }

    if (g_clk_synced)
        cron_tick(g_clk_utc_s);
}

clock_sync_state_t clock_sync_state(void)
{
    return g_sntp_state;
}

const char *clock_sync_state_name(clock_sync_state_t st)
{
    switch (st) {
    case CLOCK_SYNC_DNS:  return "dns";
    case CLOCK_SYNC_WAIT: return "waiting";
    case CLOCK_SYNC_OK:   return "ok";
    case CLOCK_SYNC_ERR:  return "error";
    case CLOCK_SYNC_IDLE:
    default:              return "idle";
    }
}

uint32_t clock_sync_count(void) { return g_sntp_sync_count; }

int32_t clock_last_sync_ago_s(uint32_t now_ms)
{
    if (!g_clk_synced || g_sntp_sync_count == 0u)
        return -1;
    return (int32_t)((now_ms - g_sntp_last_ok_ms) / 1000u);
}

int         clock_is_ntp_enabled(void)    { return g_ntp_enabled ? 1 : 0; }
const char *clock_get_server(void)        { return g_ntp_server; }
uint8_t     clock_get_sched_hour(void)    { return g_ntp_hour; }
uint8_t     clock_get_sched_minute(void)  { return g_ntp_minute; }
int16_t     clock_get_tz_offset_min(void) { return g_tz_offset_min; }
int         clock_vga_enabled(void)       { return g_vga_clk_en ? 1 : 0; }
int         clock_vga_24h(void)           { return g_vga_clk_24h ? 1 : 0; }
