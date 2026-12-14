// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Optional 80x30 4096-Color VGA Text Console & DDC Driver

#include "vga_console.h"
#include "vga_font8x16.h"
#include "panotune_regs.h"

#define VGA_GLYPH_BAR1     0x01u
#define VGA_GLYPH_BAR8     0x08u
#define VGA_GLYPH_TRACK    0x09u
#define VGA_GLYPH_PEAK     0x0Au
#define VGA_GLYPH_CHECK    0x0Bu
#define VGA_GLYPH_CROSS    0x0Cu
#define VGA_GLYPH_HLINE    0x10u

#define VGA_SAFE_C0        2u
#define VGA_SAFE_C1        (VGA_COLS - 3u)
#define VGA_SAFE_R0        1u
#define VGA_SAFE_R1        (VGA_ROWS - 2u)
#define VGA_GLYPH_VLINE    0x11u
#define VGA_GLYPH_TL       0x12u
#define VGA_GLYPH_TR       0x13u
#define VGA_GLYPH_BL       0x14u
#define VGA_GLYPH_BR       0x15u
#define VGA_GLYPH_PLAY     0x16u
#define VGA_GLYPH_PAUSE    0x17u
#define VGA_GLYPH_STOP     0x18u
#define VGA_GLYPH_NOTE     0x19u
#define VGA_GLYPH_BULLET   0x1Fu

static const uint8_t g_rbar_glyphs[7] = {
    0x0Du, 0x0Eu, 0x0Fu, 0x1Au, 0x1Bu, 0x1Cu, 0x1Du
};

enum {
    PAL_BG       = 0u,
    PAL_HDR_BG   = 1u,
    PAL_HDR_FG   = 2u,
    PAL_HDR_LBL  = 3u,
    PAL_BORDER   = 4u,
    PAL_LABEL    = 5u,
    PAL_VALUE    = 6u,
    PAL_TITLE    = 7u,
    PAL_ARTIST   = 8u,
    PAL_DIM      = 9u,
    PAL_GREEN    = 10u,
    PAL_PAUSE    = 11u,
    PAL_TRACK    = 12u,
    PAL_VU_T     = 13u,
    PAL_VU_B     = 14u,
    PAL_MAC_TEXT = 15u,
    PAL_UI_COUNT = 32u,
    PAL_VU_BAR0  = 32u,
    PAL_VU_PEAK  = 62u,
    PAL_VU_TRACK = 63u,
    PAL_USB_OK   = 64u,
    PAL_USB_NO   = 65u
};

static const uint32_t g_pal_ui_base[16] = {
    0x001122u, /* PAL_BG */
    0x003355u, /* PAL_HDR_BG */
    0xFFFFFFu, /* PAL_HDR_FG */
    0x77CCFFu, /* PAL_HDR_LBL */
    0x335577u, /* PAL_BORDER */
    0x55CCFFu, /* PAL_LABEL */
    0xEEEEFFu, /* PAL_VALUE */
    0xFFD24Cu, /* PAL_TITLE */
    0xBBFFFFu, /* PAL_ARTIST */
    0x7788AAu, /* PAL_DIM */
    0x33EE77u, /* PAL_GREEN */
    0xFFBB22u, /* PAL_PAUSE */
    0x223355u, /* PAL_TRACK */
    0xFFD24Cu, /* PAL_VU_T */
    0x66BBFFu, /* PAL_VU_B */
    0xDDDDDDu  /* PAL_MAC_TEXT */
};

static const uint32_t g_pal_ui_green[16] = {
    0x031006u, /* PAL_BG: subtle dark phosphor glow */
    0x0B3818u, /* PAL_HDR_BG: brighter banner bar */
    0xB8FFD0u, /* PAL_HDR_FG */
    0x55EE88u, /* PAL_HDR_LBL */
    0x16682Eu, /* PAL_BORDER */
    0x28CC58u, /* PAL_LABEL */
    0x78FF9Eu, /* PAL_VALUE */
    0xC8FFD8u, /* PAL_TITLE */
    0x60F48Cu, /* PAL_ARTIST */
    0x1C883Cu, /* PAL_DIM */
    0x33FF66u, /* PAL_GREEN */
    0x88FFAAu, /* PAL_PAUSE */
    0x0C2E18u, /* PAL_TRACK */
    0x98FFB0u, /* PAL_VU_T */
    0x22EE55u, /* PAL_VU_B */
    0x80FFA4u  /* PAL_MAC_TEXT */
};

static const uint32_t g_pal_ui_plasma[16] = {
    0x120500u, /* PAL_BG: subtle dark neon-orange glow */
    0x461500u, /* PAL_HDR_BG: brighter banner bar */
    0xFFE0A0u, /* PAL_HDR_FG */
    0xFF8C28u, /* PAL_HDR_LBL */
    0x7A2600u, /* PAL_BORDER */
    0xE85200u, /* PAL_LABEL */
    0xFF9438u, /* PAL_VALUE */
    0xFFE8B0u, /* PAL_TITLE */
    0xFF7C18u, /* PAL_ARTIST */
    0x993408u, /* PAL_DIM */
    0xFF6600u, /* PAL_GREEN */
    0xFFB84Cu, /* PAL_PAUSE */
    0x321406u, /* PAL_TRACK */
    0xFFC048u, /* PAL_VU_T */
    0xFF5A00u, /* PAL_VU_B */
    0xFFA048u  /* PAL_MAC_TEXT */
};

#define VGA_ART_MASTER_ADDR 0x40C80000u
static uint16_t g_art_tint_lut[256];
static int      g_art_tint_lut_theme = -1;

static int      g_vga_mode         = VGA_MODE_AUTO;
static int      g_vga_vu_mode      = VGA_VU_MODE_FULL;
static int      g_vga_vu_style     = VGA_VU_STYLE_SOLID;
static int      g_vga_vu_theme     = VGA_VU_THEME_STANDARD;
static int      g_vga_ui_theme     = VGA_UI_THEME_DEFAULT;
static uint8_t  g_vga_vu_hue       = 0u;
static int      g_vga_led_theme    = 0;
static int      g_vga_vu_led_theme = 0;
static int      g_vga_hw_pal       = 0;
static int      g_vga_ddc_ok       = 0;
static int      g_vga_enabled      = 0;
static int      g_vga_spr_en       = 1;
static int      g_vga_spr_2x       = 1;
static int      g_vga_meta_dirty   = 1;
static int      g_vu_pal_dirty     = 1;
static uint32_t g_vga_meta_hash    = 0u;
static uint32_t g_vga_art_rev      = 0u;
static uint32_t g_vga_page         = 0u;
static uint16_t g_last_ui_hue      = 0xFFFFu;
static uint16_t g_last_vu_hue      = 0xFFFFu;
static uint32_t g_vu_base_pal[32];
static uint16_t g_vu_anchor_hue    = 512u;
static uint16_t g_peak_hold_l      = 0u;
static uint16_t g_peak_hold_r      = 0u;
static uint8_t  g_peak_decay_l     = 0u;
static uint8_t  g_peak_decay_r     = 0u;
static uint16_t g_peak_hold_bl     = 0u;
static uint16_t g_peak_hold_br     = 0u;
static uint8_t  g_peak_decay_bl    = 0u;
static uint8_t  g_peak_decay_br    = 0u;
static uint16_t g_peak_hold_tl     = 0u;
static uint16_t g_peak_hold_tr     = 0u;
static uint8_t  g_peak_decay_tl    = 0u;
static uint8_t  g_peak_decay_tr    = 0u;
static uint32_t g_last_scroll_tick = 0xFFFFFFFFu;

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
    REG_VGA_DDC = ((uint32_t)(scl ? 1u : 0u) << 0) |
                  ((uint32_t)(sda ? 1u : 0u) << 1) |
                  VGA_DDC_ENC_SCL_OE_N | VGA_DDC_ENC_SDA_OE_N;
}

static inline void enc_set(int scl, int sda)
{
    REG_VGA_DDC = VGA_DDC_SCL_OE_N | VGA_DDC_SDA_OE_N |
                  (scl ? VGA_DDC_ENC_SCL_OE_N : 0u) |
                  (sda ? VGA_DDC_ENC_SDA_OE_N : 0u);
}

static inline int enc_get_sda(void)
{
    return (REG_VGA_DDC & VGA_DDC_ENC_SDA_IN) ? 1 : 0;
}

static int enc_i2c_tx_byte(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        int bit = (b >> i) & 1u;
        enc_set(0, bit);
        ddc_delay_us(5u);
        enc_set(1, bit);
        ddc_delay_us(6u);
        enc_set(0, bit);
        ddc_delay_us(4u);
    }
    enc_set(0, 1);
    ddc_delay_us(5u);
    enc_set(1, 1);
    ddc_delay_us(6u);
    int ack = !enc_get_sda();
    enc_set(0, 1);
    ddc_delay_us(5u);
    return ack;
}

static uint8_t g_ch_lines = 0u;
static uint8_t g_ch_ok[2] = { 0u, 0u };
static uint8_t g_ch_vid   = 0u;
static uint8_t g_ch_did   = 0u;
static uint8_t g_ch_pm    = 0u;
static uint8_t g_ch_dc    = 0u;
static uint8_t g_ch_tpcp  = 0u;

static int ch7301_write_reg(uint8_t addr7, uint8_t reg, uint8_t val)
{
    int ok = 0;
    enc_set(1, 0);
    ddc_delay_us(6u);
    enc_set(0, 0);
    ddc_delay_us(6u);

    if (enc_i2c_tx_byte((uint8_t)(addr7 << 1))) {
        if (enc_i2c_tx_byte(reg) && enc_i2c_tx_byte(val))
            ok = 1;
    }

    enc_set(0, 0);
    ddc_delay_us(5u);
    enc_set(1, 0);
    ddc_delay_us(5u);
    enc_set(1, 1);
    ddc_delay_us(10u);
    return ok;
}

static uint8_t enc_i2c_rx_byte(int send_ack)
{
    uint8_t v = 0u;
    for (int i = 7; i >= 0; i--) {
        enc_set(0, 1);
        ddc_delay_us(5u);
        enc_set(1, 1);
        ddc_delay_us(6u);
        if (enc_get_sda())
            v |= (uint8_t)(1u << i);
        enc_set(0, 1);
        ddc_delay_us(4u);
    }
    enc_set(0, send_ack ? 0 : 1);
    ddc_delay_us(5u);
    enc_set(1, send_ack ? 0 : 1);
    ddc_delay_us(6u);
    enc_set(0, 1);
    ddc_delay_us(5u);
    return v;
}

static int ch7301_read_reg(uint8_t addr7, uint8_t reg, uint8_t *out)
{
    int ok = 0;
    enc_set(1, 0);
    ddc_delay_us(6u);
    enc_set(0, 0);
    ddc_delay_us(6u);

    if (enc_i2c_tx_byte((uint8_t)(addr7 << 1)) && enc_i2c_tx_byte(reg)) {
        enc_set(0, 1);
        ddc_delay_us(5u);
        enc_set(1, 1);
        ddc_delay_us(6u);
        enc_set(1, 0);
        ddc_delay_us(6u);
        enc_set(0, 0);
        ddc_delay_us(6u);
        if (enc_i2c_tx_byte((uint8_t)((addr7 << 1) | 1u))) {
            if (out)
                *out = enc_i2c_rx_byte(0);
            ok = 1;
        }
    }

    enc_set(0, 0);
    ddc_delay_us(5u);
    enc_set(1, 0);
    ddc_delay_us(5u);
    enc_set(1, 1);
    ddc_delay_us(10u);
    return ok;
}

static void ch7301_init_g2(void)
{
    static const uint8_t seq[][2] = {
        { 0x1Cu, 0x00u }, /* Clock Mode: 1x DDR XCLK/XCLK* */
        { 0x1Du, 0x47u }, /* Input Clock Delay: neutral (XCLK already +90 deg) */
        { 0x1Fu, 0x80u }, /* IDF=0 (12-bit DDR RGB888), active-LOW H/V sync */
        { 0x21u, 0x09u }, /* DAC Control: SYNCO=10 (VGA H/V) + DACBP=1 (VGA RGB DAC) */
        { 0x33u, 0x08u }, /* TPCP: <= 65 MHz (25 MHz) DVI PLL charge pump */
        { 0x34u, 0x16u }, /* TPD:  <= 65 MHz (25 MHz) DVI PLL divider */
        { 0x36u, 0x60u }, /* TPF:  <= 65 MHz (25 MHz) DVI PLL filter */
        { 0x48u, 0x18u }, /* Test Pattern: normal video */
        { 0x49u, 0xC0u }  /* PM: DVIP=1, DVIL=1 (DVI ON), DACPD=0000 (VGA DACs ON), FPD=0 */
    };
    static const uint8_t addrs[2] = { 0x76u, 0x75u };

    enc_set(1, 1);
#ifdef SIM_M5B_SELFTEST
    ddc_delay_us(50u);
#else
    ddc_delay_us(5000u);
#endif
    g_ch_lines = (uint8_t)((REG_VGA_DDC >> 10) & 3u);
    g_ch_ok[0] = 0u;
    g_ch_ok[1] = 0u;
    g_ch_vid   = 0u;
    g_ch_did   = 0u;
    g_ch_pm    = 0u;
    g_ch_dc    = 0u;
    g_ch_tpcp  = 0u;

    for (uint32_t d = 0u; d < 2u; d++) {
        uint8_t ack_all = 1u;
        for (uint32_t i = 0u; i < (uint32_t)(sizeof(seq) / sizeof(seq[0])); i++) {
            if (!ch7301_write_reg(addrs[d], seq[i][0], seq[i][1]))
                ack_all = 0u;
        }
        g_ch_ok[d] = ack_all;
    }

    (void)ch7301_read_reg(0x76u, 0x4Au, &g_ch_vid);
    (void)ch7301_read_reg(0x76u, 0x4Bu, &g_ch_did);
    (void)ch7301_read_reg(0x76u, 0x49u, &g_ch_pm);
    (void)ch7301_read_reg(0x76u, 0x21u, &g_ch_dc);
    (void)ch7301_read_reg(0x76u, 0x33u, &g_ch_tpcp);
}

void vga_get_ch7301_diag(uint8_t *enc_lines, uint8_t *dvi0_ok, uint8_t *vid,
                         uint8_t *did, uint8_t *pm, uint8_t *dc, uint8_t *tpcp,
                         uint8_t *dvi1_ok)
{
    if (enc_lines) *enc_lines = g_ch_lines;
    if (dvi0_ok)   *dvi0_ok   = g_ch_ok[0];
    if (dvi1_ok)   *dvi1_ok   = g_ch_ok[1];
    if (vid)       *vid       = g_ch_vid;
    if (did)       *did       = g_ch_did;
    if (pm)        *pm        = g_ch_pm;
    if (dc)        *dc        = g_ch_dc;
    if (tpcp)      *tpcp      = g_ch_tpcp;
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
        g_vga_enabled    = 1;
        REG_VGA_SPR_CTRL = 0u;
        REG_VGA_CTRL     = VGA_CTRL_EN | VGA_CTRL_TEST_PAT;
    } else if (g_vga_mode == VGA_MODE_ON || (g_vga_mode == VGA_MODE_AUTO && g_vga_ddc_ok)) {
        g_vga_enabled    = 1;
        REG_VGA_SPR_CTRL = g_vga_spr_en ? (VGA_SPR_EN | (g_vga_spr_2x ? VGA_SPR_2X : 0u)) : 0u;
        REG_VGA_CTRL     = VGA_CTRL_EN | (g_vga_hw_pal ? VGA_CTRL_PAL_EN : 0u);
    } else {
        g_vga_enabled    = 0;
        REG_VGA_SPR_CTRL = 0u;
        REG_VGA_CTRL     = 0u;
    }
}

static uint32_t hsl_to_rgb888(int32_t h, uint32_t s, uint32_t l)
{
    h %= 1536;
    if (h < 0) h += 1536;
    uint32_t l2     = 2u * l;
    uint32_t factor = (l == 127u || l == 128u) ? 255u : ((l2 > 255u) ? (510u - l2) : l2);
    uint32_t c      = (factor * s + 127u) / 255u;
    int32_t  m      = (int32_t)l - (int32_t)(c >> 1);
    uint32_t sec    = (uint32_t)h >> 8;
    uint32_t f      = (uint32_t)h & 255u;
    uint32_t x      = (sec & 1u) ? ((c * (256u - f) + 128u) >> 8) : ((c * f + 128u) >> 8);
    uint32_t r1 = 0u, g1 = 0u, b1 = 0u;
    switch (sec) {
        case 0: r1 = c; g1 = x; b1 = 0u; break;
        case 1: r1 = x; g1 = c; b1 = 0u; break;
        case 2: r1 = 0u; g1 = c; b1 = x; break;
        case 3: r1 = 0u; g1 = x; b1 = c; break;
        case 4: r1 = x; g1 = 0u; b1 = c; break;
        default: r1 = c; g1 = 0u; b1 = x; break;
    }
    int32_t ro = (int32_t)r1 + m;
    int32_t go = (int32_t)g1 + m;
    int32_t bo = (int32_t)b1 + m;
    if (ro < 0) ro = 0; else if (ro > 255) ro = 255;
    if (go < 0) go = 0; else if (go > 255) go = 255;
    if (bo < 0) bo = 0; else if (bo > 255) bo = 255;
    return ((uint32_t)ro << 16) | ((uint32_t)go << 8) | (uint32_t)bo;
}

static uint32_t lerp_rgb888(uint32_t c0, uint32_t c1, uint32_t num, uint32_t den)
{
    if (den == 0u || num == 0u) return c0;
    if (num >= den) return c1;
    uint32_t r0 = (c0 >> 16) & 0xFFu, g0 = (c0 >> 8) & 0xFFu, b0 = c0 & 0xFFu;
    uint32_t r1 = (c1 >> 16) & 0xFFu, g1 = (c1 >> 8) & 0xFFu, b1 = c1 & 0xFFu;
    uint32_t r = (r0 * (den - num) + r1 * num + (den >> 1)) / den;
    uint32_t g = (g0 * (den - num) + g1 * num + (den >> 1)) / den;
    uint32_t b = (b0 * (den - num) + b1 * num + (den >> 1)) / den;
    return (r << 16) | (g << 8) | b;
}

static void vga_build_vu_base_palette(uint32_t out32[32], uint16_t *anchor_hue_out)
{
    uint32_t peak  = 0xFFFFFFu;
    uint32_t track = 0x223355u;
    uint16_t anchor = 512u;
    switch (g_vga_vu_theme) {
    case VGA_VU_THEME_TRAFFIC_SMOOTH:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i <= 14u)      out32[i] = lerp_rgb888(0x18E858u, 0xFFE020u, i, 14u);
            else if (i <= 22u) out32[i] = lerp_rgb888(0xFFE020u, 0xFF7818u, i - 14u, 8u);
            else               out32[i] = lerp_rgb888(0xFF7818u, 0xFF2424u, i - 22u, 7u);
        }
        anchor = 512u;
        break;
    case VGA_VU_THEME_WARM:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i <= 12u)      out32[i] = lerp_rgb888(0xB83200u, 0xFF7000u, i, 12u);
            else if (i <= 22u) out32[i] = lerp_rgb888(0xFF7000u, 0xFFC820u, i - 12u, 10u);
            else               out32[i] = lerp_rgb888(0xFFC820u, 0xFFF4A8u, i - 22u, 7u);
        }
        anchor = 85u;
        break;
    case VGA_VU_THEME_COOL:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i <= 12u)      out32[i] = lerp_rgb888(0x1848FFu, 0x20A0FFu, i, 12u);
            else if (i <= 22u) out32[i] = lerp_rgb888(0x20A0FFu, 0x20F0E8u, i - 12u, 10u);
            else               out32[i] = lerp_rgb888(0x20F0E8u, 0xC8FFFFu, i - 22u, 7u);
        }
        anchor = 853u;
        break;
    case VGA_VU_THEME_GREEN_PHOSPHOR:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i <= 19u) out32[i] = lerp_rgb888(0x0A6820u, 0x22EE55u, i, 19u);
            else          out32[i] = lerp_rgb888(0x22EE55u, 0x98FFB0u, i - 19u, 10u);
        }
        peak   = 0xD8FFE4u;
        track  = 0x0C2E18u;
        anchor = 512u;
        break;
    case VGA_VU_THEME_GREEN_PHOSPHOR_SOLID:
        for (uint32_t i = 0u; i < 30u; i++)
            out32[i] = 0x22EE55u;
        peak   = 0xB8FFD0u;
        track  = 0x0C2E18u;
        anchor = 512u;
        break;
    case VGA_VU_THEME_GAS_PLASMA:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i <= 19u) out32[i] = lerp_rgb888(0xA82400u, 0xFF5A00u, i, 19u);
            else          out32[i] = lerp_rgb888(0xFF5A00u, 0xFFB030u, i - 19u, 10u);
        }
        peak   = 0xFFE4A0u;
        track  = 0x321406u;
        anchor = 107u;
        break;
    case VGA_VU_THEME_GAS_PLASMA_SOLID:
        for (uint32_t i = 0u; i < 30u; i++)
            out32[i] = 0xFF5A00u;
        peak   = 0xFFC048u;
        track  = 0x321406u;
        anchor = 107u;
        break;
    case VGA_VU_THEME_BLUE_RED:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i <= 10u)      out32[i] = lerp_rgb888(0x1860FFu, 0x9830FFu, i, 10u);
            else if (i <= 20u) out32[i] = lerp_rgb888(0x9830FFu, 0xF02090u, i - 10u, 10u);
            else               out32[i] = lerp_rgb888(0xF02090u, 0xFF2020u, i - 20u, 9u);
        }
        anchor = 1024u;
        break;
    case VGA_VU_THEME_CYAN_MAGENTA:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i <= 10u)      out32[i] = lerp_rgb888(0x00F0FFu, 0x3888FFu, i, 10u);
            else if (i <= 20u) out32[i] = lerp_rgb888(0x3888FFu, 0xA038FFu, i - 10u, 10u);
            else               out32[i] = lerp_rgb888(0xA038FFu, 0xFF20C0u, i - 20u, 9u);
        }
        anchor = 768u;
        break;
    case VGA_VU_THEME_GRADIENT:
    case VGA_VU_THEME_RAINBOW: {
        uint32_t base_h = ((uint32_t)g_vga_vu_hue * 6u) % 1536u;
        uint32_t span   = (g_vga_vu_theme == VGA_VU_THEME_RAINBOW) ? 1280u : 512u;
        for (uint32_t i = 0u; i < 30u; i++) {
            uint32_t h = (base_h + (i * span) / 29u) % 1536u;
            out32[i] = hsl_to_rgb888((int32_t)h, 255u, 136u);
        }
        anchor = (uint16_t)base_h;
        break;
    }
    case VGA_VU_THEME_STANDARD:
    default:
        for (uint32_t i = 0u; i < 30u; i++) {
            if (i < 19u)      out32[i] = 0x22EE66u;
            else if (i < 25u) out32[i] = 0xFFCC22u;
            else              out32[i] = 0xFF3333u;
        }
        anchor = 512u;
        break;
    }
    out32[30] = peak;
    out32[31] = track;
    if (anchor_hue_out)
        *anchor_hue_out = anchor;
}

static void vga_apply_ui_palette(uint16_t hue_shift)
{
    volatile uint32_t *pal = (volatile uint32_t *)VGA_PAL_BASE;
    const uint32_t *src = g_pal_ui_base;
    if (g_vga_ui_theme == VGA_UI_THEME_GREEN_PHOSPHOR)
        src = g_pal_ui_green;
    else if (g_vga_ui_theme == VGA_UI_THEME_GAS_PLASMA)
        src = g_pal_ui_plasma;

    for (uint32_t i = 0u; i < 16u; i++) {
        uint32_t base = src[i];
        if (g_vga_ui_theme == VGA_UI_THEME_CABLE_MUSIC && (i == PAL_BG || i == PAL_BORDER))
            base = 0x000000u;
        pal[i] = vga_rotate_rgb888(base, hue_shift);
    }
    for (uint32_t i = 16u; i < 32u; i++)
        pal[i] = 0u;

    if (g_vga_ui_theme == VGA_UI_THEME_GREEN_PHOSPHOR) {
        pal[PAL_USB_OK] = vga_rotate_rgb888(0x66FF90u, hue_shift);
        pal[PAL_USB_NO] = vga_rotate_rgb888(0x1E7A38u, hue_shift);
    } else if (g_vga_ui_theme == VGA_UI_THEME_GAS_PLASMA) {
        pal[PAL_USB_OK] = vga_rotate_rgb888(0xFF9430u, hue_shift);
        pal[PAL_USB_NO] = vga_rotate_rgb888(0x8A2C06u, hue_shift);
    } else {
        pal[PAL_USB_OK] = 0x44FF77u;
        pal[PAL_USB_NO] = 0xFF4444u;
    }
    g_last_ui_hue = hue_shift;
}

static void vga_apply_vu_palette(uint16_t hue_shift)
{
    volatile uint32_t *pal = (volatile uint32_t *)VGA_PAL_BASE;
    for (uint32_t i = 0u; i < 32u; i++)
        pal[PAL_VU_BAR0 + i] = vga_rotate_rgb888(g_vu_base_pal[i], hue_shift);
    g_last_vu_hue = hue_shift;
}

static void vga_init_palette(void)
{
    volatile uint32_t *pal = (volatile uint32_t *)VGA_PAL_BASE;
    vga_apply_ui_palette(0u);
    vga_build_vu_base_palette(g_vu_base_pal, &g_vu_anchor_hue);
    vga_apply_vu_palette(0u);
    g_vu_pal_dirty = 0;

    pal[PAL_USB_OK] = 0x44FF77u;
    pal[PAL_USB_NO] = 0xFF4444u;
    uint32_t idx = 66u;
    for (uint32_t r = 0u; r < 5u; r++) {
        uint32_t r8 = r * 63u;
        for (uint32_t g = 0u; g < 6u; g++) {
            uint32_t g8 = g * 51u;
            for (uint32_t b = 0u; b < 6u; b++) {
                uint32_t b8 = b * 51u;
                pal[idx++] = (r8 << 16) | (g8 << 8) | b8;
            }
        }
    }
    for (uint32_t i = 0u; i < 10u; i++) {
        uint32_t v = (i == 9u) ? 255u : (16u + i * 26u);
        pal[246u + i] = (v << 16) | (v << 8) | v;
    }
}

static inline uint16_t vga_pack_rgb565(uint32_t r8, uint32_t g8, uint32_t b8)
{
    if (r8 > 255u) r8 = 255u;
    if (g8 > 255u) g8 = 255u;
    if (b8 > 255u) b8 = 255u;
    return (uint16_t)(((r8 & 0xF8u) << 8) | ((g8 & 0xFCu) << 3) | (b8 >> 3));
}

static void vga_ensure_art_tint_lut(int theme)
{
    if (g_art_tint_lut_theme == theme)
        return;
    uint32_t c_lo = (theme == VGA_UI_THEME_GAS_PLASMA) ? 0x120500u : 0x031006u;
    uint32_t c_md = (theme == VGA_UI_THEME_GAS_PLASMA) ? 0xFF5A00u : 0x22EE55u;
    uint32_t c_hi = (theme == VGA_UI_THEME_GAS_PLASMA) ? 0xFFE4A0u : 0xC8FFD8u;
    for (uint32_t l = 0u; l < 256u; l++) {
        uint32_t rgb = (l <= 180u) ? lerp_rgb888(c_lo, c_md, l, 180u)
                                   : lerp_rgb888(c_md, c_hi, l - 180u, 75u);
        g_art_tint_lut[l] = vga_pack_rgb565((rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu);
    }
    g_art_tint_lut_theme = theme;
}

static inline uint16_t vga_tint_pixel565(uint16_t px)
{
    uint32_t r8   = ((uint32_t)(px >> 11) & 0x1Fu) << 3;
    uint32_t g8   = ((uint32_t)(px >> 5)  & 0x3Fu) << 2;
    uint32_t b8   = ((uint32_t)px & 0x1Fu) << 3;
    uint32_t luma = (r8 * 77u + g8 * 150u + b8 * 29u) >> 8;
    return g_art_tint_lut[luma];
}

static inline uint32_t vga_tint_word565(uint32_t w)
{
    uint16_t p0 = vga_tint_pixel565((uint16_t)(w & 0xFFFFu));
    uint16_t p1 = vga_tint_pixel565((uint16_t)(w >> 16));
    return (uint32_t)p0 | ((uint32_t)p1 << 16);
}

int vga_ui_theme_tints_art(int theme)
{
    return (theme == VGA_UI_THEME_GREEN_PHOSPHOR || theme == VGA_UI_THEME_GAS_PLASMA) ? 1 : 0;
}

void vga_render_default_art(void)
{
    volatile uint32_t *dst    = VGA_SPR_UNCACHED;
    volatile uint32_t *master = (volatile uint32_t *)VGA_ART_MASTER_ADDR;
    int tint = vga_ui_theme_tints_art(g_vga_ui_theme);
    if (tint)
        vga_ensure_art_tint_lut(g_vga_ui_theme);
    g_vga_spr_en = 1;
    g_vga_spr_2x = 1;
    for (uint32_t y = 0u; y < 128u; y++) {
        int32_t dy = (int32_t)y - 64;
        uint32_t dy2 = (uint32_t)(dy * dy);
        for (uint32_t x = 0u; x < 128u; x += 2u) {
            uint16_t px[2];
            for (uint32_t k = 0u; k < 2u; k++) {
                uint32_t xx = x + k;
                int32_t dx = (int32_t)xx - 64;
                uint32_t ax = (uint32_t)(dx < 0 ? -dx : dx);
                uint32_t ay = (uint32_t)(dy < 0 ? -dy : dy);
                uint32_t r2 = (uint32_t)(dx * dx) + dy2;
                uint32_t r8, g8, b8;
                if (xx < 1u || xx >= 127u || y < 1u || y >= 127u) {
                    /* Subtle metallic inner edge */
                    r8 = 0x26u; g8 = 0x4Eu; b8 = 0x72u;
                } else if (r2 <= 19u * 19u) {
                    /* Glowing cyan/gold center record label + eighth-note icon */
                    int32_t nx = dx;
                    int32_t ny = dy;
                    int in_note = ((nx >= -1 && nx <= 1 && ny >= -10 && ny <= 5) ||
                                   (nx >= 1 && nx <= 5 && ny >= (nx - 11) && ny <= -6) ||
                                   (5 * (nx + 3) * (nx + 3) + 8 * (ny - 5) * (ny - 5) <= 90));
                    if (in_note) {
                        r8 = 0xFFu; g8 = 0xD2u; b8 = 0x4Cu;
                    } else if (r2 > 17u * 17u) {
                        r8 = 0x38u; g8 = 0xBDu; b8 = 0xF8u;
                    } else if (r2 <= 3u * 3u) {
                        r8 = 0x08u; g8 = 0x16u; b8 = 0x24u;
                    } else {
                        r8 = 0x0Cu; g8 = 0x4Eu; b8 = 0x74u;
                    }
                } else if (r2 <= 53u * 53u) {
                    /* Smooth dark vinyl disc with Moire-free grooves + diagonal sheen */
                    uint32_t rad = (ax > ay) ? (ax + ((ay * 3u) >> 3)) : (ay + ((ax * 3u) >> 3));
                    uint32_t groove = ((rad >> 1) & 1u) ? 10u : 4u;
                    int32_t diag = dx + dy;
                    uint32_t ad = (uint32_t)(diag < 0 ? -diag : diag);
                    uint32_t sheen = (ad < 16u) ? (16u - ad) : 0u;
                    r8 = 0x10u + groove + sheen;
                    g8 = 0x18u + groove + sheen;
                    b8 = 0x28u + groove + sheen + 6u;
                } else {
                    /* Smooth per-pixel midnight navy-to-teal sleeve gradient */
                    r8 = 0x08u + (y >> 2);
                    g8 = 0x16u + ((xx + y) >> 2);
                    b8 = 0x30u + ((xx + 2u * y) >> 2);
                }
                px[k] = vga_pack_rgb565(r8, g8, b8);
            }
            uint32_t w   = (uint32_t)px[0] | ((uint32_t)px[1] << 16);
            uint32_t idx = y * 64u + (x >> 1);
            master[idx] = w;
            dst[idx]    = tint ? vga_tint_word565(w) : w;
        }
    }
    g_vga_art_rev++;
    vga_apply_ctrl();
}

void vga_write_art_words(uint32_t word_off, const uint32_t *src_words, uint32_t word_count)
{
    if (!src_words || word_off >= 32768u || word_count == 0u)
        return;
    uint32_t rem = 32768u - word_off;
    if (word_count > rem)
        word_count = rem;
    volatile uint32_t *dst = VGA_SPR_UNCACHED + word_off;
    if (vga_ui_theme_tints_art(g_vga_ui_theme)) {
        vga_ensure_art_tint_lut(g_vga_ui_theme);
        for (uint32_t i = 0u; i < word_count; i++)
            dst[i] = vga_tint_word565(src_words[i]);
    } else {
        for (uint32_t i = 0u; i < word_count; i++)
            dst[i] = src_words[i];
    }
}

void vga_commit_art_rgb565(int spr_2x)
{
    g_vga_spr_en = 1;
    g_vga_spr_2x = spr_2x ? 1 : 0;
    g_vga_art_rev++;
    vga_apply_ctrl();
}

void vga_reblit_art_sync(void)
{
    uint32_t words = g_vga_spr_2x ? 8192u : 32768u;
    vga_write_art_words(0u, (const uint32_t *)VGA_ART_MASTER_ADDR, words);
}

int vga_set_art_rgb565(const uint8_t *data, uint32_t len)
{
    if (len == 0u) {
        vga_render_default_art();
        return 0;
    }
    if (!data || (len != 131072u && len != 32768u))
        return -1;
    volatile uint32_t *master = (volatile uint32_t *)VGA_ART_MASTER_ADDR;
    uint32_t words = len >> 2;
    if ((uintptr_t)data != (uintptr_t)VGA_ART_MASTER_ADDR) {
        if ((((uintptr_t)data) & 3u) == 0u) {
            typedef uint32_t __attribute__((may_alias)) vga_u32_a_t;
            const vga_u32_a_t *sw = (const vga_u32_a_t *)data;
            for (uint32_t i = 0u; i < words; i++)
                master[i] = sw[i];
        } else {
            for (uint32_t i = 0u; i < words; i++) {
                uint32_t b = i << 2;
                master[i] = (uint32_t)data[b + 0u] |
                            ((uint32_t)data[b + 1u] << 8) |
                            ((uint32_t)data[b + 2u] << 16) |
                            ((uint32_t)data[b + 3u] << 24);
            }
        }
    }
    vga_write_art_words(0u, (const uint32_t *)VGA_ART_MASTER_ADDR, words);
    g_vga_spr_en = 1;
    g_vga_spr_2x = (len == 32768u) ? 1 : 0;
    g_vga_art_rev++;
    vga_apply_ctrl();
    return 0;
}

void vga_set_spr_2x(int en2x)
{
    g_vga_spr_2x = en2x ? 1 : 0;
    vga_apply_ctrl();
}

int vga_is_spr_enabled(void)
{
    return g_vga_spr_en;
}

int vga_is_spr_2x(void)
{
    return g_vga_spr_2x;
}

uint32_t vga_get_art_rev(void)
{
    return g_vga_art_rev;
}

const uint8_t *vga_get_art_buf(uint32_t *len_out, uint16_t *dim_out)
{
    if (dim_out)
        *dim_out = g_vga_spr_2x ? 128u : 256u;
    if (len_out)
        *len_out = g_vga_spr_2x ? 32768u : 131072u;
    return (const uint8_t *)VGA_ART_MASTER_ADDR;
}

void vga_init(void)
{
    REG_VGA_CTRL     = 0u;
    REG_VGA_SPR_CTRL = 0u;
    REG_VGA_CURSOR   = 0u;
    REG_VGA_FB_BASE  = VGA_FB_PHYS;
    REG_VGA_SPR_BASE = VGA_SPR_PHYS;
    REG_VGA_SPR_POS  = (128u << 16) | 28u;
    REG_VGA_VU_STYLE = (uint32_t)g_vga_vu_style;
    g_vga_page       = 0u;
    g_vga_meta_dirty = 1;

    REG_VGA_CTRL     = VGA_CTRL_PAL_EN;
    g_vga_hw_pal     = (REG_VGA_CTRL & VGA_CTRL_PAL_EN) ? 1 : 0;
    REG_VGA_CTRL     = 0u;

    vga_upload_font();
    if (g_vga_hw_pal) {
        vga_init_palette();
        vga_clear_page(VGA_FB_PAGE0_UNCACHED, PAL_VALUE, PAL_BG);
        vga_clear_page(VGA_FB_PAGE1_UNCACHED, PAL_VALUE, PAL_BG);
    } else {
        vga_clear_page(VGA_FB_PAGE0_UNCACHED, 0xCCDu, 0x012u);
        vga_clear_page(VGA_FB_PAGE1_UNCACHED, 0xCCDu, 0x012u);
    }
    vga_render_default_art();

    g_vga_mode = VGA_MODE_AUTO;
    if (BOARD_IS_G2())
        ch7301_init_g2();
    (void)vga_ddc_detect();
    vga_apply_ctrl();
}

void vga_set_mode(int mode)
{
    if (mode < VGA_MODE_AUTO || mode > VGA_MODE_BARS)
        return;
    g_vga_mode = mode;
    g_vga_meta_dirty = 1;
    if (mode == VGA_MODE_AUTO)
        (void)vga_ddc_detect();
    vga_apply_ctrl();
}

int vga_get_mode(void)
{
    return g_vga_mode;
}

void vga_set_vu_mode(int vu_mode)
{
    int nm = (vu_mode == VGA_VU_MODE_SPLIT || vu_mode == VGA_VU_MODE_DISABLED) ? vu_mode : VGA_VU_MODE_FULL;
    if (g_vga_vu_mode != nm) {
        g_vga_vu_mode    = nm;
        g_vga_meta_dirty = 1;
    }
}

int vga_get_vu_mode(void)
{
    return g_vga_vu_mode;
}

const char *vga_vu_mode_name(int vu_mode)
{
    if (vu_mode == VGA_VU_MODE_SPLIT)
        return "bass_treble";
    if (vu_mode == VGA_VU_MODE_DISABLED)
        return "disabled";
    return "full";
}

void vga_set_led_theme(int en)
{
    int nv = en ? 1 : 0;
    if (g_vga_led_theme != nv) {
        g_vga_led_theme = nv;
        if (g_vga_hw_pal)
            g_last_ui_hue = 0xFFFFu;
        else
            g_vga_meta_dirty = 1;
    }
}

int vga_get_led_theme(void)
{
    return g_vga_led_theme;
}

void vga_set_vu_style(int style)
{
    int ns = (style >= VGA_VU_STYLE_SOLID && style <= VGA_VU_STYLE_STRIPE) ? style : VGA_VU_STYLE_SOLID;
    g_vga_vu_style = ns;
    REG_VGA_VU_STYLE = (uint32_t)ns;
}

int vga_get_vu_style(void)
{
    return g_vga_vu_style;
}

void vga_set_vu_theme(int theme)
{
    int nt = (theme >= 0 && theme < VGA_VU_THEME_COUNT) ? theme : VGA_VU_THEME_STANDARD;
    if (g_vga_vu_theme != nt) {
        g_vga_vu_theme = nt;
        g_vu_pal_dirty = 1;
    }
}

int vga_get_vu_theme(void)
{
    return g_vga_vu_theme;
}

const char *vga_vu_theme_name(int theme)
{
    switch (theme) {
    case VGA_VU_THEME_TRAFFIC_SMOOTH: return "traffic_smooth";
    case VGA_VU_THEME_WARM:           return "warm";
    case VGA_VU_THEME_COOL:           return "cool";
    case VGA_VU_THEME_GREEN_PHOSPHOR:       return "green_phosphor";
    case VGA_VU_THEME_GREEN_PHOSPHOR_SOLID: return "green_phosphor_solid";
    case VGA_VU_THEME_GAS_PLASMA:           return "gas_plasma";
    case VGA_VU_THEME_GAS_PLASMA_SOLID:     return "gas_plasma_solid";
    case VGA_VU_THEME_BLUE_RED:       return "blue_red";
    case VGA_VU_THEME_CYAN_MAGENTA:   return "cyan_magenta";
    case VGA_VU_THEME_GRADIENT:       return "gradient";
    case VGA_VU_THEME_RAINBOW:        return "rainbow";
    default:                          return "standard";
    }
}

static int vga_str_eq_ci(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb)
            return 0;
    }
    return (*a == 0 && *b == 0);
}

int vga_vu_theme_from_name(const char *name)
{
    if (!name || !name[0])
        return -1;
    for (int i = 0; i < VGA_VU_THEME_COUNT; i++) {
        if (vga_str_eq_ci(name, vga_vu_theme_name(i)))
            return i;
    }
    return -1;
}

void vga_set_vu_hue(uint8_t hue)
{
    if (g_vga_vu_hue != hue) {
        g_vga_vu_hue = hue;
        if (g_vga_vu_theme == VGA_VU_THEME_GRADIENT || g_vga_vu_theme == VGA_VU_THEME_RAINBOW)
            g_vu_pal_dirty = 1;
    }
}

uint8_t vga_get_vu_hue(void)
{
    return g_vga_vu_hue;
}

void vga_set_vu_led_theme(int en)
{
    int nv = en ? 1 : 0;
    if (g_vga_vu_led_theme != nv) {
        g_vga_vu_led_theme = nv;
        g_last_vu_hue = 0xFFFFu;
    }
}

int vga_get_vu_led_theme(void)
{
    return g_vga_vu_led_theme;
}

void vga_set_ui_theme(int theme)
{
    int nt = (theme >= 0 && theme < VGA_UI_THEME_COUNT) ? theme : VGA_UI_THEME_DEFAULT;
    if (g_vga_ui_theme != nt) {
        g_vga_ui_theme   = nt;
        g_last_ui_hue    = 0xFFFFu;
        g_vga_meta_dirty = 1;
    }
}

int vga_get_ui_theme(void)
{
    return g_vga_ui_theme;
}

const char *vga_ui_theme_name(int theme)
{
    switch (theme) {
    case VGA_UI_THEME_CABLE_MUSIC:    return "cable_music";
    case VGA_UI_THEME_GREEN_PHOSPHOR: return "green_phosphor";
    case VGA_UI_THEME_GAS_PLASMA:     return "gas_plasma";
    default:                          return "default";
    }
}

int vga_ui_theme_from_name(const char *name)
{
    if (!name || !name[0])
        return -1;
    if (vga_str_eq_ci(name, "default") || vga_str_eq_ci(name, "panotune_default"))
        return VGA_UI_THEME_DEFAULT;
    if (vga_str_eq_ci(name, "cable_music"))
        return VGA_UI_THEME_CABLE_MUSIC;
    if (vga_str_eq_ci(name, "green_phosphor"))
        return VGA_UI_THEME_GREEN_PHOSPHOR;
    if (vga_str_eq_ci(name, "gas_plasma"))
        return VGA_UI_THEME_GAS_PLASMA;
    return -1;
}

int vga_has_hw_pal(void)
{
    return g_vga_hw_pal;
}

void vga_sync_led_palette(uint16_t led_hue, uint8_t led_hue_valid)
{
    if (!g_vga_hw_pal || !g_vga_enabled || g_vga_mode == VGA_MODE_BARS)
        return;

    uint16_t ui_anchor = 875u;
    if (g_vga_ui_theme == VGA_UI_THEME_GREEN_PHOSPHOR)
        ui_anchor = 512u;
    else if (g_vga_ui_theme == VGA_UI_THEME_GAS_PLASMA)
        ui_anchor = 107u;

    uint16_t ui_hue_shift = 0u;
    if (g_vga_led_theme && led_hue_valid)
        ui_hue_shift = (uint16_t)(((uint32_t)led_hue + 1536u - (uint32_t)ui_anchor) % 1536u);
    if (ui_hue_shift != g_last_ui_hue)
        vga_apply_ui_palette(ui_hue_shift);

    if (g_vu_pal_dirty) {
        vga_build_vu_base_palette(g_vu_base_pal, &g_vu_anchor_hue);
        g_last_vu_hue  = 0xFFFFu;
        g_vu_pal_dirty = 0;
    }

    uint16_t vu_hue_shift = 0u;
    if (g_vga_vu_led_theme && led_hue_valid)
        vu_hue_shift = (uint16_t)(((uint32_t)led_hue + 1536u - (uint32_t)g_vu_anchor_hue) % 1536u);
    if (vu_hue_shift != g_last_vu_hue)
        vga_apply_vu_palette(vu_hue_shift);
}

uint32_t vga_rotate_rgb888(uint32_t rgb888, uint16_t hue_shift)
{
    uint32_t base = rgb888 & 0xFFFFFFu;
    hue_shift = (uint16_t)(hue_shift % 1536u);
    if (hue_shift == 0u)
        return base;

    uint32_t r = (base >> 16) & 0xFFu;
    uint32_t g = (base >> 8) & 0xFFu;
    uint32_t b = base & 0xFFu;

    uint32_t cmax  = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    uint32_t cmin  = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    uint32_t delta = cmax - cmin;
    if (delta == 0u)
        return base;

    uint32_t sum   = cmax + cmin;
    uint32_t l     = sum >> 1;
    uint32_t denom = (sum <= 255u) ? sum : (510u - sum);
    uint32_t s     = denom ? ((delta * 255u + (denom >> 1)) / denom) : 0u;
    if (s > 255u) s = 255u;
    if (s == 0u) return base;

    int32_t h;
    if (cmax == r)
        h = ((int32_t)g - (int32_t)b) * 256 / (int32_t)delta;
    else if (cmax == g)
        h = 512 + (((int32_t)b - (int32_t)r) * 256 / (int32_t)delta);
    else
        h = 1024 + (((int32_t)r - (int32_t)g) * 256 / (int32_t)delta);
    return hsl_to_rgb888(h + (int32_t)hue_shift, s, l);
}

uint16_t vga_rotate_rgb444(uint16_t rgb444, uint16_t hue_shift)
{
    uint32_t r8 = ((rgb444 >> 8) & 0xFu) * 17u;
    uint32_t g8 = ((rgb444 >> 4) & 0xFu) * 17u;
    uint32_t b8 = (rgb444 & 0xFu) * 17u;
    uint32_t rot = vga_rotate_rgb888((r8 << 16) | (g8 << 8) | b8, hue_shift);
    uint32_t r4 = (((rot >> 16) & 0xFFu) + 8u) / 17u;
    uint32_t g4 = (((rot >> 8) & 0xFFu) + 8u) / 17u;
    uint32_t b4 = ((rot & 0xFFu) + 8u) / 17u;
    if (r4 > 15u) r4 = 15u;
    if (g4 > 15u) g4 = 15u;
    if (b4 > 15u) b4 = 15u;
    return (uint16_t)((r4 << 8) | (g4 << 4) | b4);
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
    if (!s || row < VGA_SAFE_R0 || row > VGA_SAFE_R1 ||
        col < VGA_SAFE_C0 || col > VGA_SAFE_C1)
        return;
    uint32_t n = 0u;
    while (s[n] && (col + n) <= VGA_SAFE_C1 && n < max_len) {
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

static uint32_t fb_strlen(const char *s)
{
    uint32_t n = 0u;
    if (!s)
        return 0u;
    while (s[n])
        n++;
    return n;
}

static void fb_puts_fixed(volatile uint32_t *fb, uint32_t row, uint32_t col,
                          const char *s, uint16_t fg, uint16_t bg, uint32_t width)
{
    if (row < VGA_SAFE_R0 || row > VGA_SAFE_R1 || col < VGA_SAFE_C0 || col > VGA_SAFE_C1)
        return;
    uint32_t end = 0u;
    for (uint32_t i = 0u; i < width && (col + i) <= VGA_SAFE_C1; i++) {
        uint8_t ch = ' ';
        if (s && !end) {
            if (s[i] == 0) {
                end = 1u;
            } else {
                ch = (uint8_t)s[i];
                if (ch < 0x20u || ch > 0x7Eu)
                    ch = '?';
            }
        }
        fb[row * VGA_COLS + col + i] = vga_cell(fg, bg, 0u, ch);
    }
}

static void fb_puts_scroll(volatile uint32_t *fb, uint32_t row, uint32_t col,
                           const char *s, uint16_t fg, uint16_t bg, uint32_t width, uint32_t tick)
{
    if (!s) s = "";
    uint32_t len = fb_strlen(s);
    uint32_t off = 0u;
    if (len > width && width > 0u) {
        uint32_t max_off = len - width;
        uint32_t cycle = (max_off * 2u) + 8u;
        uint32_t pos = tick % cycle;
        if (pos < 4u)
            off = 0u;
        else if (pos < 4u + max_off)
            off = pos - 4u;
        else if (pos < 8u + max_off)
            off = max_off;
        else
            off = max_off - (pos - (8u + max_off));
    }
    fb_puts_fixed(fb, row, col, s + off, fg, bg, width);
}

static void fb_draw_box(volatile uint32_t *fb, uint32_t r0, uint32_t r1,
                        uint32_t c0, uint32_t c1, uint16_t border_fg, uint16_t bg)
{
    fb[r0 * VGA_COLS + c0] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_TL);
    fb[r0 * VGA_COLS + c1] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_TR);
    fb[r1 * VGA_COLS + c0] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_BL);
    fb[r1 * VGA_COLS + c1] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_BR);
    for (uint32_t c = c0 + 1u; c < c1; c++) {
        fb[r0 * VGA_COLS + c] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_HLINE);
        fb[r1 * VGA_COLS + c] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_HLINE);
    }
    for (uint32_t r = r0 + 1u; r < r1; r++) {
        fb[r * VGA_COLS + c0] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_VLINE);
        fb[r * VGA_COLS + c1] = vga_cell(border_fg, bg, 0u, VGA_GLYPH_VLINE);
    }
}

static void fb_draw_card_title(volatile uint32_t *fb, uint32_t r0, uint32_t c0, uint32_t c1,
                               const char *title, uint16_t fg, uint16_t bg, uint32_t tick)
{
    if (!title || !title[0])
        return;
    uint32_t card_w = (c1 - c0) + 1u;
    if (card_w <= 8u)
        return;
    uint32_t max_w = card_w - 8u;
    uint32_t len   = fb_strlen(title);
    uint32_t shown = (len > max_w) ? max_w : len;
    fb[r0 * VGA_COLS + c0 + 3u] = vga_cell(fg, bg, 0u, ' ');
    if (len > max_w)
        fb_puts_scroll(fb, r0, c0 + 4u, title, fg, bg, max_w, tick);
    else
        fb_puts_fixed(fb, r0, c0 + 4u, title, fg, bg, shown);
    fb[r0 * VGA_COLS + c0 + 4u + shown] = vga_cell(fg, bg, 0u, ' ');
}

static uint32_t fnv_str(uint32_t h, const char *s)
{
    h = (h ^ 0xFFu) * 16777619u;
    if (!s)
        return h;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

static uint32_t fnv_u32(uint32_t h, uint32_t v)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        h ^= (v & 0xFFu);
        h *= 16777619u;
        v >>= 8;
    }
    return h;
}

static void fb_draw_vu_bar_common(volatile uint32_t *fb, uint32_t row, uint32_t col,
                                  uint32_t width_cols, uint16_t peak, uint16_t hold_peak,
                                  uint16_t bg, uint16_t track_fg, int rev)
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

    const uint16_t vu_peak  = g_vga_hw_pal ? (uint16_t)PAL_VU_PEAK : 0xFFFu;
    const int      styled   = (g_vga_vu_style != VGA_VU_STYLE_SOLID);
    const uint8_t  peak_gl  = styled ? VGA_GLYPH_BAR8 : VGA_GLYPH_PEAK;
    const uint8_t  track_gl = styled ? VGA_GLYPH_BAR8 : VGA_GLYPH_TRACK;
    uint16_t       unlit_fg = track_fg;
    if (g_vga_hw_pal &&
        (g_vga_vu_theme == VGA_VU_THEME_GREEN_PHOSPHOR ||
         g_vga_vu_theme == VGA_VU_THEME_GREEN_PHOSPHOR_SOLID ||
         g_vga_vu_theme == VGA_VU_THEME_GAS_PLASMA ||
         g_vga_vu_theme == VGA_VU_THEME_GAS_PLASMA_SOLID)) {
        unlit_fg = (uint16_t)PAL_VU_TRACK;
    }

    for (uint32_t i = 0u; i < width_cols; i++) {
        uint16_t col_fg;
        if (g_vga_hw_pal) {
            uint32_t slot = (width_cols > 1u) ? ((i * 29u + ((width_cols - 1u) >> 1)) / (width_cols - 1u)) : 0u;
            col_fg = (uint16_t)(PAL_VU_BAR0 + slot);
        } else {
            if (i < (width_cols * 65u) / 100u)
                col_fg = 0x2E6u; /* Emerald green */
            else if (i < (width_cols * 85u) / 100u)
                col_fg = 0xFB2u; /* Amber */
            else
                col_fg = 0xF44u; /* Red */
        }

        uint32_t x = rev ? (col + (width_cols - 1u - i)) : (col + i);
        uint32_t rem = (scaled > (i * 8u)) ? (scaled - (i * 8u)) : 0u;
        if (rem == 1u && (g_vga_vu_style == VGA_VU_STYLE_SEG || g_vga_vu_style == VGA_VU_STYLE_DOT))
            rem = 0u;
        if (rem >= 8u) {
            fb[row * VGA_COLS + x] = vga_cell(col_fg, bg, 0u, VGA_GLYPH_BAR8);
        } else if (rem > 0u) {
            uint8_t gl = rev ? g_rbar_glyphs[rem - 1u] : (uint8_t)(VGA_GLYPH_BAR1 + rem - 1u);
            fb[row * VGA_COLS + x] = vga_cell(col_fg, bg, 0u, gl);
        } else if (hold_peak > 400u && i == hold_col) {
            fb[row * VGA_COLS + x] = vga_cell(vu_peak, bg, 0u, peak_gl);
        } else {
            fb[row * VGA_COLS + x] = vga_cell(unlit_fg, bg, 0u, track_gl);
        }
    }
}

static void fb_draw_vu_bar(volatile uint32_t *fb, uint32_t row, uint32_t col,
                           uint32_t width_cols, uint16_t peak, uint16_t hold_peak,
                           uint16_t bg, uint16_t track_fg)
{
    fb_draw_vu_bar_common(fb, row, col, width_cols, peak, hold_peak, bg, track_fg, 0);
}

static void fb_draw_vu_bar_rev(volatile uint32_t *fb, uint32_t row, uint32_t col,
                               uint32_t width_cols, uint16_t peak, uint16_t hold_peak,
                               uint16_t bg, uint16_t track_fg)
{
    fb_draw_vu_bar_common(fb, row, col, width_cols, peak, hold_peak, bg, track_fg, 1);
}

static void vu_update_hold(uint16_t peak, uint16_t *hold, uint8_t *decay)
{
    if (peak >= *hold) {
        *hold  = peak;
        *decay = 8u;
    } else if (*decay > 0u) {
        (*decay)--;
    } else {
        *hold = (uint16_t)(((*hold) * 3u) >> 2);
    }
}

static void fb_draw_vu_rows(volatile uint32_t *fb, const vga_ui_state_t *st, uint32_t yoff,
                            uint16_t bg, uint16_t lbl_fg, uint16_t track_fg,
                            uint16_t treb_fg, uint16_t bass_fg)
{
    if (st->vu_mode == VGA_VU_MODE_DISABLED)
        return;

    if (st->vu_mode == VGA_VU_MODE_SPLIT) {
        /* Side-by-side center-out mirrored L/R bars with T on top (row 21+yoff) and B on bottom (row 22+yoff) */
        fb_draw_vu_bar_rev(fb, 21u + yoff, 41u, 15u, st->peak_treb_l, g_peak_hold_tl, bg, track_fg);
        fb_puts(fb, 21u + yoff, 56u, " T ", treb_fg, bg, 3u);
        fb_draw_vu_bar(fb, 21u + yoff, 59u, 15u, st->peak_treb_r, g_peak_hold_tr, bg, track_fg);

        fb_draw_vu_bar_rev(fb, 22u + yoff, 41u, 15u, st->peak_bass_l, g_peak_hold_bl, bg, track_fg);
        fb_puts(fb, 22u + yoff, 56u, " B ", bass_fg, bg, 3u);
        fb_draw_vu_bar(fb, 22u + yoff, 59u, 15u, st->peak_bass_r, g_peak_hold_br, bg, track_fg);
    } else {
        fb_puts(fb, 21u + yoff, 42u, "L ", lbl_fg, bg, 2u);
        fb_draw_vu_bar(fb, 21u + yoff, 44u, 30u, st->peak_l, g_peak_hold_l, bg, track_fg);

        fb_puts(fb, 22u + yoff, 42u, "R ", lbl_fg, bg, 2u);
        fb_draw_vu_bar(fb, 22u + yoff, 44u, 30u, st->peak_r, g_peak_hold_r, bg, track_fg);
    }
}

void vga_render_ui(const vga_ui_state_t *st)
{
    if (!g_vga_enabled || g_vga_mode == VGA_MODE_BARS || !st)
        return;

    uint16_t hue_shift = 0u;
    if (g_vga_hw_pal) {
        vga_sync_led_palette(st->led_hue, st->led_hue_valid);
    } else if (g_vga_led_theme && st->led_hue_valid) {
        uint32_t raw  = ((uint32_t)st->led_hue + 1536u - 875u) % 1536u;
        uint32_t step = ((raw + 8u) / 16u) % 96u;
        hue_shift = (uint16_t)(step * 16u);
    }

    const uint16_t C_BG       = g_vga_hw_pal ? (uint16_t)PAL_BG :
                                ((g_vga_ui_theme == VGA_UI_THEME_CABLE_MUSIC) ? 0x000u : vga_rotate_rgb444(0x012u, hue_shift));
    const uint16_t C_HDR_BG   = g_vga_hw_pal ? (uint16_t)PAL_HDR_BG   : vga_rotate_rgb444(0x035u, hue_shift);
    const uint16_t C_HDR_FG   = g_vga_hw_pal ? (uint16_t)PAL_HDR_FG   : 0xFFFu;
    const uint16_t C_HDR_LBL  = g_vga_hw_pal ? (uint16_t)PAL_HDR_LBL  : vga_rotate_rgb444(0x7CFu, hue_shift);
    const uint16_t C_BORDER   = g_vga_hw_pal ? (uint16_t)PAL_BORDER :
                                ((g_vga_ui_theme == VGA_UI_THEME_CABLE_MUSIC) ? 0x000u : vga_rotate_rgb444(0x357u, hue_shift));
    const uint16_t C_LABEL    = g_vga_hw_pal ? (uint16_t)PAL_LABEL    : vga_rotate_rgb444(0x5CFu, hue_shift);
    const uint16_t C_VALUE    = g_vga_hw_pal ? (uint16_t)PAL_VALUE    : 0xEEFu;
    const uint16_t C_TITLE    = g_vga_hw_pal ? (uint16_t)PAL_TITLE    : vga_rotate_rgb444(0xFD4u, hue_shift);
    const uint16_t C_ARTIST   = g_vga_hw_pal ? (uint16_t)PAL_ARTIST   : vga_rotate_rgb444(0xBFFu, hue_shift);
    const uint16_t C_DIM      = g_vga_hw_pal ? (uint16_t)PAL_DIM      : vga_rotate_rgb444(0x78Au, hue_shift);
    const uint16_t C_GREEN    = g_vga_hw_pal ? (uint16_t)PAL_GREEN    : vga_rotate_rgb444(0x3E7u, hue_shift);
    const uint16_t C_PAUSE    = g_vga_hw_pal ? (uint16_t)PAL_PAUSE    : vga_rotate_rgb444(0xFB2u, hue_shift);
    const uint16_t C_TRACK    = g_vga_hw_pal ? (uint16_t)PAL_TRACK    : vga_rotate_rgb444(0x235u, hue_shift);
    const uint16_t C_VU_T     = g_vga_hw_pal ? (uint16_t)PAL_VU_T     : vga_rotate_rgb444(0xFD4u, hue_shift);
    const uint16_t C_VU_B     = g_vga_hw_pal ? (uint16_t)PAL_VU_B     : vga_rotate_rgb444(0x6BFu, hue_shift);
    const uint16_t C_MAC_TEXT = g_vga_hw_pal ? (uint16_t)PAL_MAC_TEXT : 0xDDDu;
    const uint16_t C_USB_OK   = g_vga_hw_pal ? (uint16_t)PAL_USB_OK   : 0x4F7u;
    const uint16_t C_USB_NO   = g_vga_hw_pal ? (uint16_t)PAL_USB_NO   : 0xF44u;

    /* Update peak hold indicators */
    vu_update_hold(st->peak_l,      &g_peak_hold_l,  &g_peak_decay_l);
    vu_update_hold(st->peak_r,      &g_peak_hold_r,  &g_peak_decay_r);
    vu_update_hold(st->peak_bass_l, &g_peak_hold_bl, &g_peak_decay_bl);
    vu_update_hold(st->peak_bass_r, &g_peak_hold_br, &g_peak_decay_br);
    vu_update_hold(st->peak_treb_l, &g_peak_hold_tl, &g_peak_decay_tl);
    vu_update_hold(st->peak_treb_r, &g_peak_hold_tr, &g_peak_decay_tr);

    uint32_t mh = 2166136261u;
    mh = fnv_str(mh, st->ip_str);
    mh = fnv_str(mh, st->mac_str);
    mh = fnv_str(mh, st->state_str);
    mh = fnv_str(mh, st->proto_str);
    mh = fnv_str(mh, st->codec_str);
    mh = fnv_u32(mh, st->rate_hz);
    mh = fnv_str(mh, st->title_str);
    mh = fnv_str(mh, st->artist_str);
    mh = fnv_str(mh, st->album_str);
    mh = fnv_str(mh, st->url_str);
    mh = fnv_u32(mh, (uint32_t)(st->usb_mounted ? 1u : 0u));
    mh = fnv_u32(mh, (uint32_t)(st->show_net_info ? 1u : 0u));
    mh = fnv_u32(mh, (uint32_t)(st->show_usb_info ? 1u : 0u));
    mh = fnv_u32(mh, (uint32_t)g_vga_ui_theme);
    mh = fnv_u32(mh, (uint32_t)st->vu_mode);
    mh = fnv_u32(mh, (uint32_t)hue_shift);
    mh = fnv_str(mh, st->clock_str);

    const uint32_t card_yoff = (g_vga_ui_theme == VGA_UI_THEME_CABLE_MUSIC) ? 1u : 0u;

    int is_idle = (!st->state_str || st->state_str[0] == 0 ||
                   st->state_str[0] == 'i' || st->state_str[0] == 's');
    int is_blank = is_idle;

    const char *ts = (st->title_str && st->title_str[0]) ? st->title_str : "Idle";
    const char *as = (st->artist_str && st->artist_str[0]) ? st->artist_str : "-";
    const char *als = (!is_blank && st->album_str && st->album_str[0]) ? st->album_str : "";
    const char *us = (st->url_str && st->url_str[0]) ? st->url_str : "http://panotune.local/";
    uint32_t scroll_tick = st->now_ms / 280u;

    /* Fast path: update VU bars and smooth scrolling marquee fields directly in active page */
    if (!g_vga_meta_dirty && mh == g_vga_meta_hash) {
        volatile uint32_t *cur_fb = g_vga_page ? VGA_FB_PAGE1_UNCACHED : VGA_FB_PAGE0_UNCACHED;
        fb_draw_vu_rows(cur_fb, st, card_yoff, C_BG, C_LABEL, C_TRACK, C_VU_T, C_VU_B);
        if (scroll_tick != g_last_scroll_tick) {
            g_last_scroll_tick = scroll_tick;
            if (!is_blank) {
                if (fb_strlen(als) > 27u)
                    fb_puts_scroll(cur_fb, 7u, 6u, als, C_LABEL, C_BG, 27u, scroll_tick);
                if (fb_strlen(ts) > 36u)
                    fb_puts_scroll(cur_fb, 10u + card_yoff, 40u, ts, C_TITLE, C_BG, 36u, scroll_tick);
                if (fb_strlen(as) > 36u)
                    fb_puts_scroll(cur_fb, 12u + card_yoff, 40u, as, C_ARTIST, C_BG, 36u, scroll_tick);
                if (fb_strlen(us) > 28u)
                    fb_puts_scroll(cur_fb, 14u + card_yoff, 48u, us, C_DIM, C_BG, 28u, scroll_tick);
            }
        }
        return;
    }
    g_vga_meta_hash    = mh;
    g_vga_meta_dirty   = 0;
    g_last_scroll_tick = scroll_tick;

    /* Flip into back buffer for full metadata redraw */
    uint32_t next_page = g_vga_page ^ 1u;
    volatile uint32_t *fb = next_page ? VGA_FB_PAGE1_UNCACHED : VGA_FB_PAGE0_UNCACHED;

    /* Fill entire 80x30 active display including outer safe border */
    vga_clear_page(fb, C_VALUE, C_BG);

    /* Full 80-column Title Banner background on Rows 3..5, text centered on Row 4 inside safe columns */
    uint32_t hdr_fill = vga_cell(C_HDR_FG, C_HDR_BG, 0u, ' ');
    for (uint32_t r = 3u; r <= 5u; r++) {
        for (uint32_t c = 0u; c < VGA_COLS; c++)
            fb[r * VGA_COLS + c] = hdr_fill;
    }
    fb[4u * VGA_COLS + 3u] = vga_cell(C_TITLE, C_HDR_BG, 0u, VGA_GLYPH_NOTE);
    if (st->show_dev_name && st->dev_name_str && st->dev_name_str[0]) {
        uint32_t nw = st->show_net_info ? 12u : 32u;
        fb_puts_fixed(fb, 4u, 5u, st->dev_name_str, C_HDR_FG, C_HDR_BG, nw);
    } else {
        fb_puts_fixed(fb, 4u, 5u, "PanoTune", C_HDR_FG, C_HDR_BG, 8u);
    }
    if (st->show_net_info) {
        fb_puts_fixed(fb, 4u, 18u, "IP:", C_HDR_LBL, C_HDR_BG, 3u);
        fb_puts_fixed(fb, 4u, 21u, st->ip_str ? st->ip_str : "-", C_HDR_FG, C_HDR_BG, 15u);
        fb_puts_fixed(fb, 4u, 39u, "MAC:", C_HDR_LBL, C_HDR_BG, 4u);
        fb_puts_fixed(fb, 4u, 43u, st->mac_str ? st->mac_str : "-", C_MAC_TEXT, C_HDR_BG, 17u);
    }
    if (st->show_usb_info) {
        fb_puts_fixed(fb, 4u, 73u, "USB:", C_HDR_LBL, C_HDR_BG, 4u);
        fb[4u * VGA_COLS + 77u] = vga_cell(st->usb_mounted ? C_USB_OK : C_USB_NO,
                                           C_HDR_BG, 0u,
                                           st->usb_mounted ? VGA_GLYPH_CHECK : VGA_GLYPH_CROSS);
    } else if (!st->show_net_info && st->clock_str && st->clock_str[0]) {
        uint32_t clen = fb_strlen(st->clock_str);
        if (clen > 12u) clen = 12u;
        fb_puts_fixed(fb, 4u, 78u - clen, st->clock_str, C_HDR_FG, C_HDR_BG, clen);
    }

    /* Album Art Frame (rows 7..24, cols 2..36; 256x256 sprite at y=128, x=28 inside rows 8..23, cols 3..35) */
    fb_draw_box(fb, 7u, 24u, 2u, 36u, C_BORDER, C_BG);
    fb_draw_card_title(fb, 7u, 2u, 36u, als, C_LABEL, C_BG, scroll_tick);

    /* Now Playing Card (cols 38..77, rows 7..18 + card_yoff — directly adjacent to VU card) */
    fb_draw_box(fb, 7u + card_yoff, 18u + card_yoff, 38u, 77u, C_BORDER, C_BG);
    fb_draw_card_title(fb, 7u + card_yoff, 38u, 77u, is_blank ? "Idle" : "NOW PLAYING", C_LABEL, C_BG, scroll_tick);

    if (!is_blank) {
        uint8_t st_glyph = VGA_GLYPH_STOP;
        uint16_t st_col  = C_DIM;
        if (st->state_str) {
            if (st->state_str[0] == 'p' && st->state_str[1] == 'l') {
                st_glyph = VGA_GLYPH_PLAY;
                st_col   = C_GREEN;
            } else if (st->state_str[0] == 'p' && st->state_str[1] == 'a') {
                st_glyph = VGA_GLYPH_PAUSE;
                st_col   = C_PAUSE;
            } else if (st->state_str[0] == 'b') {
                st_glyph = VGA_GLYPH_BULLET;
                st_col   = C_LABEL;
            }
        }
        fb[(8u + card_yoff) * VGA_COLS + 40u] = vga_cell(st_col, C_BG, 0u, st_glyph);
        fb_puts(fb, 8u + card_yoff, 42u, st->state_str ? st->state_str : "idle", st_col, C_BG, 12u);

        fb_puts(fb, 9u + card_yoff, 40u, "Title:", C_LABEL, C_BG, 6u);
        fb_puts_scroll(fb, 10u + card_yoff, 40u, ts, C_TITLE, C_BG, 36u, scroll_tick);

        fb_puts(fb, 11u + card_yoff, 40u, "Artist:", C_LABEL, C_BG, 7u);
        fb_puts_scroll(fb, 12u + card_yoff, 40u, as, C_ARTIST, C_BG, 36u, scroll_tick);

        fb_puts(fb, 14u + card_yoff, 40u, "Source:", C_LABEL, C_BG, 7u);
        fb_puts_scroll(fb, 14u + card_yoff, 48u, us, C_DIM, C_BG, 28u, scroll_tick);

        fb_puts(fb, 15u + card_yoff, 40u, "Protocol:", C_LABEL, C_BG, 9u);
        fb_puts(fb, 15u + card_yoff, 50u, (st->proto_str && st->proto_str[0]) ? st->proto_str : "-", C_VALUE, C_BG, 26u);

        fb_puts(fb, 16u + card_yoff, 40u, "Codec:", C_LABEL, C_BG, 6u);
        const char *cs = (st->codec_str && st->codec_str[0]) ? st->codec_str : "-";
        uint32_t clen = 0u;
        while (cs[clen] && clen < 10u) clen++;
        fb_puts(fb, 16u + card_yoff, 47u, cs, C_GREEN, C_BG, 10u);
        fb_puts(fb, 16u + card_yoff, 47u + clen, " @ ", C_DIM, C_BG, 3u);
        fb_put_u32(fb, 16u + card_yoff, 50u + clen, st->rate_hz, C_VALUE, C_BG);
        uint32_t rdigits = 1u;
        for (uint32_t rv = st->rate_hz; rv >= 10u; rv /= 10u) rdigits++;
        fb_puts(fb, 16u + card_yoff, 50u + clen + rdigits, " Hz", C_DIM, C_BG, 3u);
    }

    /* Stereo Hardware VU Card (cols 38..77, rows 19..24 + card_yoff; hidden when disabled) */
    if (st->vu_mode != VGA_VU_MODE_DISABLED) {
        fb_draw_box(fb, 19u + card_yoff, 24u + card_yoff, 38u, 77u, C_BORDER, C_BG);
        fb_draw_vu_rows(fb, st, card_yoff, C_BG, C_LABEL, C_TRACK, C_VU_T, C_VU_B);
    }

    /* Flip VGA DMA base to new page (hardware latches cleanly on VBlank) */
    g_vga_page = next_page;
    REG_VGA_FB_BASE = VGA_FB_PHYS + (next_page ? 0x4000u : 0x0000u);
}
