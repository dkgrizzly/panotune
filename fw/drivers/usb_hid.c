// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room USB HID Boot Keyboard & Consumer Control Driver

#include "usb_hid.h"

#define HID_USAGE_PAGE_CONSUMER 0x0Cu

static void hid_zero(void *dst, uint32_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0u; i < n; i++)
        p[i] = 0u;
}

static hid_event_t map_boot_keycode(uint8_t kc)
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

static hid_event_t map_consumer_usage(uint16_t usage)
{
    switch (usage) {
        case 0x00CDu: return HID_EV_PLAY_PAUSE;
        case 0x00B0u: return HID_EV_PLAY;
        case 0x00B1u: return HID_EV_PAUSE;
        case 0x00B5u: return HID_EV_NEXT;
        case 0x00B6u: return HID_EV_PREV;
        case 0x00B7u: return HID_EV_STOP;
        case 0x00E2u: return HID_EV_MUTE;
        case 0x00E9u: return HID_EV_VOL_UP;
        case 0x00EAu: return HID_EV_VOL_DOWN;
        default:      return HID_EV_NONE;
    }
}

typedef struct {
    uint16_t usage_page;
    int32_t  logical_min;
    uint32_t report_size;
    uint32_t report_count;
    uint8_t  report_id;
} hid_global_t;

typedef struct {
    uint8_t  id;
    uint16_t bit_off;
} hid_rid_off_t;

static uint16_t get_rid_bit_off(const hid_rid_off_t *tbl, uint8_t cnt, uint8_t rid)
{
    for (uint8_t i = 0u; i < cnt; i++) {
        if (tbl[i].id == rid)
            return tbl[i].bit_off;
    }
    return 0u;
}

static void add_rid_bit_off(hid_rid_off_t *tbl, uint8_t *cnt, uint8_t rid, uint16_t delta)
{
    for (uint8_t i = 0u; i < *cnt; i++) {
        if (tbl[i].id == rid) {
            tbl[i].bit_off = (uint16_t)(tbl[i].bit_off + delta);
            return;
        }
    }
    if (*cnt < 16u) {
        tbl[*cnt].id = rid;
        tbl[*cnt].bit_off = delta;
        (*cnt)++;
    }
}

static uint32_t read_le_u32(const uint8_t *p, uint8_t dsz)
{
    uint32_t v = 0u;
    for (uint8_t i = 0u; i < dsz; i++)
        v |= ((uint32_t)p[i]) << (i * 8u);
    return v;
}

static int32_t read_le_s32(const uint8_t *p, uint8_t dsz)
{
    if (dsz == 0u)
        return 0;
    uint32_t v = read_le_u32(p, dsz);
    if (dsz == 1u)
        return (int32_t)(int8_t)(v & 0xFFu);
    if (dsz == 2u)
        return (int32_t)(int16_t)(v & 0xFFFFu);
    return (int32_t)v;
}

int hid_parse_report_desc(const uint8_t *desc, uint16_t len, hid_slot_t *slot)
{
    if (!desc || !slot || len == 0u)
        return -1;

    slot->has_report_id = 0u;
    slot->map_count = 0u;

    hid_global_t g = {0u, 0, 0u, 0u, 0u};
    hid_global_t stack[4];
    uint8_t sp = 0u;

    uint32_t local_usages[32];
    uint8_t  local_ucnt = 0u;
    uint32_t usage_min = 0u;
    uint32_t usage_max = 0u;
    uint8_t  has_umin = 0u;
    uint8_t  has_umax = 0u;

    hid_rid_off_t rid_offs[16];
    uint8_t rid_cnt = 0u;

    uint16_t pos = 0u;
    while (pos < len) {
        uint8_t b0 = desc[pos++];
        if (b0 == 0xFEu) { // Long item: skip safely
            if (pos + 2u > len)
                break;
            uint8_t lsz = desc[pos];
            pos = (uint16_t)(pos + 2u);
            if ((uint32_t)pos + lsz > len)
                break;
            pos = (uint16_t)(pos + lsz);
            continue;
        }

        uint8_t dsz   = b0 & 3u;
        if (dsz == 3u)
            dsz = 4u;
        uint8_t btype = (b0 >> 2) & 3u;
        uint8_t btag  = (b0 >> 4) & 0xFu;

        if ((uint32_t)pos + dsz > len)
            break;

        const uint8_t *dp = &desc[pos];
        uint32_t uval = read_le_u32(dp, dsz);
        pos = (uint16_t)(pos + dsz);

        if (btype == 1u) { // Global
            switch (btag) {
                case 0u: g.usage_page   = (uint16_t)uval; break;
                case 1u: g.logical_min  = read_le_s32(dp, dsz); break;
                case 7u: g.report_size  = uval; break;
                case 8u:
                    g.report_id = (uint8_t)uval;
                    slot->has_report_id = 1u;
                    break;
                case 9u: g.report_count = uval; break;
                case 10u:
                    if (sp < 4u)
                        stack[sp++] = g;
                    break;
                case 11u:
                    if (sp > 0u)
                        g = stack[--sp];
                    break;
                default: break;
            }
        } else if (btype == 2u) { // Local
            switch (btag) {
                case 0u:
                    if (local_ucnt < 32u)
                        local_usages[local_ucnt++] = uval;
                    break;
                case 1u:
                    usage_min = uval;
                    has_umin = 1u;
                    break;
                case 2u:
                    usage_max = uval;
                    has_umax = 1u;
                    break;
                default: break;
            }
        } else if (btype == 0u) { // Main
            if (btag == 8u) { // Input
                uint16_t bit_off = get_rid_bit_off(rid_offs, rid_cnt, g.report_id);
                uint32_t total_bits = g.report_size * g.report_count;
                uint16_t span = (total_bits > 0xFFFFu) ? 0u : (uint16_t)total_bits;

                if ((uval & 0x01u) == 0u && g.report_size > 0u && g.report_count > 0u) {
                    int is_var = ((uval & 0x02u) != 0u);
                    if (is_var && g.report_size <= 32u) {
                        for (uint32_t k = 0u; k < g.report_count && slot->map_count < HID_MAX_MAPS; k++) {
                            uint16_t up = g.usage_page;
                            uint16_t u16 = 0u;
                            if (local_ucnt > 0u) {
                                uint32_t raw_u = local_usages[(k < local_ucnt) ? k : (local_ucnt - 1u)];
                                if (raw_u > 0xFFFFu)
                                    up = (uint16_t)(raw_u >> 16);
                                u16 = (uint16_t)(raw_u & 0xFFFFu);
                            } else if (has_umin) {
                                uint32_t raw_u = usage_min + k;
                                if (has_umax && raw_u > usage_max)
                                    raw_u = usage_max;
                                if (raw_u > 0xFFFFu)
                                    up = (uint16_t)(raw_u >> 16);
                                u16 = (uint16_t)(raw_u & 0xFFFFu);
                            }
                            if (up == HID_USAGE_PAGE_CONSUMER) {
                                hid_event_t ev = map_consumer_usage(u16);
                                if (ev != HID_EV_NONE) {
                                    hid_map_t *m = &slot->maps[slot->map_count++];
                                    m->kind        = HID_MAP_VAR_BIT;
                                    m->report_id   = g.report_id;
                                    m->bit_off     = (uint16_t)(bit_off + k * g.report_size);
                                    m->bit_size    = (uint8_t)g.report_size;
                                    m->count       = 1u;
                                    m->event       = (uint8_t)ev;
                                    m->usage_min   = u16;
                                    m->logical_min = g.logical_min;
                                }
                            }
                        }
                    } else if (!is_var && g.usage_page == HID_USAGE_PAGE_CONSUMER &&
                               g.report_size <= 32u && slot->map_count < HID_MAX_MAPS) {
                        hid_map_t *m = &slot->maps[slot->map_count++];
                        m->kind        = HID_MAP_ARRAY;
                        m->report_id   = g.report_id;
                        m->bit_off     = bit_off;
                        m->bit_size    = (uint8_t)g.report_size;
                        m->count       = (g.report_count > 16u) ? 16u : (uint8_t)g.report_count;
                        m->event       = (uint8_t)HID_EV_NONE;
                        m->usage_min   = has_umin ? (uint16_t)(usage_min & 0xFFFFu) : 0u;
                        m->logical_min = g.logical_min;
                    }
                }
                if (span > 0u)
                    add_rid_bit_off(rid_offs, &rid_cnt, g.report_id, span);
            }
            local_ucnt = 0u;
            usage_min  = 0u;
            usage_max  = 0u;
            has_umin   = 0u;
            has_umax   = 0u;
        }
    }
    return (int)slot->map_count;
}

static uint32_t extract_bits_le(const uint8_t *buf, uint16_t byte_len, uint16_t bit_off, uint8_t bit_size)
{
    if (!buf || bit_size == 0u || bit_size > 32u)
        return 0u;
    uint32_t end_bit = (uint32_t)bit_off + bit_size;
    if (end_bit > ((uint32_t)byte_len * 8u))
        return 0u;

    uint32_t v = 0u;
    for (uint8_t b = 0u; b < bit_size; b++) {
        uint16_t idx = (uint16_t)((bit_off + b) >> 3);
        uint8_t  sh  = (uint8_t)((bit_off + b) & 7u);
        if (buf[idx] & (1u << sh))
            v |= (1u << b);
    }
    return v;
}

static hid_event_t decode_boot_kbd(hid_slot_t *slot, const uint8_t *rep, int len)
{
    hid_event_t ev = HID_EV_NONE;
    for (int i = 2; i < 8 && i < len; i++) {
        uint8_t kc = rep[i];
        if (kc == 0u)
            continue;
        int seen = 0;
        for (int j = 0; j < 6; j++) {
            if (slot->prev_keys[j] == kc) {
                seen = 1;
                break;
            }
        }
        if (!seen && ev == HID_EV_NONE)
            ev = map_boot_keycode(kc);
    }
    for (int j = 0; j < 6; j++)
        slot->prev_keys[j] = ((2 + j) < len) ? rep[2 + j] : 0u;
    return ev;
}

static void push_pressed_ev(uint16_t *cur_evs, uint8_t *cur_cnt, uint16_t tok, hid_event_t ev)
{
    if (ev == HID_EV_NONE || *cur_cnt >= 4u)
        return;
    for (uint8_t i = 0u; i < *cur_cnt; i++) {
        if (cur_evs[i] == tok)
            return;
    }
    cur_evs[(*cur_cnt)++] = tok;
}

static hid_event_t commit_edge_events(uint16_t prev_cons[4], const uint16_t cur_toks[4],
                                      const uint8_t cur_evs[4], uint8_t cur_cnt)
{
    hid_event_t out = HID_EV_NONE;
    for (uint8_t i = 0u; i < cur_cnt; i++) {
        int seen = 0;
        for (uint8_t j = 0u; j < 4u; j++) {
            if (prev_cons[j] == cur_toks[i]) {
                seen = 1;
                break;
            }
        }
        if (!seen && out == HID_EV_NONE)
            out = (hid_event_t)cur_evs[i];
    }
    for (uint8_t j = 0u; j < 4u; j++)
        prev_cons[j] = (j < cur_cnt) ? cur_toks[j] : 0u;
    return out;
}

static hid_event_t decode_consumer(hid_slot_t *slot, const uint8_t *rep, int len)
{
    if (len <= 0)
        return HID_EV_NONE;

    uint8_t rid = 0u;
    const uint8_t *pay = rep;
    uint16_t plen = (uint16_t)len;
    if (slot->has_report_id) {
        rid = rep[0];
        pay = rep + 1;
        plen = (uint16_t)(len - 1);
    }

    int any_map_for_rid = 0;
    for (uint8_t i = 0u; i < slot->map_count; i++) {
        if (slot->maps[i].report_id == rid) {
            any_map_for_rid = 1;
            break;
        }
    }
    if (!any_map_for_rid)
        return HID_EV_NONE;

    uint16_t cur_toks[4] = {0u, 0u, 0u, 0u};
    uint8_t  cur_evs[4]  = {0u, 0u, 0u, 0u};
    uint8_t  cur_cnt = 0u;

    for (uint8_t i = 0u; i < slot->map_count && cur_cnt < 4u; i++) {
        const hid_map_t *m = &slot->maps[i];
        if (m->report_id != rid)
            continue;
        if (m->kind == HID_MAP_VAR_BIT) {
            uint32_t v = extract_bits_le(pay, plen, m->bit_off, m->bit_size);
            if (v != 0u && m->event != HID_EV_NONE) {
                uint8_t before = cur_cnt;
                push_pressed_ev(cur_toks, &cur_cnt, (uint16_t)(0xFF00u | m->event), (hid_event_t)m->event);
                if (cur_cnt > before)
                    cur_evs[before] = m->event;
            }
        } else if (m->kind == HID_MAP_ARRAY) {
            for (uint8_t k = 0u; k < m->count && cur_cnt < 4u; k++) {
                uint32_t v = extract_bits_le(pay, plen, (uint16_t)(m->bit_off + k * m->bit_size), m->bit_size);
                if (v == 0u)
                    continue;
                int32_t u = (m->usage_min != 0u && (int32_t)v >= m->logical_min)
                            ? ((int32_t)m->usage_min + (int32_t)v - m->logical_min)
                            : (int32_t)v;
                if (u <= 0 || u > 0xFFFF)
                    continue;
                hid_event_t ev = map_consumer_usage((uint16_t)u);
                if (ev != HID_EV_NONE) {
                    uint8_t before = cur_cnt;
                    push_pressed_ev(cur_toks, &cur_cnt, (uint16_t)u, ev);
                    if (cur_cnt > before)
                        cur_evs[before] = (uint8_t)ev;
                }
            }
        }
    }
    return commit_edge_events(slot->prev_cons, cur_toks, cur_evs, cur_cnt);
}

static hid_event_t decode_raw_fallback(hid_slot_t *slot, const uint8_t *rep, int len)
{
    uint16_t cur_toks[4] = {0u, 0u, 0u, 0u};
    uint8_t  cur_evs[4]  = {0u, 0u, 0u, 0u};
    uint8_t  cur_cnt = 0u;

    uint16_t usage = 0u;
    if (len == 2)
        usage = (uint16_t)rep[0] | ((uint16_t)rep[1] << 8);
    else if (len >= 3)
        usage = (uint16_t)rep[1] | ((uint16_t)rep[2] << 8);

    hid_event_t ev = map_consumer_usage(usage);
    if (usage != 0u && ev != HID_EV_NONE) {
        cur_toks[0] = usage;
        cur_evs[0]  = (uint8_t)ev;
        cur_cnt     = 1u;
    }
    return commit_edge_events(slot->prev_cons, cur_toks, cur_evs, cur_cnt);
}

hid_event_t hid_decode_report(hid_slot_t *slot, const uint8_t *rep, int len)
{
    if (!slot || !rep || len <= 0)
        return HID_EV_NONE;
    if (slot->mode == HID_MODE_BOOT_KBD)
        return decode_boot_kbd(slot, rep, len);
    if (slot->mode == HID_MODE_CONSUMER)
        return decode_consumer(slot, rep, len);
    if (slot->mode == HID_MODE_RAW_FALLBACK)
        return decode_raw_fallback(slot, rep, len);
    return HID_EV_NONE;
}

static int try_add_dev_hid_eps(usb_hid_t *hid, usb_device_t *dev)
{
    if (!dev)
        return 0;

    usb_hid_ep_t fallback_ep;
    uint8_t ep_cnt = dev->hid_ep_count;
    if (ep_cnt == 0u && dev->has_hid) {
        ep_cnt = 1u;
        hid_zero(&fallback_ep, sizeof(fallback_ep));
        fallback_ep.iface    = dev->hid_iface;
        fallback_ep.subclass = 1u;
        fallback_ep.proto    = dev->hid_proto ? dev->hid_proto : 1u;
        fallback_ep.ep_in    = dev->hid_ep_in;
        fallback_ep.mps_in   = dev->hid_mps_in ? dev->hid_mps_in : 8u;
        fallback_ep.interval = dev->hid_interval;
    }

    uint8_t start_slot = hid->slot_count;
    uint8_t configured_end = start_slot;
    uint8_t rdesc[512];

    // Phase 1: complete all EP0 control requests before arming any INT PTDs
    for (uint8_t ei = 0u; ei < ep_cnt && configured_end < HID_MAX_SLOTS; ei++) {
        usb_hid_ep_t *ep = (dev->hid_ep_count > 0u) ? &dev->hid_eps[ei] : &fallback_ep;
        uint8_t slot_id = configured_end;
        hid_slot_t *s = &hid->slots[slot_id];
        hid_zero(s, sizeof(*s));
        s->dev     = dev;
        s->ep_idx  = ei;
        s->slot_id = slot_id;

        if (ep->subclass == 1u && ep->proto == 1u) {
            (void)usb_ctrl_xfer(dev, 0x21u, 0x0Bu, 0u, ep->iface, 0, 0u); // SET_PROTOCOL(0=Boot)
            (void)usb_ctrl_xfer(dev, 0x21u, 0x0Au, 0u, ep->iface, 0, 0u); // SET_IDLE(0)
            s->mode = HID_MODE_BOOT_KBD;
            configured_end++;
        } else {
            if (ep->subclass == 1u)
                (void)usb_ctrl_xfer(dev, 0x21u, 0x0Bu, 1u, ep->iface, 0, 0u); // SET_PROTOCOL(1=Report)
            (void)usb_ctrl_xfer(dev, 0x21u, 0x0Au, 0u, ep->iface, 0, 0u); // SET_IDLE(0)
            uint16_t rq_len = ep->rdesc_len;
            if (rq_len == 0u)
                rq_len = 256u;
            if (rq_len > sizeof(rdesc))
                rq_len = (uint16_t)sizeof(rdesc);
            int rc = usb_ctrl_xfer(dev, 0x81u, 0x06u, 0x2200u, ep->iface, rdesc, rq_len);
            ep->rdesc_rc = (rc > 32767) ? 32767 : ((rc < -32768) ? -32768 : (int16_t)rc);
            if (rc > 0) {
                (void)hid_parse_report_desc(rdesc, (uint16_t)rc, s);
                if (s->map_count == 0u) {
                    hid_zero(s, sizeof(*s));
                    continue;
                }
                s->mode = HID_MODE_CONSUMER;
            } else if (ep->proto == 0u) {
                s->mode = HID_MODE_RAW_FALLBACK;
            } else {
                hid_zero(s, sizeof(*s));
                continue;
            }
            configured_end++;
        }
    }

    // Phase 2: arm INT IN PTDs for all configured slots on this device
    int added = 0;
    uint8_t out_idx = start_slot;
    for (uint8_t i = start_slot; i < configured_end; i++) {
        hid_slot_t tmp = hid->slots[i];
        tmp.slot_id = out_idx;
        if (usb_int_in_arm_slot(dev, tmp.ep_idx, out_idx) < 0)
            continue;
        tmp.active = 1u;
        hid->slots[out_idx++] = tmp;
        if (!hid->dev)
            hid->dev = dev;
        added++;
    }
    for (uint8_t i = out_idx; i < configured_end; i++)
        hid_zero(&hid->slots[i], sizeof(hid->slots[i]));
    hid->slot_count = out_idx;
    return added;
}

int usb_hid_init_bus(usb_hid_t *hid, usb_bus_state_t *bus)
{
    if (!hid || !bus)
        return -1;
    hid_zero(hid, sizeof(*hid));

    for (uint8_t i = 0u; i < bus->dev_count && i < USB_MAX_DEVS && hid->slot_count < HID_MAX_SLOTS; i++) {
        usb_device_t *dev = &bus->devs[i];
        if (dev->has_hid || dev->hid_ep_count > 0u)
            (void)try_add_dev_hid_eps(hid, dev);
    }
    if (hid->slot_count == 0u)
        return -1;
    hid->ready = 1u;
    return 0;
}

int usb_hid_init(usb_hid_t *hid, usb_device_t *dev)
{
    if (!hid || !dev || (!dev->has_hid && dev->hid_ep_count == 0u))
        return -1;
    hid_zero(hid, sizeof(*hid));
    if (try_add_dev_hid_eps(hid, dev) <= 0)
        return -2;
    hid->ready = 1u;
    return 0;
}

const char *hid_event_name(hid_event_t ev)
{
    switch (ev) {
        case HID_EV_PLAY_PAUSE: return "PLAY_PAUSE";
        case HID_EV_NEXT:       return "NEXT";
        case HID_EV_PREV:       return "PREV";
        case HID_EV_VOL_UP:     return "VOL_UP";
        case HID_EV_VOL_DOWN:   return "VOL_DOWN";
        case HID_EV_MUTE:       return "MUTE";
        case HID_EV_STOP:       return "STOP";
        case HID_EV_PLAY:       return "PLAY";
        case HID_EV_PAUSE:      return "PAUSE";
        default:                return "NONE";
    }
}

void usb_hid_set_report_cb(usb_hid_t *hid, hid_report_cb_t cb)
{
    if (hid)
        hid->report_cb = cb;
}

hid_event_t usb_hid_poll(usb_hid_t *hid)
{
    if (!hid || !hid->ready)
        return HID_EV_NONE;

    uint8_t rep[64];
    hid_event_t out_ev = HID_EV_NONE;
    for (uint8_t i = 0u; i < hid->slot_count; i++) {
        hid_slot_t *s = &hid->slots[i];
        if (!s->active || !s->dev)
            continue;
        int rc = usb_int_in_poll_slot(s->dev, s->ep_idx, s->slot_id, rep, (uint16_t)sizeof(rep));
        if (rc <= 0)
            continue;
        s->rx_count++;
        s->last_len = (rc > 255) ? 255u : (uint8_t)rc;
        uint8_t cp = (rc > 8) ? 8u : (uint8_t)rc;
        for (uint8_t b = 0u; b < 8u; b++)
            s->last_raw[b] = (b < cp) ? rep[b] : 0u;

        hid_event_t ev = hid_decode_report(s, rep, rc);
        if (hid->report_cb) {
            uint8_t iface = (s->dev && s->ep_idx < s->dev->hid_ep_count)
                            ? s->dev->hid_eps[s->ep_idx].iface : 0u;
            hid->report_cb(s->slot_id, iface, s->mode, rep, rc, ev);
        }
        if (ev != HID_EV_NONE && out_ev == HID_EV_NONE) {
            out_ev = ev;
            hid->ev_count++;
            hid->last_ev = (uint8_t)ev;
        }
    }
    return out_ev;
}
