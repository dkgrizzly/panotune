// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room USB HID Boot Keyboard Media Control Driver

#include "usb_hid.h"

static hid_event_t map_keycode(uint8_t kc)
{
    switch (kc) {
        case 0x2Cu: return HID_EV_PLAY_PAUSE; // Space
        case 0x4Fu:
        case 0x11u: return HID_EV_NEXT;       // Right Arrow / 'N'
        case 0x50u:
        case 0x13u: return HID_EV_PREV;       // Left Arrow / 'P'
        case 0x52u:
        case 0x80u: return HID_EV_VOL_UP;     // Up Arrow / Volume Up
        case 0x51u:
        case 0x81u: return HID_EV_VOL_DOWN;   // Down Arrow / Volume Down
        case 0x10u:
        case 0x7Fu: return HID_EV_MUTE;       // 'M' / Mute
        default:    return HID_EV_NONE;
    }
}

int usb_hid_init(usb_hid_t *hid, usb_device_t *dev)
{
    for (int i = 0; i < 6; i++)
        hid->prev_keys[i] = 0u;
    hid->dev = dev;
    hid->ready = 0u;
    if (!dev || !dev->has_hid)
        return -1;

    // SET_PROTOCOL(0 = Boot Protocol) & SET_IDLE(0)
    (void)usb_ctrl_xfer(dev, 0x21u, 0x0Bu, 0u, dev->hid_iface, 0, 0u);
    (void)usb_ctrl_xfer(dev, 0x21u, 0x0Au, 0u, dev->hid_iface, 0, 0u);

    if (usb_int_in_arm(dev) < 0)
        return -2;
    hid->ready = 1u;
    return 0;
}

hid_event_t usb_hid_poll(usb_hid_t *hid)
{
    if (!hid || !hid->ready)
        return HID_EV_NONE;

    uint8_t rep[8];
    for (int i = 0; i < 8; i++)
        rep[i] = 0u;

    int rc = usb_int_in_poll(hid->dev, rep, 8u);
    if (rc <= 0)
        return HID_EV_NONE;

    hid_event_t ev = HID_EV_NONE;
    for (int i = 2; i < 8 && i < rc; i++) {
        uint8_t kc = rep[i];
        if (kc == 0u)
            continue;
        int seen = 0;
        for (int j = 0; j < 6; j++) {
            if (hid->prev_keys[j] == kc) {
                seen = 1;
                break;
            }
        }
        if (!seen && ev == HID_EV_NONE)
            ev = map_keycode(kc);
    }

    for (int j = 0; j < 6; j++)
        hid->prev_keys[j] = ((2 + j) < rc) ? rep[2 + j] : 0u;
    return ev;
}
