#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Kuder
"""Pixel-exact VGA/DVI theme and VU meter screenshot renderer matching vga_text_ctrl.v and vga_console.c."""

from dataclasses import dataclass
import math
import os
import re
import struct
import zlib


REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT_HEADER_PATH = os.path.join(REPO_ROOT, "fw", "drivers", "vga_font8x16.h")
OUT_DIR = os.path.join(REPO_ROOT, "docs", "images")

VGA_COLS = 80
VGA_ROWS = 30
WIDTH = 640
HEIGHT = 480

SPR_X = 28
SPR_Y = 128
SPR_SIZE = 256

# Box & symbol glyph indices from vga_console.c
GLYPH_BAR1 = 0x01
GLYPH_BAR8 = 0x08
GLYPH_TRACK = 0x09
GLYPH_PEAK = 0x0A
GLYPH_CHECK = 0x0B
GLYPH_CROSS = 0x0C
GLYPH_HLINE = 0x10
GLYPH_VLINE = 0x11
GLYPH_TL = 0x12
GLYPH_TR = 0x13
GLYPH_BL = 0x14
GLYPH_BR = 0x15
GLYPH_PLAY = 0x16
GLYPH_PAUSE = 0x17
GLYPH_STOP = 0x18
GLYPH_NOTE = 0x19
GLYPH_BULLET = 0x1F
RBAR_GLYPHS = (0x0D, 0x0E, 0x0F, 0x1A, 0x1B, 0x1C, 0x1D)
VU_STYLE_GLYPHS = (
    set(range(0x01, 0x09))
    | set(range(0x0D, 0x10))
    | set(range(0x1A, 0x1E))
)

# Palette indices matching vga_console.c
PAL_BG = 0
PAL_HDR_BG = 1
PAL_HDR_FG = 2
PAL_HDR_LBL = 3
PAL_BORDER = 4
PAL_LABEL = 5
PAL_VALUE = 6
PAL_TITLE = 7
PAL_ARTIST = 8
PAL_DIM = 9
PAL_GREEN = 10
PAL_PAUSE = 11
PAL_TRACK = 12
PAL_VU_T = 13
PAL_VU_B = 14
PAL_MAC_TEXT = 15
PAL_VU_BAR0 = 32
PAL_VU_PEAK = 62
PAL_VU_TRACK = 63
PAL_USB_OK = 64
PAL_USB_NO = 65

UI_PAL_BASE = (
    0x001122, 0x003355, 0xFFFFFF, 0x77CCFF,
    0x335577, 0x55CCFF, 0xEEEEFF, 0xFFD24C,
    0xBBFFFF, 0x7788AA, 0x33EE77, 0xFFBB22,
    0x223355, 0xFFD24C, 0x66BBFF, 0xDDDDDD,
)
UI_PAL_GREEN = (
    0x031006, 0x0B3818, 0xB8FFD0, 0x55EE88,
    0x16682E, 0x28CC58, 0x78FF9E, 0xC8FFD8,
    0x60F48C, 0x1C883C, 0x33FF66, 0x88FFAA,
    0x0C2E18, 0x98FFB0, 0x22EE55, 0x80FFA4,
)
UI_PAL_PLASMA = (
    0x120500, 0x461500, 0xFFE0A0, 0xFF8C28,
    0x7A2600, 0xE85200, 0xFF9438, 0xFFE8B0,
    0xFF7C18, 0x993408, 0xFF6600, 0xFFB84C,
    0x321406, 0xFFC048, 0xFF5A00, 0xFFA048,
)

UI_DEFAULT = "default"
UI_CABLE_MUSIC = "cable_music"
UI_GREEN_PHOSPHOR = "green_phosphor"
UI_GAS_PLASMA = "gas_plasma"

VU_MODE_FULL = "full"
VU_MODE_SPLIT = "bass_treble"
VU_MODE_DISABLED = "disabled"

VU_STYLE_SOLID = 0
VU_STYLE_SEG = 1
VU_STYLE_DOT = 2
VU_STYLE_STRIPE = 3


def parse_font_header(path: str) -> list[list[int]]:
    """Parse g_vga_font8x16[128][16] bytes from fw/drivers/vga_font8x16.h."""
    with open(path, "r", encoding="utf-8") as fh:
        text = fh.read()
    # Strip C comments so hex numbers inside comments never interfere.
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    glyphs: list[list[int]] = []
    for match in re.finditer(r"\{((?:0x[0-9A-Fa-f]{2}\s*,?\s*){16})\}", text):
        row_bytes = [int(b, 16) for b in re.findall(r"0x[0-9A-Fa-f]{2}", match.group(1))]
        if len(row_bytes) == 16:
            glyphs.append(row_bytes)
    if len(glyphs) != 128:
        raise ValueError(f"Expected 128 glyphs from {path}, got {len(glyphs)}")
    return glyphs


def c_div(a: int, b: int) -> int:
    """Truncating integer division matching C int32 division."""
    return int(a / b)


def hsl_to_rgb888(h: int, s: int, l_val: int) -> int:
    """Exact match to hsl_to_rgb888() in fw/drivers/vga_console.c."""
    h %= 1536
    l2 = 2 * l_val
    factor = 255 if l_val in (127, 128) else ((510 - l2) if l2 > 255 else l2)
    c = (factor * s + 127) // 255
    m = l_val - (c >> 1)
    sec = h >> 8
    f = h & 255
    x = ((c * (256 - f) + 128) >> 8) if (sec & 1) else ((c * f + 128) >> 8)
    if sec == 0:
        r1, g1, b1 = c, x, 0
    elif sec == 1:
        r1, g1, b1 = x, c, 0
    elif sec == 2:
        r1, g1, b1 = 0, c, x
    elif sec == 3:
        r1, g1, b1 = 0, x, c
    elif sec == 4:
        r1, g1, b1 = x, 0, c
    else:
        r1, g1, b1 = c, 0, x
    ro = max(0, min(255, r1 + m))
    go = max(0, min(255, g1 + m))
    bo = max(0, min(255, b1 + m))
    return (ro << 16) | (go << 8) | bo


def lerp_rgb888(c0: int, c1: int, num: int, den: int) -> int:
    """Exact match to lerp_rgb888() in fw/drivers/vga_console.c."""
    if den == 0 or num == 0:
        return c0
    if num >= den:
        return c1
    r0, g0, b0 = (c0 >> 16) & 0xFF, (c0 >> 8) & 0xFF, c0 & 0xFF
    r1, g1, b1 = (c1 >> 16) & 0xFF, (c1 >> 8) & 0xFF, c1 & 0xFF
    r = (r0 * (den - num) + r1 * num + (den >> 1)) // den
    g = (g0 * (den - num) + g1 * num + (den >> 1)) // den
    b = (b0 * (den - num) + b1 * num + (den >> 1)) // den
    return (r << 16) | (g << 8) | b


def build_vu_palette(vu_theme: str, vu_hue: int = 0) -> list[int]:
    """Exact match to vga_build_vu_base_palette() in fw/drivers/vga_console.c."""
    out = [0] * 32
    peak = 0xFFFFFF
    track = 0x223355

    if vu_theme == "traffic_smooth":
        for i in range(30):
            if i <= 14:
                out[i] = lerp_rgb888(0x18E858, 0xFFE020, i, 14)
            elif i <= 22:
                out[i] = lerp_rgb888(0xFFE020, 0xFF7818, i - 14, 8)
            else:
                out[i] = lerp_rgb888(0xFF7818, 0xFF2424, i - 22, 7)
    elif vu_theme == "warm":
        for i in range(30):
            if i <= 12:
                out[i] = lerp_rgb888(0xB83200, 0xFF7000, i, 12)
            elif i <= 22:
                out[i] = lerp_rgb888(0xFF7000, 0xFFC820, i - 12, 10)
            else:
                out[i] = lerp_rgb888(0xFFC820, 0xFFF4A8, i - 22, 7)
    elif vu_theme == "cool":
        for i in range(30):
            if i <= 12:
                out[i] = lerp_rgb888(0x1848FF, 0x20A0FF, i, 12)
            elif i <= 22:
                out[i] = lerp_rgb888(0x20A0FF, 0x20F0E8, i - 12, 10)
            else:
                out[i] = lerp_rgb888(0x20F0E8, 0xC8FFFF, i - 22, 7)
    elif vu_theme == "green_phosphor":
        for i in range(30):
            if i <= 19:
                out[i] = lerp_rgb888(0x0A6820, 0x22EE55, i, 19)
            else:
                out[i] = lerp_rgb888(0x22EE55, 0x98FFB0, i - 19, 10)
        peak = 0xD8FFE4
        track = 0x0C2E18
    elif vu_theme == "green_phosphor_solid":
        for i in range(30):
            out[i] = 0x22EE55
        peak = 0xB8FFD0
        track = 0x0C2E18
    elif vu_theme == "gas_plasma":
        for i in range(30):
            if i <= 19:
                out[i] = lerp_rgb888(0xA82400, 0xFF5A00, i, 19)
            else:
                out[i] = lerp_rgb888(0xFF5A00, 0xFFB030, i - 19, 10)
        peak = 0xFFE4A0
        track = 0x321406
    elif vu_theme == "gas_plasma_solid":
        for i in range(30):
            out[i] = 0xFF5A00
        peak = 0xFFC048
        track = 0x321406
    elif vu_theme == "blue_red":
        for i in range(30):
            if i <= 10:
                out[i] = lerp_rgb888(0x1860FF, 0x9830FF, i, 10)
            elif i <= 20:
                out[i] = lerp_rgb888(0x9830FF, 0xF02090, i - 10, 10)
            else:
                out[i] = lerp_rgb888(0xF02090, 0xFF2020, i - 20, 9)
    elif vu_theme == "cyan_magenta":
        for i in range(30):
            if i <= 10:
                out[i] = lerp_rgb888(0x00F0FF, 0x3888FF, i, 10)
            elif i <= 20:
                out[i] = lerp_rgb888(0x3888FF, 0xA038FF, i - 10, 10)
            else:
                out[i] = lerp_rgb888(0xA038FF, 0xFF20C0, i - 20, 9)
    elif vu_theme in ("gradient", "rainbow"):
        base_h = (vu_hue * 6) % 1536
        span = 1280 if vu_theme == "rainbow" else 512
        for i in range(30):
            h = (base_h + (i * span) // 29) % 1536
            out[i] = hsl_to_rgb888(h, 255, 136)
    else:  # standard
        for i in range(30):
            if i < 19:
                out[i] = 0x22EE66
            elif i < 25:
                out[i] = 0xFFCC22
            else:
                out[i] = 0xFF3333
    out[30] = peak
    out[31] = track
    return out


def build_palette(ui_theme: str, vu_theme: str, vu_hue: int = 0) -> list[tuple[int, int, int]]:
    """Build full 256-entry RGB888 palette matching vga_init_palette()."""
    pal_u32 = [0] * 256
    if ui_theme == UI_GREEN_PHOSPHOR:
        src = UI_PAL_GREEN
        usb_ok, usb_no = 0x66FF90, 0x1E7A38
    elif ui_theme == UI_GAS_PLASMA:
        src = UI_PAL_PLASMA
        usb_ok, usb_no = 0xFF9430, 0x8A2C06
    else:
        src = UI_PAL_BASE
        usb_ok, usb_no = 0x44FF77, 0xFF4444

    for i in range(16):
        c = src[i]
        if ui_theme == UI_CABLE_MUSIC and i in (PAL_BG, PAL_BORDER):
            c = 0x000000
        pal_u32[i] = c

    vu32 = build_vu_palette(vu_theme, vu_hue)
    for i in range(32):
        pal_u32[PAL_VU_BAR0 + i] = vu32[i]
    pal_u32[PAL_USB_OK] = usb_ok
    pal_u32[PAL_USB_NO] = usb_no

    return [((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF) for c in pal_u32]


def pack_rgb565(r8: int, g8: int, b8: int) -> int:
    r = max(0, min(255, r8))
    g = max(0, min(255, g8))
    b = max(0, min(255, b8))
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def unpack_rgb565_hw(px: int) -> tuple[int, int, int]:
    """Expand RGB565 to RGB888 identically to rtl/vga/vga_text_ctrl.v."""
    r5 = (px >> 11) & 0x1F
    g6 = (px >> 5) & 0x3F
    b5 = px & 0x1F
    return ((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2))


def build_art_tint_lut(ui_theme: str) -> list[int]:
    """Exact match to vga_ensure_art_tint_lut() in fw/drivers/vga_console.c."""
    if ui_theme == UI_GAS_PLASMA:
        c_lo, c_md, c_hi = 0x120500, 0xFF5A00, 0xFFE4A0
    else:
        c_lo, c_md, c_hi = 0x031006, 0x22EE55, 0xC8FFD8
    lut = [0] * 256
    for lum in range(256):
        rgb = lerp_rgb888(c_lo, c_md, lum, 180) if lum <= 180 else lerp_rgb888(c_md, c_hi, lum - 180, 75)
        lut[lum] = pack_rgb565((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF)
    return lut


def tint_art_rgb565(art: list[int], ui_theme: str) -> list[int]:
    if ui_theme not in (UI_GREEN_PHOSPHOR, UI_GAS_PLASMA):
        return art
    lut = build_art_tint_lut(ui_theme)
    out = [0] * len(art)
    for idx, px in enumerate(art):
        r8 = ((px >> 11) & 0x1F) << 3
        g8 = ((px >> 5) & 0x3F) << 2
        b8 = (px & 0x1F) << 3
        luma = (r8 * 77 + g8 * 150 + b8 * 29) >> 8
        out[idx] = lut[luma]
    return out


def make_cover_synthwave() -> list[int]:
    """Generate colorful 256x256 retro synthwave sunset album artwork (RGB565)."""
    pixels = [0] * (SPR_SIZE * SPR_SIZE)
    cx, cy = 128.0, 122.0
    for y in range(SPR_SIZE):
        for x in range(SPR_SIZE):
            if x < 2 or x >= SPR_SIZE - 2 or y < 2 or y >= SPR_SIZE - 2:
                pixels[y * SPR_SIZE + x] = pack_rgb565(0x38, 0x90, 0xD8)
                continue

            dx = x - cx
            dy = y - cy
            dist = math.hypot(dx, dy)

            # Deep cosmic twilight sky gradient
            sky_t = min(1.0, y / 172.0)
            r = 16.0 + 78.0 * (sky_t ** 1.4)
            g = 12.0 + 18.0 * sky_t
            b = 58.0 + 70.0 * math.sin(sky_t * math.pi * 0.85)

            # Subtle diagonal nebula ribbon and pinpoint stars
            ribbon = math.exp(-(((y - (52.0 + 0.28 * x)) / 36.0) ** 2))
            r += 48.0 * ribbon
            g += 14.0 * ribbon
            b += 68.0 * ribbon
            if y < 164 and ((x * 73 + y * 151) % 313 == 0):
                r, g, b = 225.0, 240.0, 255.0

            # Glowing segmented sunset disc
            if dist < 66.0 and y < 172:
                sun_t = max(0.0, min(1.0, (y - 56.0) / 114.0))
                stripe_gap = (y > 122) and ((y % 12) >= (9 - (y - 122) // 16))
                if not stripe_gap:
                    r = 255.0
                    g = 224.0 - 154.0 * sun_t
                    b = 56.0 + 96.0 * (sun_t ** 1.6)
            elif dist < 80.0 and y < 172:
                halo = (1.0 - (dist - 66.0) / 14.0) * 0.45
                r = r * (1.0 - halo) + 255.0 * halo
                g = g * (1.0 - halo) + 110.0 * halo
                b = b * (1.0 - halo) + 140.0 * halo

            # Mountain silhouettes on the horizon (y around 148..172)
            ridge_y = (
                164.0
                - 20.0 * max(0.0, 1.0 - abs(x - 52.0) / 48.0)
                - 14.0 * max(0.0, 1.0 - abs(x - 196.0) / 56.0)
                - 9.0 * max(0.0, 1.0 - abs(x - 124.0) / 36.0)
            )
            if ridge_y <= y < 172:
                r, g, b = 18.0, 12.0, 42.0

            # Neon perspective grid floor (y >= 172)
            if y >= 172:
                depth = (y - 170.0) / 86.0
                r = 12.0 + 18.0 * (1.0 - depth)
                g = 6.0 + 10.0 * depth
                b = 34.0 + 36.0 * (1.0 - depth)
                gx = (x - 128.0) / (0.14 + 1.35 * depth)
                gx_dist = abs(gx / 24.0 - round(gx / 24.0)) * (0.14 + 1.35 * depth) * 24.0
                hz_pos = (16.0 / (0.12 + depth)) % 4.0
                if y <= 174 or gx_dist < 1.2 or hz_pos < 0.75:
                    glow = 0.85 if y <= 174 else 0.72
                    r = r * (1.0 - glow) + 38.0 * glow
                    g = g * (1.0 - glow) + 235.0 * glow
                    b = b * (1.0 - glow) + 245.0 * glow

            pixels[y * SPR_SIZE + x] = pack_rgb565(int(r), int(g), int(b))
    return pixels


def make_cover_smooth_jazz() -> list[int]:
    """Generate warm midnight-jazz cityscape 256x256 album artwork (RGB565)."""
    pixels = [0] * (SPR_SIZE * SPR_SIZE)
    buildings = (
        (6, 44, 108),
        (46, 84, 78),
        (86, 122, 122),
        (124, 158, 96),
        (160, 202, 70),
        (204, 248, 104),
    )
    for y in range(SPR_SIZE):
        for x in range(SPR_SIZE):
            if x < 2 or x >= SPR_SIZE - 2 or y < 2 or y >= SPR_SIZE - 2:
                pixels[y * SPR_SIZE + x] = pack_rgb565(0xB8, 0x86, 0x32)
                continue

            t = y / 255.0
            r = 10.0 + 36.0 * (1.0 - abs(t - 0.55))
            g = 18.0 + 28.0 * (1.0 - t)
            b = 48.0 + 52.0 * (1.0 - t)

            # Warm golden moon upper-right
            md = math.hypot(x - 186.0, y - 62.0)
            if md < 34.0:
                r, g, b = 255.0, 214.0, 118.0
            elif md < 54.0:
                halo = (1.0 - (md - 34.0) / 20.0) * 0.45
                r = r * (1.0 - halo) + 245.0 * halo
                g = g * (1.0 - halo) + 172.0 * halo
                b = b * (1.0 - halo) + 74.0 * halo

            # Skyline silhouette + lit amber windows
            for bx0, bx1, top_y in buildings:
                if bx0 <= x < bx1 and top_y <= y < 194:
                    r, g, b = 12.0, 14.0, 28.0
                    wx = (x - bx0 - 4) % 9
                    wy = (y - top_y - 6) % 12
                    if 0 <= wx < 5 and 0 <= wy < 6 and x - bx0 >= 4 and bx1 - x >= 4:
                        lit = ((x // 9) * 19 + (y // 12) * 31 + bx0) % 5
                        if lit in (0, 2, 3):
                            r, g, b = 248.0, 184.0, 68.0
                    break

            # Shimmering brass/cyan harbor reflection below y=194
            if y >= 194:
                wave = math.sin(y * 0.42 + x * 0.08)
                reflect = math.exp(-(((x - 186.0) / 42.0) ** 2)) * (0.55 + 0.45 * wave)
                r = 14.0 + 210.0 * max(0.0, reflect)
                g = 24.0 + 135.0 * max(0.0, reflect)
                b = 58.0 + 28.0 * max(0.0, wave)

            pixels[y * SPR_SIZE + x] = pack_rgb565(int(r), int(g), int(b))
    return pixels


@dataclass
class RenderConfig:
    ui_theme: str
    vu_mode: str
    vu_style: int
    vu_theme: str
    vu_hue: int = 0
    show_dev_name: bool = False
    dev_name: str = ""
    show_net_info: bool = False
    show_usb_info: bool = True
    usb_mounted: bool = True
    clock_str: str = ""
    state_str: str = "playing"
    title_str: str = "Neon Skyline"
    artist_str: str = "The Synth Collective"
    album_str: str = "Midnight Horizons"
    url_str: str = "/media/neon_skyline.flac"
    proto_str: str = "USB"
    codec_str: str = "FLAC"
    rate_hz: int = 48000
    peak_l: int = 29600
    peak_r: int = 24800
    hold_l: int = 31800
    hold_r: int = 28200
    peak_treb_l: int = 23200
    peak_treb_r: int = 25600
    hold_tl: int = 27500
    hold_tr: int = 29400
    peak_bass_l: int = 29800
    peak_bass_r: int = 27800
    hold_bl: int = 31800
    hold_br: int = 30600


class TextFramebuffer:
    """80x30 hardware-matching cell framebuffer (fg_idx, bg_idx, glyph)."""

    def __init__(self, fg: int = PAL_VALUE, bg: int = PAL_BG) -> None:
        self.cells: list[tuple[int, int, int]] = [(fg, bg, ord(" "))] * (VGA_COLS * VGA_ROWS)

    def set_cell(self, row: int, col: int, fg: int, bg: int, glyph: int) -> None:
        if 0 <= row < VGA_ROWS and 0 <= col < VGA_COLS:
            self.cells[row * VGA_COLS + col] = (fg, bg, glyph & 0x7F)

    def puts_fixed(self, row: int, col: int, s: str, fg: int, bg: int, width: int) -> None:
        end = False
        for i in range(width):
            ch = " "
            if s and not end:
                if i >= len(s):
                    end = True
                else:
                    c = ord(s[i])
                    ch = chr(c) if 0x20 <= c <= 0x7E else "?"
            self.set_cell(row, col + i, fg, bg, ord(ch))

    def puts(self, row: int, col: int, s: str, fg: int, bg: int, max_len: int) -> None:
        for i, raw in enumerate(s[:max_len]):
            c = ord(raw)
            self.set_cell(row, col + i, fg, bg, c if 0x20 <= c <= 0x7E else ord("?"))

    def draw_box(self, r0: int, r1: int, c0: int, c1: int, fg: int, bg: int) -> None:
        self.set_cell(r0, c0, fg, bg, GLYPH_TL)
        self.set_cell(r0, c1, fg, bg, GLYPH_TR)
        self.set_cell(r1, c0, fg, bg, GLYPH_BL)
        self.set_cell(r1, c1, fg, bg, GLYPH_BR)
        for c in range(c0 + 1, c1):
            self.set_cell(r0, c, fg, bg, GLYPH_HLINE)
            self.set_cell(r1, c, fg, bg, GLYPH_HLINE)
        for r in range(r0 + 1, r1):
            self.set_cell(r, c0, fg, bg, GLYPH_VLINE)
            self.set_cell(r, c1, fg, bg, GLYPH_VLINE)

    def draw_card_title(self, r0: int, c0: int, c1: int, title: str, fg: int, bg: int) -> None:
        if not title:
            return
        max_w = (c1 - c0 + 1) - 8
        if max_w <= 0:
            return
        shown = min(len(title), max_w)
        self.set_cell(r0, c0 + 3, fg, bg, ord(" "))
        self.puts_fixed(r0, c0 + 4, title[:shown], fg, bg, shown)
        self.set_cell(r0, c0 + 4 + shown, fg, bg, ord(" "))


def draw_vu_bar(
    fb: TextFramebuffer,
    row: int,
    col: int,
    width_cols: int,
    peak: int,
    hold_peak: int,
    cfg: RenderConfig,
    rev: bool,
) -> None:
    """Exact match to fb_draw_vu_bar_common() in fw/drivers/vga_console.c."""
    scaled = (peak * (width_cols * 8)) >> 15
    if peak > 400 and scaled == 0:
        scaled = 1
    scaled = min(scaled, width_cols * 8)

    hold_col = min(width_cols - 1, (hold_peak * width_cols) >> 15)
    styled = cfg.vu_style != VU_STYLE_SOLID
    peak_gl = GLYPH_BAR8 if styled else GLYPH_PEAK
    track_gl = GLYPH_BAR8 if styled else GLYPH_TRACK
    phosphor_vu = cfg.vu_theme in (
        "green_phosphor",
        "green_phosphor_solid",
        "gas_plasma",
        "gas_plasma_solid",
    )
    unlit_fg = PAL_VU_TRACK if phosphor_vu else PAL_TRACK

    for i in range(width_cols):
        slot = ((i * 29 + ((width_cols - 1) >> 1)) // (width_cols - 1)) if width_cols > 1 else 0
        col_fg = PAL_VU_BAR0 + slot
        x = (col + (width_cols - 1 - i)) if rev else (col + i)
        rem = (scaled - (i * 8)) if scaled > (i * 8) else 0
        if rem == 1 and cfg.vu_style in (VU_STYLE_SEG, VU_STYLE_DOT):
            rem = 0
        if rem >= 8:
            fb.set_cell(row, x, col_fg, PAL_BG, GLYPH_BAR8)
        elif rem > 0:
            gl = RBAR_GLYPHS[rem - 1] if rev else (GLYPH_BAR1 + rem - 1)
            fb.set_cell(row, x, col_fg, PAL_BG, gl)
        elif hold_peak > 400 and i == hold_col:
            fb.set_cell(row, x, PAL_VU_PEAK, PAL_BG, peak_gl)
        else:
            fb.set_cell(row, x, unlit_fg, PAL_BG, track_gl)


def build_ui_cells(cfg: RenderConfig) -> TextFramebuffer:
    """Populate 80x30 cell grid matching vga_render_ui()."""
    fb = TextFramebuffer(PAL_VALUE, PAL_BG)
    card_yoff = 1 if cfg.ui_theme == UI_CABLE_MUSIC else 0

    for r in range(3, 6):
        for c in range(VGA_COLS):
            fb.set_cell(r, c, PAL_HDR_FG, PAL_HDR_BG, ord(" "))

    fb.set_cell(4, 3, PAL_TITLE, PAL_HDR_BG, GLYPH_NOTE)
    if cfg.show_dev_name and cfg.dev_name:
        nw = 12 if cfg.show_net_info else 32
        fb.puts_fixed(4, 5, cfg.dev_name, PAL_HDR_FG, PAL_HDR_BG, nw)
    else:
        fb.puts_fixed(4, 5, "PanoTune", PAL_HDR_FG, PAL_HDR_BG, 8)

    if cfg.show_usb_info:
        fb.puts_fixed(4, 73, "USB:", PAL_HDR_LBL, PAL_HDR_BG, 4)
        fb.set_cell(
            4,
            77,
            PAL_USB_OK if cfg.usb_mounted else PAL_USB_NO,
            PAL_HDR_BG,
            GLYPH_CHECK if cfg.usb_mounted else GLYPH_CROSS,
        )
    elif not cfg.show_net_info and cfg.clock_str:
        clen = min(12, len(cfg.clock_str))
        fb.puts_fixed(4, 78 - clen, cfg.clock_str, PAL_HDR_FG, PAL_HDR_BG, clen)

    # Album Art frame
    fb.draw_box(7, 24, 2, 36, PAL_BORDER, PAL_BG)
    fb.draw_card_title(7, 2, 36, cfg.album_str, PAL_LABEL, PAL_BG)

    # Now Playing card
    fb.draw_box(7 + card_yoff, 18 + card_yoff, 38, 77, PAL_BORDER, PAL_BG)
    fb.draw_card_title(7 + card_yoff, 38, 77, "NOW PLAYING", PAL_LABEL, PAL_BG)
    fb.set_cell(8 + card_yoff, 40, PAL_GREEN, PAL_BG, GLYPH_PLAY)
    fb.puts(8 + card_yoff, 42, cfg.state_str, PAL_GREEN, PAL_BG, 12)
    fb.puts(9 + card_yoff, 40, "Title:", PAL_LABEL, PAL_BG, 6)
    fb.puts_fixed(10 + card_yoff, 40, cfg.title_str, PAL_TITLE, PAL_BG, 36)
    fb.puts(11 + card_yoff, 40, "Artist:", PAL_LABEL, PAL_BG, 7)
    fb.puts_fixed(12 + card_yoff, 40, cfg.artist_str, PAL_ARTIST, PAL_BG, 36)
    fb.puts(14 + card_yoff, 40, "Source:", PAL_LABEL, PAL_BG, 7)
    fb.puts_fixed(14 + card_yoff, 48, cfg.url_str, PAL_DIM, PAL_BG, 28)
    fb.puts(15 + card_yoff, 40, "Protocol:", PAL_LABEL, PAL_BG, 9)
    fb.puts(15 + card_yoff, 50, cfg.proto_str, PAL_VALUE, PAL_BG, 26)
    fb.puts(16 + card_yoff, 40, "Codec:", PAL_LABEL, PAL_BG, 6)
    cs = cfg.codec_str[:10]
    fb.puts(16 + card_yoff, 47, cs, PAL_GREEN, PAL_BG, 10)
    fb.puts(16 + card_yoff, 47 + len(cs), " @ ", PAL_DIM, PAL_BG, 3)
    rate_str = str(cfg.rate_hz)
    fb.puts(16 + card_yoff, 50 + len(cs), rate_str, PAL_VALUE, PAL_BG, 12)
    fb.puts(16 + card_yoff, 50 + len(cs) + len(rate_str), " Hz", PAL_DIM, PAL_BG, 3)

    # VU Meter card
    if cfg.vu_mode != VU_MODE_DISABLED:
        fb.draw_box(19 + card_yoff, 24 + card_yoff, 38, 77, PAL_BORDER, PAL_BG)
        if cfg.vu_mode == VU_MODE_SPLIT:
            draw_vu_bar(fb, 21 + card_yoff, 41, 15, cfg.peak_treb_l, cfg.hold_tl, cfg, True)
            fb.puts(21 + card_yoff, 56, " T ", PAL_VU_T, PAL_BG, 3)
            draw_vu_bar(fb, 21 + card_yoff, 59, 15, cfg.peak_treb_r, cfg.hold_tr, cfg, False)
            draw_vu_bar(fb, 22 + card_yoff, 41, 15, cfg.peak_bass_l, cfg.hold_bl, cfg, True)
            fb.puts(22 + card_yoff, 56, " B ", PAL_VU_B, PAL_BG, 3)
            draw_vu_bar(fb, 22 + card_yoff, 59, 15, cfg.peak_bass_r, cfg.hold_br, cfg, False)
        else:
            fb.puts(21 + card_yoff, 42, "L ", PAL_LABEL, PAL_BG, 2)
            draw_vu_bar(fb, 21 + card_yoff, 44, 30, cfg.peak_l, cfg.hold_l, cfg, False)
            fb.puts(22 + card_yoff, 42, "R ", PAL_LABEL, PAL_BG, 2)
            draw_vu_bar(fb, 22 + card_yoff, 44, 30, cfg.peak_r, cfg.hold_r, cfg, False)

    return fb


def rasterize_frame(
    font: list[list[int]],
    cfg: RenderConfig,
    cover_rgb565: list[int],
    crop: tuple[int, int, int, int] | None = None,
) -> tuple[int, int, bytes]:
    """Rasterize 640x480 hardware video frame (or exact crop box) to RGB24 bytes."""
    pal = build_palette(cfg.ui_theme, cfg.vu_theme, cfg.vu_hue)
    fb = build_ui_cells(cfg)
    tinted_art = tint_art_rgb565(cover_rgb565, cfg.ui_theme)
    spr_pixels = [unpack_rgb565_hw(px) for px in tinted_art]

    x0, y0, x1, y1 = crop if crop is not None else (0, 0, WIDTH, HEIGHT)
    out_w = x1 - x0
    out_h = y1 - y0
    raw = bytearray(out_h * (1 + out_w * 3))
    stride = 1 + out_w * 3
    vu_style = cfg.vu_style

    for y in range(y0, y1):
        row_off = (y - y0) * stride
        raw[row_off] = 0  # PNG filter type 0
        cell_row = y >> 4
        glyph_y = y & 15
        y_mod8 = y & 7
        spr_in_y = SPR_Y <= y < (SPR_Y + SPR_SIZE)
        spr_dy_off = (y - SPR_Y) * SPR_SIZE if spr_in_y else 0

        for x in range(x0, x1):
            px_off = row_off + 1 + (x - x0) * 3
            if spr_in_y and SPR_X <= x < (SPR_X + SPR_SIZE):
                r, g, b = spr_pixels[spr_dy_off + (x - SPR_X)]
            else:
                fg_idx, bg_idx, glyph = fb.cells[cell_row * VGA_COLS + (x >> 3)]
                x_mod8 = x & 7
                vu_masked = False
                if glyph in VU_STYLE_GLYPHS and vu_style != VU_STYLE_SOLID:
                    col_mask = x_mod8 in (0, 3, 4, 7)
                    if vu_style == VU_STYLE_SEG and col_mask:
                        vu_masked = True
                    elif vu_style == VU_STYLE_DOT and (col_mask or y_mod8 in (0, 3, 4, 7)):
                        vu_masked = True
                    elif vu_style == VU_STYLE_STRIPE and y_mod8 in (0, 1, 6, 7):
                        vu_masked = True
                if vu_masked:
                    pal_idx = 0
                else:
                    bit = (font[glyph][glyph_y] >> (7 - x_mod8)) & 1
                    pal_idx = fg_idx if bit else bg_idx
                r, g, b = pal[pal_idx]
            raw[px_off] = r
            raw[px_off + 1] = g
            raw[px_off + 2] = b

    return out_w, out_h, bytes(raw)


def png_chunk(tag: bytes, data: bytes) -> bytes:
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    )


def write_png(path: str, width: int, height: int, raw_scanlines: bytes) -> None:
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png_bytes = (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", ihdr)
        + png_chunk(b"IDAT", zlib.compress(raw_scanlines, 9))
        + png_chunk(b"IEND", b"")
    )
    with open(path, "wb") as fh:
        fh.write(png_bytes)


def main() -> int:
    os.makedirs(OUT_DIR, exist_ok=True)
    font = parse_font_header(FONT_HEADER_PATH)
    cover_synth = make_cover_synthwave()
    cover_jazz = make_cover_smooth_jazz()

    # 4 Main UI Theme Screenshots (640x480)
    main_shots: list[tuple[str, RenderConfig, list[int]]] = [
        (
            "theme-default.png",
            RenderConfig(
                ui_theme=UI_DEFAULT,
                vu_mode=VU_MODE_FULL,
                vu_style=VU_STYLE_SEG,
                vu_theme="standard",
            ),
            cover_synth,
        ),
        (
            "theme-cable-music.png",
            RenderConfig(
                ui_theme=UI_CABLE_MUSIC,
                vu_mode=VU_MODE_DISABLED,
                vu_style=VU_STYLE_SOLID,
                vu_theme="standard",
                show_dev_name=True,
                dev_name="Cable Music 14: Smooth Jazz",
                show_net_info=False,
                show_usb_info=False,
                clock_str="12:00 PM",
                title_str="Blue Rain on 5th",
                artist_str="Harbor City Quartet",
                album_str="Late Night Velvet",
                url_str="http://radio.example/jazz",
                proto_str="Icecast",
                codec_str="MP3",
                rate_hz=44100,
            ),
            cover_jazz,
        ),
        (
            "theme-green-phosphor.png",
            RenderConfig(
                ui_theme=UI_GREEN_PHOSPHOR,
                vu_mode=VU_MODE_FULL,
                vu_style=VU_STYLE_DOT,
                vu_theme="green_phosphor_solid",
            ),
            cover_synth,
        ),
        (
            "theme-gas-plasma.png",
            RenderConfig(
                ui_theme=UI_GAS_PLASMA,
                vu_mode=VU_MODE_FULL,
                vu_style=VU_STYLE_STRIPE,
                vu_theme="gas_plasma_solid",
            ),
            cover_synth,
        ),
    ]

    for filename, cfg, cover in main_shots:
        w, h, raw = rasterize_frame(font, cfg, cover)
        out_path = os.path.join(OUT_DIR, filename)
        write_png(out_path, w, h, raw)
        print(f"wrote {out_path} ({w}x{h})")

    # 12 Cropped VU Meter Theme Screenshots (320x96 on Cable Music UI theme)
    vu_crop_box = (304, 320, 624, 416)
    vu_shots: list[tuple[str, str, int, str, int]] = [
        ("vu-standard.png", "standard", VU_STYLE_SOLID, VU_MODE_FULL, 0),
        ("vu-traffic-smooth.png", "traffic_smooth", VU_STYLE_SEG, VU_MODE_SPLIT, 0),
        ("vu-warm.png", "warm", VU_STYLE_DOT, VU_MODE_FULL, 0),
        ("vu-cool.png", "cool", VU_STYLE_STRIPE, VU_MODE_SPLIT, 0),
        ("vu-green-phosphor-solid.png", "green_phosphor_solid", VU_STYLE_SEG, VU_MODE_FULL, 0),
        ("vu-green-phosphor.png", "green_phosphor", VU_STYLE_STRIPE, VU_MODE_SPLIT, 0),
        ("vu-gas-plasma-solid.png", "gas_plasma_solid", VU_STYLE_DOT, VU_MODE_FULL, 0),
        ("vu-gas-plasma.png", "gas_plasma", VU_STYLE_SOLID, VU_MODE_SPLIT, 0),
        ("vu-blue-red.png", "blue_red", VU_STYLE_STRIPE, VU_MODE_FULL, 0),
        ("vu-cyan-magenta.png", "cyan_magenta", VU_STYLE_DOT, VU_MODE_SPLIT, 0),
        ("vu-gradient.png", "gradient", VU_STYLE_SOLID, VU_MODE_FULL, 140),
        ("vu-rainbow.png", "rainbow", VU_STYLE_SEG, VU_MODE_SPLIT, 0),
    ]

    for filename, vu_theme, vu_style, vu_mode, vu_hue in vu_shots:
        cfg = RenderConfig(
            ui_theme=UI_CABLE_MUSIC,
            vu_mode=vu_mode,
            vu_style=vu_style,
            vu_theme=vu_theme,
            vu_hue=vu_hue,
        )
        w, h, raw = rasterize_frame(font, cfg, cover_synth, crop=vu_crop_box)
        out_path = os.path.join(OUT_DIR, filename)
        write_png(out_path, w, h, raw)
        print(f"wrote {out_path} ({w}x{h})")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
