// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 19: Opt-In OTA Updates via GitHub Releases (SPEC-017)

#ifndef OTA_MGR_H
#define OTA_MGR_H

#include <stdint.h>
#include "https_client.h"
#include "pmod_loader.h"
#include "pmod_usb_mgr.h"
#include "vfs.h"

#define OTA_MODE_DISABLED 0u
#define OTA_MODE_CHECK    1u
#define OTA_MODE_DOWNLOAD 2u
#define OTA_MODE_APPLY    3u

#define OTA_DEFAULT_URL   "https://github.com/dkgrizzly/panotune/releases/latest/download/manifest.json"
#define OTA_URL_MAX       160u
#define OTA_MAX_PMODS     20u
#define OTA_STAGE_DIR     "/updates"
#define OTA_IDLE_APPLY_MS 30000u
#define OTA_BOOT_CHECK_MS 60000u

typedef enum {
    OTA_ST_IDLE = 0,
    OTA_ST_CHECKING,
    OTA_ST_AVAILABLE,
    OTA_ST_UP_TO_DATE,
    OTA_ST_DOWNLOADING,
    OTA_ST_DOWNLOADED,
    OTA_ST_APPLYING,
    OTA_ST_REBOOTING,
    OTA_ST_DONE,
    OTA_ST_ERROR
} ota_state_t;

typedef struct {
    char     name[32];
    char     filename[48];
    char     url[256];
    char     sha256[65];
    uint32_t size;
    uint32_t crc32;
    uint8_t  need_update;
    uint8_t  staged;
    uint8_t  applied;
    uint8_t  was_enabled;
    uint8_t  was_loaded;
} ota_artifact_t;

typedef struct {
    char           target[32];
    char           version[24];
    char           git_rev_str[16];
    uint32_t       git_rev;
    uint8_t        dirty;
    ota_artifact_t gateware;
    ota_artifact_t firmware;
    ota_artifact_t pmods[OTA_MAX_PMODS];
    uint32_t       pmod_count;
} ota_manifest_t;

typedef struct {
    uint8_t        mode;
    uint8_t        sched_hour;
    uint8_t        sched_minute;
    uint8_t        gw_reboot_pending;
    uint32_t       gw_prev_rev;
    char           manifest_url[OTA_URL_MAX];

    ota_state_t    state;
    uint8_t        manifest_valid;
    uint8_t        update_available;
    uint8_t        updates_needed;
    uint8_t        all_staged;
    uint8_t        fw_applied;
    uint8_t        gw_applied;
    uint8_t        auto_apply_armed;

    uint32_t       last_check_ms;
    uint64_t       last_check_utc;
    uint32_t       progress_done;
    uint32_t       progress_total;
    int32_t        last_err;
    char           error[48];
    char           cur_item[48];

    ota_manifest_t manifest;
} ota_status_t;

typedef struct {
    uint32_t    (*now_ms)(void);
    int         (*net_ready)(void);
    int         (*stream_is_idle_or_standby)(void);
    void        (*stop_playback)(void);
    uint32_t    (*get_gw_rev)(void);
    const char *(*get_fw_version)(void);
    int         (*read_flash)(uint32_t off, void *dst, uint32_t len);
    int         (*write_flash_image)(uint32_t flash_off, const uint8_t *data, uint32_t len);
    int         (*https_fetch_url)(const char *url, uint8_t *out, uint32_t cap,
                                   https_fetch_res_t *res_out);
    int         (*https_fetch_stream)(const char *url, https_sink_cb_t cb, void *user,
                                      https_fetch_res_t *res_out);
    int         (*save_cfg_gw_pending)(int pending, uint32_t prev_rev);
    void        (*schedule_reboot)(uint32_t delay_ms);
    void        (*log_fn)(const char *msg);
    vfs_fs_t       *vfs;
    pmod_mgr_t     *pmod;
    pmod_usb_ctx_t *pmod_usb;
    uint8_t        *stage_buf;
    uint32_t        stage_cap;
} ota_ops_t;

void        ota_sha256(const uint8_t *data, uint32_t len, uint8_t digest_out[32]);
void        ota_sha256_hex(const uint8_t *data, uint32_t len, char hex_out[65]);
int         ota_sha256_vfs(vfs_fs_t *vfs, const char *path, char hex_out[65], uint32_t *size_out);
int         ota_semver_cmp(const char *a, const char *b);
int         ota_parse_manifest(const char *json, uint32_t len, ota_manifest_t *out);
const char *ota_mode_name(uint8_t mode);
const char *ota_state_name(ota_state_t st);

void        ota_mgr_init(const ota_ops_t *ops);
void        ota_mgr_apply_cfg(uint8_t mode, uint8_t hour, uint8_t minute,
                              const char *manifest_url, uint8_t gw_reboot_pending,
                              uint32_t gw_prev_rev);
void        ota_mgr_clear_gw_reboot_pending(void);
void        ota_mgr_poll(uint32_t now_ms);

int         ota_mgr_check(int evaluate_only);
int         ota_mgr_download(void);
int         ota_mgr_apply(int stop_if_busy);
int         ota_mgr_set_manifest_from_buf(const char *json, uint32_t len);

const ota_status_t *ota_mgr_status(void);
int                 ota_mgr_status_json(char *out, uint32_t max_len, int saved_flag, int flash_rc);

#endif
