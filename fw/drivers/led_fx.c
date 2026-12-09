// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune RGB LED Effect Engine (6.1 kHz Hardware PWM + Legacy Binary Fallback)

#include "led_fx.h"

static led_state_cfg_t g_states[LED_STATE_COUNT];
static int             g_hw_pwm = 0;
static int             g_preview_state = -1;
static uint32_t        g_preview_until_ms = 0u;
static uint32_t        g_lfsr = 0xACE1u;
static uint16_t        g_cur_hue = 875u;
static int             g_cur_hue_valid = 0;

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
        { LED_PRESET_PLASMA_SLOW,  0xFFu, 0x80u, 0x00u, 255u, 255u, 166u, 0u }, /* idle */
        { LED_PRESET_BREATHE_FAST, 0xFFu, 0xA0u, 0x00u, 160u, 210u, 128u, 0u }, /* buffering */
        { LED_PRESET_PLASMA_FAST,  0x00u, 0xFFu, 0x80u,  63u, 255u, 128u, 0u }, /* playing */
        { LED_PRESET_PLASMA_FAST,  0x80u, 0x00u, 0xFFu,  64u, 140u, 128u, 0u }, /* paused */
        { LED_PRESET_BLINK_FAST,   0xFFu, 0x18u, 0x18u, 200u, 255u, 128u, 0u }, /* error */
        { LED_PRESET_BLINK_SLOW,   0xFFu, 0x00u, 0x00u, 140u, 200u,  32u, 0u }  /* net_down */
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
    g_cur_hue = 875u;
    g_cur_hue_valid = 0;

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
        if (g_states[i].speed == 0u)
            g_states[i].speed = 128u;
        g_states[i].rsv = 0u;
    }
}

int led_fx_set_state(led_state_t st, const led_state_cfg_t *cfg)
{
    if ((uint32_t)st >= LED_STATE_COUNT || !cfg)
        return -1;
    led_state_cfg_t c = *cfg;
    if (c.preset >= LED_PRESET_COUNT)
        return -1;
    if (c.speed == 0u)
        c.speed = 128u;
    c.rsv = 0u;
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

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static uint16_t wrap_hue(int32_t h)
{
    int32_t m = h % 1536;
    if (m < 0)
        m += 1536;
    return (uint16_t)m;
}

static int32_t hue_delta_signed(int32_t from_h, int32_t to_h)
{
    int32_t d = (to_h - from_h) % 1536;
    if (d > 768)
        d -= 1536;
    else if (d < -768)
        d += 1536;
    return d;
}

static void rgb_to_hsl(uint8_t r, uint8_t g, uint8_t b,
                       uint16_t *h_out, uint8_t *s_out, uint8_t *l_out)
{
    uint32_t cmax = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    uint32_t cmin = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    uint32_t sum  = cmax + cmin;
    uint32_t l    = sum >> 1;
    uint32_t delta = cmax - cmin;

    *l_out = (uint8_t)l;
    if (delta == 0u) {
        *h_out = 0u;
        *s_out = 0u;
        return;
    }

    uint32_t denom = (sum <= 255u) ? sum : (510u - sum);
    uint32_t s = denom ? ((delta * 255u + (denom >> 1)) / denom) : 0u;
    if (s > 255u)
        s = 255u;
    *s_out = (uint8_t)s;

    int32_t h;
    if (cmax == r)
        h = ((int32_t)g - (int32_t)b) * 256 / (int32_t)delta;
    else if (cmax == g)
        h = 512 + (((int32_t)b - (int32_t)r) * 256 / (int32_t)delta);
    else
        h = 1024 + (((int32_t)r - (int32_t)g) * 256 / (int32_t)delta);
    *h_out = wrap_hue(h);
}

static void hsl_to_rgb(uint16_t h_in, uint8_t s, uint8_t l,
                       uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    if (s == 0u) {
        *r_out = l;
        *g_out = l;
        *b_out = l;
        return;
    }

    uint32_t h = (uint32_t)(h_in % 1536u);
    uint32_t l2 = 2u * (uint32_t)l;
    uint32_t factor = (l == 127u || l == 128u) ? 255u : ((l2 > 255u) ? (510u - l2) : l2);
    uint32_t c = (factor * (uint32_t)s + 127u) / 255u;
    int32_t  m = (int32_t)l - (int32_t)(c >> 1);

    uint32_t sec = h >> 8;
    uint32_t f   = h & 255u;
    uint32_t x   = (sec & 1u) ? ((c * (256u - f) + 128u) >> 8) : ((c * f + 128u) >> 8);

    uint32_t r1 = 0u, g1 = 0u, b1 = 0u;
    switch (sec) {
        case 0: r1 = c; g1 = x; b1 = 0u; break;
        case 1: r1 = x; g1 = c; b1 = 0u; break;
        case 2: r1 = 0u; g1 = c; b1 = x; break;
        case 3: r1 = 0u; g1 = x; b1 = c; break;
        case 4: r1 = x; g1 = 0u; b1 = c; break;
        default: r1 = c; g1 = 0u; b1 = x; break;
    }
    *r_out = (uint8_t)clamp_i32((int32_t)r1 + m, 0, 255);
    *g_out = (uint8_t)clamp_i32((int32_t)g1 + m, 0, 255);
    *b_out = (uint8_t)clamp_i32((int32_t)b1 + m, 0, 255);
}

static void rgb_to_hsv(uint8_t r, uint8_t g, uint8_t b,
                       uint16_t *h_out, uint8_t *s_out, uint8_t *v_out)
{
    uint32_t cmax = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    uint32_t cmin = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    uint32_t d    = cmax - cmin;
    *v_out = (uint8_t)cmax;
    if (cmax == 0u || d == 0u) {
        *h_out = 0u;
        *s_out = 0u;
        return;
    }
    uint32_t s = (d * 255u + (cmax >> 1)) / cmax;
    if (s > 255u)
        s = 255u;
    *s_out = (uint8_t)s;

    int32_t h;
    if (cmax == r)
        h = ((int32_t)g - (int32_t)b) * 256 / (int32_t)d;
    else if (cmax == g)
        h = 512 + (((int32_t)b - (int32_t)r) * 256 / (int32_t)d);
    else
        h = 1024 + (((int32_t)r - (int32_t)g) * 256 / (int32_t)d);
    *h_out = wrap_hue(h);
}

static void hsv_to_rgb(uint16_t h_in, uint8_t s, uint8_t v,
                       uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    if (s == 0u) {
        *r_out = v;
        *g_out = v;
        *b_out = v;
        return;
    }
    uint32_t h   = (uint32_t)(h_in % 1536u);
    uint32_t sec = h >> 8;
    uint32_t f   = h & 255u;
    uint32_t p   = ((uint32_t)v * (255u - (uint32_t)s) + 127u) / 255u;
    uint32_t q   = ((uint32_t)v * (255u - (((uint32_t)s * f + 128u) >> 8)) + 127u) / 255u;
    uint32_t t   = ((uint32_t)v * (255u - (((uint32_t)s * (256u - f) + 128u) >> 8)) + 127u) / 255u;
    switch (sec) {
        case 0: *r_out = v;          *g_out = (uint8_t)t; *b_out = (uint8_t)p; break;
        case 1: *r_out = (uint8_t)q; *g_out = v;          *b_out = (uint8_t)p; break;
        case 2: *r_out = (uint8_t)p; *g_out = v;          *b_out = (uint8_t)t; break;
        case 3: *r_out = (uint8_t)p; *g_out = (uint8_t)q; *b_out = v;          break;
        case 4: *r_out = (uint8_t)t; *g_out = (uint8_t)p; *b_out = v;          break;
        default:*r_out = v;          *g_out = (uint8_t)p; *b_out = (uint8_t)q; break;
    }
}

static int32_t step_towards_i32(int32_t cur, int32_t tgt, int32_t step)
{
    if (cur < tgt)
        return ((cur + step) >= tgt) ? tgt : (cur + step);
    if (cur > tgt)
        return ((cur - step) <= tgt) ? tgt : (cur - step);
    return tgt;
}

static int32_t step_hue_q8(int32_t cur_q8, int32_t tgt_q8, int32_t step_q8)
{
    const int32_t FULL_Q8 = 1536 * 256;
    const int32_t HALF_Q8 = 768 * 256;
    int32_t diff = (tgt_q8 - cur_q8) % FULL_Q8;
    if (diff > HALF_Q8)
        diff -= FULL_Q8;
    else if (diff < -HALF_Q8)
        diff += FULL_Q8;
    int32_t adiff = (diff < 0) ? -diff : diff;
    if (adiff <= step_q8)
        return tgt_q8;
    int32_t nxt = (diff > 0) ? (cur_q8 + step_q8) : (cur_q8 - step_q8);
    nxt %= FULL_Q8;
    if (nxt < 0)
        nxt += FULL_Q8;
    return nxt;
}

typedef struct {
    int32_t  h_cur_q8;
    int32_t  s_cur_q8;
    int32_t  h_tgt_q8;
    int32_t  s_tgt_q8;
    uint32_t cfg_key;
    uint32_t last_ms;
    uint8_t  inited;
} plasma_fx_state_t;

typedef struct {
    int32_t  h_cur_q8;
    int32_t  s_cur_q8;
    int32_t  l_cur_q8;
    int32_t  h_tgt_q8;
    int32_t  s_tgt_q8;
    int32_t  l_tgt_q8;
    int32_t  cur_mag;
    uint32_t cfg_key;
    uint32_t last_ms;
    uint8_t  inited;
} candle_fx_state_t;

static plasma_fx_state_t g_plasma_st;
static candle_fx_state_t g_candle_st;

static void plasma_pick_target(uint16_t h_base, uint8_t s_base, uint8_t scale)
{
    uint16_t h_rand = (uint16_t)(next_rand16() % 1536u);
    uint8_t  s_rand = (uint8_t)(next_rand16() & 0xFFu);
    int32_t  dh = hue_delta_signed((int32_t)h_base, (int32_t)h_rand);
    uint16_t h_t = wrap_hue((int32_t)h_base + ((dh * (int32_t)scale) >> 8));
    int32_t  s_t = (((int32_t)(255u - scale) * (int32_t)s_base) + ((int32_t)scale * (int32_t)s_rand)) >> 8;
    g_plasma_st.h_tgt_q8 = (int32_t)h_t << 8;
    g_plasma_st.s_tgt_q8 = clamp_i32(s_t, 0, 255) << 8;
}

static void candle_map_hsv(uint16_t h_base, uint8_t s_base, uint8_t v_base,
                           uint8_t rand_val, uint8_t scale,
                           uint16_t *h_t, uint8_t *s_t, uint8_t *v_t, int32_t *mag_out)
{
    int32_t raw   = (int32_t)rand_val - 128; /* -128..+127 */
    int32_t delta = (raw * (int32_t)scale) / 255;
    if (delta > 0) {
        int32_t pos  = (delta >= 127) ? 128 : delta; /* 1..128 */
        int32_t pos2 = (pos * pos) >> 7;             /* 0..128 quadratic desat */
        *h_t = wrap_hue((int32_t)h_base + ((pos * 86) >> 7)); /* +10 deg @ 192, +20 deg @ 255 */
        *s_t = (uint8_t)clamp_i32((int32_t)s_base - ((pos2 * (int32_t)s_base) >> 7), 0, 255);
        *v_t = (uint8_t)clamp_i32((int32_t)v_base + ((pos * (255 - (int32_t)v_base)) >> 7), 0, 255);
        if (mag_out) *mag_out = pos;
    } else {
        *h_t = h_base;
        *s_t = s_base;
        *v_t = (v_base == 0u) ? 0u : (uint8_t)clamp_i32(((int32_t)v_base * (256 + delta)) >> 8, 1, 255);
        if (mag_out) *mag_out = -delta;
    }
}

void led_fx_candle_target(uint8_t r_base, uint8_t g_base, uint8_t b_base,
                          uint8_t rand_val, uint8_t scale,
                          uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    uint16_t hb = 0u, ht = 0u;
    uint8_t sb = 0u, vb = 0u, st = 0u, vt = 0u;
    rgb_to_hsv(r_base, g_base, b_base, &hb, &sb, &vb);
    candle_map_hsv(hb, sb, vb, rand_val, scale, &ht, &st, &vt, 0);
    hsv_to_rgb(ht, st, vt, r_out, g_out, b_out);
}

static void candle_pick_target(uint16_t h_base, uint8_t s_base, uint8_t v_base, uint8_t scale)
{
    uint32_t rand_val;
    if ((next_rand16() & 7u) == 0u) {
        /* Occasional sharp "lick" of light or sudden breeze dip */
        rand_val = next_rand16() & 0xFFu;
    } else {
        uint32_t r1 = next_rand16() & 0xFFu;
        uint32_t r2 = next_rand16() & 0xFFu;
        rand_val = (r1 + r2 + 1u) >> 1;
        if (rand_val > 255u)
            rand_val = 255u;
    }
    uint16_t ht = 0u;
    uint8_t  st = 0u, vt = 0u;
    int32_t  mag = 0;
    candle_map_hsv(h_base, s_base, v_base, (uint8_t)rand_val, scale, &ht, &st, &vt, &mag);
    g_candle_st.h_tgt_q8 = (int32_t)ht << 8;
    g_candle_st.s_tgt_q8 = (int32_t)st << 8;
    g_candle_st.l_tgt_q8 = (int32_t)vt << 8;
    g_candle_st.cur_mag  = mag;
}

static void led_fx_eval_ex(const led_state_cfg_t *cfg, uint32_t now_ms, uint16_t vu_peak,
                           uint8_t *r_out, uint8_t *g_out, uint8_t *b_out,
                           uint8_t *pre_r_out, uint8_t *pre_g_out, uint8_t *pre_b_out)
{
    uint32_t r = cfg->r;
    uint32_t g = cfg->g;
    uint32_t b = cfg->b;
    uint32_t scale = cfg->scale;
    uint32_t bright = cfg->bright;
    uint32_t eff_spd = cfg->speed ? cfg->speed : 128u;
    uint32_t mod = 255u;

    switch (cfg->preset) {
        case LED_PRESET_OFF:
            r = g = b = 0u;
            break;

        case LED_PRESET_SOLID:
            break;

        case LED_PRESET_BREATHE_SLOW:
        case LED_PRESET_BREATHE_FAST: {
            uint32_t base_spd = (cfg->preset == LED_PRESET_BREATHE_SLOW) ? 64u : 220u;
            uint32_t spd = (base_spd * eff_spd) >> 7;
            if (spd == 0u)
                spd = 1u;
            /* Scale modulates breath floor/depth: high scale = deep breathe (8..255) */
            uint32_t ph = (now_ms * spd) >> 10;
            uint32_t s = sample_sin64(ph);
            uint32_t floor_v = (scale >= 220u) ? 8u : ((220u - scale) >> 1);
            mod = floor_v + (((255u - floor_v) * s) / 255u);
            break;
        }

        case LED_PRESET_PLASMA_SLOW:
        case LED_PRESET_PLASMA_FAST: {
            uint16_t h_base = 0u;
            uint8_t  s_base = 0u, l_base = 0u;
            rgb_to_hsl((uint8_t)r, (uint8_t)g, (uint8_t)b, &h_base, &s_base, &l_base);

            uint32_t key = ((uint32_t)cfg->preset << 24) | ((uint32_t)r << 16) |
                           ((uint32_t)g << 8) | (uint32_t)b;
            if (!g_plasma_st.inited || g_plasma_st.cfg_key != key || now_ms < g_plasma_st.last_ms) {
                g_plasma_st.inited   = 1u;
                g_plasma_st.cfg_key  = key;
                g_plasma_st.last_ms  = now_ms;
                g_plasma_st.h_cur_q8 = (int32_t)h_base << 8;
                g_plasma_st.s_cur_q8 = (int32_t)s_base << 8;
                plasma_pick_target(h_base, s_base, (uint8_t)scale);
            } else {
                uint32_t dt = now_ms - g_plasma_st.last_ms;
                g_plasma_st.last_ms = now_ms;
                if (dt > 2000u)
                    dt = 2000u;
                while (dt > 0u) {
                    uint32_t chunk = (dt > 30u) ? 30u : dt;
                    dt -= chunk;
                    uint32_t k_mul = (cfg->preset == LED_PRESET_PLASMA_SLOW) ? 17u : 68u;
                    int32_t step_h = (int32_t)((chunk * eff_spd * k_mul) >> 7);
                    if (step_h < 1)
                        step_h = 1;
                    int32_t step_s = (step_h >> 2) | 1;
                    g_plasma_st.h_cur_q8 = step_hue_q8(g_plasma_st.h_cur_q8, g_plasma_st.h_tgt_q8, step_h);
                    g_plasma_st.s_cur_q8 = step_towards_i32(g_plasma_st.s_cur_q8, g_plasma_st.s_tgt_q8, step_s);
                    if (g_plasma_st.h_cur_q8 == g_plasma_st.h_tgt_q8 &&
                        g_plasma_st.s_cur_q8 == g_plasma_st.s_tgt_q8) {
                        plasma_pick_target(h_base, s_base, (uint8_t)scale);
                    }
                }
            }
            uint8_t pr = 0u, pg = 0u, pb = 0u;
            hsl_to_rgb((uint16_t)(g_plasma_st.h_cur_q8 >> 8),
                       (uint8_t)clamp_i32(g_plasma_st.s_cur_q8 >> 8, 0, 255),
                       l_base, &pr, &pg, &pb);
            r = pr; g = pg; b = pb;
            break;
        }

        case LED_PRESET_CANDLE: {
            uint16_t h_base = 0u;
            uint8_t  s_base = 0u, v_base = 0u;
            rgb_to_hsv((uint8_t)r, (uint8_t)g, (uint8_t)b, &h_base, &s_base, &v_base);

            uint32_t key = ((uint32_t)cfg->preset << 24) | ((uint32_t)r << 16) |
                           ((uint32_t)g << 8) | (uint32_t)b;
            if (!g_candle_st.inited || g_candle_st.cfg_key != key || now_ms < g_candle_st.last_ms) {
                g_candle_st.inited   = 1u;
                g_candle_st.cfg_key  = key;
                g_candle_st.last_ms  = now_ms;
                g_candle_st.h_cur_q8 = (int32_t)h_base << 8;
                g_candle_st.s_cur_q8 = (int32_t)s_base << 8;
                g_candle_st.l_cur_q8 = (int32_t)v_base << 8;
                candle_pick_target(h_base, s_base, v_base, (uint8_t)scale);
            } else {
                uint32_t dt = now_ms - g_candle_st.last_ms;
                g_candle_st.last_ms = now_ms;
                if (dt > 2000u)
                    dt = 2000u;
                while (dt > 0u) {
                    uint32_t chunk = (dt > 30u) ? 30u : dt;
                    dt -= chunk;
                    uint32_t rate_q8 = ((16u + (uint32_t)g_candle_st.cur_mag * 12u) * eff_spd) >> 7;
                    if (rate_q8 == 0u)
                        rate_q8 = 1u;
                    int32_t step = (int32_t)((chunk * rate_q8) >> 4);
                    if (step < 1)
                        step = 1;
                    g_candle_st.h_cur_q8 = step_hue_q8(g_candle_st.h_cur_q8, g_candle_st.h_tgt_q8, step);
                    g_candle_st.s_cur_q8 = step_towards_i32(g_candle_st.s_cur_q8, g_candle_st.s_tgt_q8, step);
                    g_candle_st.l_cur_q8 = step_towards_i32(g_candle_st.l_cur_q8, g_candle_st.l_tgt_q8, step);
                    if (g_candle_st.h_cur_q8 == g_candle_st.h_tgt_q8 &&
                        g_candle_st.s_cur_q8 == g_candle_st.s_tgt_q8 &&
                        g_candle_st.l_cur_q8 == g_candle_st.l_tgt_q8) {
                        candle_pick_target(h_base, s_base, v_base, (uint8_t)scale);
                    }
                }
            }
            uint8_t cr = 0u, cg = 0u, cb = 0u;
            hsv_to_rgb((uint16_t)(g_candle_st.h_cur_q8 >> 8),
                       (uint8_t)clamp_i32(g_candle_st.s_cur_q8 >> 8, 0, 255),
                       (uint8_t)clamp_i32(g_candle_st.l_cur_q8 >> 8, 0, 255),
                       &cr, &cg, &cb);
            r = cr; g = cg; b = cb;
            break;
        }

        case LED_PRESET_BLINK_SLOW:
        case LED_PRESET_BLINK_FAST: {
            uint32_t base_period = (cfg->preset == LED_PRESET_BLINK_SLOW) ? 1000u : 250u;
            uint32_t period = (base_period * 128u) / eff_spd;
            if (period < 40u)
                period = 40u;
            uint32_t on_ms = (period * (64u + ((scale * 128u) >> 8))) >> 8;
            mod = ((now_ms % period) < on_ms) ? 255u : 0u;
            break;
        }

        case LED_PRESET_VU_PULSE: {
            static uint32_t vu_env = 30u;
            uint32_t boost = ((uint32_t)vu_peak * (128u + scale)) >> 14;
            if (boost > 225u)
                boost = 225u;
            uint32_t tgt = 30u + boost;
            uint32_t step = (eff_spd >> 2) + 8u;
            vu_env = (uint32_t)step_towards_i32((int32_t)vu_env, (int32_t)tgt, (int32_t)step);
            mod = vu_env;
            break;
        }

        default:
            break;
    }

    if (pre_r_out) *pre_r_out = (uint8_t)r;
    if (pre_g_out) *pre_g_out = (uint8_t)g;
    if (pre_b_out) *pre_b_out = (uint8_t)b;

    uint32_t gain = (bright * mod + 127u) / 255u;
    uint8_t rl = (uint8_t)((r * gain + 127u) / 255u);
    uint8_t gl = (uint8_t)((g * gain + 127u) / 255u);
    uint8_t bl = (uint8_t)((b * gain + 127u) / 255u);

    *r_out = gamma22(rl);
    *g_out = gamma22(gl);
    *b_out = gamma22(bl);
}

void led_fx_eval(const led_state_cfg_t *cfg, uint32_t now_ms, uint16_t vu_peak,
                 uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    led_fx_eval_ex(cfg, now_ms, vu_peak, r_out, g_out, b_out, 0, 0, 0);
}

void led_fx_tick(uint32_t now_ms, led_state_t state, uint16_t vu_peak)
{
    int prev = led_fx_get_preview_state(now_ms);
    uint32_t idx = (prev >= 0) ? (uint32_t)prev : (uint32_t)state;
    if (idx >= LED_STATE_COUNT)
        idx = LED_STATE_IDLE;

    uint8_t r = 0u, g = 0u, b = 0u;
    uint8_t pr = 0u, pg = 0u, pb = 0u;
    led_fx_eval_ex(&g_states[idx], now_ms, vu_peak, &r, &g, &b, &pr, &pg, &pb);

    if (g_states[idx].preset == LED_PRESET_OFF || g_states[idx].bright == 0u) {
        g_cur_hue_valid = 0;
    } else {
        uint16_t eh = 0u;
        uint8_t es = 0u, el = 0u;
        rgb_to_hsl(pr, pg, pb, &eh, &es, &el);
        if (es >= 24u) {
            g_cur_hue = eh;
            g_cur_hue_valid = 1;
        } else if (!g_cur_hue_valid) {
            rgb_to_hsl(g_states[idx].r, g_states[idx].g, g_states[idx].b, &eh, &es, &el);
            if (es >= 24u) {
                g_cur_hue = eh;
                g_cur_hue_valid = 1;
            }
        }
    }

#ifndef NET_HOST_TEST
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
#else
    (void)g_hw_pwm;
    (void)r;
    (void)g;
    (void)b;
#endif
}

int led_fx_get_cur_hue(uint16_t *hue_out)
{
    if (hue_out)
        *hue_out = g_cur_hue;
    return g_cur_hue_valid;
}
