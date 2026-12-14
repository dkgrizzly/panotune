// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room SMSC USB3300 ULPI + USB2514 Hub Host Controller Driver (SPEC-013)

#ifndef USB_ULPI_H
#define USB_ULPI_H

#include "usb_isp1760.h"

int usb_ulpi_host_init(usb_bus_state_t *bus, usb_log_fn_t log_fn);
int usb_ulpi_scan_bus(usb_bus_state_t *bus);
int usb_ulpi_ctrl_xfer(const usb_device_t *dev,
                       uint8_t bmRequestType, uint8_t bRequest,
                       uint16_t wValue, uint16_t wIndex,
                       void *data, uint16_t wLength);
int usb_ulpi_bulk_xfer(usb_device_t *dev, uint8_t ep, uint8_t dir_in,
                       uint16_t mps, uint8_t *dt_io, void *data, uint32_t len);
int usb_ulpi_int_in_arm_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot);
int usb_ulpi_int_in_poll_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot,
                              void *buf, uint16_t max_len);
int usb_ulpi_int_in_arm(usb_device_t *dev);
int usb_ulpi_int_in_poll(usb_device_t *dev, void *buf, uint16_t max_len);
typedef struct {
    uint16_t done;
    uint16_t tmo_cnt;
    uint16_t crc_cnt;
    uint16_t nak_cnt;
    uint16_t dte_cnt;
    uint8_t  addr;
    uint8_t  ep;
    uint8_t  pid;
    uint8_t  exp_dt;
    uint8_t  got_pid;
    uint8_t  got_len;
    uint32_t stat;
    uint32_t phy;
} ulpi_err_info_t;

void usb_ulpi_get_last_err(ulpi_err_info_t *out);
void usb_ulpi_diag(usb_log_fn_t log_fn);
const char *usb_ulpi_get_boot_log(void);

#endif
