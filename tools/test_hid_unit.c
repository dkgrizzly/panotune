// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit Tests for USB HID Boot Keyboard & Consumer Control Parser

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "usb_hid.h"

static const uint8_t *g_stub_rdesc = 0;
static uint16_t g_stub_rdesc_len = 0;
static uint8_t g_stub_if_rdesc = 0;
static uint8_t g_armed_slots[4];
static uint8_t g_pend_rep[4][64];
static int     g_pend_len[4];

int usb_ctrl_xfer(const usb_device_t *dev,
                  uint8_t bmRequestType, uint8_t bRequest,
                  uint16_t wValue, uint16_t wIndex,
                  void *data, uint16_t wLength)
{
    (void)dev;
    if (bmRequestType == 0x81u && bRequest == 0x06u && wValue == 0x2200u && wIndex == g_stub_if_rdesc) {
        uint16_t n = (g_stub_rdesc_len < wLength) ? g_stub_rdesc_len : wLength;
        if (data && g_stub_rdesc && n > 0u)
            memcpy(data, g_stub_rdesc, n);
        return (int)n;
    }
    if (bmRequestType == 0x21u && (bRequest == 0x0Au || bRequest == 0x0Bu))
        return 0;
    return -1;
}

int usb_int_in_arm_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot)
{
    (void)dev;
    (void)ep_idx;
    if (slot >= 4u)
        return -1;
    g_armed_slots[slot] = 1u;
    return 0;
}

int usb_int_in_poll_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot,
                         void *buf, uint16_t max_len)
{
    (void)dev;
    (void)ep_idx;
    if (slot >= 4u || g_pend_len[slot] <= 0)
        return 0;
    int n = g_pend_len[slot];
    if (n > (int)max_len)
        n = (int)max_len;
    if (buf)
        memcpy(buf, g_pend_rep[slot], (size_t)n);
    g_pend_len[slot] = 0;
    return n;
}

static void test_boot_kbd(void)
{
    hid_slot_t s;
    memset(&s, 0, sizeof(s));
    s.mode = HID_MODE_BOOT_KBD;

    uint8_t rep_next[8] = {0, 0, 0x4F, 0, 0, 0, 0, 0};
    uint8_t rep_rel[8]  = {0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t rep_vup[8]  = {0, 0, 0x80, 0, 0, 0, 0, 0};
    uint8_t rep_vdn[8]  = {0, 0, 0x81, 0, 0, 0, 0, 0};
    uint8_t rep_mute[8] = {0, 0, 0x7F, 0, 0, 0, 0, 0};
    uint8_t rep_spc[8]  = {0, 0, 0x2C, 0, 0, 0, 0, 0};
    uint8_t rep_prv[8]  = {0, 0, 0x50, 0, 0, 0, 0, 0};

    assert(hid_decode_report(&s, rep_next, 8) == HID_EV_NEXT);
    assert(hid_decode_report(&s, rep_next, 8) == HID_EV_NONE); // hold suppressed
    assert(hid_decode_report(&s, rep_rel, 8)  == HID_EV_NONE); // release
    assert(hid_decode_report(&s, rep_next, 8) == HID_EV_NEXT); // re-press triggers
    assert(hid_decode_report(&s, rep_rel, 8)  == HID_EV_NONE);
    assert(hid_decode_report(&s, rep_spc, 8)  == HID_EV_PLAY_PAUSE);
    assert(hid_decode_report(&s, rep_prv, 8)  == HID_EV_PREV);
    assert(hid_decode_report(&s, rep_vup, 8)  == HID_EV_VOL_UP);
    assert(hid_decode_report(&s, rep_vdn, 8)  == HID_EV_VOL_DOWN);
    assert(hid_decode_report(&s, rep_mute, 8) == HID_EV_MUTE);
}

static void test_consumer_array_reports(void)
{
    // Consumer Control 16-bit Array with Report ID 3
    static const uint8_t desc_rid3[] = {
        0x05, 0x0C,       // Usage Page (Consumer)
        0x09, 0x01,       // Usage (Consumer Control)
        0xA1, 0x01,       // Collection (Application)
        0x85, 0x03,       //   Report ID (3)
        0x15, 0x00,       //   Logical Minimum (0)
        0x26, 0xFF, 0x03, //   Logical Maximum (0x03FF)
        0x19, 0x00,       //   Usage Minimum (0)
        0x2A, 0xFF, 0x03, //   Usage Maximum (0x03FF)
        0x75, 0x10,       //   Report Size (16)
        0x95, 0x01,       //   Report Count (1)
        0x81, 0x00,       //   Input (Data, Array, Abs)
        0xC0              // End Collection
    };

    hid_slot_t s;
    memset(&s, 0, sizeof(s));
    s.mode = HID_MODE_CONSUMER;
    int maps = hid_parse_report_desc(desc_rid3, sizeof(desc_rid3), &s);
    assert(maps == 1);
    assert(s.has_report_id == 1u);
    assert(s.maps[0].kind == HID_MAP_ARRAY);
    assert(s.maps[0].report_id == 3u);
    assert(s.maps[0].bit_off == 0u);
    assert(s.maps[0].bit_size == 16u);

    uint8_t r_pp[3]   = {0x03, 0xCD, 0x00};
    uint8_t r_rel[3]  = {0x03, 0x00, 0x00};
    uint8_t r_play[3] = {0x03, 0xB0, 0x00};
    uint8_t r_pau[3]  = {0x03, 0xB1, 0x00};
    uint8_t r_nxt[3]  = {0x03, 0xB5, 0x00};
    uint8_t r_prv[3]  = {0x03, 0xB6, 0x00};
    uint8_t r_stp[3]  = {0x03, 0xB7, 0x00};
    uint8_t r_mut[3]  = {0x03, 0xE2, 0x00};
    uint8_t r_vup[3]  = {0x03, 0xE9, 0x00};
    uint8_t r_vdn[3]  = {0x03, 0xEA, 0x00};
    uint8_t r_other[3]= {0x01, 0xCD, 0x00}; // wrong report ID ignored

    assert(hid_decode_report(&s, r_other, 3) == HID_EV_NONE);
    assert(hid_decode_report(&s, r_pp, 3)    == HID_EV_PLAY_PAUSE);
    assert(hid_decode_report(&s, r_pp, 3)    == HID_EV_NONE);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_play, 3)  == HID_EV_PLAY);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_pau, 3)   == HID_EV_PAUSE);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_nxt, 3)   == HID_EV_NEXT);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_prv, 3)   == HID_EV_PREV);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_stp, 3)   == HID_EV_STOP);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_mut, 3)   == HID_EV_MUTE);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_vup, 3)   == HID_EV_VOL_UP);
    assert(hid_decode_report(&s, r_rel, 3)   == HID_EV_NONE);
    assert(hid_decode_report(&s, r_vdn, 3)   == HID_EV_VOL_DOWN);

    // Same without Report ID
    static const uint8_t desc_no_rid[] = {
        0x05, 0x0C,       // Usage Page (Consumer)
        0x09, 0x01,       // Usage (Consumer Control)
        0xA1, 0x01,       // Collection (Application)
        0x15, 0x00,
        0x26, 0xFF, 0x02,
        0x19, 0x00,
        0x2A, 0xFF, 0x02,
        0x75, 0x10,
        0x95, 0x01,
        0x81, 0x00,
        0xC0
    };
    memset(&s, 0, sizeof(s));
    s.mode = HID_MODE_CONSUMER;
    maps = hid_parse_report_desc(desc_no_rid, sizeof(desc_no_rid), &s);
    assert(maps == 1);
    assert(s.has_report_id == 0u);
    uint8_t r2[2] = {0xCD, 0x00};
    assert(hid_decode_report(&s, r2, 2) == HID_EV_PLAY_PAUSE);
}

static void test_multi_rid_var_bitfield(void)
{
    // Report ID 1 = Mouse (ignored for Consumer), Report ID 2 = 8-bit Consumer Var flags
    static const uint8_t desc_multi[] = {
        0x05, 0x01,       // Usage Page (Generic Desktop)
        0x09, 0x02,       // Usage (Mouse)
        0xA1, 0x01,
        0x85, 0x01,       // Report ID 1
        0x05, 0x09,       // Button
        0x19, 0x01, 0x29, 0x03,
        0x15, 0x00, 0x25, 0x01,
        0x75, 0x01, 0x95, 0x03, 0x81, 0x02,
        0x75, 0x05, 0x95, 0x01, 0x81, 0x03, // padding
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F,
        0x75, 0x08, 0x95, 0x02, 0x81, 0x06,
        0xC0,

        0x05, 0x0C,       // Usage Page (Consumer)
        0x09, 0x01,
        0xA1, 0x01,
        0x85, 0x02,       // Report ID 2
        0x15, 0x00, 0x25, 0x01,
        0x75, 0x01,
        0x95, 0x07,
        0x09, 0xCD,       // bit 0: Play/Pause
        0x09, 0xB5,       // bit 1: Next
        0x09, 0xB6,       // bit 2: Prev
        0x09, 0xB7,       // bit 3: Stop
        0x09, 0xE9,       // bit 4: Vol+
        0x09, 0xEA,       // bit 5: Vol-
        0x09, 0xE2,       // bit 6: Mute
        0x81, 0x02,       // Input (Data, Var, Abs)
        0x95, 0x01, 0x81, 0x03, // bit 7 padding (Constant)
        0xC0
    };

    hid_slot_t s;
    memset(&s, 0, sizeof(s));
    s.mode = HID_MODE_CONSUMER;
    int maps = hid_parse_report_desc(desc_multi, sizeof(desc_multi), &s);
    assert(maps == 7);
    assert(s.has_report_id == 1u);
    assert(s.maps[0].report_id == 2u);
    assert(s.maps[0].bit_off == 0u);
    assert(s.maps[6].bit_off == 6u);

    uint8_t r_mouse[4] = {0x01, 0x01, 0x10, 0x20};
    assert(hid_decode_report(&s, r_mouse, 4) == HID_EV_NONE);

    uint8_t r_pp[2]  = {0x02, 0x01};
    uint8_t r_nxt[2] = {0x02, 0x02};
    uint8_t r_prv[2] = {0x02, 0x04};
    uint8_t r_stp[2] = {0x02, 0x08};
    uint8_t r_vup[2] = {0x02, 0x10};
    uint8_t r_vdn[2] = {0x02, 0x20};
    uint8_t r_mut[2] = {0x02, 0x40};
    uint8_t r_rel[2] = {0x02, 0x00};

    assert(hid_decode_report(&s, r_pp, 2)  == HID_EV_PLAY_PAUSE);
    assert(hid_decode_report(&s, r_pp, 2)  == HID_EV_NONE);
    assert(hid_decode_report(&s, r_rel, 2) == HID_EV_NONE);
    assert(hid_decode_report(&s, r_nxt, 2) == HID_EV_NEXT);
    assert(hid_decode_report(&s, r_rel, 2) == HID_EV_NONE);
    assert(hid_decode_report(&s, r_prv, 2) == HID_EV_PREV);
    assert(hid_decode_report(&s, r_rel, 2) == HID_EV_NONE);
    assert(hid_decode_report(&s, r_stp, 2) == HID_EV_STOP);
    assert(hid_decode_report(&s, r_rel, 2) == HID_EV_NONE);
    assert(hid_decode_report(&s, r_vup, 2) == HID_EV_VOL_UP);
    assert(hid_decode_report(&s, r_rel, 2) == HID_EV_NONE);
    assert(hid_decode_report(&s, r_vdn, 2) == HID_EV_VOL_DOWN);
    assert(hid_decode_report(&s, r_rel, 2) == HID_EV_NONE);
    assert(hid_decode_report(&s, r_mut, 2) == HID_EV_MUTE);
}

static uint8_t     g_cb_calls = 0;
static uint8_t     g_cb_iface = 0;
static hid_event_t g_cb_ev = HID_EV_NONE;

static void stub_report_cb(uint8_t slot_id, uint8_t iface, uint8_t mode,
                           const uint8_t *rep, int len, hid_event_t ev)
{
    (void)slot_id;
    (void)mode;
    (void)rep;
    (void)len;
    g_cb_calls++;
    g_cb_iface = iface;
    g_cb_ev = ev;
}

static void test_raw_fallback_and_multi_iface_bus(void)
{
    hid_slot_t rf;
    memset(&rf, 0, sizeof(rf));
    rf.mode = HID_MODE_RAW_FALLBACK;
    uint8_t raw2[2] = {0xCD, 0x00};
    uint8_t raw3[3] = {0x03, 0xB5, 0x00};
    uint8_t rel[3]  = {0x03, 0x00, 0x00};
    assert(hid_decode_report(&rf, raw2, 2) == HID_EV_PLAY_PAUSE);
    assert(hid_decode_report(&rf, rel, 3)  == HID_EV_NONE);
    assert(hid_decode_report(&rf, raw3, 3) == HID_EV_NEXT);

    static const uint8_t cons_desc[] = {
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
        0x85, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x02,
        0x19, 0x00, 0x2A, 0xFF, 0x02,
        0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
        0xC0
    };
    g_stub_rdesc = cons_desc;
    g_stub_rdesc_len = sizeof(cons_desc);
    g_stub_if_rdesc = 1u;
    memset(g_armed_slots, 0, sizeof(g_armed_slots));
    memset(g_pend_len, 0, sizeof(g_pend_len));

    usb_bus_state_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.dev_count = 1u;
    usb_device_t *dev = &bus.devs[0];
    dev->addr = 4u;
    dev->has_hid = 1u;
    dev->hid_ep_count = 2u;
    // IF0: Boot Keyboard
    dev->hid_eps[0].iface = 0u;
    dev->hid_eps[0].subclass = 1u;
    dev->hid_eps[0].proto = 1u;
    dev->hid_eps[0].ep_in = 0x81u;
    dev->hid_eps[0].mps_in = 8u;
    // IF1: Consumer Control
    dev->hid_eps[1].iface = 1u;
    dev->hid_eps[1].subclass = 0u;
    dev->hid_eps[1].proto = 0u;
    dev->hid_eps[1].ep_in = 0x82u;
    dev->hid_eps[1].mps_in = 8u;
    dev->hid_eps[1].rdesc_len = sizeof(cons_desc);

    usb_hid_t hid;
    assert(usb_hid_init_bus(&hid, &bus) == 0);
    assert(hid.ready == 1u);
    assert(hid.slot_count == 2u);
    assert(hid.slots[0].mode == HID_MODE_BOOT_KBD);
    assert(hid.slots[1].mode == HID_MODE_CONSUMER);
    assert(g_armed_slots[0] == 1u && g_armed_slots[1] == 1u);

    // Media key arrives on slot 1 (Consumer IF1) while slot 0 (Boot KBD) is idle
    assert(strcmp(hid_event_name(HID_EV_PLAY_PAUSE), "PLAY_PAUSE") == 0);
    assert(strcmp(hid_event_name(HID_EV_STOP), "STOP") == 0);
    g_cb_calls = 0;
    usb_hid_set_report_cb(&hid, stub_report_cb);
    uint8_t msg[3] = {0x02, 0xCD, 0x00};
    memcpy(g_pend_rep[1], msg, 3);
    g_pend_len[1] = 3;
    assert(usb_hid_poll(&hid) == HID_EV_PLAY_PAUSE);
    assert(hid.ev_count == 1u);
    assert(hid.slots[1].rx_count == 1u);
    assert(g_cb_calls == 1u && g_cb_iface == 1u && g_cb_ev == HID_EV_PLAY_PAUSE);
}

static void test_logitech_unifying(void)
{
    // Exact Logitech Unifying 046D:C52B IF1 Mouse (RID 2) + Consumer Control (RID 3)
    static const uint8_t unifying_if1_desc[] = {
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, // Mouse RID 2
        0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x10,
        0x15, 0x00, 0x25, 0x01, 0x95, 0x10, 0x75, 0x01, 0x81, 0x02,
        0x05, 0x01, 0x16, 0x01, 0xF8, 0x26, 0xFF, 0x07, 0x75, 0x0C,
        0x95, 0x02, 0x09, 0x30, 0x09, 0x31, 0x81, 0x06, 0x15, 0x81,
        0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x09, 0x38, 0x81, 0x06,
        0xC0, 0xC0,
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03, // Consumer RID 3
        0x75, 0x10, 0x95, 0x02, 0x15, 0x01, 0x26, 0x8C, 0x02,
        0x19, 0x01, 0x2A, 0x8C, 0x02, 0x81, 0x00,
        0xC0
    };

    hid_slot_t s;
    memset(&s, 0, sizeof(s));
    s.mode = HID_MODE_CONSUMER;
    int maps = hid_parse_report_desc(unifying_if1_desc, sizeof(unifying_if1_desc), &s);
    assert(maps == 1);
    assert(s.has_report_id == 1u);
    assert(s.maps[0].kind == HID_MAP_ARRAY);
    assert(s.maps[0].report_id == 3u);
    assert(s.maps[0].bit_off == 0u);
    assert(s.maps[0].bit_size == 16u);
    assert(s.maps[0].count == 2u);
    assert(s.maps[0].usage_min == 1u);
    assert(s.maps[0].logical_min == 1);

    uint8_t pp[5]    = {0x03, 0xCD, 0x00, 0x00, 0x00};
    uint8_t rel[5]   = {0x03, 0x00, 0x00, 0x00, 0x00};
    uint8_t vup[5]   = {0x03, 0xE9, 0x00, 0x00, 0x00};
    uint8_t nxt[5]   = {0x03, 0xB5, 0x00, 0x00, 0x00};
    uint8_t mouse[7] = {0x02, 0x01, 0x00, 0x05, 0x00, 0xFF, 0x00};

    assert(hid_decode_report(&s, pp, 5)    == HID_EV_PLAY_PAUSE);
    assert(hid_decode_report(&s, mouse, 7) == HID_EV_NONE); // Mouse does not clear held Consumer state
    assert(hid_decode_report(&s, pp, 5)    == HID_EV_NONE); // Hold still suppressed
    assert(hid_decode_report(&s, rel, 5)   == HID_EV_NONE);
    assert(hid_decode_report(&s, vup, 5)   == HID_EV_VOL_UP);
    assert(hid_decode_report(&s, rel, 5)   == HID_EV_NONE);
    assert(hid_decode_report(&s, nxt, 5)   == HID_EV_NEXT);
}

int main(void)
{
    test_boot_kbd();
    test_consumer_array_reports();
    test_multi_rid_var_bitfield();
    test_raw_fallback_and_multi_iface_bus();
    test_logitech_unifying();
    printf("ALL HID PARSER & MULTI-IFACE TESTS PASSED\n");
    return 0;
}
