// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Wolfson WM8750BL Stereo Codec I2C Driver (0x1A / 0x34)

#ifndef WM8750_H
#define WM8750_H

#include <stdint.h>

typedef enum {
    WM8750_ROUTE_AUTO_HP = 0,
    WM8750_ROUTE_HEADPHONE,
    WM8750_ROUTE_SPEAKER,
    WM8750_ROUTE_BOTH
} wm8750_route_t;

int wm8750_write_reg(uint8_t reg, uint16_t val9);
int wm8750_init(uint32_t sample_rate_hz, int is_24bit);
int wm8750_set_rate(uint32_t sample_rate_hz, int is_24bit);
int wm8750_set_volume(uint8_t vol_pct);
int wm8750_set_mute(int mute);
int wm8750_set_eq(int8_t bass_db, int8_t treble_db);
int     wm8750_set_route(wm8750_route_t route);
wm8750_route_t wm8750_get_route(void);
uint8_t wm8750_get_volume(void);
int     wm8750_get_mute(void);
int     wm8750_adc_select(uint8_t lsel, uint8_t rsel, int dc_meas_in1, int enable);
int     wm8750_hp_sense_enable(int enable);

#endif
