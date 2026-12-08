// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Optional 80x30 4096-Color VGA Text Console & DDC Driver

#include "vga_console.h"
#include "vga_font8x16.h"
#include "panotune_regs.h"

#define VGA_GLYPH_BAR1     0x01u
#define VGA_GLYPH_BAR8     0x08u
#define VGA_GLYPH_TRACK    0x09u
#define VGA_GLYPH_PEAK     0x0Au
#define VGA_GLYPH_HLINE    0x10u
#define VGA_GLYPH_VLINE    0x11u
#define VGA_GLYPH_TL       0x12u
#define VGA_GLYPH_TR       0x13u
#define VGA_GLYPH_BL       0x14u
#define VGA_GLYPH_BR       0x15u
#define VGA_GLYPH_PLAY     0x16u
#define VGA_GLYPH_PAUSE    0x17u
#define VGA_GLYPH_STOP     0x18u
#define VGA_GLYPH_NOTE     0x19u
#define VGA_GLYPH_SPK      0x1Au
#define VGA_GLYPH_SOLID    0x1Bu
#define VGA_GLYPH_T_L      0x1Du
#define VGA_GLYPH_T_R      0x1Eu
#define VGA_GLYPH_BULLET   0x1Fu

static int      g_vga_mode         = VGA_MODE_AUTO;
static int      g_vga_ddc_ok       = 0;
static int      g_vga_enabled      = 0;
static uint32_t g_vga_page         = 0u;
static uint16_t g_peak_hold_l      = 0u;
static uint16_t g_peak_hold_r      = 0u;
static uint8_t  g_peak_decay_l     = 0u;
static uint8_t  g_peak_decay_r     = 0u;

static inline uint32_t vga_cell(uint16_t fg444, uint16_t bg444, uint8_t inv, uint8_t glyph)
{
    return (((uint32_t)bg444 & 0xFFFu) << 20) |
           (((uint32_t)fg444 & 0xFFFu) << 8)  |
           ((inv ? 1u : 0u) << 7) |
           ((uint32_t)glyph & 0x7Fu);
}

static void ddc_delay_us(uint32_t us)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((uint32_t)(REG_TIME_US_LO - t0) < us)
        ;
}

static inline void ddc_set(int scl, int sda)
{
    REG_VGA_DDC = ((uint32_t)(scl ? 1u : 0u) << 0) | ((uint32_t)(sda ? 1u : 0u) << 1);
}

static inline int ddc_get_sda(void)
{
    return (REG_VGA_DDC & VGA_DDC_SDA_IN) ? 1 : 0;
}

static inline int ddc_get_scl(void)
{
    return (REG_VGA_DDC & VGA_DDC_SCL_IN) ? 1 : 0;
}

int vga_ddc_detect(void)
{
    /* Release bus cleanly first; if lines are stuck low, no valid DDC monitor */
    ddc_set(1, 1);
    ddc_delay_us(10u);
    if (!ddc_get_scl() || !ddc_get_sda()) {
        g_vga_ddc_ok = 0;
        return 0;
    }

    /* I2C START */
    ddc_set(1, 0);
    ddc_delay_us(6u);
    ddc_set(0, 0);
    ddc_delay_us(6u);

    /* Address byte 0xA0 (7-bit EDID 0x50 + write=0), MSB first */
    uint8_t addr = 0xA0u;
    for (int i = 7; i >= 0; i--) {
        int bit = (addr >> i) & 1u;
        ddc_set(0, bit);
        ddc_delay_us(5u);
        ddc_set(1, bit);
        ddc_delay_us(6u);
        ddc_set(0, bit);
        ddc_delay_us(4u);
    }

    /* ACK bit clock */
    ddc_set(0, 1);
    ddc_delay_us(5u);
    ddc_set(1, 1);
    ddc_delay_us(6u);
    int ack = !ddc_get_sda();
    ddc_set(0, 1);
    ddc_delay_us(5u);

    /* I2C STOP */
    ddc_set(0, 0);
    ddc_delay_us(5u);
    ddc_set(1, 0);
    ddc_delay_us(5u);
    ddc_set(1, 1);
    ddc_delay_us(10u);

    g_vga_ddc_ok = ack;
    return ack;
}

static void vga_upload_font(void)
{
    volatile uint32_t *dst = (volatile uint32_t *)VGA_FONT_BASE;
    for (uint32_t g = 0u; g < 128u; g++) {
        for (uint32_t q = 0u; q < 4u; q++) {
            uint32_t b0 = g_vga_font8x16[g][q * 4u + 0u];
            uint32_t b1 = g_vga_font8x16[g][q * 4u + 1u];
            uint32_t b2 = g_vga_font8x16[g][q * 4u + 2u];
            uint32_t b3 = g_vga_font8x16[g][q * 4u + 3u];
            dst[g * 4u + q] = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        }
    }
}

static void vga_clear_page(volatile uint32_t *fb, uint16_t fg, uint16_t bg)
{
    uint32_t fill = vga_cell(fg, bg, 0u, ' ');
    for (uint32_t i = 0u; i < (VGA_COLS * VGA_ROWS); i++)
        fb[i] = fill;
}

static void vga_apply_ctrl(void)
{
    if (g_vga_mode == VGA_MODE_BARS) {
        g_vga_enabled = 1;
        REG_VGA_CTRL  = VGA_CTRL_EN | VGA_CTRL_TEST_PAT;
    } else if (g_vga_mode == VGA_MODE_ON || (g_vga_mode == VGA_MODE_AUTO && g_vga_ddc_ok)) {
        g_vga_enabled = 1;
        REG_VGA_CTRL  = VGA_CTRL_EN;
    } else {
        g_vga_enabled = 0;
        REG_VGA_CTRL  = 0u;
    }
}

void vga_init(void)
{
    REG_VGA_CTRL    = 0u;
    REG_VGA_CURSOR  = 0u;
    REG_VGA_FB_BASE = VGA_FB_PHYS;
    g_vga_page      = 0u;

    vga_upload_font();
    vga_clear_page(VGA_FB_PAGE0_UNCACHED, 0xCCDu, 0x012u);
    vga_clear_page(VGA_FB_PAGE1_UNCACHED, 0xCCDu, 0x012u);

    g_vga_mode = VGA_MODE_AUTO;
    (void)vga_ddc_detect();
    vga_apply_ctrl();
}

void vga_set_mode(int mode)
{
    if (mode < VGA_MODE_AUTO || mode > VGA_MODE_BARS)
        return;
    g_vga_mode = mode;
    if (mode == VGA_MODE_AUTO)
        (void)vga_ddc_detect();
    vga_apply_ctrl();
}

int vga_get_mode(void)
{
    return g_vga_mode;
}

int vga_is_enabled(void)
{
    return g_vga_enabled;
}

int vga_is_ddc_detected(void)
{
    return g_vga_ddc_ok;
}

const char *vga_mode_name(int mode)
{
    switch (mode) {
    case VGA_MODE_ON:   return "on";
    case VGA_MODE_OFF:  return "off";
    case VGA_MODE_BARS: return "bars";
    default:            return "auto";
    }
}

static void fb_puts(volatile uint32_t *fb, uint32_t row, uint32_t col,
                    const char *s, uint16_t fg, uint16_t bg, uint32_t max_len)
{
    if (!s || row >= VGA_ROWS || col >= VGA_COLS)
        return;
    uint32_t n = 0u;
    while (s[n] && (col + n) < VGA_COLS && n < max_len) {
        uint8_t ch = (uint8_t)s[n];
        if (ch < 0x20u || ch > 0x7Eu)
            ch = '?';
        fb[row * VGA_COLS + col + n] = vga_cell(fg, bg, 0u, ch);
        n++;
    }
}

static void fb_put_u32(volatile uint32_t *fb, uint32_t row, uint32_t col,
                       uint32_t val, uint16_t fg, uint16_t bg)
{
    char buf[12];
    int p = 0;
    if (val == 0u) {
        buf[p++] = '0';
    } else {
        char tmp[12];
        int tp = 0;
        while (val > 0u && tp < 11) {
            tmp[tp++] = (char)('0' + (val % 10u));
            val /= 10u;
        }
        while (tp > 0)
            buf[p++] = tmp[--tp];
    }
    buf[p] = 0;
    fb_puts(fb, row, col, buf, fg, bg, 12u);
}

static void fb_put_i8_signed(volatile uint32_t *fb, uint32_t row, uint32_t col,
                             int8_t val, uint16_t fg, uint16_t bg)
{
    char buf[5];
    int p = 0;
    if (val > 0) {
        buf[p++] = '+';
        buf[p++] = (char)('0' + (val % 10));
    } else if (val < 0) {
        buf[p++] = '-';
        buf[p++] = (char)('0' + ((-val) % 10));
    } else {
        buf[p++] = ' ';
        buf[p++] = '0';
    }
    buf[p] = 0;
    fb_puts(fb, row, col, buf, fg, bg, 4u);
}

static void fb_draw_box(volatile uint32_t *fb, uint32_t r0, uint32_t r1,
                        uint16_t border_fg, uint16_t bg)
{
    fb[r0 * VGA_COLS + 0u]            = vga_cell(border_fg, bg, 0u, VGA_GLYPH_TL);
    fb[r0 * VGA_COLS + (VGA_COLS - 1u)] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_TR);
    fb[r1 * VGA_COLS + 0u]            = vga_cell(border_fg, bg, 0u, VGA_GLYPH_BL);
    fb[r1 * VGA_COLS + (VGA_COLS - 1u)] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_BR);
    for (uint32_t c = 1u; c < VGA_COLS - 1u; c++) {
        fb[r0 * VGA_COLS + c] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_HLINE);
        fb[r1 * VGA_COLS + c] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_HLINE);
    }
    for (uint32_t r = r0 + 1u; r < r1; r++) {
        fb[r * VGA_COLS + 0u]            = vga_cell(border_fg, bg, 0u, VGA_GLYPH_VLINE);
        fb[r * VGA_COLS + (VGA_COLS - 1u)] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_VLINE);
    }
}

static void fb_draw_vu_bar(volatile uint32_t *fb, uint32_t row, uint32_t col,
                           uint32_t width_cols, uint16_t peak, uint16_t hold_peak,
                           uint16_t bg)
{
    /* Sub-character 8 pixels/col: scale 0..32767 linearly with light boost for low levels */
    uint32_t scaled = ((uint32_t)peak * (width_cols * 8u)) >> 15;
    if (peak > 400u && scaled == 0u)
        scaled = 1u;
    if (scaled > width_cols * 8u)
        scaled = width_cols * 8u;

    uint32_t hold_col = ((uint32_t)hold_peak * width_cols) >> 15;
    if (hold_col >= width_cols)
        hold_col = width_cols - 1u;

    for (uint32_t i = 0u; i < width_cols; i++) {
        uint16_t col_fg;
        if (i < (width_cols * 65u) / 100u)
            col_fg = 0x2E6u; /* Emerald green */
        else if (i < (width_cols * 85u) / 100u)
            col_fg = 0xFB2u; /* Amber */
        else
            col_fg = 0xF44u; /* Red */

        uint32_t rem = (scaled > (i * 8u)) ? (scaled - (i * 8u)) : 0u;
        if (rem >= 8u) {
            fb[row * VGA_COLS + col + i] = vga_cell(col_fg, bg, 0u, VGA_GLYPH_BAR8);
        } else if (rem > 0u) {
            fb[row * VGA_COLS + col + i] = vga_cell(col_fg, bg, 0u, (uint8_t)(VGA_GLYPH_BAR1 + rem - 1u));
        } else if (hold_peak > 400u && i == hold_col) {
            fb[row * VGA_COLS + col + i] = vga_cell(0xFFFu, bg, 0u, VGA_GLYPH_PEAK);
        } else {
            fb[row * VGA_COLS + col + i] = vga_cell(0x235u, bg, 0u, VGA_GLYPH_TRACK);
        }
    }
}

void vga_render_ui(const vga_ui_state_t *st)
{
    if (!g_vga_enabled || g_vga_mode == VGA_MODE_BARS || !st)
        return;

    /* Flip into back buffer */
    uint32_t next_page = g_vga_page ^ 1u;
    volatile uint32_t *fb = next_page ? VGA_FB_PAGE1_UNCACHED : VGA_FB_PAGE0_UNCACHED;

    const uint16_t C_BG       = 0x012u; /* Deep midnight navy */
    const uint16_t C_HDR_BG   = 0x035u; /* Slate teal header */
    const uint16_t C_HDR_FG   = 0xFFFu;
    const uint16_t C_BORDER   = 0x357u;
    const uint16_t C_LABEL    = 0x5CFu; /* Cyan label */
    const uint16_t C_VALUE    = 0xEEFu;
    const uint16_t C_TITLE    = 0xFD4u; /* Warm gold */
    const uint16_t C_DIM      = 0x78Au;
    const uint16_t C_GREEN    = 0x3E7u;
    const uint16_t C_BADGE    = 0xB8Fu;

    vga_clear_page(fb, C_VALUE, C_BG);

    /* Row 0..1: Header banner */
    uint32_t hdr_fill = vga_cell(C_HDR_FG, C_HDR_BG, 0u, ' ');
    for (uint32_t c = 0u; c < VGA_COLS; c++) {
        fb[0u * VGA_COLS + c] = hdr_fill;
        fb[1u * VGA_COLS + c] = hdr_fill;
    }
    fb[2u] = vga_cell(0xFD4u, C_HDR_BG, 0u, VGA_GLYPH_NOTE);
    fb_puts(fb, 0u, 4u, "PANOTUNE AUDIO ENGINE", 0xFFFu, C_HDR_BG, 24u);
    fb_puts(fb, 0u, 30u, "RV32IMC 25MHz  4096-Color VGA Console", 0x8DFu, C_HDR_BG, 46u);
    fb_puts(fb, 1u, 4u, "IP:", 0x7CFu, C_HDR_BG, 4u);
    fb_puts(fb, 1u, 8u, st->ip_str ? st->ip_str : "-", 0xFFFu, C_HDR_BG, 16u);
    fb_puts(fb, 1u, 27u, "MAC:", 0x7CFu, C_HDR_BG, 5u);
    fb_puts(fb, 1u, 32u, st->mac_str ? st->mac_str : "-", 0xDDDu, C_HDR_BG, 18u);
    fb_puts(fb, 1u, 55u, "USB:", 0x7CFu, C_HDR_BG, 4u);
    fb_puts(fb, 1u, 60u, st->usb_mounted ? "MOUNTED" : "NONE",
            st->usb_mounted ? 0x4F7u : 0x89Au, C_HDR_BG, 8u);

    /* Now Playing Card (rows 3..11) */
    fb_draw_box(fb, 3u, 11u, C_BORDER, C_BG);
    fb_puts(fb, 3u, 3u, " NOW PLAYING ", C_LABEL, C_BG, 16u);

    uint8_t st_glyph = VGA_GLYPH_STOP;
    uint16_t st_col  = C_DIM;
    if (st->state_str) {
        if (st->state_str[0] == 'p' && st->state_str[1] == 'l') {
            st_glyph = VGA_GLYPH_PLAY;
            st_col   = C_GREEN;
        } else if (st->state_str[0] == 'p' && st->state_str[1] == 'a') {
            st_glyph = VGA_GLYPH_PAUSE;
            st_col   = 0xFB2u;
        } else if (st->state_str[0] == 'b') {
            st_glyph = VGA_GLYPH_BULLET;
            st_col   = 0x5CFu;
        }
    }
    fb[5u * VGA_COLS + 3u] = vga_cell(st_col, C_BG, 0u, st_glyph);
    fb_puts(fb, 5u, 5u, st->state_str ? st->state_str : "idle", st_col, C_BG, 12u);

    fb_puts(fb, 5u, 19u, "PROTO:", C_LABEL, C_BG, 6u);
    fb_puts(fb, 5u, 26u, (st->proto_str && st->proto_str[0]) ? st->proto_str : "-", C_VALUE, C_BG, 14u);
    fb_puts(fb, 5u, 42u, "CODEC:", C_LABEL, C_BG, 6u);
    fb_puts(fb, 5u, 49u, (st->codec_str && st->codec_str[0]) ? st->codec_str : "-", C_GREEN, C_BG, 10u);
    fb_puts(fb, 5u, 61u, "RATE:", C_LABEL, C_BG, 5u);
    fb_put_u32(fb, 5u, 67u, st->rate_hz, C_VALUE, C_BG);
    fb_puts(fb, 5u, 73u, "Hz", C_DIM, C_BG, 2u);

    fb_puts(fb, 7u, 3u, "TITLE:", C_LABEL, C_BG, 6u);
    fb_puts(fb, 7u, 10u, (st->title_str && st->title_str[0]) ? st->title_str : "(No active track)",
            C_TITLE, C_BG, 67u);
    fb_puts(fb, 9u, 3u, "SRC  :", C_LABEL, C_BG, 6u);
    fb_puts(fb, 9u, 10u, (st->url_str && st->url_str[0]) ? st->url_str : "http://panotune.local/",
            C_DIM, C_BG, 67u);

    /* Update peak hold indicators */
    if (st->peak_l >= g_peak_hold_l) {
        g_peak_hold_l  = st->peak_l;
        g_peak_decay_l = 8u;
    } else if (g_peak_decay_l > 0u) {
        g_peak_decay_l--;
    } else {
        g_peak_hold_l = (uint16_t)((g_peak_hold_l * 3u) >> 2);
    }
    if (st->peak_r >= g_peak_hold_r) {
        g_peak_hold_r  = st->peak_r;
        g_peak_decay_r = 8u;
    } else if (g_peak_decay_r > 0u) {
        g_peak_decay_r--;
    } else {
        g_peak_hold_r = (uint16_t)((g_peak_hold_r * 3u) >> 2);
    }

    /* Stereo Hardware VU Card (rows 13..18) */
    fb_draw_box(fb, 13u, 18u, C_BORDER, C_BG);
    fb_puts(fb, 13u, 3u, " REAL-TIME STEREO OUTPUT VU ", C_LABEL, C_BG, 30u);
    fb_puts(fb, 15u, 3u, "L ", C_LABEL, C_BG, 2u);
    fb_draw_vu_bar(fb, 15u, 5u, 64u, st->peak_l, g_peak_hold_l, C_BG);
    fb_put_u32(fb, 15u, 71u, (uint32_t)st->peak_l, C_DIM, C_BG);

    fb_puts(fb, 16u, 3u, "R ", C_LABEL, C_BG, 2u);
    fb_draw_vu_bar(fb, 16u, 5u, 64u, st->peak_r, g_peak_hold_r, C_BG);
    fb_put_u32(fb, 16u, 71u, (uint32_t)st->peak_r, C_DIM, C_BG);

    /* Mixer / Audio Telemetry Card (rows 20..23) */
    fb_draw_box(fb, 20u, 23u, C_BORDER, C_BG);
    fb_puts(fb, 20u, 3u, " WM8750BL ANALOG & DMA ", C_LABEL, C_BG, 26u);
    fb[21u * VGA_COLS + 3u] = vga_cell(C_LABEL, C_BG, 0u, VGA_GLYPH_SPK);
    fb_puts(fb, 21u, 5u, "VOL:", C_LABEL, C_BG, 4u);
    fb_put_u32(fb, 21u, 10u, st->vol, st->mute ? 0xF55u : C_VALUE, C_BG);
    fb_puts(fb, 21u, 13u, st->mute ? "% MUTE" : "%", st->mute ? 0xF55u : C_DIM, C_BG, 6u);

    fb_puts(fb, 21u, 22u, "EQ B/T:", C_LABEL, C_BG, 7u);
    fb_put_i8_signed(fb, 21u, 30u, st->bass, C_VALUE, C_BG);
    fb_puts(fb, 21u, 32u, "/", C_DIM, C_BG, 1u);
    fb_put_i8_signed(fb, 21u, 33u, st->treble, C_VALUE, C_BG);

    fb_puts(fb, 21u, 38u, "OUT:", C_LABEL, C_BG, 4u);
    fb_puts(fb, 21u, 43u, st->route_str ? st->route_str : "both", C_VALUE, C_BG, 6u);

    fb_puts(fb, 21u, 51u, "FRAMES:", C_LABEL, C_BG, 7u);
    fb_put_u32(fb, 21u, 59u, st->frames, C_DIM, C_BG);

    fb_puts(fb, 22u, 5u, "UNDERRUNS:", C_LABEL, C_BG, 10u);
    fb_put_u32(fb, 22u, 16u, st->underruns, st->underruns ? 0xF44u : C_GREEN, C_BG);
    fb_puts(fb, 22u, 26u, "RX_DROPS:", C_LABEL, C_BG, 9u);
    fb_put_u32(fb, 22u, 36u, st->rx_drops, st->rx_drops ? 0xFB2u : C_GREEN, C_BG);
    fb_puts(fb, 22u, 48u, "UPTIME:", C_LABEL, C_BG, 7u);
    fb_put_u32(fb, 22u, 56u, st->uptime_s, C_DIM, C_BG);
    fb_puts(fb, 22u, 65u, "s", C_DIM, C_BG, 1u);

    /* Loaded Modules & Dynamic Codecs Card (rows 25..28) */
    fb_draw_box(fb, 25u, 28u, C_BORDER, C_BG);
    fb_puts(fb, 25u, 3u, " RUNTIME PLUGINS & DYNAMIC CODECS ", C_LABEL, C_BG, 36u);
    fb_puts(fb, 26u, 3u, "MODS  :", C_LABEL, C_BG, 7u);
    fb_puts(fb, 26u, 11u, (st->modules_str && st->modules_str[0]) ? st->modules_str : "(none)",
            C_BADGE, C_BG, 66u);
    fb_puts(fb, 27u, 3u, "CODECS:", C_LABEL, C_BG, 7u);
    fb_puts(fb, 27u, 11u, (st->codecs_str && st->codecs_str[0]) ? st->codecs_str : "internal(wav,flac,mp3)",
            C_GREEN, C_BG, 66u);

    /* Footer line (row 29) */
    fb_puts(fb, 29u, 2u, "DDC:", C_DIM, C_BG, 4u);
    fb_puts(fb, 29u, 7u, g_vga_ddc_ok ? "EDID" : "NONE", g_vga_ddc_ok ? C_GREEN : C_DIM, C_BG, 5u);
    fb_puts(fb, 29u, 15u, "MODE:", C_DIM, C_BG, 5u);
    fb_puts(fb, 29u, 21u, vga_mode_name(g_vga_mode), C_VALUE, C_BG, 6u);
    fb_puts(fb, 29u, 30u, "EXTS:", C_DIM, C_BG, 5u);
    fb_puts(fb, 29u, 36u, (st->exts_str && st->exts_str[0]) ? st->exts_str : "wav,flac,mp3",
            C_DIM, C_BG, 42u);

    /* Flip VGA DMA base to new page (hardware latches cleanly on VBlank) */
    g_vga_page = next_page;
    REG_VGA_FB_BASE = VGA_FB_PHYS + (next_page ? 0x4000u : 0x0000u);
}
