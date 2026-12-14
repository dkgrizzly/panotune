// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room NXP ISP1760/ISP1761 + SMSC USB2513 Host Controller Driver (SPEC-006)

#include "usb_isp1760.h"
#include "usb_ulpi.h"
#include "panotune_regs.h"

#define ISP_REG(off)   (*(volatile uint32_t *)(USB_BASE + (uint32_t)(off)))
#define ISP_REG16(off) (*(volatile uint16_t *)(USB_BASE + (uint32_t)(off)))

#define ISP_USBCMD         0x0020u
#define ISP_CONFIGFLAG     0x0060u
#define ISP_PORTSC1        0x0064u
#define ISP_ISO_SKIP       0x0134u
#define ISP_INT_DONE       0x0140u
#define ISP_INT_SKIP       0x0144u
#define ISP_INT_LAST       0x0148u
#define ISP_ATL_DONE       0x0150u
#define ISP_ATL_SKIP       0x0154u
#define ISP_ATL_LAST       0x0158u
#define ISP_HW_MODE_CTRL   0x0300u
#define ISP_CHIP_ID        0x0304u
#define ISP_SCRATCH        0x0308u
#define ISP_SW_RESET       0x030Cu
#define ISP_BUFFER_STATUS  0x0334u
#define ISP_MEMORY_REG     0x033Cu
#define ISP_PORT1_CTRL     0x0374u

#define ISP_INT_PTD0_OFF   0x0800u
#define ISP_ATL_PTD0_OFF   0x0C00u
#define ISP_ATL_PAY_OFF    0x1000u
#define ISP_INT_PAY_OFF    0x2000u

#define TOK_OUT            0u
#define TOK_IN             1u
#define TOK_SETUP          2u

#define EPT_CTRL           0u
#define EPT_BULK           2u
#define EPT_INT            3u

static usb_log_fn_t g_log = 0;
static uint32_t g_last_dw3 = 0u;
static uint32_t g_int_active_mask = 0u;
static uint32_t g_int_done_latch  = 0u;

static void log_str(const char *s)
{
    if (g_log)
        g_log(s);
}

static void log_hex32(uint32_t v)
{
    char buf[9];
    for (int i = 0; i < 8; i++) {
        uint32_t n = (v >> ((7 - i) * 4)) & 0xFu;
        buf[i] = (char)(n < 10u ? ('0' + n) : ('A' + n - 10u));
    }
    buf[8] = 0;
    log_str(buf);
}

static void delay_us(uint32_t us)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_TIME_US_LO - t0) < us) {
    }
}

static void delay_ms(uint32_t ms)
{
    delay_us(ms * 1000u);
}

static void mem_zero(void *dst, uint32_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0; i < n; i++)
        p[i] = 0u;
}

// -----------------------------------------------------------------------------
// USB2513 Strapping Helper (CFG_SEL[1:0] = 00 -> Internal Default Config)
// -----------------------------------------------------------------------------
static void usb2513_reset_hw_default(uint32_t gpio_keep)
{
    // Drive SCL/CFG_SEL0 (H2) and SDA (H3) low across RESET_N rising edge
    REG_UHUB_I2C_OUT = 0u;
    REG_GPIO_OUT     = gpio_keep;
    delay_ms(15u);
    REG_GPIO_OUT = gpio_keep | GPIO_UHUB_RST_N;
    delay_ms(10u);
    REG_UHUB_I2C_OUT = UHUB_I2C_SCL_OE_N | UHUB_I2C_SDA_OE_N;
    delay_ms(10u);
}

// -----------------------------------------------------------------------------
// ISP1760/1761 Internal SRAM Access (32-bit aligned transfers)
// -----------------------------------------------------------------------------
static void isp_mem_write(uint16_t off, const void *src, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)src;
    for (uint32_t i = 0; i < len; i += 4u) {
        uint32_t w = 0u;
        for (uint32_t b = 0; b < 4u && (i + b) < len; b++)
            w |= ((uint32_t)p[i + b]) << (b * 8u);
        ISP_REG(off + i) = w;
    }
}

static void isp_mem_read(uint16_t off, void *dst, uint32_t len)
{
    uint8_t *p = (uint8_t *)dst;
    uint16_t base = (uint16_t)(off & ~7u);
    uint32_t end  = (uint32_t)off + len;
    ISP_REG(ISP_MEMORY_REG) = (uint32_t)base;
    delay_us(2u);
    for (uint32_t cur = base; cur < end; cur += 4u) {
        uint32_t w = ISP_REG(cur);
        for (uint32_t b = 0u; b < 4u; b++) {
            uint32_t pos = cur + b;
            if (pos >= off && pos < end)
                p[pos - off] = (uint8_t)(w >> (b * 8u));
        }
    }
}

// -----------------------------------------------------------------------------
// ATL & INT PTD Scheduling (Exact ISP1760/1761 Descriptor Layout)
// -----------------------------------------------------------------------------
static void build_ptd(uint32_t ptd[8], const usb_device_t *dev,
                      uint8_t ep, uint8_t token, uint8_t ep_type,
                      uint16_t mps, uint16_t len, uint8_t dt,
                      uint8_t ping, uint16_t pay_off, uint8_t uframe, uint8_t rl)
{
    uint32_t split = (dev->speed != USB_SPEED_HIGH) ? 1u : 0u;
    uint32_t se    = (dev->speed == USB_SPEED_LOW) ? 2u : 0u;
    uint16_t dsa   = (uint16_t)((pay_off - 0x0400u) >> 3);

    ptd[0] = 1u |
             (((uint32_t)len & 0x7FFFu) << 3) |
             (((uint32_t)mps & 0x7FFu) << 18) |
             (1u << 29) |
             (((uint32_t)ep & 1u) << 31);

    ptd[1] = (((uint32_t)ep >> 1) & 7u) |
             (((uint32_t)dev->addr & 0x7Fu) << 3) |
             (((uint32_t)token & 3u) << 10) |
             (((uint32_t)ep_type & 3u) << 12);
    if (split) {
        ptd[1] |= (1u << 14) |
                  ((se & 3u) << 16) |
                  (((uint32_t)dev->tt_port & 0x7Fu) << 18) |
                  (((uint32_t)dev->tt_hub & 0x7Fu) << 25);
    }

    ptd[2] = ((uint32_t)uframe & 0xFFu) |
             (((uint32_t)dsa & 0xFFFFu) << 8) |
             (((uint32_t)rl & 0xFu) << 25);

    ptd[3] = (1u << 31) |
             (((dev->speed == USB_SPEED_HIGH && token == TOK_OUT) ? ((uint32_t)(ping & 1u) << 26) : 0u)) |
             (((uint32_t)dt & 1u) << 25) |
             (3u << 23) |
             (((uint32_t)rl & 0xFu) << 19);

    ptd[4] = (ep_type == EPT_INT) ? 0x01u : 0u;
    ptd[5] = (split && ep_type == EPT_INT) ? 0xFFu : 0u;
    ptd[6] = 0u;
    ptd[7] = 0u;
}

static int isp_run_atl(const usb_device_t *dev, uint8_t ep, uint8_t token,
                       uint8_t ep_type, uint16_t mps, uint8_t *dt_io,
                       void *data, uint16_t len)
{
    uint8_t rl = (dev->speed == USB_SPEED_HIGH) ? 15u : 0u;
    uint8_t dt = dt_io ? *dt_io : 0u;
    uint8_t ping = 0u;
    uint16_t done = 0u;
    uint16_t rem = len;
    uint8_t *buf = (uint8_t *)data;
    uint32_t t_start = REG_TIME_US_LO;

    for (;;) {
        uint32_t ptd[8];
        build_ptd(ptd, dev, ep, token, ep_type, mps, rem, dt,
                  ping, ISP_ATL_PAY_OFF, 0u, rl);

        if (rem > 0u && token != TOK_IN)
            isp_mem_write(ISP_ATL_PAY_OFF, buf + done, rem);

        // Write DW1..DW7 before DW0 (Valid=1 triggers execution)
        (void)ISP_REG16(ISP_ATL_DONE);
        isp_mem_write(ISP_ATL_PTD0_OFF + 4u, &ptd[1], 28u);
        ISP_REG(ISP_ATL_PTD0_OFF) = ptd[0];
        ISP_REG(ISP_ATL_SKIP) = 0xFFFFFFFEu;
        ISP_REG(ISP_BUFFER_STATUS) |= 0x01u;

        uint32_t ptd_rb[4] = {0u, 0u, 0u, 0u};
        uint32_t t0 = REG_TIME_US_LO;
        uint32_t polls = 0u;
        int timed_out = 0;
        while ((ISP_REG16(ISP_ATL_DONE) & 1u) == 0u) {
#ifndef SIM_M4_SELFTEST
            delay_us(50u);
            if ((++polls & 3u) == 0u) {
                isp_mem_read(ISP_ATL_PTD0_OFF, ptd_rb, 16u);
                if ((ptd_rb[0] & 1u) == 0u || (ptd_rb[3] & 0x80000000u) == 0u)
                    break;
            }
#else
            (void)polls;
#endif
            if ((REG_TIME_US_LO - t0) > 1000000u) {
                timed_out = 1;
                break;
            }
        }

        isp_mem_read(ISP_ATL_PTD0_OFF, ptd_rb, 16u);
        (void)ISP_REG16(ISP_ATL_DONE);
        uint32_t dw3 = ptd_rb[3];
        g_last_dw3 = dw3;
        ISP_REG(ISP_ATL_SKIP) = 0xFFFFFFFFu;
        ISP_REG(ISP_ATL_PTD0_OFF) = 0u;
        ISP_REG(ISP_BUFFER_STATUS) &= ~0x01u;
#ifndef SIM_M4_SELFTEST
        delay_us(50u);
#endif
        dt = (uint8_t)((dw3 >> 25) & 1u);
        ping = (uint8_t)((dw3 >> 26) & 1u);
        if (timed_out) {
            if (dt_io)
                *dt_io = dt;
            return -1;
        }
        if (dw3 & (1u << 30)) { // Halt (STALL)
            if (dt_io)
                *dt_io = dt;
            return -2;
        }
        if (dw3 & ((1u << 29) | (1u << 28))) { // Babble / XactErr
            if (dt_io)
                *dt_io = dt;
            return -3;
        }

        uint16_t xferred = (uint16_t)(dw3 & 0x7FFFu);
        if (xferred > rem)
            xferred = rem;
        if (xferred > 0u && token == TOK_IN)
            isp_mem_read(ISP_ATL_PAY_OFF, buf + done, xferred);
        done = (uint16_t)(done + xferred);
        rem  = (uint16_t)(rem - xferred);

        if ((dw3 & (1u << 31)) == 0u)
            break;
        if (len > 0u && rem == 0u)
            break;
        if ((REG_TIME_US_LO - t_start) > 5000000u) {
            if (dt_io)
                *dt_io = dt;
            return -1;
        }
#ifndef SIM_M4_SELFTEST
        delay_us(200u);
#endif
    }

    if (dt_io)
        *dt_io = dt;
    return (int)done;
}

static int ctrl_xfer_once(const usb_device_t *dev,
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
    int rc = isp_run_atl(dev, 0u, TOK_SETUP, EPT_CTRL, dev->ep0_mps, &dt, setup, 8u);
    if (rc < 0)
        return rc;

    uint16_t max_chunk = (dev->speed != USB_SPEED_HIGH && dev->ep0_mps > 0u)
                         ? (uint16_t)dev->ep0_mps : 512u;
    uint16_t rem = wLength;
    uint8_t *p = (uint8_t *)data;
    uint8_t dir_in = (bmRequestType & 0x80u) ? 1u : 0u;
    dt = 1u;
    while (rem > 0u) {
        uint16_t chunk = (rem > max_chunk) ? max_chunk : rem;
        rc = isp_run_atl(dev, 0u, dir_in ? TOK_IN : TOK_OUT, EPT_CTRL,
                         dev->ep0_mps, &dt, p, chunk);
        if (rc < 0)
            return rc;
        p += rc;
        rem -= (uint16_t)rc;
        if ((uint16_t)rc < chunk)
            break;
    }

    uint8_t st_dt = 1u;
    rc = isp_run_atl(dev, 0u, dir_in ? TOK_OUT : TOK_IN, EPT_CTRL,
                     dev->ep0_mps, &st_dt, 0, 0u);
    if (rc < 0)
        return rc;
    return (int)(p - (uint8_t *)data);
}

int usb_ctrl_xfer(const usb_device_t *dev,
                  uint8_t bmRequestType, uint8_t bRequest,
                  uint16_t wValue, uint16_t wIndex,
                  void *data, uint16_t wLength)
{
    if (BOARD_IS_G2())
        return usb_ulpi_ctrl_xfer(dev, bmRequestType, bRequest, wValue, wIndex, data, wLength);
#ifdef SIM_M4_SELFTEST
    return ctrl_xfer_once(dev, bmRequestType, bRequest, wValue, wIndex, data, wLength);
#else
    int rc = -1;
    for (int attempt = 0; attempt < 3; attempt++) {
        rc = ctrl_xfer_once(dev, bmRequestType, bRequest, wValue, wIndex, data, wLength);
        if (rc >= 0)
            return rc;
        delay_ms(5u);
    }
    return rc;
#endif
}

int usb_bulk_xfer(usb_device_t *dev, uint8_t ep, uint8_t dir_in,
                  uint16_t mps, uint8_t *dt_io, void *data, uint32_t len)
{
    if (BOARD_IS_G2())
        return usb_ulpi_bulk_xfer(dev, ep, dir_in, mps, dt_io, data, len);
    uint8_t *p = (uint8_t *)data;
    uint32_t done = 0u;
    while (done < len) {
        uint16_t chunk = (uint16_t)((len - done > 4096u) ? 4096u : (len - done));
        int rc = isp_run_atl(dev, ep & 0x0Fu, dir_in ? TOK_IN : TOK_OUT,
                             EPT_BULK, mps, dt_io, p + done, chunk);
        if (rc < 0)
            return rc;
        done += (uint32_t)rc;
        if ((uint16_t)rc < chunk)
            break;
    }
    return (int)done;
}

static uint8_t calc_int_uframe(const usb_device_t *dev, uint8_t interval)
{
    if (dev->speed == USB_SPEED_HIGH)
        return 0x08u;
    if (interval >= 16u)
        return 0x40u;
    if (interval >= 8u)
        return 0x20u;
    return 0x08u;
}

static uint32_t highest_set_bit_mask(uint32_t mask)
{
    uint32_t last = 1u;
    for (uint32_t i = 0u; i < 32u; i++) {
        if (mask & (1u << i))
            last = (1u << i);
    }
    return last;
}

static const usb_hid_ep_t *get_hid_ep_const(const usb_device_t *dev, uint8_t ep_idx,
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

int usb_int_in_arm_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot)
{
    if (BOARD_IS_G2())
        return usb_ulpi_int_in_arm_slot(dev, ep_idx, slot);
    if (!dev || slot >= 4u)
        return -1;
    usb_hid_ep_t fb;
    const usb_hid_ep_t *ep = get_hid_ep_const(dev, ep_idx, &fb);
    if (!ep)
        return -1;

    uint16_t mps = ep->mps_in ? ep->mps_in : 8u;
    if (mps > 64u)
        mps = 64u;
    uint16_t ptd_off = (uint16_t)(ISP_INT_PTD0_OFF + (uint16_t)slot * 32u);
    uint16_t pay_off = (uint16_t)(ISP_INT_PAY_OFF + (uint16_t)slot * 64u);
    uint8_t  uframe  = calc_int_uframe(dev, ep->interval);

    uint32_t ptd[8];
    build_ptd(ptd, dev, ep->ep_in & 0x0Fu, TOK_IN, EPT_INT,
              mps, mps, ep->dt_in, 0u, pay_off, uframe, 0u);
    isp_mem_write((uint16_t)(ptd_off + 4u), &ptd[1], 28u);
    ISP_REG(ptd_off) = ptd[0];

    g_int_active_mask |= (1u << slot);
    ISP_REG(ISP_INT_LAST) = highest_set_bit_mask(g_int_active_mask);
    ISP_REG(ISP_INT_SKIP) = ~g_int_active_mask;
    ISP_REG(ISP_BUFFER_STATUS) |= 0x02u;
    return 0;
}

int usb_int_in_poll_slot(usb_device_t *dev, uint8_t ep_idx, uint8_t slot,
                         void *buf, uint16_t max_len)
{
    if (BOARD_IS_G2())
        return usb_ulpi_int_in_poll_slot(dev, ep_idx, slot, buf, max_len);
    if (!dev || slot >= 4u)
        return -1;
    usb_hid_ep_t fb;
    if (!get_hid_ep_const(dev, ep_idx, &fb))
        return -1;

    uint32_t mask = (1u << slot);
    uint16_t ptd_off = (uint16_t)(ISP_INT_PTD0_OFF + (uint16_t)slot * 32u);
    uint16_t pay_off = (uint16_t)(ISP_INT_PAY_OFF + (uint16_t)slot * 64u);

    g_int_done_latch |= ISP_REG(ISP_INT_DONE);
    uint32_t ptd_rb[4] = {0u, 0u, 0u, 0u};
    int done = ((g_int_done_latch & mask) != 0u);
#ifndef SIM_M4_SELFTEST
    if (!done) {
        isp_mem_read(ptd_off, ptd_rb, 16u);
        if ((ptd_rb[0] & 1u) == 0u || (ptd_rb[3] & 0x80000000u) == 0u)
            done = 1;
    }
#endif
    if (!done)
        return 0;

    g_int_done_latch &= ~mask;
    isp_mem_read(ptd_off, ptd_rb, 16u);
    uint32_t dw3 = ptd_rb[3];

    g_int_active_mask &= ~mask;
    ISP_REG(ISP_INT_SKIP) = ~g_int_active_mask;
    ISP_REG(ptd_off) = 0u;

    uint8_t dt_next = (uint8_t)((dw3 >> 25) & 1u);
    if (ep_idx < dev->hid_ep_count)
        dev->hid_eps[ep_idx].dt_in = dt_next;
    if (ep_idx == 0u)
        dev->hid_dt_in = dt_next;

    int out_len = 0;
    if (dw3 & (1u << 30)) {
        out_len = -2;
    } else if (!(dw3 & ((1u << 29) | (1u << 28)))) {
        uint16_t n = (uint16_t)(dw3 & 0x7FFFu);
        if (n > max_len)
            n = max_len;
        if (n > 0u && buf)
            isp_mem_read(pay_off, buf, n);
        out_len = (int)n;
    }
    (void)usb_int_in_arm_slot(dev, ep_idx, slot);
    return out_len;
}

int usb_int_in_arm(usb_device_t *dev)
{
    return usb_int_in_arm_slot(dev, 0u, 0u);
}

int usb_int_in_poll(usb_device_t *dev, void *buf, uint16_t max_len)
{
    return usb_int_in_poll_slot(dev, 0u, 0u, buf, max_len);
}

// -----------------------------------------------------------------------------
// USB Standard Descriptors & Recursive Hub Enumeration
// -----------------------------------------------------------------------------
static int enum_usb_dev(usb_bus_state_t *bus, uint8_t speed,
                        uint8_t parent_addr, uint8_t parent_port,
                        uint8_t tt_hub, uint8_t tt_port, uint8_t depth)
{
    if (bus->dev_count >= USB_MAX_DEVS || depth > 3u)
        return 0;

    uint8_t idx = bus->dev_count;
    usb_device_t *dev = &bus->devs[idx];
    mem_zero(dev, sizeof(*dev));
    dev->addr        = 0u;
    dev->speed       = speed;
    dev->parent_addr = parent_addr;
    dev->parent_port = parent_port;
    dev->tt_hub      = tt_hub;
    dev->tt_port     = tt_port;
    dev->ep0_mps     = (speed == USB_SPEED_HIGH) ? 64u : 8u;

    uint8_t ddesc[18];
    mem_zero(ddesc, sizeof(ddesc));
    int rc = usb_ctrl_xfer(dev, 0x80u, 0x06u, 0x0100u, 0u, ddesc, 8u);
    if (rc < 8) {
        log_str("USB ENUM ERR rc=");
        log_hex32((uint32_t)rc);
        log_str(" dw3=");
        log_hex32(g_last_dw3);
        log_str("\n");
        return -1;
    }
    if (ddesc[7] >= 8u && ddesc[7] <= 64u)
        dev->ep0_mps = ddesc[7];

    uint8_t new_addr = (uint8_t)(bus->dev_count + 1u);
    rc = usb_ctrl_xfer(dev, 0x00u, 0x05u, new_addr, 0u, 0, 0u);
    if (rc < 0) {
        log_str("USB ENUM ERR rc=");
        log_hex32((uint32_t)rc);
        log_str(" dw3=");
        log_hex32(g_last_dw3);
        log_str("\n");
        return -1;
    }
    delay_ms(4u);
    dev->addr = new_addr;
    bus->dev_count++;

    if (usb_ctrl_xfer(dev, 0x80u, 0x06u, 0x0100u, 0u, ddesc, 18u) >= 18) {
        dev->vid = (uint16_t)ddesc[8] | ((uint16_t)ddesc[9] << 8);
        dev->pid = (uint16_t)ddesc[10] | ((uint16_t)ddesc[11] << 8);
        if (ddesc[4] == 0x09u)
            dev->is_hub = 1u;
    }

    uint8_t cfg[512];
    mem_zero(cfg, sizeof(cfg));
    rc = usb_ctrl_xfer(dev, 0x80u, 0x06u, 0x0200u, 0u, cfg, 9u);
    if (rc < 9) {
        log_str("USB CFG ERR addr=");
        log_hex32(dev->addr);
        log_str(" rc=");
        log_hex32((uint32_t)rc);
        log_str(" dw3=");
        log_hex32(g_last_dw3);
        log_str("\n");
        return 0;
    }
    uint16_t tot = (uint16_t)cfg[2] | ((uint16_t)cfg[3] << 8);
    if (tot > sizeof(cfg))
        tot = sizeof(cfg);
    rc = usb_ctrl_xfer(dev, 0x80u, 0x06u, 0x0200u, 0u, cfg, tot);
    if (rc < (int)tot) {
        log_str("USB CFG ERR addr=");
        log_hex32(dev->addr);
        log_str(" rc=");
        log_hex32((uint32_t)rc);
        log_str(" dw3=");
        log_hex32(g_last_dw3);
        log_str("\n");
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
                    dev->msc_mps_in = mps ? mps : 512u;
                } else {
                    dev->msc_ep_out  = ep_addr;
                    dev->msc_mps_out = mps ? mps : 512u;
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

    int sc_rc = usb_ctrl_xfer(dev, 0x00u, 0x09u, cfg_val, 0u, 0, 0u);
    if (sc_rc < 0) {
        log_str("USB SET_CFG ERR rc=");
        log_hex32((uint32_t)sc_rc);
        log_str("\n");
    }
    delay_ms(4u);

    if (dev->has_msc && bus->msc_idx < 0)
        bus->msc_idx = (int8_t)idx;
    if (dev->has_hid && (bus->hid_idx < 0 || dev->hid_proto == 1u))
        bus->hid_idx = (int8_t)idx;

    log_str("USB DEV addr=");
    log_hex32(dev->addr);
    log_str(" VID:PID=");
    log_hex32(((uint32_t)dev->vid << 16) | dev->pid);
    if (dev->is_hub) log_str(" [HUB]");
    if (dev->has_msc) log_str(" [MSC]");
    if (dev->has_hid) log_str(" [HID]");
    log_str("\n");

    if (dev->is_hub) {
        uint8_t hdesc[16];
        mem_zero(hdesc, sizeof(hdesc));
        int hrc = usb_ctrl_xfer(dev, 0xA0u, 0x06u, 0x2900u, 0u, hdesc, 9u);
        if (hrc < 7) {
            log_str("USB HUB DESC ERR rc=");
            log_hex32((uint32_t)hrc);
            log_str("\n");
            return 0;
        }
        uint8_t nports = hdesc[2];
        uint32_t pgood_ms = (uint32_t)hdesc[5] * 2u;
        uint32_t hchar = (uint32_t)hdesc[3] | ((uint32_t)hdesc[4] << 8) |
                         ((uint32_t)hdesc[7] << 16) | ((uint32_t)hdesc[8] << 24);
        if (nports > 7u)
            nports = 7u;
        dev->hub_ports = nports;
#ifdef SIM_M4_SELFTEST
        if (pgood_ms < 40u)
            pgood_ms = 40u;
#else
        pgood_ms += 400u;
        if (pgood_ms < 500u)
            pgood_ms = 500u;
#endif
        log_str("USB HUB addr=");
        log_hex32(dev->addr);
        log_str(" nports=");
        log_hex32(nports);
        log_str(" pgood=");
        log_hex32(pgood_ms);
        log_str("\n");
        log_str("USB HUB hchar=");
        log_hex32(hchar);
        log_str("\n");

        uint8_t hst[4] = {0, 0, 0, 0};
        if (usb_ctrl_xfer(dev, 0xA0u, 0x00u, 0u, 0u, hst, 4u) >= 4) {
            uint32_t hs32 = (uint32_t)hst[0] | ((uint32_t)hst[1] << 8) |
                            ((uint32_t)hst[2] << 16) | ((uint32_t)hst[3] << 24);
            log_str("USB HUB hstat=");
            log_hex32(hs32);
            log_str("\n");
        }

        for (uint8_t p = 1u; p <= nports; p++) {
            int prc = usb_ctrl_xfer(dev, 0x23u, 0x03u, 8u, p, 0, 0u); // PORT_POWER
            if (prc < 0) {
                log_str("USB HUB pwr ERR p=");
                log_hex32(p);
                log_str(" rc=");
                log_hex32((uint32_t)prc);
                log_str("\n");
            }
        }
        delay_ms(pgood_ms);

        for (uint8_t p = 1u; p <= nports; p++) {
            uint8_t pst[4] = {0, 0, 0, 0};
            if (usb_ctrl_xfer(dev, 0xA3u, 0x00u, 0u, p, pst, 4u) < 4) {
                log_str("USB HUB p=");
                log_hex32(p);
                log_str(" ps ERR\n");
                continue;
            }
            uint32_t ps32 = (uint32_t)pst[0] | ((uint32_t)pst[1] << 8) |
                            ((uint32_t)pst[2] << 16) | ((uint32_t)pst[3] << 24);
            log_str("USB HUB p=");
            log_hex32(p);
            log_str(" ps=");
            log_hex32(ps32);
            log_str("\n");
            uint16_t ps = (uint16_t)(ps32 & 0xFFFFu);
            if ((ps & 1u) == 0u)
                continue;

            (void)usb_ctrl_xfer(dev, 0x23u, 0x01u, 16u, p, 0, 0u); // C_PORT_CONNECTION
            (void)usb_ctrl_xfer(dev, 0x23u, 0x03u, 4u, p, 0, 0u);  // PORT_RESET
            delay_ms(50u);
            for (int t = 0; t < 20; t++) {
                if (usb_ctrl_xfer(dev, 0xA3u, 0x00u, 0u, p, pst, 4u) >= 4) {
                    ps = (uint16_t)pst[0] | ((uint16_t)pst[1] << 8);
                    if ((ps & (1u << 4)) == 0u && (ps & (1u << 1)) != 0u)
                        break;
                }
                delay_ms(10u);
            }
            log_str("USB HUB p=");
            log_hex32(p);
            log_str(" rst=");
            log_hex32(ps);
            log_str("\n");
            (void)usb_ctrl_xfer(dev, 0x23u, 0x01u, 20u, p, 0, 0u); // C_PORT_RESET
#ifndef SIM_M4_SELFTEST
            delay_ms(20u);
#endif

            uint8_t cspd = USB_SPEED_FULL;
            if (ps & (1u << 9))
                cspd = USB_SPEED_LOW;
            else if (ps & (1u << 10))
                cspd = USB_SPEED_HIGH;

            uint8_t c_hub  = (dev->speed == USB_SPEED_HIGH && cspd != USB_SPEED_HIGH) ? dev->addr : dev->tt_hub;
            uint8_t c_port = (dev->speed == USB_SPEED_HIGH && cspd != USB_SPEED_HIGH) ? p : dev->tt_port;
            (void)enum_usb_dev(bus, cspd, dev->addr, p, c_hub, c_port, (uint8_t)(depth + 1u));
        }
    }
    return 0;
}

int usb_scan_bus(usb_bus_state_t *bus)
{
    if (BOARD_IS_G2())
        return usb_ulpi_scan_bus(bus);
    g_int_active_mask = 0u;
    g_int_done_latch  = 0u;
    ISP_REG(ISP_INT_SKIP) = 0xFFFFFFFFu;
    ISP_REG(ISP_BUFFER_STATUS) &= ~0x02u;
    bus->dev_count = 0u;
    bus->msc_idx   = -1;
    bus->hid_idx   = -1;
    mem_zero(bus->devs, sizeof(bus->devs));

    uint32_t psc = ISP_REG(ISP_PORTSC1);
    bus->portsc1        = psc;
    bus->root_connected = (uint8_t)(psc & 1u);
    bus->root_enabled   = 0u;

    if (!bus->root_connected) {
        log_str("USB ROOT: no device\n");
        return 0;
    }

    ISP_REG(ISP_PORTSC1) = (psc & ~(1u << 2)) | (1u << 8); // PORT_RESET
    delay_ms(50u);
    ISP_REG(ISP_PORTSC1) &= ~(1u << 8);
    delay_ms(10u);

    for (int t = 0; t < 20; t++) {
        psc = ISP_REG(ISP_PORTSC1);
        if (psc & (1u << 2))
            break;
        delay_ms(5u);
    }
    bus->portsc1      = psc;
    bus->root_enabled = (uint8_t)((psc >> 2) & 1u);
    bus->root_speed   = USB_SPEED_HIGH;

    log_str("USB PORTSC1=");
    log_hex32(psc);
    log_str("\n");

    if (!bus->root_enabled)
        return -1;
#ifndef SIM_M4_SELFTEST
    delay_ms(20u);
#endif

    return enum_usb_dev(bus, USB_SPEED_HIGH, 0u, 1u, 0u, 0u, 0u);
}

int usb_host_init(usb_bus_state_t *bus, usb_log_fn_t log_fn)
{
    if (BOARD_IS_G2())
        return usb_ulpi_host_init(bus, log_fn);
    g_log = log_fn;
    mem_zero(bus, sizeof(*bus));

    bus->dcm_locked = (uint8_t)((REG_USB_BRIDGE_STATUS & USB_BRIDGE_DCM_LOCKED) != 0u);
    if (!bus->dcm_locked) {
        log_str("USB ERR: clk_24 DCM unlocked\n");
        return -1;
    }

    // Pulse USB2513 + ISP1761 reset while preserving GPIO_ETH_RST_N & LEDs
    uint32_t gpio_keep = (REG_GPIO_OUT & ~(GPIO_USB_RST_N | GPIO_UHUB_RST_N)) | GPIO_ETH_RST_N;
    usb2513_reset_hw_default(gpio_keep);
    bus->uhub_i2c_ack = 0u;
    log_str("USB2513 HW-default (CFG_SEL=00)\n");

    REG_GPIO_OUT = gpio_keep | GPIO_UHUB_RST_N | GPIO_USB_RST_N;
    delay_ms(20u);

    // Switch ISP1761 to 16-bit bus mode and verify CHIP_ID & SCRATCH
    ISP_REG(ISP_HW_MODE_CTRL) = 0x00000000u;
    bus->chip_id = ISP_REG(ISP_CHIP_ID);
    uint16_t id16 = (uint16_t)(bus->chip_id & 0xFFFFu);
    log_str("ISP CHIP_ID=");
    log_hex32(bus->chip_id);
    log_str("\n");
    if (id16 != 0x1760u && id16 != 0x1761u)
        return -2;

    ISP_REG(ISP_SCRATCH) = 0xA55A1234u;
    if (ISP_REG(ISP_SCRATCH) != 0xA55A1234u)
        return -3;

    // Software reset + transceiver reset, then restore 16-bit mode
    ISP_REG(ISP_SW_RESET) = 0x00000001u;
    delay_ms(20u);
    ISP_REG(ISP_HW_MODE_CTRL) = 0x00000000u;
    ISP_REG(ISP_HW_MODE_CTRL) = 0x80000000u; // ALL_ATX_RESET
    delay_ms(10u);
    ISP_REG(ISP_HW_MODE_CTRL) = 0x00000000u;

    // Port 1 pure host mode + VBUS_DRV + DP/DM pulldowns
    ISP_REG(ISP_PORT1_CTRL) = 0xFFFF0000u;
    ISP_REG(ISP_PORT1_CTRL) = 0x0000041Eu;

    // EHCI reset & enable
    ISP_REG(ISP_USBCMD) = 0x00000002u;
    for (int t = 0; t < 50 && (ISP_REG(ISP_USBCMD) & 2u); t++)
        delay_ms(1u);
    ISP_REG(ISP_USBCMD)     = 0x00000001u;
    ISP_REG(ISP_CONFIGFLAG) = 0x00000001u;
    ISP_REG(ISP_ISO_SKIP)   = 0xFFFFFFFFu;
    ISP_REG(ISP_INT_SKIP)   = 0xFFFFFFFFu;
    ISP_REG(ISP_ATL_SKIP)   = 0xFFFFFFFFu;
    ISP_REG(ISP_INT_LAST)   = 1u;
    ISP_REG(ISP_ATL_LAST)   = 1u;

    ISP_REG(ISP_PORTSC1) |= (1u << 12); // Port Power
    delay_ms(50u);

    return usb_scan_bus(bus);
}
