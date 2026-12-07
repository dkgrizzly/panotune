// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room USB HID Boot Keyboard Media Control Driver

#ifndef USB_HID_H
#define USB_HID_H

#include <stdint.h>
#include "usb_isp1760.h"

typedef enum {
    HID_EV_NONE = 0,
    HID_EV_PLAY_PAUSE,
    HID_EV_NEXT,
    HID_EV_PREV,
    HID_EV_VOL_UP,
    HID_EV_VOL_DOWN,
    HID_EV_MUTE
} hid_event_t;

typedef struct {
    usb_device_t *dev;
    uint8_t       ready;
    uint8_t       prev_keys[6];
} usb_hid_t;

int usb_hid_init(usb_hid_t *hid, usb_device_t *dev);
hid_event_t usb_hid_poll(usb_hid_t *hid);

#endif
