// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 3 Audio Verification & Live Playback Application

#include <stdint.h>
#include <stddef.h>
#include "panotune_regs.h"
#include "idt_ics307.h"
#include "wm8750.h"
#include "audio_dma.h"
#include "codec_wav.h"
#include "codec_flac.h"
#include "codec_mp3.h"
#include "test_audio_clips.h"

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++)
        d[i] = (uint8_t)c;
    return dst;
}

#define AUD_DMA_PHYS_ADDR  0x40200000u
#define AUD_DMA_UNCACHED   ((volatile uint32_t *)0x60200000u)
#define GPIO_BASE_RST_MASK (GPIO_ETH_RST_N | GPIO_USB_RST_N | GPIO_UHUB_RST_N)

static char     g_logbuf[4096];
static uint32_t g_log_wr = 0u;

static flac_dec_t g_flac;
static mp3_dec_t  g_mp3;
static uint32_t   g_pcm_tmp[4096];

static uint32_t   g_bench_wav_x10  = 0u;
static uint32_t   g_bench_flac_x10 = 0u;
static uint32_t   g_bench_mp3_x10  = 0u;
#ifndef SIM_M3_SELFTEST
static uint32_t   g_cur_rate_hz    = 48000u;
static uint32_t   g_cur_dma_bytes  = 0u;
static int        g_wm_ok          = 0;
#endif

static inline uint32_t rdcycle(void)
{
    uint32_t v;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

static void uart_putc(char c)
{
    while (REG_UART_STATUS & UART_TX_FULL) {
    }
    REG_UART_DATA = (uint32_t)(uint8_t)c;
}

static void uart_flush(void)
{
    while (!(REG_UART_STATUS & UART_TX_EMPTY)) {
    }
}

static void app_log(const char *s)
{
    while (*s) {
        char c = *s++;
        uart_putc(c);
        g_logbuf[g_log_wr & 4095u] = c;
        g_log_wr++;
    }
}

#ifndef SIM_M3_SELFTEST
static uint32_t out_str(char *dst, uint32_t pos, uint32_t max, const char *s)
{
    while (*s && pos + 1u < max)
        dst[pos++] = *s++;
    dst[pos] = 0;
    return pos;
}
#endif

static uint32_t out_dec(char *dst, uint32_t pos, uint32_t max, uint32_t v)
{
    char tmp[12];
    int n = 0;
    if (v == 0u)
        tmp[n++] = '0';
    else {
        while (v > 0u) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0 && pos + 1u < max)
        dst[pos++] = tmp[--n];
    dst[pos] = 0;
    return pos;
}

#ifndef SIM_M3_SELFTEST
static uint32_t out_hex(char *dst, uint32_t pos, uint32_t max, uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    for (int sh = 28; sh >= 0 && pos + 1u < max; sh -= 4)
        dst[pos++] = hx[(v >> sh) & 0xFu];
    dst[pos] = 0;
    return pos;
}
#endif

static void log_u32(const char *pfx, uint32_t v, const char *sfx)
{
    char b[32];
    app_log(pfx);
    (void)out_dec(b, 0u, sizeof(b), v);
    app_log(b);
    app_log(sfx);
}

static void log_pct(const char *name, uint32_t x10)
{
    char b[32];
    app_log(name);
    (void)out_dec(b, 0u, sizeof(b), x10 / 10u);
    app_log(b);
    app_log(".");
    (void)out_dec(b, 0u, sizeof(b), x10 % 10u);
    app_log(b);
    app_log("%\n");
}

static uint32_t calc_cpu_x10(uint32_t cycles, uint32_t samples, uint32_t sr_hz)
{
    if (samples == 0u)
        return 9999u;
    // Scale cycles by 100 in 32-bit math (safe up to 8.9M cycles without uint64 division)
    uint32_t c100 = cycles / 100u;
    return (c100 * sr_hz) / (250u * samples);
}

static int run_codec_benchmarks(uint32_t *wav_frames_out)
{
    wav_dec_t wd;
    if (wav_init(&wd, g_clip_wav, (uint32_t)sizeof(g_clip_wav)) != 0)
        return -1;
    uint32_t c0 = rdcycle();
    uint32_t wn = wav_decode_16b(&wd, g_pcm_tmp, 1024u);
    uint32_t cw = rdcycle() - c0;
    if (wn != 1024u)
        return -2;
    g_bench_wav_x10 = calc_cpu_x10(cw, wn, wd.sample_rate);
    if (wav_frames_out)
        *wav_frames_out = wn;

    if (flac_init(&g_flac, g_clip_flac, (uint32_t)sizeof(g_clip_flac)) != 0)
        return -3;
    c0 = rdcycle();
    int fn = flac_decode_frame_16b(&g_flac, g_pcm_tmp, 4096u);
    uint32_t cf = rdcycle() - c0;
    if (fn <= 0)
        return -4;
    g_bench_flac_x10 = calc_cpu_x10(cf, (uint32_t)fn, g_flac.sample_rate);

    if (mp3_init(&g_mp3, g_clip_mp3, (uint32_t)sizeof(g_clip_mp3)) != 0)
        return -5;
    int m0 = mp3_decode_frame(&g_mp3, g_pcm_tmp);
    if (m0 <= 0)
        return -6;
    c0 = rdcycle();
    int m1 = mp3_decode_frame(&g_mp3, g_pcm_tmp);
    uint32_t cm = rdcycle() - c0;
    if (m1 <= 0)
        return -7;
    if (cw == 0u || cf == 0u || cm == 0u)
        return -8;
    g_bench_mp3_x10 = calc_cpu_x10(cm, (uint32_t)m1, g_mp3.sample_rate);

    log_u32("CYC WAV=", cw, " ");
    log_u32("FLAC=", cf, " ");
    log_u32("MP3=", cm, "\n");
    log_pct("CPU WAV 48k  : ", g_bench_wav_x10);
    log_pct("CPU FLAC 44k1: ", g_bench_flac_x10);
    log_pct("CPU MP3 44k1 : ", g_bench_mp3_x10);
    return 0;
}

static void copy_pcm_to_dma_uncached(const uint32_t *src, uint32_t n_frames)
{
    volatile uint32_t *dst = AUD_DMA_UNCACHED;
    for (uint32_t i = 0u; i < n_frames; i++)
        dst[i] = src[i];
}

#ifndef SIM_M3_SELFTEST
// Quarter-wave 64-entry sine LUT in Q15 (0..pi/2) for live continuous test tones
static const int16_t g_qsin_q15[65] = {
        0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
     6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
    32767
};

static int16_t sin_q15(uint32_t phase16)
{
    uint32_t p = phase16 & 0xFFFFu;
    uint32_t quad = p >> 14;
    uint32_t idx = (p >> 8) & 63u;
    uint32_t frac = p & 0xFFu;
    if (quad == 1u || quad == 3u) {
        idx = 63u - idx;
        frac = 256u - frac;
        if (frac == 256u) {
            idx++;
            frac = 0u;
        }
    }
    int32_t a = g_qsin_q15[idx];
    int32_t b = g_qsin_q15[idx + 1u];
    int32_t v = a + (((b - a) * (int32_t)frac) >> 8);
    v = (v * 14746) >> 15; // ~0.45 full scale (-7 dBFS clean line level)
    return (quad >= 2u) ? (int16_t)(-v) : (int16_t)v;
}

static void start_periodic_tone(uint32_t sr_hz)
{
    uint32_t n_frames;
    uint32_t cycles_l;
    if (sr_hz == 44100u) {
        n_frames = 1680u; // 1680 * 525 / 44100 = 20.000 exact cycles; 6720 B (% 16 == 0)
        cycles_l = 20u;
    } else {
        sr_hz = 48000u;
        n_frames = 1920u; // 1920 * 450 / 48000 = 18.000 exact cycles; 7680 B (% 16 == 0)
        cycles_l = 18u;
    }
    uint32_t cycles_r = cycles_l * 2u; // 900 Hz @ 48k, 1050 Hz @ 44.1k
    volatile uint32_t *dst = AUD_DMA_UNCACHED;
    for (uint32_t i = 0u; i < n_frames; i++) {
        uint32_t pl = (((i * cycles_l) % n_frames) * 65536u) / n_frames;
        uint32_t pr = (((i * cycles_r) % n_frames) * 65536u) / n_frames;
        uint16_t l = (uint16_t)sin_q15(pl);
        uint16_t r = (uint16_t)sin_q15(pr);
        dst[i] = ((uint32_t)r << 16) | (uint32_t)l;
    }
    g_cur_rate_hz   = sr_hz;
    g_cur_dma_bytes = n_frames * 4u;
    (void)idt_set_rate_family(sr_hz == 44100u);
    (void)idt_wait_lock((sr_hz == 44100u) ? 11289u : 12288u, 300u);
    (void)wm8750_set_rate(sr_hz, 0);
    (void)audio_dma_start(AUD_DMA_PHYS_ADDR, g_cur_dma_bytes, sr_hz, 0);
}
#endif

#ifndef SIM_M3_SELFTEST
static uint8_t  g_mac[6];
static uint32_t g_ip   = 0u;
static uint32_t g_mask = 0xFFFFFF00u;
static uint32_t g_gw   = 0u;

static int s_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) { a++; b++; }
    return (*a == 0 && *b == 0);
}

static int s_starts(const char *s, const char *pfx)
{
    while (*pfx) {
        if (*s++ != *pfx++) return 0;
    }
    return 1;
}

static int parse_int(const char *s, int *out)
{
    int neg = 0, v = 0, any = 0;
    while (*s == ' ') s++;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        any = 1;
        s++;
    }
    if (!any) return -1;
    *out = neg ? -v : v;
    return 0;
}

static inline uint16_t rd16be(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static inline uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr16be(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline void wr32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void mem_cpy(uint8_t *d, const uint8_t *s, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) d[i] = s[i];
}

static uint16_t ip_csum(const uint8_t *b, uint32_t len)
{
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i + 1u < len; i += 2u)
        sum += rd16be(b + i);
    if (len & 1u)
        sum += ((uint32_t)b[len - 1u] << 8);
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum & 0xFFFFu);
}

static void net_tx(const uint8_t *f, uint32_t len)
{
    uint32_t t0 = REG_TIME_US_LO;
    while ((REG_ETH_STATUS & ETH_STAT_TX_READY) == 0u) {
        if ((REG_TIME_US_LO - t0) > 100000u)
            return;
    }
    uint32_t words = (len + 3u) >> 2;
    volatile uint32_t *dst = ETH_BUF_PTR;
    for (uint32_t i = 0u; i < words; i++)
        dst[i] = rd32le(f + i * 4u);
    REG_ETH_TX_PUSH = len;
}

static uint32_t play_clip(const char *kind)
{
    uint32_t frames = 0u;
    uint32_t sr = 48000u;
    if (s_eq(kind, "wav")) {
        wav_dec_t wd;
        if (wav_init(&wd, g_clip_wav, (uint32_t)sizeof(g_clip_wav)) == 0) {
            frames = wav_decode_16b(&wd, g_pcm_tmp, 4096u);
            sr = wd.sample_rate;
        }
    } else if (s_eq(kind, "flac")) {
        if (flac_init(&g_flac, g_clip_flac, (uint32_t)sizeof(g_clip_flac)) == 0) {
            uint32_t tot = 0u;
            while (tot < 4096u) {
                int n = flac_decode_frame_16b(&g_flac, g_pcm_tmp + tot, 4096u - tot);
                if (n <= 0) break;
                tot += (uint32_t)n;
            }
            frames = tot & ~3u;
            sr = g_flac.sample_rate;
        }
    } else if (s_eq(kind, "mp3")) {
        if (mp3_init(&g_mp3, g_clip_mp3, (uint32_t)sizeof(g_clip_mp3)) == 0) {
            uint32_t tot = 0u;
            while (tot + MP3_MAX_SAMPLES_PER_FRAME <= 4096u) {
                int n = mp3_decode_frame(&g_mp3, g_pcm_tmp + tot);
                if (n <= 0) break;
                tot += (uint32_t)n;
            }
            frames = tot & ~3u;
            sr = g_mp3.sample_rate;
        }
    }
    if (frames < 8u)
        return 0u;
    copy_pcm_to_dma_uncached(g_pcm_tmp, frames);
    g_cur_rate_hz = sr;
    g_cur_dma_bytes = frames * 4u;
    (void)idt_set_rate_family(sr == 44100u);
    (void)idt_wait_lock((sr == 44100u) ? 11289u : 12288u, 300u);
    (void)wm8750_set_rate(sr, 0);
    (void)audio_dma_start(AUD_DMA_PHYS_ADDR, g_cur_dma_bytes, sr, 0);
    return frames;
}

static uint32_t run_console_cmd(const char *cmd, char *out, uint32_t max_out)
{
    uint32_t p = 0u;
    if (s_eq(cmd, "help")) {
        return out_str(out, 0u, max_out,
                       "help | audio status | audio rate <44100|48000> | audio play <wav|flac|mp3> | audio vol <0..100> | audio mute <0|1> | audio eq <b > <t> | audio slip <+1|-1> | log | reboot\n");
    }
    if (s_eq(cmd, "log")) {
        uint32_t avail = (g_log_wr > 4096u) ? 4096u : g_log_wr;
        uint32_t take  = (avail > (max_out - 2u)) ? (max_out - 2u) : avail;
        uint32_t start = g_log_wr - take;
        for (uint32_t i = 0u; i < take; i++)
            out[i] = g_logbuf[(start + i) & 4095u];
        out[take] = 0;
        return take;
    }
    if (s_eq(cmd, "audio status")) {
        uint16_t pl = 0u, pr = 0u;
        audio_dma_get_peaks(&pl, &pr, 0);
        uint32_t mclk_khz = idt_measure_mclk_khz();
        p = out_str(out, p, max_out, "rate="); p = out_dec(out, p, max_out, g_cur_rate_hz);
        p = out_str(out, p, max_out, " mclk_khz="); p = out_dec(out, p, max_out, mclk_khz);
        p = out_str(out, p, max_out, " wm_ok="); p = out_dec(out, p, max_out, (uint32_t)g_wm_ok);
        p = out_str(out, p, max_out, "\nframes="); p = out_dec(out, p, max_out, REG_AUD_FRAMES);
        p = out_str(out, p, max_out, " underruns="); p = out_dec(out, p, max_out, REG_AUD_UNDERRUNS);
        p = out_str(out, p, max_out, " peak_l="); p = out_dec(out, p, max_out, pl);
        p = out_str(out, p, max_out, " peak_r="); p = out_dec(out, p, max_out, pr);
        p = out_str(out, p, max_out, " slips=0x"); p = out_hex(out, p, max_out, REG_AUD_SLIP_COUNT);
        p = out_str(out, p, max_out, "\ncpu_x10 wav="); p = out_dec(out, p, max_out, g_bench_wav_x10);
        p = out_str(out, p, max_out, " flac="); p = out_dec(out, p, max_out, g_bench_flac_x10);
        p = out_str(out, p, max_out, " mp3="); p = out_dec(out, p, max_out, g_bench_mp3_x10);
        p = out_str(out, p, max_out, "\n");
        return p;
    }
    if (s_eq(cmd, "audio rate 44100")) {
        start_periodic_tone(44100u);
        p = out_str(out, p, max_out, "RATE 44100 mclk_khz=");
        p = out_dec(out, p, max_out, idt_measure_mclk_khz());
        return out_str(out, p, max_out, "\n");
    }
    if (s_eq(cmd, "audio rate 48000")) {
        start_periodic_tone(48000u);
        p = out_str(out, p, max_out, "RATE 48000 mclk_khz=");
        p = out_dec(out, p, max_out, idt_measure_mclk_khz());
        return out_str(out, p, max_out, "\n");
    }
    if (s_starts(cmd, "audio play ")) {
        uint32_t fr = play_clip(cmd + 11);
        if (fr == 0u)
            return out_str(out, 0u, max_out, "PLAY ERR\n");
        p = out_str(out, p, max_out, "PLAY OK frames=");
        p = out_dec(out, p, max_out, fr);
        p = out_str(out, p, max_out, " rate=");
        p = out_dec(out, p, max_out, g_cur_rate_hz);
        return out_str(out, p, max_out, "\n");
    }
    if (s_starts(cmd, "audio vol ")) {
        int v = 0;
        if (parse_int(cmd + 10, &v) < 0 || v < 0 || v > 100)
            return out_str(out, 0u, max_out, "VOL ERR\n");
        (void)wm8750_set_volume((uint8_t)v);
        return out_str(out, 0u, max_out, "VOL OK\n");
    }
    if (s_starts(cmd, "audio mute ")) {
        int m = 0;
        if (parse_int(cmd + 11, &m) < 0)
            return out_str(out, 0u, max_out, "MUTE ERR\n");
        (void)wm8750_set_mute(m != 0);
        return out_str(out, 0u, max_out, "MUTE OK\n");
    }
    if (s_starts(cmd, "audio eq ")) {
        const char *q = cmd + 9;
        int b = 0, t = 0;
        if (parse_int(q, &b) < 0)
            return out_str(out, 0u, max_out, "EQ ERR\n");
        while (*q == ' ') q++;
        if (*q == '-' || *q == '+') q++;
        while (*q >= '0' && *q <= '9') q++;
        if (parse_int(q, &t) < 0)
            return out_str(out, 0u, max_out, "EQ ERR\n");
        (void)wm8750_set_eq((int8_t)b, (int8_t)t);
        return out_str(out, 0u, max_out, "EQ OK\n");
    }
    if (s_starts(cmd, "audio slip ")) {
        int d = 0;
        if (parse_int(cmd + 11, &d) < 0 || (d != 1 && d != -1))
            return out_str(out, 0u, max_out, "SLIP ERR\n");
        (void)audio_dma_slip((int8_t)d);
        return out_str(out, 0u, max_out, "SLIP OK\n");
    }
    if (s_eq(cmd, "reboot")) {
        REG_SOFT_RESET = 0x52535401u;
        return 0u;
    }
    return out_str(out, 0u, max_out, "ERR unknown cmd\n");
}

static void net_poll(void)
{
    if (g_ip == 0u || (REG_ETH_STATUS & ETH_STAT_RX_AVAIL) == 0u)
        return;

    uint32_t len = REG_ETH_RX_LEN & 0x7FFu;
    if (len < 14u || len > 1536u) {
        REG_ETH_RX_POP = 1u;
        return;
    }
    uint8_t *rx = (uint8_t *)NETBOOT_SCRATCH_RX;
    volatile uint32_t *src = ETH_BUF_PTR;
    for (uint32_t i = 0u; i < ((len + 3u) >> 2); i++)
        wr32le(rx + i * 4u, src[i]);
    REG_ETH_RX_POP = 1u;

    uint16_t etype = rd16be(rx + 12);
    uint8_t *tx = (uint8_t *)NETBOOT_SCRATCH_TX;
    if (etype == 0x0806u && len >= 42u && rd16be(rx + 20) == 1u && rd32be(rx + 38) == g_ip) {
        mem_cpy(tx + 0, rx + 6, 6u); mem_cpy(tx + 6, g_mac, 6u); wr16be(tx + 12, 0x0806u);
        wr16be(tx + 14, 1u); wr16be(tx + 16, 0x0800u); tx[18] = 6u; tx[19] = 4u; wr16be(tx + 20, 2u);
        mem_cpy(tx + 22, g_mac, 6u); wr32be(tx + 28, g_ip);
        mem_cpy(tx + 32, rx + 22, 6u); wr32be(tx + 38, rd32be(rx + 28));
        net_tx(tx, 42u);
        return;
    }
    if (etype != 0x0800u || (rx[14] & 0xF0u) != 0x40u)
        return;
    uint32_t ihl = (uint32_t)(rx[14] & 0x0Fu) * 4u;
    if (ihl < 20u || (14u + ihl) > len)
        return;
    uint32_t src_ip = rd32be(rx + 26), dst_ip = rd32be(rx + 30);
    if (rx[23] == 1u && dst_ip == g_ip && (14u + ihl + 8u) <= len) {
        uint32_t icmp_len = rd16be(rx + 16) - ihl;
        if (rx[14u + ihl] == 8u && (14u + ihl + icmp_len) <= len) {
            mem_cpy(tx, rx, 14u + ihl + icmp_len);
            mem_cpy(tx + 0, rx + 6, 6u); mem_cpy(tx + 6, g_mac, 6u);
            wr32be(tx + 26, g_ip); wr32be(tx + 30, src_ip);
            wr16be(tx + 24, 0u); wr16be(tx + 24, ip_csum(tx + 14, ihl));
            tx[14u + ihl] = 0u;
            wr16be(tx + 14u + ihl + 2u, 0u);
            wr16be(tx + 14u + ihl + 2u, ip_csum(tx + 14u + ihl, icmp_len));
            net_tx(tx, 14u + ihl + icmp_len);
        }
        return;
    }
    if (rx[23] != 17u || ihl != 20u || len < 58u)
        return;
    uint16_t sport = rd16be(rx + 34), dport = rd16be(rx + 36);
    uint16_t ulen  = rd16be(rx + 38);
    if (dport != 5054u || ulen < 24u || (34u + ulen) > len)
        return;
    if (dst_ip != g_ip && dst_ip != 0xFFFFFFFFu)
        return;
    const uint8_t *req = rx + 42;
    if (req[0] != 'P' || req[1] != 'T')
        return;

    uint8_t cmd = req[2];
    uint32_t seq = rd32le(req + 4), arg0 = rd32le(req + 8), arg1 = rd32le(req + 12);
    uint8_t *rsp = tx + 42;
    rsp[0] = 'p'; rsp[1] = 't'; rsp[2] = cmd; rsp[3] = 0u;
    wr32le(rsp + 4, seq); wr32le(rsp + 8, arg0); wr32le(rsp + 12, arg1);
    uint32_t tpay = 0u;

    if (cmd == 0x01u) {
        mem_cpy(rsp + 16, g_mac, 6u);
        rsp[22] = (uint8_t)(REG_LPDDR_CAL & 7u);
        rsp[23] = (uint8_t)((REG_ETH_STATUS >> 3) & 1u);
        wr32le(rsp + 24, g_ip); wr32le(rsp + 28, g_mask); wr32le(rsp + 32, g_gw);
        wr32le(rsp + 36, REG_TIME_US_LO);
        wr32le(rsp + 40, REG_ETH_RX_COUNT); wr32le(rsp + 44, REG_ETH_TX_COUNT);
        wr32le(rsp + 8, 32u); wr32le(rsp + 12, 1u);
        tpay = 32u;
    } else if (cmd == 0x02u) {
        uint32_t cnt = (arg1 == 0u) ? 1u : (arg1 > 128u ? 128u : arg1);
        for (uint32_t i = 0u; i < cnt; i++)
            wr32le(rsp + 16 + i * 4u, REG32((arg0 & ~3u) + i * 4u));
        tpay = cnt * 4u;
    } else if (cmd == 0x03u) {
        REG32(arg0 & ~3u) = arg1;
    } else if (cmd == 0x20u) {
        uint32_t rlen = (uint32_t)ulen - 24u;
        char cbuf[128];
        uint32_t cl = (arg0 < rlen) ? arg0 : rlen;
        if (cl >= sizeof(cbuf)) cl = sizeof(cbuf) - 1u;
        mem_cpy((uint8_t *)cbuf, req + 16, cl);
        cbuf[cl] = 0;
        while (cl > 0u && (cbuf[cl - 1u] == '\n' || cbuf[cl - 1u] == '\r'))
            cbuf[--cl] = 0;
        tpay = run_console_cmd(cbuf, (char *)(rsp + 16), 1024u);
    } else {
        rsp[3] = 2u;
    }

    mem_cpy(tx + 0, rx + 6, 6u); mem_cpy(tx + 6, g_mac, 6u); wr16be(tx + 12, 0x0800u);
    uint8_t *ip = tx + 14;
    ip[0] = 0x45u; ip[1] = 0u; wr16be(ip + 2, (uint16_t)(28u + 16u + tpay));
    wr16be(ip + 4, 0u); wr16be(ip + 6, 0x4000u); ip[8] = 64u; ip[9] = 17u; wr16be(ip + 10, 0u);
    wr32be(ip + 12, g_ip); wr32be(ip + 16, src_ip);
    wr16be(ip + 10, ip_csum(ip, 20u));
    wr16be(tx + 34, 5054u); wr16be(tx + 36, sport);
    wr16be(tx + 38, (uint16_t)(8u + 16u + tpay)); wr16be(tx + 40, 0u);
    net_tx(tx, 42u + 16u + tpay);
}
#endif

void app_trap_handler(void)
{
    app_log("AUDIO_APP TRAP\n");
    uart_flush();
    for (;;) {
        REG_GPIO_OUT = GPIO_BASE_RST_MASK | LED_RED_BIT;
    }
}

void app_main(void)
{
    __asm__ volatile("csrw 0x320, zero");

#ifndef SIM_M3_SELFTEST
    const boot_info_t *bi = (const boot_info_t *)BOOT_INFO_UNCACHED;
    if (bi->magic == BOOT_INFO_MAGIC && bi->version == BOOT_INFO_VERSION && bi->ip_addr != 0u) {
        for (int i = 0; i < 6; i++) g_mac[i] = bi->mac[i];
        g_ip   = bi->ip_addr;
        g_mask = bi->netmask;
        g_gw   = bi->gateway;
    }
#endif

    app_log("PANOTUNE M3 AUDIO START\n");

#ifdef SIM_M3_SELFTEST
    int ok = 1;
    if (idt_set_rate_family(0) != 0 || idt_wait_lock(12288u, 250u) != 0)
        ok = 0;
    if (wm8750_init(48000u, 0) != 0 ||
        wm8750_set_volume(80u) != 0 ||
        wm8750_set_eq(3, -2) != 0 ||
        wm8750_set_route(WM8750_ROUTE_HEADPHONE) != 0 ||
        wm8750_set_route(WM8750_ROUTE_BOTH) != 0)
        ok = 0;

    uint32_t wav_frames = 0u;
    if (run_codec_benchmarks(&wav_frames) != 0)
        ok = 0;
    if (g_bench_wav_x10 >= 750u || g_bench_flac_x10 >= 750u || g_bench_mp3_x10 >= 750u)
        ok = 0;

    wav_dec_t wd;
    if (wav_init(&wd, g_clip_wav, (uint32_t)sizeof(g_clip_wav)) != 0 ||
        wav_decode_16b(&wd, g_pcm_tmp, 1024u) != 1024u)
        ok = 0;
    copy_pcm_to_dma_uncached(g_pcm_tmp, 1024u);

    if (audio_dma_start(AUD_DMA_PHYS_ADDR, 1024u * 4u, 48000u, 0) != 0)
        ok = 0;

    uint32_t t0 = REG_TIME_US_LO;
    while (audio_dma_frames_played() < 120u && (REG_TIME_US_LO - t0) < 20000u) {
    }
    if (audio_dma_slip(1) != 0 || audio_dma_slip(-1) != 0)
        ok = 0;

    while (audio_dma_frames_played() < 260u && (REG_TIME_US_LO - t0) < 40000u) {
    }

    uint16_t pl = 0u, pr = 0u;
    audio_dma_get_peaks(&pl, &pr, 0);
    log_u32("DMA frames=", audio_dma_frames_played(), " ");
    log_u32("peak_l=", pl, " ");
    log_u32("peak_r=", pr, " ");
    log_u32("underruns=", REG_AUD_UNDERRUNS, "\n");

    if (pl <= 1000u || pr <= 1000u || REG_AUD_UNDERRUNS != 0u || REG_AUD_SLIP_COUNT != 0x00010001u)
        ok = 0;

    if (ok)
        app_log("PANOTUNE M3 AUDIO APP PASS\n");
    else
        app_log("PANOTUNE M3 AUDIO APP FAIL\n");
    uart_flush();
    for (;;) {
        REG_GPIO_OUT = GPIO_BASE_RST_MASK | (ok ? LED_GREEN_BIT : LED_RED_BIT);
    }
#else
    (void)run_codec_benchmarks(NULL);
    (void)idt_set_rate_family(0);
    (void)idt_wait_lock(12288u, 300u);
    g_wm_ok = (wm8750_init(48000u, 0) == 0);
    if (g_wm_ok) {
        (void)wm8750_set_route(WM8750_ROUTE_BOTH);
        (void)wm8750_set_volume(85u);
        (void)wm8750_set_mute(0);
    }
    start_periodic_tone(48000u);
    log_u32("LIVE AUDIO READY wm_ok=", (uint32_t)g_wm_ok, "\n");
    uart_flush();
    for (;;) {
        net_poll();
        uint32_t now = REG_TIME_US_LO;
        REG_GPIO_OUT = GPIO_BASE_RST_MASK | (((now >> 19) & 1u) ? LED_GREEN_BIT : LED_BLUE_BIT);
    }
#endif
}
