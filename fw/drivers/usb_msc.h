// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room USB Mass Storage Bulk-Only Transport (BOT) + SCSI Block Driver

#ifndef USB_MSC_H
#define USB_MSC_H

#include <stdint.h>
#include "usb_isp1760.h"

typedef struct {
    usb_device_t *dev;
    uint32_t      tag;
    uint32_t      block_count;
    uint32_t      block_size;
    char          vendor[9];
    char          product[17];
    uint8_t       ready;
    uint8_t       dbg_stage;
    int32_t       dbg_rc;
} usb_msc_t;

int usb_msc_init(usb_msc_t *msc, usb_device_t *dev);
int usb_msc_read_sectors(usb_msc_t *msc, uint32_t lba, uint32_t count, void *buf);
int usb_msc_write_sectors(usb_msc_t *msc, uint32_t lba, uint32_t count, const void *buf);

#endif
