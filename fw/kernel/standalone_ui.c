// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone Pano Button & RGB LED Controls (REQ-USB-002)

#include "standalone_ui.h"
#include "panotune_regs.h"

static void prev_track(standalone_ui_t *ui)
{
    if (ui->track_count > 0u)
        ui->track_idx = (ui->track_idx == 0u) ? (uint16_t)(ui->track_count - 1u)
                                              : (uint16_t)(ui->track_idx - 1u);
}

static void next_track(standalone_ui_t *ui)
{
    if (ui->track_count > 0u)
        ui->track_idx = (uint16_t)((ui->track_idx + 1u) % ui->track_count);
}

static void toggle_play(standalone_ui_t *ui)
{
    if (ui->track_count == 0u)
        return;
    ui->play_state = (ui->play_state == UI_PLAY_PLAYING) ? UI_PLAY_PAUSED : UI_PLAY_PLAYING;
}

void ui_init(standalone_ui_t *ui)
{
    uint8_t *p = (uint8_t *)ui;
    for (uint32_t i = 0; i < sizeof(*ui); i++)
        p[i] = 0u;
    ui->mode   = UI_MODE_STANDALONE;
    ui->volume = 75u;
}

void ui_on_usb_mount(standalone_ui_t *ui, uint16_t track_count)
{
    ui->track_count = track_count;
    ui->track_idx   = 0u;
    if (track_count > 0u && ui->mode == UI_MODE_STANDALONE)
        ui->play_state = UI_PLAY_PLAYING;
}

void ui_on_hid_event(standalone_ui_t *ui, hid_event_t ev)
{
    switch (ev) {
        case HID_EV_PLAY_PAUSE: toggle_play(ui); break;
        case HID_EV_PLAY:       if (ui->play_state == UI_PLAY_PAUSED) toggle_play(ui); break;
        case HID_EV_PAUSE:      if (ui->play_state == UI_PLAY_PLAYING) toggle_play(ui); break;
        case HID_EV_STOP:       if (ui->play_state != UI_PLAY_STOPPED) ui->play_state = UI_PLAY_STOPPED; break;
        case HID_EV_NEXT:       next_track(ui); break;
        case HID_EV_PREV:       prev_track(ui); break;
        case HID_EV_VOL_UP:     if (ui->volume <= 95u) ui->volume += 5u; break;
        case HID_EV_VOL_DOWN:   if (ui->volume >= 5u) ui->volume -= 5u; break;
        case HID_EV_MUTE:       ui->muted ^= 1u; break;
        default: break;
    }
}

void ui_poll_button(standalone_ui_t *ui, uint8_t raw_btn, uint32_t now_us)
{
    if (raw_btn != ui->btn_raw_last) {
        ui->btn_raw_last  = raw_btn;
        ui->btn_change_us = now_us;
    }
    if (raw_btn != ui->btn_stable && (now_us - ui->btn_change_us) >= 20000u) {
        ui->btn_stable = raw_btn;
        if (raw_btn) {
            ui->press_start_us = now_us;
            ui->long_fired     = 0u;
        } else {
            if (!ui->long_fired) {
                ui->click_count++;
                ui->last_release_us = now_us;
            }
        }
    }

    if (ui->btn_stable && !ui->long_fired && (now_us - ui->press_start_us) >= 1200000u) {
        ui->long_fired  = 1u;
        ui->click_count = 0u;
        ui->mode = (ui->mode == UI_MODE_STANDALONE) ? UI_MODE_NETWORK : UI_MODE_STANDALONE;
    }

    if (!ui->btn_stable && ui->click_count > 0u && (now_us - ui->last_release_us) >= 350000u) {
        if (ui->click_count == 1u)
            toggle_play(ui);
        else if (ui->click_count == 2u)
            next_track(ui);
        else
            prev_track(ui);
        ui->click_count = 0u;
    }
}

uint32_t ui_compute_leds(const standalone_ui_t *ui, uint32_t now_us)
{
    uint32_t leds = 0u;
    if (ui->mode == UI_MODE_NETWORK) {
        leds = LED_BLUE_BIT;
    } else if (ui->play_state == UI_PLAY_PLAYING) {
        leds = LED_GREEN_BIT;
    } else if (ui->play_state == UI_PLAY_PAUSED) {
        leds = ((now_us >> 19) & 1u) ? LED_GREEN_BIT : 0u;
    } else {
        leds = ((now_us >> 18) & 1u) ? LED_RED_BIT : 0u;
    }
    if (ui->btn_stable)
        leds |= LED_BLUE_BIT;
    return leds;
}
