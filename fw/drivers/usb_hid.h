// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room USB HID Boot Keyboard & Consumer Control Driver

#ifndef USB_HID_H
#define USB_HID_H

#include <stdint.h>
#include "usb_isp1760.h"

#define HID_MAX_SLOTS        4u
#define HID_MAX_MAPS         16u

#define HID_MODE_BOOT_KBD    0u
#define HID_MODE_CONSUMER    1u
#define HID_MODE_RAW_FALLBACK 2u

#define HID_MAP_VAR_BIT      1u
#define HID_MAP_ARRAY        2u

typedef enum {
    HID_EV_NONE = 0,
    HID_EV_PLAY_PAUSE,
    HID_EV_NEXT,
    HID_EV_PREV,
    HID_EV_VOL_UP,
    HID_EV_VOL_DOWN,
    HID_EV_MUTE,
    HID_EV_STOP,
    HID_EV_PLAY,
    HID_EV_PAUSE
} hid_event_t;

typedef struct {
    uint8_t  kind;       // HID_MAP_VAR_BIT or HID_MAP_ARRAY
    uint8_t  report_id;
    uint16_t bit_off;
    uint8_t  bit_size;
    uint8_t  count;
    uint8_t  event;      // hid_event_t for HID_MAP_VAR_BIT
    uint16_t usage_min;  // For HID_MAP_ARRAY offset calculation
    int32_t  logical_min;
} hid_map_t;

typedef struct {
    usb_device_t *dev;
    uint8_t       ep_idx;
    uint8_t       slot_id;
    uint8_t       active;
    uint8_t       mode;
    uint8_t       has_report_id;
    uint8_t       map_count;
    hid_map_t     maps[HID_MAX_MAPS];
    uint8_t       prev_keys[6];
    uint16_t      prev_cons[4];
    uint32_t      rx_count;
    uint8_t       last_len;
    uint8_t       last_raw[8];
} hid_slot_t;

typedef void (*hid_report_cb_t)(uint8_t slot_id, uint8_t iface, uint8_t mode,
                                const uint8_t *rep, int len, hid_event_t ev);

typedef struct {
    usb_device_t    *dev;
    uint8_t          ready;
    uint8_t          slot_count;
    hid_slot_t       slots[HID_MAX_SLOTS];
    uint32_t         ev_count;
    uint8_t          last_ev;
    hid_report_cb_t  report_cb;
} usb_hid_t;

int usb_hid_init_bus(usb_hid_t *hid, usb_bus_state_t *bus);
int usb_hid_init(usb_hid_t *hid, usb_device_t *dev);
void usb_hid_set_report_cb(usb_hid_t *hid, hid_report_cb_t cb);
const char *hid_event_name(hid_event_t ev);
hid_event_t usb_hid_poll(usb_hid_t *hid);

int hid_parse_report_desc(const uint8_t *desc, uint16_t len, hid_slot_t *slot);
hid_event_t hid_decode_report(hid_slot_t *slot, const uint8_t *rep, int len);

#endif
