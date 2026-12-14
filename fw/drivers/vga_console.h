// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Optional 80x30 4096-Color VGA Text Console & DDC Driver

#ifndef VGA_CONSOLE_H
#define VGA_CONSOLE_H

#include <stdint.h>

#define VGA_MODE_AUTO 0
#define VGA_MODE_ON   1
#define VGA_MODE_OFF  2
#define VGA_MODE_BARS 3

#define VGA_VU_MODE_FULL     0
#define VGA_VU_MODE_SPLIT    1
#define VGA_VU_MODE_DISABLED 2

#define VGA_VU_STYLE_SOLID  0
#define VGA_VU_STYLE_SEG    1
#define VGA_VU_STYLE_DOT    2
#define VGA_VU_STYLE_STRIPE 3

#define VGA_VU_THEME_STANDARD       0
#define VGA_VU_THEME_TRAFFIC_SMOOTH 1
#define VGA_VU_THEME_WARM           2
#define VGA_VU_THEME_COOL           3
#define VGA_VU_THEME_GREEN_PHOSPHOR 4
#define VGA_VU_THEME_GAS_PLASMA     5
#define VGA_VU_THEME_BLUE_RED       6
#define VGA_VU_THEME_CYAN_MAGENTA   7
#define VGA_VU_THEME_GRADIENT             8
#define VGA_VU_THEME_RAINBOW              9
#define VGA_VU_THEME_GREEN_PHOSPHOR_SOLID 10
#define VGA_VU_THEME_GAS_PLASMA_SOLID     11
#define VGA_VU_THEME_COUNT                12

#define VGA_UI_THEME_DEFAULT              0
#define VGA_UI_THEME_CABLE_MUSIC          1
#define VGA_UI_THEME_GREEN_PHOSPHOR       2
#define VGA_UI_THEME_GAS_PLASMA           3
#define VGA_UI_THEME_COUNT                4

#define VGA_COLS 80u
#define VGA_ROWS 30u

typedef struct {
    const char *ip_str;
    const char *mac_str;
    const char *state_str;
    const char *proto_str;
    const char *codec_str;
    uint32_t    rate_hz;
    const char *title_str;
    const char *artist_str;
    const char *album_str;
    const char *url_str;
    uint32_t    now_ms;
    uint8_t     vol;
    uint8_t     mute;
    int8_t      bass;
    int8_t      treble;
    const char *route_str;
    uint16_t    peak_l;
    uint16_t    peak_r;
    uint16_t    peak_bass_l;
    uint16_t    peak_bass_r;
    uint16_t    peak_treb_l;
    uint16_t    peak_treb_r;
    uint8_t     vu_mode;
    uint16_t    led_hue;
    uint8_t     led_hue_valid;
    uint32_t    frames;
    uint32_t    underruns;
    uint32_t    rx_drops;
    const char *modules_str;
    const char *codecs_str;
    const char *exts_str;
    int         usb_mounted;
    uint8_t     show_net_info;
    uint8_t     show_usb_info;
    uint8_t     show_dev_name;
    const char *dev_name_str;
    uint32_t    uptime_s;
    const char *clock_str;
} vga_ui_state_t;

void vga_init(void);
int  vga_ddc_detect(void);
void vga_set_mode(int mode);
int  vga_get_mode(void);
void vga_set_vu_mode(int vu_mode);
int  vga_get_vu_mode(void);
const char *vga_vu_mode_name(int vu_mode);
void     vga_set_led_theme(int en);
int      vga_get_led_theme(void);
void     vga_set_vu_style(int style);
int      vga_get_vu_style(void);
void     vga_set_vu_theme(int theme);
int      vga_get_vu_theme(void);
const char *vga_vu_theme_name(int theme);
int      vga_vu_theme_from_name(const char *name);
void     vga_set_vu_hue(uint8_t hue);
uint8_t  vga_get_vu_hue(void);
void     vga_set_vu_led_theme(int en);
int      vga_get_vu_led_theme(void);
void     vga_set_ui_theme(int theme);
int      vga_get_ui_theme(void);
const char *vga_ui_theme_name(int theme);
int      vga_ui_theme_from_name(const char *name);
int      vga_ui_theme_tints_art(int theme);
int      vga_has_hw_pal(void);
uint32_t vga_rotate_rgb888(uint32_t rgb888, uint16_t hue_shift);
uint16_t vga_rotate_rgb444(uint16_t rgb444, uint16_t hue_shift);
void     vga_sync_led_palette(uint16_t led_hue, uint8_t led_hue_valid);
int  vga_is_enabled(void);
int  vga_is_ddc_detected(void);
const char *vga_mode_name(int mode);
void vga_render_default_art(void);
int  vga_set_art_rgb565(const uint8_t *data, uint32_t len);
void vga_write_art_words(uint32_t word_off, const uint32_t *src_words, uint32_t word_count);
void vga_commit_art_rgb565(int spr_2x);
void vga_reblit_art_sync(void);
void vga_set_spr_2x(int en2x);
int  vga_is_spr_enabled(void);
int  vga_is_spr_2x(void);
uint32_t vga_get_art_rev(void);
const uint8_t *vga_get_art_buf(uint32_t *len_out, uint16_t *dim_out);
void vga_render_ui(const vga_ui_state_t *st);
void vga_get_ch7301_diag(uint8_t *enc_lines, uint8_t *dvi0_ok, uint8_t *vid,
                         uint8_t *did, uint8_t *pm, uint8_t *dc, uint8_t *tpcp,
                         uint8_t *dvi1_ok);

#endif
