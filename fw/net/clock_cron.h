// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune SNTPv4 Wall-Clock & Generic Cron-Like Task Scheduler (SPEC-015)

#ifndef CLOCK_CRON_H
#define CLOCK_CRON_H

#include <stdint.h>

#define CLOCK_NTP_EPOCH_OFFSET 2208988800u /* Seconds between 1900-01-01 and 1970-01-01 */
#define CLOCK_SNTP_PORT        123u
#define CLOCK_SNTP_LOCAL_PORT  54123u
#define CRON_MAX_TASKS         8u
#define CRON_NAME_MAX          24u

typedef enum {
    CLOCK_SYNC_IDLE = 0,
    CLOCK_SYNC_DNS  = 1,
    CLOCK_SYNC_WAIT = 2,
    CLOCK_SYNC_OK   = 3,
    CLOCK_SYNC_ERR  = 4
} clock_sync_state_t;

typedef struct {
    int32_t year;   /* e.g. 2026 */
    uint8_t month;  /* 1..12 */
    uint8_t day;    /* 1..31 */
    uint8_t hour;   /* 0..23 */
    uint8_t minute; /* 0..59 */
    uint8_t second; /* 0..59 */
    uint8_t dow;    /* 0=Sunday .. 6=Saturday */
} clock_tm_t;

typedef void (*cron_cb_t)(void *ctx);

typedef struct {
    char      name[CRON_NAME_MAX];
    int8_t    minute;   /* 0..59, or -1 for '*' */
    int8_t    hour;     /* 0..23, or -1 for '*' */
    int8_t    dom;      /* 1..31, or -1 for '*' */
    int8_t    month;    /* 1..12, or -1 for '*' */
    int8_t    dow;      /* 0..6 (Sun=0), or -1 for '*' */
    uint8_t   used;
    uint8_t   enabled;
    uint8_t   has_fired;
    uint32_t  last_fired_min;
    uint32_t  run_count;
    cron_cb_t cb;
    void     *ctx;
} cron_task_t;

/* Pure calendar, formatting, and SNTPv4 wire helpers (host-testable) */
void clock_epoch_to_tm(int64_t epoch_sec, clock_tm_t *out);
void clock_format_iso(int64_t epoch_sec, int16_t tz_offset_min, int utc_z, char out[26]);
void clock_format_vga(int64_t epoch_sec, int16_t tz_offset_min, int use_24h, char out[12]);

void sntp_build_request(uint8_t pkt[48], uint32_t tx_sec_ntp, uint32_t tx_frac);
int  sntp_parse_response(const uint8_t *pkt, uint32_t len,
                         uint32_t expect_tx_sec, uint32_t expect_tx_frac,
                         uint64_t *utc_sec_out, uint32_t *frac_ms_out);

/* Generic cron scheduler */
void cron_init(void);
int  cron_register(const char *name, int8_t minute, int8_t hour,
                   int8_t dom, int8_t month, int8_t dow,
                   int enabled, cron_cb_t cb, void *ctx);
int  cron_update(int id, int8_t minute, int8_t hour,
                 int8_t dom, int8_t month, int8_t dow, int enabled);
int  cron_task_count(void);
const cron_task_t *cron_task_get(int id);
void cron_tick(uint64_t utc_epoch);

/* Wall-clock + SNTPv4 state machine */
void clock_cron_init(uint32_t now_ms);
void clock_cron_apply_cfg(int enabled, const char *server,
                          uint8_t hour, uint8_t minute,
                          int16_t tz_offset_min,
                          int vga_en, int vga_24h);
void clock_cron_poll(uint32_t now_ms, int net_ready);

void clock_set_utc(uint64_t utc_sec, uint32_t frac_ms, uint32_t now_ms);
int  clock_is_synced(void);
uint64_t clock_now_utc(uint32_t now_ms);
int  clock_sntp_sync_now(uint32_t now_ms, const char *server_override);

clock_sync_state_t clock_sync_state(void);
const char        *clock_sync_state_name(clock_sync_state_t st);
uint32_t           clock_sync_count(void);
int32_t            clock_last_sync_ago_s(uint32_t now_ms);
int                clock_is_ntp_enabled(void);
const char        *clock_get_server(void);
uint8_t            clock_get_sched_hour(void);
uint8_t            clock_get_sched_minute(void);
int16_t            clock_get_tz_offset_min(void);
int                clock_vga_enabled(void);
int                clock_vga_24h(void);

#endif
