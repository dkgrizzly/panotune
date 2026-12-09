// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune RGB LED Effect Engine (6.1 kHz Hardware PWM + Legacy Binary Fallback)

#ifndef LED_FX_H
#define LED_FX_H

#include <stdint.h>
#include "panotune_regs.h"

typedef enum {
    LED_STATE_IDLE = 0,
    LED_STATE_BUFFERING = 1,
    LED_STATE_PLAYING = 2,
    LED_STATE_PAUSED = 3,
    LED_STATE_ERROR = 4,
    LED_STATE_NET_DOWN = 5
} led_state_t;

typedef enum {
    LED_PRESET_OFF = 0,
    LED_PRESET_SOLID = 1,
    LED_PRESET_BREATHE_SLOW = 2,
    LED_PRESET_BREATHE_FAST = 3,
    LED_PRESET_PLASMA_SLOW = 4,
    LED_PRESET_PLASMA_FAST = 5,
    LED_PRESET_CANDLE = 6,
    LED_PRESET_BLINK_SLOW = 7,
    LED_PRESET_BLINK_FAST = 8,
    LED_PRESET_VU_PULSE = 9,
    LED_PRESET_COUNT = 10
} led_preset_t;

void        led_fx_fill_defaults(led_state_cfg_t out[LED_STATE_COUNT]);
void        led_fx_init(const led_state_cfg_t *initial_or_null);
void        led_fx_get_states(led_state_cfg_t out[LED_STATE_COUNT]);
void        led_fx_set_states(const led_state_cfg_t in[LED_STATE_COUNT]);
int         led_fx_set_state(led_state_t st, const led_state_cfg_t *cfg);
void        led_fx_reset_defaults(void);
void        led_fx_set_preview(int state_or_neg1, uint32_t now_ms, uint32_t dur_ms);
int         led_fx_get_preview_state(uint32_t now_ms);
int         led_fx_has_hw_pwm(void);

void        led_fx_eval(const led_state_cfg_t *cfg, uint32_t now_ms, uint16_t vu_peak,
                        uint8_t *r_out, uint8_t *g_out, uint8_t *b_out);
void        led_fx_candle_target(uint8_t r_base, uint8_t g_base, uint8_t b_base,
                                 uint8_t rand_val, uint8_t scale,
                                 uint8_t *r_out, uint8_t *g_out, uint8_t *b_out);
void        led_fx_tick(uint32_t now_ms, led_state_t state, uint16_t vu_peak);
int         led_fx_get_cur_hue(uint16_t *hue_out);

const char *led_fx_state_name(led_state_t st);
int         led_fx_parse_state(const char *s);
const char *led_fx_preset_name(led_preset_t pr);
int         led_fx_parse_preset(const char *s);

#endif
