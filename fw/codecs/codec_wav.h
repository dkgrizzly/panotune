// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Fixed-Point RIFF/WAVE PCM Decoder (16/24-bit, Mono/Stereo)

#ifndef CODEC_WAV_H
#define CODEC_WAV_H

#include <stdint.h>

typedef struct {
    const uint8_t *data_ptr;
    uint32_t       data_size;
    uint32_t       data_pos;
    uint32_t       sample_rate;
    uint16_t       channels;
    uint16_t       bits_per_sample;
    uint32_t       total_frames;
} wav_dec_t;

int      wav_init(wav_dec_t *d, const uint8_t *buf, uint32_t len);
uint32_t wav_decode_16b(wav_dec_t *d, uint32_t *out_lr16, uint32_t max_frames);
uint32_t wav_decode_24b(wav_dec_t *d, uint32_t *out_lr24, uint32_t max_frames);

#endif
