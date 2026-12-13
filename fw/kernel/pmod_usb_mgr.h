// SPDX-License-Identifier: GPL-3.0-or-later
// USB FAT32 /pmods Storage, Persistent Enable/Disable Toggles & Exclusive Speaker Protocol Manager (M15)

#ifndef PMOD_USB_MGR_H
#define PMOD_USB_MGR_H

#include <stdint.h>
#include "pmod_loader.h"
#include "vfs.h"

#define PMOD_USB_DIR_ENABLED  "/pmods"
#define PMOD_USB_DIR_DISABLED "/pmods-disabled"
#define PMOD_USB_DIR_LEGACY   "/panotune/modules"
#define PMOD_USB_MAX_LIST     24u

#define PMOD_KIND_SPEAKER     0u
#define PMOD_KIND_STREAM      1u
#define PMOD_KIND_CODEC       2u
#define PMOD_KIND_ARTWORK     3u
#define PMOD_KIND_OTHER       4u
#define PMOD_KIND_SECURITY    5u

typedef int (*pmod_usb_load_fn_t)(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len);

typedef struct {
    pmod_mgr_t         *mgr;
    vfs_fs_t           *fs;
    uint8_t            *stage_buf;
    uint32_t            stage_cap;
    pmod_usb_load_fn_t  load_fn;
    void (*on_before_unload)(const char *slot_name);
    void (*log_fn)(const char *msg);
} pmod_usb_ctx_t;

typedef struct {
    char     name[32];
    uint8_t  loaded;
    uint8_t  enabled;
    uint8_t  on_usb;
    uint8_t  speaker_proto;
    uint8_t  kind;
    uint32_t size;
} pmod_usb_item_t;

int      pmod_is_speaker_proto(const char *name_or_proto);
int      pmod_slot_is_speaker_proto(const pmod_mgr_t *mgr, int slot_idx);

void     pmod_usb_autoload(pmod_usb_ctx_t *ctx);
uint32_t pmod_usb_list(pmod_usb_ctx_t *ctx, pmod_usb_item_t *out, uint32_t max_out);
int      pmod_usb_set_enabled(pmod_usb_ctx_t *ctx, const char *name, int enable);
int      pmod_usb_temp_load(pmod_usb_ctx_t *ctx, const char *name);
int      pmod_usb_temp_unload(pmod_usb_ctx_t *ctx, const char *name);
int      pmod_usb_handle_upload(pmod_usb_ctx_t *ctx, const char *name, const uint8_t *data, uint32_t len);

#endif
