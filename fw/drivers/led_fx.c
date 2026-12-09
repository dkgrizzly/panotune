// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune RGB LED Effect Engine (6.1 kHz Hardware PWM + Legacy Binary Fallback)

#include "led_fx.h"

static led_state_cfg_t g_states[LED_STATE_COUNT];
static int             g_hw_pwm = 0;
static int             g_preview_state = -1;
static uint32_t        g_preview_until_ms = 0u;
static uint32_t        g_lfsr = 0xACE1u;

/* 64-entry symmetric sine (0..255) indexed by 0..63 */
static uint8_t sample_sin64(uint32_t phase_8_8)
{
    static const uint8_t quarter16[17] = {
        128, 140, 152, 165, 177, 188, 199, 209,
        218, 226, 234, 240, 245, 249, 252, 254, 255
    };
    uint32_t p = (phase_8_8 >> 2) & 63u;
    uint32_t q = p & 15u;
    uint8_t v0, v1;
    if (p < 16u) {
        v0 = quarter16[q];
        v1 = quarter16[q + 1u];
    } else if (p < 32u) {
        v0 = quarter16[16u - q];
        v1 = quarter16[15u - q];
    } else if (p < 48u) {
        v0 = (uint8_t)(255u - quarter16[q]);
        v1 = (uint8_t)(255u - quarter16[q + 1u]);
    } else {
        v0 = (uint8_t)(255u - quarter16[16u - q]);
        v1 = (uint8_t)(255u - quarter16[15u - q]);
    }
    uint32_t frac = phase_8_8 & 3u;
    return (uint8_t)((v0 * (4u - frac) + v1 * frac) >> 2);
}

/* Perceived brightness gamma ~2.2 curve */
static uint8_t gamma22(uint8_t lin)
{
    if (lin == 0u)
        return 0u;
    uint32_t x = lin;
    uint32_t sq = (x * x + 127u) / 255u;
    uint32_t cu = (sq * x + 127u) / 255u;
    uint32_t out = (sq + cu + 1u) >> 1;
    if (out == 0u)
        out = 1u;
    if (out > 255u)
        out = 255u;
    return (uint8_t)out;
}

static int fx_str_eq_ci(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb)
            return 0;
    }
    return (*a == 0 && *b == 0);
}

static uint32_t next_rand16(void)
{
    uint32_t x = g_lfsr;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x == 0u)
        x = 0xACE1u;
    g_lfsr = x;
    return x & 0xFFFFu;
}

const char *led_fx_state_name(led_state_t st)
{
    static const char *const k_names[LED_STATE_COUNT] = {
        "idle", "buffering", "playing", "paused", "error", "net_down"
    };
    return ((uint32_t)st < LED_STATE_COUNT) ? k_names[st] : "idle";
}

int led_fx_parse_state(const char *s)
{
    if (!s || !*s)
        return -1;
    for (uint32_t i = 0u; i < LED_STATE_COUNT; i++) {
        if (fx_str_eq_ci(s, led_fx_state_name((led_state_t)i)))
            return (int)i;
    }
    if (fx_str_eq_ci(s, "playback"))
        return LED_STATE_PLAYING;
    return -1;
}

const char *led_fx_preset_name(led_preset_t pr)
{
    static const char *const k_presets[LED_PRESET_COUNT] = {
        "off", "solid", "breathe_slow", "breathe_fast",
        "plasma_slow", "plasma_fast", "candle",
        "blink_slow", "blink_fast", "vu_pulse"
    };
    return ((uint32_t)pr < LED_PRESET_COUNT) ? k_presets[pr] : "off";
}

int led_fx_parse_preset(const char *s)
{
    if (!s || !*s)
        return -1;
    for (uint32_t i = 0u; i < LED_PRESET_COUNT; i++) {
        if (fx_str_eq_ci(s, led_fx_preset_name((led_preset_t)i)))
            return (int)i;
    }
    return -1;
}

void led_fx_fill_defaults(led_state_cfg_t out[LED_STATE_COUNT])
{
    static const led_state_cfg_t k_def[LED_STATE_COUNT] = {
        { LED_PRESET_BREATHE_SLOW, 0x00u, 0x88u, 0xFFu, 140u, 180u, {0, 0} }, /* idle */
        { LED_PRESET_BREATHE_FAST, 0xFFu, 0xA0u, 0x00u, 160u, 210u, {0, 0} }, /* buffering */
        { LED_PRESET_PLASMA_SLOW,  0x00u, 0xFFu, 0x80u, 128u, 200u, {0, 0} }, /* playing */
        { LED_PRESET_SOLID,        0xFFu, 0xB8u, 0x00u, 128u, 140u, {0, 0} }, /* paused */
        { LED_PRESET_BLINK_FAST,   0xFFu, 0x18u, 0x18u, 200u, 255u, {0, 0} }, /* error */
        { LED_PRESET_BLINK_SLOW,   0x00u, 0x58u, 0xFFu, 140u, 200u, {0, 0} }  /* net_down */
    };
    for (uint32_t i = 0u; i < LED_STATE_COUNT; i++)
        out[i] = k_def[i];
}

void led_fx_init(const led_state_cfg_t *initial_or_null)
{
    if (initial_or_null)
        led_fx_set_states(initial_or_null);
    else
        led_fx_fill_defaults(g_states);

    g_preview_state = -1;
    g_preview_until_ms = 0u;

#if defined(__riscv) && !defined(NET_HOST_TEST)
    REG_GPIO_LED_PWM = GPIO_LED_PWM_EN;
    g_hw_pwm = ((REG_GPIO_LED_PWM & GPIO_LED_PWM_EN) != 0u) ? 1 : 0;
#else
    g_hw_pwm = 1;
#endif
}

void led_fx_get_states(led_state_cfg_t out[LED_STATE_COUNT])
{
    for (uint32_t i = 0u; i < LED_STATE_COUNT; i++)
        out[i] = g_states[i];
}

void led_fx_set_states(const led_state_cfg_t in[LED_STATE_COUNT])
{
    for (uint32_t i = 0u; i < LED_STATE_COUNT; i++) {
        g_states[i] = in[i];
        if (g_states[i].preset >= LED_PRESET_COUNT)
            g_states[i].preset = LED_PRESET_SOLID;
        g_states[i].rsv[0] = 0u;
        g_states[i].rsv[1] = 0u;
    }
}

int led_fx_set_state(led_state_t st, const led_state_cfg_t *cfg)
{
    if ((uint32_t)st >= LED_STATE_COUNT || !cfg)
        return -1;
    led_state_cfg_t c = *cfg;
    if (c.preset >= LED_PRESET_COUNT)
        return -1;
    c.rsv[0] = 0u;
    c.rsv[1] = 0u;
    g_states[st] = c;
    return 0;
}

void led_fx_reset_defaults(void)
{
    led_fx_fill_defaults(g_states);
}

void led_fx_set_preview(int state_or_neg1, uint32_t now_ms, uint32_t dur_ms)
{
    if (state_or_neg1 < 0 || state_or_neg1 >= (int)LED_STATE_COUNT) {
        g_preview_state = -1;
        g_preview_until_ms = 0u;
    } else {
        g_preview_state = state_or_neg1;
        g_preview_until_ms = now_ms + (dur_ms ? dur_ms : 5000u);
    }
}

int led_fx_get_preview_state(uint32_t now_ms)
{
    if (g_preview_state >= 0 && (int32_t)(now_ms - g_preview_until_ms) >= 0)
        g_preview_state = -1;
    return g_preview_state;
}

int led_fx_has_hw_pwm(void)
{
    return g_hw_pwm;
}

void led_fx_eval(const led_state_cfg_t *cfg, uint32_t now_ms, uint16_t vu_peak,
                 uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    uint32_t r = cfg->r;
    uint32_t g = cfg->g;
    uint32_t b = cfg->b;
    uint32_t scale = cfg->scale;
    uint32_t bright = cfg->bright;
    uint32_t mod = 255u;

    switch (cfg->preset) {
        case LED_PRESET_OFF:
            r = g = b = 0u;
            break;

        case LED_PRESET_SOLID:
            break;

        case LED_PRESET_BREATHE_SLOW:
        case LED_PRESET_BREATHE_FAST: {
            uint32_t spd = (cfg->preset == LED_PRESET_BREATHE_SLOW) ? 64u : 220u;
            /* Scale modulates breath floor/depth: high scale = deep breathe (16..255) */
            uint32_t ph = (now_ms * spd) >> 10;
            uint32_t s = sample_sin64(ph);
            uint32_t floor_v = (scale >= 220u) ? 8u : (220u - scale) >> 1;
            mod = floor_v + (((255u - floor_v) * s) / 255u);
            break;
        }

        case LED_PRESET_PLASMA_SLOW:
        case LED_PRESET_PLASMA_FAST: {
            uint32_t base_spd = (cfg->preset == LED_PRESET_PLASMA_SLOW) ? 28u : 130u;
            uint32_t spd = base_spd + ((base_spd * scale) >> 8);
            uint32_t ph = (now_ms * spd) >> 10;
            uint32_t pr = sample_sin64(ph);
            uint32_t pg = sample_sin64(ph + 85u);
            uint32_t pb = sample_sin64(ph + 170u);
            /* Blend smoothly with selected tint color when scale is mid-range */
            uint32_t tint = 64u;
            r = ((pr * (256u - tint)) + (r * tint)) >> 8;
            g = ((pg * (256u - tint)) + (g * tint)) >> 8;
            b = ((pb * (256u - tint)) + (b * tint)) >> 8;
            break;
        }

        case LED_PRESET_CANDLE: {
            /* Deterministic pseudo-organic candle flicker updated on 40 ms grid + LFSR */
            static uint32_t last_slot = 0xFFFFFFFFu;
            static uint32_t cur_flick = 200u;
            uint32_t slot = now_ms / 42u;
            if (slot != last_slot) {
                last_slot = slot;
                uint32_t n1 = next_rand16() & 0xFFu;
                uint32_t n2 = next_rand16() & 0xFFu;
                uint32_t rnd = (n1 + n2) >> 1;
                /* Occasional subtle dip like a breeze */
                if ((next_rand16() & 15u) == 0u)
                    rnd >>= 1;
                uint32_t depth = 30u + ((scale * 195u) >> 8);
                uint32_t target = 255u - ((depth * (255u - rnd)) >> 8);
                cur_flick = (cur_flick * 2u + target) / 3u;
            }
            mod = cur_flick;
            break;
        }

        case LED_PRESET_BLINK_SLOW:
        case LED_PRESET_BLINK_FAST: {
            uint32_t period = (cfg->preset == LED_PRESET_BLINK_SLOW) ? 1000u : 250u;
            uint32_t on_ms = (period * (64u + ((scale * 128u) >> 8))) >> 8;
            mod = ((now_ms % period) < on_ms) ? 255u : 0u;
            break;
        }

        case LED_PRESET_VU_PULSE: {
            uint32_t boost = ((uint32_t)vu_peak * (128u + scale)) >> 14;
            if (boost > 225u)
                boost = 225u;
            mod = 30u + boost;
            break;
        }

        default:
            break;
    }

    uint32_t gain = (bright * mod + 127u) / 255u;
    uint8_t rl = (uint8_t)((r * gain + 127u) / 255u);
    uint8_t gl = (uint8_t)((g * gain + 127u) / 255u);
    uint8_t bl = (uint8_t)((b * gain + 127u) / 255u);

    *r_out = gamma22(rl);
    *g_out = gamma22(gl);
    *b_out = gamma22(bl);
}

void led_fx_tick(uint32_t now_ms, led_state_t state, uint16_t vu_peak)
{
    int prev = led_fx_get_preview_state(now_ms);
    uint32_t idx = (prev >= 0) ? (uint32_t)prev : (uint32_t)state;
    if (idx >= LED_STATE_COUNT)
        idx = LED_STATE_IDLE;

    uint8_t r = 0u, g = 0u, b = 0u;
    led_fx_eval(&g_states[idx], now_ms, vu_peak, &r, &g, &b);

    if (g_hw_pwm) {
        REG_GPIO_LED_PWM = GPIO_LED_PWM_EN |
                           ((uint32_t)b << 16) |
                           ((uint32_t)g << 8) |
                           (uint32_t)r;
    } else {
        uint32_t bits = 0u;
        if (r >= 64u) bits |= LED_RED_BIT;
        if (g >= 64u) bits |= LED_GREEN_BIT;
        if (b >= 64u) bits |= LED_BLUE_BIT;
        uint32_t base_rst = REG_GPIO_OUT & (GPIO_ETH_RST_N | GPIO_USB_RST_N | GPIO_UHUB_RST_N);
        REG_GPIO_OUT = base_rst | bits;
    }
}
