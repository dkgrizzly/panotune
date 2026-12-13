// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Audio I2S TX + LPDDR DMA + Slip + Peak VU Driver

#ifndef AUDIO_DMA_H
#define AUDIO_DMA_H

#include <stdint.h>

int      audio_dma_start(uint32_t lpddr_addr, uint32_t len_bytes, uint32_t rate_hz, int is_24bit);
void     audio_dma_stop(void);
void     audio_dma_set_hw_mono(int en);
int      audio_dma_get_hw_mono(void);
void     audio_dma_set_adc_en(int en);
void     audio_dma_get_adc_lr(int16_t *l_out, int16_t *r_out);
uint32_t audio_dma_adc_frames(void);
uint32_t audio_dma_get_rd_off(void);
int      audio_dma_slip(int8_t dir);
void     audio_dma_get_peaks(uint16_t *l_peak, uint16_t *r_peak, int clear);
void     audio_dma_get_peaks_ex(uint16_t *l_peak, uint16_t *r_peak,
                                uint16_t *bass_l, uint16_t *bass_r,
                                uint16_t *treb_l, uint16_t *treb_r, int clear);
uint32_t audio_dma_frames_played(void);
uint32_t audio_dma_fifo_level(void);

#endif
