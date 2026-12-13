// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Audio I2S TX + LPDDR DMA + Slip + Peak VU Driver

#include "audio_dma.h"
#include "panotune_regs.h"

static int g_hw_mono = 0;
static int g_adc_en  = 0;

int audio_dma_start(uint32_t lpddr_addr, uint32_t len_bytes, uint32_t rate_hz, int is_24bit)
{
    if ((lpddr_addr & 0x0Fu) != 0u || (len_bytes & 0x0Fu) != 0u || len_bytes < 32u)
        return -1;

    REG_AUD_CTRL     = AUD_CTRL_FIFO_CLR | (g_adc_en ? AUD_CTRL_ADC_EN : 0u);
    REG_AUD_DMA_BASE = lpddr_addr;
    REG_AUD_DMA_LEN  = len_bytes;

    uint32_t ctrl = AUD_CTRL_TX_EN | AUD_CTRL_DMA_EN;
    if (is_24bit)
        ctrl |= AUD_CTRL_FMT_24B;
    if (rate_hz >= 80000u)
        ctrl |= AUD_CTRL_RATE_2X;
    if (g_hw_mono)
        ctrl |= AUD_CTRL_MONO_EN;
    if (g_adc_en)
        ctrl |= AUD_CTRL_ADC_EN;
    REG_AUD_CTRL = ctrl;
    return 0;
}

void audio_dma_stop(void)
{
    REG_AUD_CTRL = AUD_CTRL_FIFO_CLR | (g_adc_en ? AUD_CTRL_ADC_EN : 0u);
}

void audio_dma_set_adc_en(int en)
{
    g_adc_en = en ? 1 : 0;
    uint32_t ctrl = REG_AUD_CTRL & ~AUD_CTRL_FIFO_CLR;
    if (g_adc_en)
        ctrl |= AUD_CTRL_ADC_EN;
    else
        ctrl &= ~AUD_CTRL_ADC_EN;
    REG_AUD_CTRL = ctrl;
}

void audio_dma_get_adc_lr(int16_t *l_out, int16_t *r_out)
{
    uint32_t v = REG_AUD_ADC_LR;
    if (l_out) *l_out = (int16_t)(v & 0xFFFFu);
    if (r_out) *r_out = (int16_t)(v >> 16);
}

uint32_t audio_dma_adc_frames(void)
{
    return REG_AUD_ADC_CNT;
}

void audio_dma_set_hw_mono(int en)
{
    g_hw_mono = en ? 1 : 0;
    uint32_t ctrl = REG_AUD_CTRL & ~AUD_CTRL_FIFO_CLR;
    if (g_hw_mono)
        ctrl |= AUD_CTRL_MONO_EN;
    else
        ctrl &= ~AUD_CTRL_MONO_EN;
    REG_AUD_CTRL = ctrl;
}

int audio_dma_get_hw_mono(void)
{
    return g_hw_mono;
}

uint32_t audio_dma_get_rd_off(void)
{
    return REG_AUD_DMA_RD_OFF;
}

int audio_dma_slip(int8_t dir)
{
    if (dir == 0)
        return 0;
    uint32_t t0 = REG_TIME_US_LO;
    while (REG_AUD_SLIP_CTRL & 1u) {
        if ((REG_TIME_US_LO - t0) > 10000u)
            return -1;
    }
    REG_AUD_SLIP_CTRL = (dir > 0) ? AUD_SLIP_REQ_DUP : AUD_SLIP_REQ_DROP;
    return 0;
}

void audio_dma_get_peaks_ex(uint16_t *l_peak, uint16_t *r_peak,
                            uint16_t *bass_l, uint16_t *bass_r,
                            uint16_t *treb_l, uint16_t *treb_r, int clear)
{
    uint32_t v = REG_AUD_PEAK_LR;
    uint32_t vb = REG_AUD_PEAK_BASS_LR;
    uint32_t vt = REG_AUD_PEAK_TREB_LR;
    if (l_peak) *l_peak = (uint16_t)(v & 0xFFFFu);
    if (r_peak) *r_peak = (uint16_t)(v >> 16);
    if (bass_l) *bass_l = (uint16_t)(vb & 0xFFFFu);
    if (bass_r) *bass_r = (uint16_t)(vb >> 16);
    if (treb_l) *treb_l = (uint16_t)(vt & 0xFFFFu);
    if (treb_r) *treb_r = (uint16_t)(vt >> 16);
    if (clear) {
        REG_AUD_PEAK_LR      = 1u;
        REG_AUD_PEAK_BASS_LR = 1u;
        REG_AUD_PEAK_TREB_LR = 1u;
    }
}

void audio_dma_get_peaks(uint16_t *l_peak, uint16_t *r_peak, int clear)
{
    audio_dma_get_peaks_ex(l_peak, r_peak, 0, 0, 0, 0, clear);
}

uint32_t audio_dma_frames_played(void)
{
    return REG_AUD_FRAMES;
}

uint32_t audio_dma_fifo_level(void)
{
    return REG_AUD_STATUS & 0x7FFu;
}
