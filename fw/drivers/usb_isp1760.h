// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room NXP ISP1760/ISP1761 + SMSC USB2513 Host Controller Driver (SPEC-006)

#ifndef USB_ISP1760_H
#define USB_ISP1760_H

#include <stdint.h>

#define USB_SPEED_FULL 0u
#define USB_SPEED_LOW  1u
#define USB_SPEED_HIGH 2u

#define USB_MAX_DEVS    12u
#define USB_MAX_HID_EPS 4u

typedef void (*usb_log_fn_t)(const char *s);

typedef struct {
    uint8_t  iface;
    uint8_t  subclass;
    uint8_t  proto;
    uint8_t  ep_in;
    uint8_t  interval;
    uint8_t  dt_in;
    uint16_t mps_in;
    uint16_t rdesc_len;
    int16_t  rdesc_rc;
} usb_hid_ep_t;

typedef struct {
    uint8_t  addr;
    uint8_t  speed;
    uint8_t  parent_addr;
    uint8_t  parent_port;
    uint8_t  tt_hub;
    uint8_t  tt_port;
    uint8_t  is_hub;
    uint8_t  hub_ports;
    uint8_t  ep0_mps;
    uint16_t vid;
    uint16_t pid;

    // Mass Storage BOT interface (if has_msc)
    uint8_t  has_msc;
    uint8_t  msc_iface;
    uint8_t  msc_ep_in;
    uint8_t  msc_ep_out;
    uint16_t msc_mps_in;
    uint16_t msc_mps_out;
    uint8_t  msc_dt_in;
    uint8_t  msc_dt_out;

    // HID interface(s) (legacy first/boot fields + full multi-endpoint array)
    uint8_t      has_hid;
    uint8_t      hid_iface;
    uint8_t      hid_proto;
    uint8_t      hid_ep_in;
    uint16_t     hid_mps_in;
    uint8_t      hid_interval;
    uint8_t      hid_dt_in;
    uint8_t      hid_ep_count;
    usb_hid_ep_t hid_eps[USB_MAX_HID_EPS];
} usb_device_t;

typedef struct {
    uint32_t chip_id;
    uint8_t  dcm_locked;
    uint8_t  uhub_i2c_ack;
    uint8_t  root_connected;
    uint8_t  root_enabled;
    uint8_t  root_speed;
    uint32_t portsc1;
    uint8_t  dev_count;
    int8_t   msc_idx;
    int8_t   hid_idx;
    usb_device_t devs[USB_MAX_DEVS];
} usb_bus_state_t;

int usb_host_init(usb_bus_state_t *bus, usb_log_fn_t log_fn);
int usb_scan_bus(usb_bus_state_t *bus);

int usb_ctrl_xfer(const usb_device_t *dev,
                  uint8_t bmRequestType, uint8_t bRequest,
                  uint16_t wValue, uint16_t wIndex,
                  void *data, uint16_t wLength);

int usb_bulk_xfer(usb_device_t *dev, uint8_t ep, uint8_t dir_in,
                  uint16_t mps, uint8_t *dt_io, void *data, uint32_t len);

int usb_int_in_arm_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot);
int usb_int_in_poll_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot,
                         void *buf, uint16_t max_len);
int usb_int_in_arm(usb_device_t *dev);
int usb_int_in_poll(usb_device_t *dev, void *buf, uint16_t max_len);

#endif
