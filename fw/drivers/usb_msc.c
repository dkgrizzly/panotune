// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room USB Mass Storage Bulk-Only Transport (BOT) + SCSI Block Driver

#include "usb_msc.h"
#include "panotune_regs.h"

static void msc_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++)
        b[i] = 0u;
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void clear_halt(usb_device_t *dev, uint8_t ep, uint8_t *dt)
{
    (void)usb_ctrl_xfer(dev, 0x02u, 0x01u, 0x0000u, ep, 0, 0u);
    *dt = 0u;
}

static void bot_reset_recovery(usb_msc_t *msc)
{
    usb_device_t *dev = msc->dev;
    (void)usb_ctrl_xfer(dev, 0x21u, 0xFFu, 0x0000u, dev->msc_iface, 0, 0u);
#if !defined(SIM_M4_SELFTEST) && !defined(SIM_M5B_SELFTEST)
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < 50000u) {
    }
#endif
    clear_halt(dev, dev->msc_ep_in, &dev->msc_dt_in);
    clear_halt(dev, dev->msc_ep_out, &dev->msc_dt_out);
}

static int bot_scsi_cmd(usb_msc_t *msc, const uint8_t *cdb, uint8_t cdb_len,
                        void *data, uint32_t data_len, uint8_t dir_in)
{
    usb_device_t *dev = msc->dev;
    uint8_t cbw[31];
    msc_zero(cbw, sizeof(cbw));
    wr32le(cbw + 0, 0x43425355u); // "USBC"
    wr32le(cbw + 4, ++msc->tag);
    wr32le(cbw + 8, data_len);
    cbw[12] = dir_in ? 0x80u : 0x00u;
    cbw[13] = 0u;
    cbw[14] = cdb_len;
    for (uint8_t i = 0; i < cdb_len && i < 16u; i++)
        cbw[15u + i] = cdb[i];

    int rc = usb_bulk_xfer(dev, dev->msc_ep_out, 0u, dev->msc_mps_out,
                           &dev->msc_dt_out, cbw, 31u);
    if (rc < 0) {
        msc->dbg_stage = 1u;
        msc->dbg_rc    = rc;
        bot_reset_recovery(msc);
        return -1;
    }

    if (data_len > 0u) {
        uint8_t ep = dir_in ? dev->msc_ep_in : dev->msc_ep_out;
        uint16_t mps = dir_in ? dev->msc_mps_in : dev->msc_mps_out;
        uint8_t *dt = dir_in ? &dev->msc_dt_in : &dev->msc_dt_out;
        rc = usb_bulk_xfer(dev, ep, dir_in, mps, dt, data, data_len);
        if (rc == -2) {
            clear_halt(dev, ep, dt);
        } else if (rc < 0 || (!dir_in && rc < (int)data_len)) {
            msc->dbg_stage = 2u;
            msc->dbg_rc    = rc;
            bot_reset_recovery(msc);
            return -1;
        }
    }

    uint8_t csw[13];
    msc_zero(csw, sizeof(csw));
    rc = usb_bulk_xfer(dev, dev->msc_ep_in, 1u, dev->msc_mps_in,
                       &dev->msc_dt_in, csw, 13u);
    if (rc == -2) {
        clear_halt(dev, dev->msc_ep_in, &dev->msc_dt_in);
        rc = usb_bulk_xfer(dev, dev->msc_ep_in, 1u, dev->msc_mps_in,
                           &dev->msc_dt_in, csw, 13u);
    }
    if (rc < 13 || rd32le(csw + 0) != 0x53425355u ||
        rd32le(csw + 4) != msc->tag || csw[12] == 2u) {
        msc->dbg_stage = 3u;
        msc->dbg_rc    = (rc < 13) ? rc : (int32_t)csw[12];
        bot_reset_recovery(msc);
        return -1;
    }
    if (csw[12] != 0u) {
        msc->dbg_stage = 4u;
        msc->dbg_rc    = (int32_t)csw[12];
        return -(100 + (int)csw[12]);
    }
    return 0;
}

int usb_msc_init(usb_msc_t *msc, usb_device_t *dev)
{
    msc_zero(msc, sizeof(*msc));
    msc->dev = dev;
    if (!dev || !dev->has_msc)
        return -1;

    uint8_t inq[36];
    uint8_t cdb_inq[6] = { 0x12u, 0u, 0u, 0u, 36u, 0u };
    if (bot_scsi_cmd(msc, cdb_inq, 6u, inq, 36u, 1u) < 0)
        return -2;

    for (int i = 0; i < 8; i++)
        msc->vendor[i] = (char)inq[8 + i];
    msc->vendor[8] = 0;
    for (int i = 0; i < 16; i++)
        msc->product[i] = (char)inq[16 + i];
    msc->product[16] = 0;

    for (int retry = 0; retry < 5; retry++) {
        uint8_t cdb_tur[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
        if (bot_scsi_cmd(msc, cdb_tur, 6u, 0, 0u, 0u) == 0)
            break;
        uint8_t sense[18];
        uint8_t cdb_rs[6] = { 0x03u, 0u, 0u, 0u, 18u, 0u };
        (void)bot_scsi_cmd(msc, cdb_rs, 6u, sense, 18u, 1u);
        uint32_t t0 = REG_TIME_US_LO;
        while ((REG_TIME_US_LO - t0) < 20000u) {
        }
    }

    uint8_t cap[8];
    uint8_t cdb_cap[10] = { 0x25u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    int cap_rc = -1;
    for (int retry = 0; retry < 3; retry++) {
        cap_rc = bot_scsi_cmd(msc, cdb_cap, 10u, cap, 8u, 1u);
        if (cap_rc == 0)
            break;
        uint8_t sense[18];
        uint8_t cdb_rs[6] = { 0x03u, 0u, 0u, 0u, 18u, 0u };
        (void)bot_scsi_cmd(msc, cdb_rs, 6u, sense, 18u, 1u);
        uint32_t t0 = REG_TIME_US_LO;
        while ((REG_TIME_US_LO - t0) < 20000u) {
        }
    }
    if (cap_rc < 0)
        return -3;

    msc->block_count = rd32be(cap + 0) + 1u;
    msc->block_size  = rd32be(cap + 4);
    if (msc->block_size != 512u)
        return -4;

    msc->ready = 1u;
    return 0;
}

static int msc_rw_sectors(usb_msc_t *msc, uint32_t lba, uint32_t count, void *buf, uint8_t dir_in)
{
    if (!msc || !msc->ready)
        return -1;
    uint8_t *ptr = (uint8_t *)buf;
    uint32_t rem = count;
    uint32_t cur = lba;
    uint8_t opcode = dir_in ? 0x28u : 0x2Au;
    while (rem > 0u) {
        uint32_t chunk = (rem > 8u) ? 8u : rem;
        uint8_t cdb[10] = {
            opcode, 0u,
            (uint8_t)(cur >> 24), (uint8_t)(cur >> 16),
            (uint8_t)(cur >> 8),  (uint8_t)(cur & 0xFFu),
            0u,
            (uint8_t)(chunk >> 8), (uint8_t)(chunk & 0xFFu),
            0u
        };
        int xrc = -1;
        for (int attempt = 0; attempt < 2; attempt++) {
            xrc = bot_scsi_cmd(msc, cdb, 10u, ptr, chunk * 512u, dir_in);
            if (xrc == 0)
                break;
        }
        if (xrc < 0)
            return -2;
        cur += chunk;
        ptr += chunk * 512u;
        rem -= chunk;
    }
    return 0;
}

int usb_msc_read_sectors(usb_msc_t *msc, uint32_t lba, uint32_t count, void *buf)
{
    return msc_rw_sectors(msc, lba, count, buf, 1u);
}

int usb_msc_write_sectors(usb_msc_t *msc, uint32_t lba, uint32_t count, const void *buf)
{
    return msc_rw_sectors(msc, lba, count, (void *)buf, 0u);
}
