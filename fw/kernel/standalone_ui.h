// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone Pano Button & RGB LED Controls (REQ-USB-002)

#ifndef STANDALONE_UI_H
#define STANDALONE_UI_H

#include <stdint.h>
#include "usb_hid.h"

typedef enum {
    UI_MODE_STANDALONE = 0,
    UI_MODE_NETWORK    = 1
} ui_mode_t;

typedef enum {
    UI_PLAY_STOPPED = 0,
    UI_PLAY_PLAYING = 1,
    UI_PLAY_PAUSED  = 2
} ui_play_state_t;

typedef struct {
    ui_mode_t       mode;
    ui_play_state_t play_state;
    uint16_t        track_idx;
    uint16_t        track_count;
    uint8_t         volume;
    uint8_t         muted;

    uint8_t         btn_stable;
    uint8_t         btn_raw_last;
    uint32_t        btn_change_us;
    uint32_t        press_start_us;
    uint8_t         long_fired;
    uint8_t         click_count;
    uint32_t        last_release_us;
} standalone_ui_t;

void ui_init(standalone_ui_t *ui);
void ui_on_usb_mount(standalone_ui_t *ui, uint16_t track_count);
void ui_on_hid_event(standalone_ui_t *ui, hid_event_t ev);
void ui_poll_button(standalone_ui_t *ui, uint8_t raw_btn, uint32_t now_us);
uint32_t ui_compute_leds(const standalone_ui_t *ui, uint32_t now_us);

#endif
