// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Audio I2S TX + LPDDR DMA + Slip + Peak VU Driver

#include "audio_dma.h"
#include "panotune_regs.h"

int audio_dma_start(uint32_t lpddr_addr, uint32_t len_bytes, uint32_t rate_hz, int is_24bit)
{
    if ((lpddr_addr & 0x0Fu) != 0u || (len_bytes & 0x0Fu) != 0u || len_bytes < 32u)
        return -1;

    REG_AUD_CTRL     = AUD_CTRL_FIFO_CLR;
    REG_AUD_DMA_BASE = lpddr_addr;
    REG_AUD_DMA_LEN  = len_bytes;

    uint32_t ctrl = AUD_CTRL_TX_EN | AUD_CTRL_DMA_EN;
    if (is_24bit)
        ctrl |= AUD_CTRL_FMT_24B;
    if (rate_hz >= 80000u)
        ctrl |= AUD_CTRL_RATE_2X;
    REG_AUD_CTRL = ctrl;
    return 0;
}

void audio_dma_stop(void)
{
    REG_AUD_CTRL = AUD_CTRL_FIFO_CLR;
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

void audio_dma_get_peaks(uint16_t *l_peak, uint16_t *r_peak, int clear)
{
    uint32_t v = REG_AUD_PEAK_LR;
    if (l_peak)
        *l_peak = (uint16_t)(v & 0xFFFFu);
    if (r_peak)
        *r_peak = (uint16_t)(v >> 16);
    if (clear)
        REG_AUD_PEAK_LR = 1u;
}

uint32_t audio_dma_frames_played(void)
{
    return REG_AUD_FRAMES;
}
