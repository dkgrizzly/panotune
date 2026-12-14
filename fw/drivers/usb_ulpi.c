// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room SMSC USB3300 ULPI + USB2514 Hub Host Controller Driver (SPEC-013)

#include "usb_ulpi.h"
#include "panotune_regs.h"

#define ULPI_PID_OUT    0x1u
#define ULPI_PID_ACK    0x2u
#define ULPI_PID_DATA0  0x3u
#define ULPI_PID_IN     0x9u
#define ULPI_PID_NAK    0xAu
#define ULPI_PID_DATA1  0xBu
#define ULPI_PID_SETUP  0xDu
#define ULPI_PID_STALL  0xEu

#define ULPI_REG_FUNC_CTRL 0x04u
#define ULPI_REG_OTG_CTRL  0x0Au

static usb_log_fn_t g_ulpi_log = 0;
static char         g_boot_log[768];
static uint32_t     g_boot_log_pos = 0u;
static int          g_boot_log_cap = 0;

typedef struct {
    usb_device_t *dev;
    uint8_t       ep_idx;
    uint8_t       armed;
    uint32_t      last_poll_us;
} ulpi_int_slot_t;

static ulpi_int_slot_t g_int_slots[4];
static ulpi_err_info_t g_last_err;

void usb_ulpi_get_last_err(ulpi_err_info_t *out)
{
    if (out)
        *out = g_last_err;
}

static void ulog_str(const char *s)
{
    if (g_boot_log_cap && s) {
        for (uint32_t i = 0u; s[i] && g_boot_log_pos + 1u < sizeof(g_boot_log); i++)
            g_boot_log[g_boot_log_pos++] = s[i];
        g_boot_log[g_boot_log_pos] = 0;
    }
    if (g_ulpi_log)
        g_ulpi_log(s);
}

static void ulog_hex32(uint32_t v)
{
    char buf[9];
    for (int i = 0; i < 8; i++) {
        uint32_t n = (v >> ((7 - i) * 4)) & 0xFu;
        buf[i] = (char)(n < 10u ? ('0' + n) : ('A' + n - 10u));
    }
    buf[8] = 0;
    ulog_str(buf);
}

static void ulog_phy_byte(int v)
{
    if (v < 0) {
        ulog_str("-1");
        return;
    }
    char buf[3];
    uint32_t b = (uint32_t)v & 0xFFu;
    buf[0] = (char)((b >> 4) < 10u ? ('0' + (b >> 4)) : ('A' + (b >> 4) - 10u));
    buf[1] = (char)((b & 0xFu) < 10u ? ('0' + (b & 0xFu)) : ('A' + (b & 0xFu) - 10u));
    buf[2] = 0;
    ulog_str(buf);
}

static void udelay_us(uint32_t us)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < us) {
    }
}

static void udelay_ms(uint32_t ms)
{
    udelay_us(ms * 1000u);
}

static void umem_zero(void *dst, uint32_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0u; i < n; i++)
        p[i] = 0u;
}

static int ulpi_wait_idle(uint32_t timeout_us)
{
    uint32_t t0 = REG_TIME_US_LO;
    while (REG_ULPI_STAT & ULPI_STAT_BUSY) {
        if ((REG_TIME_US_LO - t0) > timeout_us)
            return -1;
    }
    return 0;
}

static int ulpi_phy_write(uint8_t addr, uint8_t val)
{
    if (ulpi_wait_idle(10000u) != 0)
        return -1;
    REG_ULPI_PHY_REG = (((uint32_t)addr & 0x3Fu) << ULPI_PHY_ADDR_SHIFT) | (uint32_t)val;
    return ulpi_wait_idle(10000u);
}

static int ulpi_phy_read(uint8_t addr)
{
    if (ulpi_wait_idle(10000u) != 0)
        return -1;
    REG_ULPI_PHY_REG = ULPI_PHY_RD | (((uint32_t)addr & 0x3Fu) << ULPI_PHY_ADDR_SHIFT);
    if (ulpi_wait_idle(10000u) != 0)
        return -1;
    return (int)(REG_ULPI_PHY_REG & 0xFFu);
}

static void ulpi_wr_tx_buf(const uint8_t *src, uint32_t len)
{
    if (!src || len == 0u)
        return;
    uint32_t words = (len + 3u) >> 2;
    for (uint32_t i = 0u; i < words; i++) {
        uint32_t b0 = ((i * 4u + 0u) < len) ? src[i * 4u + 0u] : 0u;
        uint32_t b1 = ((i * 4u + 1u) < len) ? src[i * 4u + 1u] : 0u;
        uint32_t b2 = ((i * 4u + 2u) < len) ? src[i * 4u + 2u] : 0u;
        uint32_t b3 = ((i * 4u + 3u) < len) ? src[i * 4u + 3u] : 0u;
        ULPI_TX_BUF(i) = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
    }
}

static void ulpi_rd_rx_buf(uint8_t *dst, uint32_t len)
{
    if (!dst || len == 0u)
        return;
    uint32_t words = (len + 3u) >> 2;
    for (uint32_t i = 0u; i < words; i++) {
        uint32_t w = ULPI_RX_BUF(i);
        if ((i * 4u + 0u) < len) dst[i * 4u + 0u] = (uint8_t)(w & 0xFFu);
        if ((i * 4u + 1u) < len) dst[i * 4u + 1u] = (uint8_t)((w >> 8) & 0xFFu);
        if ((i * 4u + 2u) < len) dst[i * 4u + 2u] = (uint8_t)((w >> 16) & 0xFFu);
        if ((i * 4u + 3u) < len) dst[i * 4u + 3u] = (uint8_t)((w >> 24) & 0xFFu);
    }
}

static void ulpi_apply_speed(const usb_device_t *dev)
{
    uint32_t ctrl = REG_ULPI_CTRL;
    if (dev && dev->speed == USB_SPEED_LOW)
        ctrl |= ULPI_CTRL_LS_PRE;
    else
        ctrl &= ~ULPI_CTRL_LS_PRE;
    REG_ULPI_CTRL = ctrl;
}

static int ulpi_pkt_once(const usb_device_t *dev, uint8_t ep, uint8_t pid,
                         uint8_t *dt_io, void *buf, uint16_t len, int single_shot)
{
    uint8_t dt = dt_io ? (*dt_io & 1u) : 0u;
    int has_data = (pid == ULPI_PID_SETUP || pid == ULPI_PID_OUT) ? 1 : 0;
    uint32_t max_tries = single_shot ? 1u : 500u;
    uint16_t tmo_cnt = 0u, crc_cnt = 0u, nak_cnt = 0u, dte_cnt = 0u;
    uint8_t  got_pid = 0u, got_len = 0u;
    uint32_t last_st = 0u, last_phy = 0u;

    ulpi_apply_speed(dev);
    if (has_data && len > 0u)
        ulpi_wr_tx_buf((const uint8_t *)buf, len);

    for (uint32_t attempt = 0u; attempt < max_tries; attempt++) {
        if (ulpi_wait_idle(10000u) != 0) {
            last_st = REG_ULPI_STAT;
            last_phy = REG_ULPI_PHY_REG;
            goto fail_err;
        }
        uint32_t cmd = ((uint32_t)len & ULPI_XFER_LEN_MASK) |
                       (((uint32_t)ep & 0xFu) << ULPI_XFER_EP_SHIFT) |
                       (((uint32_t)(dev ? dev->addr : 0u) & 0x7Fu) << ULPI_XFER_ADDR_SHIFT) |
                       (((uint32_t)pid & 0xFu) << ULPI_XFER_PID_SHIFT) |
                       (dt ? ULPI_XFER_DATA1 : 0u) |
                       (has_data ? ULPI_XFER_HAS_DATA : 0u) |
                       ((pid == ULPI_PID_IN) ? ULPI_XFER_SEND_ACK : 0u);
        REG_ULPI_XFER = cmd;
        if (ulpi_wait_idle(20000u) != 0) {
            last_st = REG_ULPI_STAT;
            last_phy = REG_ULPI_PHY_REG;
            goto fail_err;
        }

        uint32_t st = REG_ULPI_STAT;
        last_st = st;
        last_phy = REG_ULPI_PHY_REG;
        if ((st & ULPI_STAT_RX_OK) == 0u || (st & (ULPI_STAT_RX_TMO | ULPI_STAT_RX_CRC_ERR)) != 0u) {
            if (st & ULPI_STAT_RX_CRC_ERR)
                crc_cnt++;
            else
                tmo_cnt++;
            if (single_shot)
                return 0;
            udelay_us(100u);
            continue;
        }

        uint8_t rx_pid = (uint8_t)((st >> ULPI_STAT_RX_PID_SHIFT) & 0xFu);
        got_pid = rx_pid;
        got_len = (uint8_t)((st >> ULPI_STAT_RX_LEN_SHIFT) & 0x7Fu);
        if (rx_pid == ULPI_PID_STALL) {
            if (!single_shot) {
                g_last_err.done    = 0u;
                g_last_err.tmo_cnt = tmo_cnt;
                g_last_err.crc_cnt = crc_cnt;
                g_last_err.nak_cnt = nak_cnt;
                g_last_err.dte_cnt = dte_cnt;
                g_last_err.addr    = dev ? dev->addr : 0u;
                g_last_err.ep      = ep;
                g_last_err.pid     = pid;
                g_last_err.exp_dt  = dt;
                g_last_err.got_pid = got_pid;
                g_last_err.got_len = got_len;
                g_last_err.stat    = last_st;
                g_last_err.phy     = last_phy;
            }
            return -2;
        }
        if (rx_pid == ULPI_PID_NAK) {
            nak_cnt++;
            if (single_shot)
                return 0;
            udelay_us(200u);
            continue;
        }
        if (has_data) {
            if (rx_pid != ULPI_PID_ACK) {
                tmo_cnt++;
                if (single_shot)
                    return 0;
                udelay_us(150u);
                continue;
            }
            if (dt_io)
                *dt_io = (uint8_t)(dt ^ 1u);
            return (int)len;
        } else {
            if (rx_pid != ULPI_PID_DATA0 && rx_pid != ULPI_PID_DATA1) {
                tmo_cnt++;
                if (single_shot)
                    return 0;
                udelay_us(150u);
                continue;
            }
            if (dt_io) {
                uint8_t exp_pid = dt ? ULPI_PID_DATA1 : ULPI_PID_DATA0;
                if (rx_pid != exp_pid) {
                    dte_cnt++;
                    if (single_shot)
                        return 0;
                    udelay_us(100u);
                    continue;
                }
            }
            uint16_t rx_len = (uint16_t)((st >> ULPI_STAT_RX_LEN_SHIFT) & 0x7Fu);
            if (rx_len > len)
                rx_len = len;
            if (rx_len > 0u && buf)
                ulpi_rd_rx_buf((uint8_t *)buf, rx_len);
            if (dt_io)
                *dt_io = (uint8_t)(dt ^ 1u);
            return (int)rx_len;
        }
    }
    if (single_shot)
        return 0;
fail_err:
    g_last_err.done    = 0u;
    g_last_err.tmo_cnt = tmo_cnt;
    g_last_err.crc_cnt = crc_cnt;
    g_last_err.nak_cnt = nak_cnt;
    g_last_err.dte_cnt = dte_cnt;
    g_last_err.addr    = dev ? dev->addr : 0u;
    g_last_err.ep      = ep;
    g_last_err.pid     = pid;
    g_last_err.exp_dt  = dt;
    g_last_err.got_pid = got_pid;
    g_last_err.got_len = got_len;
    g_last_err.stat    = last_st;
    g_last_err.phy     = last_phy;
    return -1;
}

static int ulpi_run_data_stage(const usb_device_t *dev, uint8_t ep, uint8_t pid,
                               uint16_t mps, uint8_t *dt_io, uint8_t *buf, uint32_t len)
{
    uint16_t pkt_mps = (mps > 0u && mps <= 64u) ? mps : 64u;
    uint32_t done = 0u;
    if (len == 0u)
        return ulpi_pkt_once(dev, ep, pid, dt_io, buf, 0u, 0);
    while (done < len) {
        uint16_t chunk = (uint16_t)((len - done > pkt_mps) ? pkt_mps : (len - done));
        int rc = ulpi_pkt_once(dev, ep, pid, dt_io, buf + done, chunk, 0);
        if (rc < 0) {
            g_last_err.done = (uint16_t)done;
            return rc;
        }
        done += (uint32_t)rc;
        if ((uint16_t)rc < chunk)
            break;
    }
    return (int)done;
}

int usb_ulpi_ctrl_xfer(const usb_device_t *dev,
                       uint8_t bmRequestType, uint8_t bRequest,
                       uint16_t wValue, uint16_t wIndex,
                       void *data, uint16_t wLength)
{
    uint8_t setup[8];
    setup[0] = bmRequestType;
    setup[1] = bRequest;
    setup[2] = (uint8_t)(wValue & 0xFFu);
    setup[3] = (uint8_t)(wValue >> 8);
    setup[4] = (uint8_t)(wIndex & 0xFFu);
    setup[5] = (uint8_t)(wIndex >> 8);
    setup[6] = (uint8_t)(wLength & 0xFFu);
    setup[7] = (uint8_t)(wLength >> 8);

    uint8_t dt = 0u;
    int rc = ulpi_pkt_once(dev, 0u, ULPI_PID_SETUP, &dt, setup, 8u, 0);
    if (rc < 0)
        return rc;

    uint16_t mps = (dev && dev->ep0_mps >= 8u && dev->ep0_mps <= 64u) ? dev->ep0_mps : 64u;
    uint8_t dir_in = (bmRequestType & 0x80u) ? 1u : 0u;
    int data_rc = 0;
    dt = 1u;
    if (wLength > 0u) {
        data_rc = ulpi_run_data_stage(dev, 0u, dir_in ? ULPI_PID_IN : ULPI_PID_OUT,
                                      mps, &dt, (uint8_t *)data, wLength);
        if (data_rc < 0)
            return data_rc;
    }

    uint8_t st_dt = 1u;
    rc = ulpi_pkt_once(dev, 0u, dir_in ? ULPI_PID_OUT : ULPI_PID_IN, &st_dt, 0, 0u, 0);
    if (rc < 0)
        return rc;
    return data_rc;
}

int usb_ulpi_bulk_xfer(usb_device_t *dev, uint8_t ep, uint8_t dir_in,
                       uint16_t mps, uint8_t *dt_io, void *data, uint32_t len)
{
    return ulpi_run_data_stage(dev, ep & 0x0Fu, dir_in ? ULPI_PID_IN : ULPI_PID_OUT,
                               mps, dt_io, (uint8_t *)data, len);
}

static const usb_hid_ep_t *ulpi_get_hid_ep(const usb_device_t *dev, uint8_t ep_idx,
                                           usb_hid_ep_t *fallback)
{
    if (ep_idx < dev->hid_ep_count)
        return &dev->hid_eps[ep_idx];
    if (ep_idx == 0u && dev->has_hid) {
        fallback->iface     = dev->hid_iface;
        fallback->subclass  = 0u;
        fallback->proto     = dev->hid_proto;
        fallback->ep_in     = dev->hid_ep_in;
        fallback->interval  = dev->hid_interval;
        fallback->dt_in     = dev->hid_dt_in;
        fallback->mps_in    = dev->hid_mps_in ? dev->hid_mps_in : 8u;
        fallback->rdesc_len = 0u;
        return fallback;
    }
    return 0;
}

int usb_ulpi_int_in_arm_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot)
{
    if (!dev || slot >= 4u)
        return -1;
    usb_hid_ep_t fb;
    if (!ulpi_get_hid_ep(dev, ep_idx, &fb))
        return -1;
    g_int_slots[slot].dev          = dev;
    g_int_slots[slot].ep_idx       = ep_idx;
    g_int_slots[slot].armed        = 1u;
    g_int_slots[slot].last_poll_us = REG_TIME_US_LO;
    return 0;
}

int usb_ulpi_int_in_poll_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot,
                              void *buf, uint16_t max_len)
{
    if (!dev || slot >= 4u || !g_int_slots[slot].armed)
        return -1;
    uint32_t now = REG_TIME_US_LO;
    usb_hid_ep_t fb;
    const usb_hid_ep_t *ep = ulpi_get_hid_ep(dev, ep_idx, &fb);
    if (!ep)
        return -1;

    uint32_t ivl_us = (uint32_t)(ep->interval ? ep->interval : 8u) * 1000u;
#ifndef SIM_M4_SELFTEST
    if ((now - g_int_slots[slot].last_poll_us) < ivl_us)
        return 0;
#endif
    (void)ivl_us;
    g_int_slots[slot].last_poll_us = now;

    uint8_t dt = (ep_idx < dev->hid_ep_count) ? dev->hid_eps[ep_idx].dt_in : dev->hid_dt_in;
    uint16_t req_len = (ep->mps_in > 0u && ep->mps_in <= 64u) ? ep->mps_in : 8u;
    if (req_len > max_len && max_len > 0u)
        req_len = max_len;
    int rc = ulpi_pkt_once(dev, ep->ep_in & 0x0Fu, ULPI_PID_IN, &dt, (uint8_t *)buf, req_len, 1);
    if (ep_idx < dev->hid_ep_count)
        dev->hid_eps[ep_idx].dt_in = dt;
    if (ep_idx == 0u)
        dev->hid_dt_in = dt;
    return rc;
}

int usb_ulpi_int_in_arm(usb_device_t *dev)
{
    return usb_ulpi_int_in_arm_slot(dev, 0u, 0u);
}

int usb_ulpi_int_in_poll(usb_device_t *dev, void *buf, uint16_t max_len)
{
    return usb_ulpi_int_in_poll_slot(dev, 0u, 0u, buf, max_len);
}

static int ulpi_enum_dev(usb_bus_state_t *bus, uint8_t speed,
                         uint8_t parent_addr, uint8_t parent_port, uint8_t depth)
{
    if (bus->dev_count >= USB_MAX_DEVS || depth > 3u)
        return 0;

    uint8_t idx = bus->dev_count;
    usb_device_t *dev = &bus->devs[idx];
    umem_zero(dev, sizeof(*dev));
    dev->speed       = speed;
    dev->parent_addr = parent_addr;
    dev->parent_port = parent_port;
    dev->ep0_mps     = (speed == USB_SPEED_LOW) ? 8u : 64u;

    uint8_t ddesc[18];
    umem_zero(ddesc, sizeof(ddesc));
    int rc = usb_ulpi_ctrl_xfer(dev, 0x80u, 0x06u, 0x0100u, 0u, ddesc, 8u);
    if (rc < 8) {
        ulog_str("ULPI ENUM FAIL step=1 rc=");
        ulog_hex32((uint32_t)rc);
        ulog_str(" STAT=");
        ulog_hex32(REG_ULPI_STAT);
        ulog_str(" PHY=");
        ulog_hex32(REG_ULPI_PHY_REG);
        ulog_str("\n");
        return -1;
    }
    if (ddesc[7] >= 8u && ddesc[7] <= 64u)
        dev->ep0_mps = ddesc[7];

    uint8_t new_addr = (uint8_t)(bus->dev_count + 1u);
    rc = usb_ulpi_ctrl_xfer(dev, 0x00u, 0x05u, new_addr, 0u, 0, 0u);
    if (rc < 0) {
        ulog_str("ULPI ENUM FAIL step=2 rc=");
        ulog_hex32((uint32_t)rc);
        ulog_str(" STAT=");
        ulog_hex32(REG_ULPI_STAT);
        ulog_str(" PHY=");
        ulog_hex32(REG_ULPI_PHY_REG);
        ulog_str("\n");
        return -1;
    }
#ifdef SIM_M4_SELFTEST
    udelay_ms(1u);
#else
    udelay_ms(10u);
#endif
    dev->addr = new_addr;
    bus->dev_count++;

    if (usb_ulpi_ctrl_xfer(dev, 0x80u, 0x06u, 0x0100u, 0u, ddesc, 18u) >= 18) {
        dev->vid = (uint16_t)ddesc[8] | ((uint16_t)ddesc[9] << 8);
        dev->pid = (uint16_t)ddesc[10] | ((uint16_t)ddesc[11] << 8);
        if (ddesc[4] == 0x09u)
            dev->is_hub = 1u;
    }

    uint8_t cfg[512];
    umem_zero(cfg, sizeof(cfg));
    rc = usb_ulpi_ctrl_xfer(dev, 0x80u, 0x06u, 0x0200u, 0u, cfg, 9u);
    if (rc < 9) {
        uint32_t t8 = g_last_err.tmo_cnt > 255u ? 255u : g_last_err.tmo_cnt;
        uint32_t c8 = g_last_err.crc_cnt > 255u ? 255u : g_last_err.crc_cnt;
        uint32_t n8 = g_last_err.nak_cnt > 255u ? 255u : g_last_err.nak_cnt;
        uint32_t d8 = g_last_err.dte_cnt > 255u ? 255u : g_last_err.dte_cnt;
        ulog_str("ULPI CFG FAIL a="); ulog_phy_byte(new_addr);
        ulog_str(" tot=09 rc="); ulog_hex32((uint32_t)rc);
        ulog_str(" done="); ulog_hex32(g_last_err.done);
        ulog_str(" tmo/crc/nak/dte="); ulog_hex32((t8 << 24) | (c8 << 16) | (n8 << 8) | d8);
        ulog_str(" st="); ulog_hex32(g_last_err.stat);
        ulog_str("\n");
        return 0;
    }
    uint16_t tot = (uint16_t)cfg[2] | ((uint16_t)cfg[3] << 8);
    if (tot > sizeof(cfg))
        tot = sizeof(cfg);
    rc = usb_ulpi_ctrl_xfer(dev, 0x80u, 0x06u, 0x0200u, 0u, cfg, tot);
    if (rc < (int)tot) {
        uint32_t t8 = g_last_err.tmo_cnt > 255u ? 255u : g_last_err.tmo_cnt;
        uint32_t c8 = g_last_err.crc_cnt > 255u ? 255u : g_last_err.crc_cnt;
        uint32_t n8 = g_last_err.nak_cnt > 255u ? 255u : g_last_err.nak_cnt;
        uint32_t d8 = g_last_err.dte_cnt > 255u ? 255u : g_last_err.dte_cnt;
        ulog_str("ULPI CFG FAIL a="); ulog_phy_byte(new_addr);
        ulog_str(" tot="); ulog_hex32(tot);
        ulog_str(" rc="); ulog_hex32((uint32_t)rc);
        ulog_str(" done="); ulog_hex32(g_last_err.done);
        ulog_str(" tmo/crc/nak/dte="); ulog_hex32((t8 << 24) | (c8 << 16) | (n8 << 8) | d8);
        ulog_str(" st="); ulog_hex32(g_last_err.stat);
        ulog_str("\n");
        return 0;
    }

    uint8_t cfg_val = cfg[5];
    uint8_t cur_cls = 0u, cur_sub = 0u, cur_prt = 0u, cur_if = 0u;
    uint16_t cur_hid_rdesc_len = 0u;
    uint32_t pos = 0u;
    while ((pos + 2u) <= tot) {
        uint8_t dlen  = cfg[pos];
        uint8_t dtype = cfg[pos + 1u];
        if (dlen < 2u || (pos + dlen) > tot)
            break;
        if (dtype == 4u && dlen >= 9u) {
            cur_if  = cfg[pos + 2u];
            cur_cls = cfg[pos + 5u];
            cur_sub = cfg[pos + 6u];
            cur_prt = cfg[pos + 7u];
            cur_hid_rdesc_len = 0u;
            if (cur_cls == 0x09u)
                dev->is_hub = 1u;
        } else if (dtype == 0x21u && dlen >= 9u && cur_cls == 0x03u) {
            if (cfg[pos + 6u] == 0x22u)
                cur_hid_rdesc_len = (uint16_t)cfg[pos + 7u] | ((uint16_t)cfg[pos + 8u] << 8);
        } else if (dtype == 5u && dlen >= 7u) {
            uint8_t ep_addr = cfg[pos + 2u];
            uint8_t bm_attr = cfg[pos + 3u] & 3u;
            uint16_t mps    = (uint16_t)cfg[pos + 4u] | ((uint16_t)(cfg[pos + 5u] & 7u) << 8);
            uint8_t ivl     = cfg[pos + 6u];
            if (cur_cls == 0x08u && cur_sub == 0x06u && cur_prt == 0x50u && bm_attr == 2u) {
                dev->has_msc   = 1u;
                dev->msc_iface = cur_if;
                if (ep_addr & 0x80u) {
                    dev->msc_ep_in  = ep_addr;
                    dev->msc_mps_in = (mps && mps <= 64u) ? mps : 64u;
                } else {
                    dev->msc_ep_out  = ep_addr;
                    dev->msc_mps_out = (mps && mps <= 64u) ? mps : 64u;
                }
            } else if (cur_cls == 0x03u && bm_attr == 3u && (ep_addr & 0x80u)) {
                if (dev->hid_ep_count < USB_MAX_HID_EPS) {
                    usb_hid_ep_t *hep = &dev->hid_eps[dev->hid_ep_count++];
                    hep->iface     = cur_if;
                    hep->subclass  = cur_sub;
                    hep->proto     = cur_prt;
                    hep->ep_in     = ep_addr;
                    hep->interval  = ivl;
                    hep->dt_in     = 0u;
                    hep->mps_in    = mps ? mps : 8u;
                    hep->rdesc_len = cur_hid_rdesc_len;
                }
                if (!dev->has_hid || (cur_prt == 1u && dev->hid_proto != 1u)) {
                    dev->has_hid      = 1u;
                    dev->hid_iface    = cur_if;
                    dev->hid_proto    = cur_prt;
                    dev->hid_ep_in    = ep_addr;
                    dev->hid_mps_in   = mps ? mps : 8u;
                    dev->hid_interval = ivl;
                }
            }
        }
        pos += dlen;
    }

    (void)usb_ulpi_ctrl_xfer(dev, 0x00u, 0x09u, cfg_val, 0u, 0, 0u);
    udelay_ms(4u);

    if (dev->has_msc && bus->msc_idx < 0)
        bus->msc_idx = (int8_t)idx;
    if (dev->has_hid && (bus->hid_idx < 0 || dev->hid_proto == 1u))
        bus->hid_idx = (int8_t)idx;

    ulog_str("ULPI DEV addr=");
    ulog_hex32(dev->addr);
    ulog_str(" VID:PID=");
    ulog_hex32(((uint32_t)dev->vid << 16) | dev->pid);
    if (dev->is_hub) ulog_str(" [HUB]");
    if (dev->has_msc) ulog_str(" [MSC]");
    if (dev->has_hid) ulog_str(" [HID]");
    ulog_str("\n");

    if (dev->is_hub) {
        uint8_t hdesc[16];
        umem_zero(hdesc, sizeof(hdesc));
        if (usb_ulpi_ctrl_xfer(dev, 0xA0u, 0x06u, 0x2900u, 0u, hdesc, 9u) < 7)
            return 0;
        uint8_t nports = hdesc[2];
        if (nports > 7u)
            nports = 7u;
        dev->hub_ports = nports;
        uint32_t pgood_ms = (uint32_t)hdesc[5] * 2u;
#ifdef SIM_M4_SELFTEST
        if (pgood_ms < 10u) pgood_ms = 10u;
#else
        if (pgood_ms < 300u) pgood_ms = 300u;
#endif
        for (uint8_t p = 1u; p <= nports; p++)
            (void)usb_ulpi_ctrl_xfer(dev, 0x23u, 0x03u, 8u, p, 0, 0u);
        udelay_ms(pgood_ms);

        for (uint8_t p = 1u; p <= nports; p++) {
            uint8_t pst[4] = {0, 0, 0, 0};
            if (usb_ulpi_ctrl_xfer(dev, 0xA3u, 0x00u, 0u, p, pst, 4u) < 4)
                continue;
            uint16_t ps = (uint16_t)pst[0] | ((uint16_t)pst[1] << 8);
            if ((ps & 1u) == 0u)
                continue;
            (void)usb_ulpi_ctrl_xfer(dev, 0x23u, 0x01u, 16u, p, 0, 0u);
            (void)usb_ulpi_ctrl_xfer(dev, 0x23u, 0x03u, 4u, p, 0, 0u);
#ifdef SIM_M4_SELFTEST
            udelay_ms(5u);
#else
            udelay_ms(50u);
#endif
            for (int t = 0; t < 15; t++) {
                if (usb_ulpi_ctrl_xfer(dev, 0xA3u, 0x00u, 0u, p, pst, 4u) >= 4) {
                    ps = (uint16_t)pst[0] | ((uint16_t)pst[1] << 8);
                    if ((ps & (1u << 4)) == 0u && (ps & (1u << 1)) != 0u)
                        break;
                }
                udelay_ms(5u);
            }
            (void)usb_ulpi_ctrl_xfer(dev, 0x23u, 0x01u, 20u, p, 0, 0u);
#ifdef SIM_M4_SELFTEST
            udelay_us(100u);
#else
            udelay_ms(20u); // T_RSTRCY post-reset recovery
#endif
            uint8_t cspd = (ps & (1u << 9)) ? USB_SPEED_LOW : USB_SPEED_FULL;
            (void)ulpi_enum_dev(bus, cspd, dev->addr, p, (uint8_t)(depth + 1u));
        }
    }
    return 0;
}

int usb_ulpi_scan_bus(usb_bus_state_t *bus)
{
    umem_zero(g_int_slots, sizeof(g_int_slots));
    bus->dev_count = 0u;
    bus->msc_idx   = -1;
    bus->hid_idx   = -1;
    umem_zero(bus->devs, sizeof(bus->devs));

    uint32_t st = REG_ULPI_STAT;
    uint32_t ls = (st & ULPI_STAT_LINE_MASK) >> ULPI_STAT_LINE_SHIFT;
    int dbg = ulpi_phy_read(0x15u);
    uint32_t ls_dbg = (dbg >= 0) ? ((uint32_t)dbg & 3u) : 0u;
    bus->portsc1        = st;
    bus->root_connected = (ls != 0u || ls_dbg != 0u) ? 1u : 0u;
    bus->root_enabled   = 0u;

    ulog_str("ULPI ROOT STAT=");
    ulog_hex32(st);
    ulog_str(" RXCMD=");
    ulog_hex32(REG_ULPI_PHY_REG);
    ulog_str(" DBG=");
    ulog_phy_byte(dbg);
    ulog_str("\n");

    if (!bus->root_connected) {
        ulog_str("ULPI ROOT: no device\n");
        return 0;
    }

    // Halt SOFs before driving 20 ms SE0 USB bus reset, then restore Full-Speed host transceiver
    REG_ULPI_CTRL = ULPI_CTRL_PHY_RST_N;
    (void)ulpi_phy_write(ULPI_REG_FUNC_CTRL, 0x50u);
#ifdef SIM_M4_SELFTEST
    udelay_us(200u);
#else
    udelay_ms(20u);
#endif
    (void)ulpi_phy_write(ULPI_REG_FUNC_CTRL, 0x45u);
    ulog_str("POSTRST R04="); ulog_phy_byte(ulpi_phy_read(0x04u));
    ulog_str(" R15="); ulog_phy_byte(ulpi_phy_read(0x15u));
    ulog_str(" STAT="); ulog_hex32(REG_ULPI_STAT);
    ulog_str(" PHY="); ulog_hex32(REG_ULPI_PHY_REG);
    ulog_str("\n");
    REG_ULPI_CTRL = ULPI_CTRL_PHY_RST_N | ULPI_CTRL_SOF_EN;
#ifdef SIM_M4_SELFTEST
    udelay_us(200u);
#else
    udelay_ms(20u);
#endif
    ulog_str("POSTSOF STAT="); ulog_hex32(REG_ULPI_STAT);
    ulog_str(" PHY="); ulog_hex32(REG_ULPI_PHY_REG);
    ulog_str(" R04="); ulog_phy_byte(ulpi_phy_read(0x04u));
    ulog_str(" R15="); ulog_phy_byte(ulpi_phy_read(0x15u));
    ulog_str("\n");

#ifndef SIM_M4_SELFTEST
    {
        usb_device_t tmp_dev;
        umem_zero(&tmp_dev, sizeof(tmp_dev));
        tmp_dev.addr = 0u;
        tmp_dev.speed = USB_SPEED_FULL;
        uint8_t dt = 0u;
        uint8_t setup[8] = {0x80u, 0x06u, 0x00u, 0x01u, 0x00u, 0x00u, 0x08u, 0x00u};
        int prc = ulpi_pkt_once(&tmp_dev, 0u, ULPI_PID_SETUP, &dt, setup, 8u, 1);
        ulog_str("PROBE1 rc="); ulog_hex32((uint32_t)prc);
        ulog_str(" STAT="); ulog_hex32(REG_ULPI_STAT);
        ulog_str(" PHY="); ulog_hex32(REG_ULPI_PHY_REG);
        ulog_str(" R04="); ulog_phy_byte(ulpi_phy_read(0x04u));
        ulog_str(" R15="); ulog_phy_byte(ulpi_phy_read(0x15u));
        ulog_str("\n");
        if (prc <= 0) {
            for (uint32_t ti = 0u; ti < 16u; ti++) {
                if ((ti & 3u) == 0u) ulog_str("T:");
                ulog_str(" "); ulog_hex32(ULPI_DBG_BUF(ti));
                if ((ti & 3u) == 3u) ulog_str("\n");
            }
        }
    }
#endif
    g_boot_log_cap = 0;

    bus->root_enabled = 1u;
    bus->root_speed   = USB_SPEED_FULL;
    return ulpi_enum_dev(bus, USB_SPEED_FULL, 0u, 1u, 0u);
}

int usb_ulpi_host_init(usb_bus_state_t *bus, usb_log_fn_t log_fn)
{
    g_ulpi_log = log_fn;
    if (g_boot_log_pos == 0u)
        g_boot_log_cap = 1;
    umem_zero(bus, sizeof(*bus));
    umem_zero(g_int_slots, sizeof(g_int_slots));

    bus->chip_id    = REG_ULPI_ID;
    bus->dcm_locked = 1u;
    if (bus->chip_id != ULPI_ID_MAGIC) {
        ulog_str("ULPI ERR: bad ID=");
        ulog_hex32(bus->chip_id);
        ulog_str("\n");
        return -1;
    }

    uint32_t gpio_keep = (REG_GPIO_OUT & ~(GPIO_USB_RST_N | GPIO_UHUB_RST_N)) | GPIO_ETH_RST_N;
    REG_UHUB_I2C_OUT = 0u;
    REG_GPIO_OUT     = gpio_keep;
    REG_ULPI_CTRL    = 0u;
#ifdef SIM_M4_SELFTEST
    udelay_us(50u);
#else
    udelay_ms(10u);
#endif
    // Release USB3300 reset FIRST so its 60 MHz ULPI clock and PLL lock before USB2514 wakes
    REG_GPIO_OUT     = gpio_keep | GPIO_USB_RST_N;
    REG_ULPI_CTRL    = ULPI_CTRL_PHY_RST_N;
#ifdef SIM_M4_SELFTEST
    udelay_us(100u);
#else
    udelay_ms(20u);
#endif

    int vid_lo = ulpi_phy_read(0x00u);
    int vid_hi = ulpi_phy_read(0x01u);
    int pid_lo = ulpi_phy_read(0x02u);
    int pid_hi = ulpi_phy_read(0x03u);
    ulog_str("ULPI PHY VID=");
    ulog_hex32(((uint32_t)(vid_hi & 0xFF) << 8) | (uint32_t)(vid_lo & 0xFF));
    ulog_str(" PID=");
    ulog_hex32(((uint32_t)(pid_hi & 0xFF) << 8) | (uint32_t)(pid_lo & 0xFF));
    ulog_str(" STAT=");
    ulog_hex32(REG_ULPI_STAT);
    ulog_str("\n");

    (void)ulpi_phy_write(ULPI_REG_FUNC_CTRL, 0x45u);
    (void)ulpi_phy_write(ULPI_REG_OTG_CTRL,  0x06u);
    ulog_str("PREHUB R04="); ulog_phy_byte(ulpi_phy_read(0x04u));
    ulog_str(" R0A="); ulog_phy_byte(ulpi_phy_read(0x0Au));
    ulog_str(" R15="); ulog_phy_byte(ulpi_phy_read(0x15u));
    ulog_str(" PHY="); ulog_hex32(REG_ULPI_PHY_REG);
    ulog_str("\n");

    // Release USB2514 hub reset after USB3300 is configured so LineState 00->01 is observed
    REG_GPIO_OUT     = gpio_keep | GPIO_UHUB_RST_N | GPIO_USB_RST_N;
    REG_UHUB_I2C_OUT = UHUB_I2C_SCL_OE_N | UHUB_I2C_SDA_OE_N;
#ifdef SIM_M4_SELFTEST
    udelay_us(100u);
#else
    udelay_ms(50u);
#endif
    ulog_str("ULPI CFG STAT=");
    ulog_hex32(REG_ULPI_STAT);
    ulog_str(" RXCMD=");
    ulog_hex32(REG_ULPI_PHY_REG);
    ulog_str("\n");

    int rc = usb_ulpi_scan_bus(bus);
    g_boot_log_cap = 0;
    return rc;
}

const char *usb_ulpi_get_boot_log(void)
{
    return g_boot_log;
}

void usb_ulpi_diag(usb_log_fn_t log_fn)
{
    usb_log_fn_t prev = g_ulpi_log;
    if (log_fn)
        g_ulpi_log = log_fn;

    ulog_str("SYS="); ulog_hex32(REG_SYS_STATUS);
    ulog_str(" GPIO="); ulog_hex32(REG_GPIO_OUT);
    ulog_str(" ID="); ulog_hex32(REG_ULPI_ID);
    ulog_str("\nCTRL="); ulog_hex32(REG_ULPI_CTRL);
    ulog_str(" STAT="); ulog_hex32(REG_ULPI_STAT);
    ulog_str(" PHY="); ulog_hex32(REG_ULPI_PHY_REG);
    ulog_str("\nR:");
    static const uint8_t regs[] = {
        0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x07u, 0x0Au, 0x13u, 0x14u, 0x15u, 0x16u
    };
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(regs) / sizeof(regs[0])); i++) {
        ulog_str(" ");
        ulog_phy_byte(regs[i]);
        ulog_str("=");
        ulog_phy_byte(ulpi_phy_read(regs[i]));
    }
    (void)ulpi_phy_write(0x16u, 0xA5u);
    int scr = ulpi_phy_read(0x16u);
    (void)ulpi_phy_write(0x16u, 0x00u);
    ulog_str("\nSCR_A5="); ulog_phy_byte(scr);
    ulog_str(" STAT="); ulog_hex32(REG_ULPI_STAT);
    ulog_str(" PHY="); ulog_hex32(REG_ULPI_PHY_REG);
    ulog_str("\n");
    if (g_boot_log_pos > 0u) {
        ulog_str("--- BOOT ---\n");
        ulog_str(g_boot_log);
    }

    g_ulpi_log = prev;
}
