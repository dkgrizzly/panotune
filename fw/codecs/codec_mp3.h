// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Fixed-Point MPEG-1 / MPEG-2 Layer III (MP3) Decoder

#ifndef CODEC_MP3_H
#define CODEC_MP3_H

#include <stdint.h>

#define MP3_MAX_SAMPLES_PER_FRAME 1152u

typedef struct {
    const uint8_t *buf;
    uint32_t       len;
    uint32_t       pos;

    uint32_t       sample_rate;
    uint16_t       bitrate_kbps;
    uint8_t        channels;

    // Bit reservoir state & main_data concatenation buffer
    uint32_t       reserv_len;
    uint32_t       reserv_wr;
    uint8_t        main_buf[2048];

    // Persistent Layer III DSP state pointers/counters (sample buffers in 0-wait .scratch SRAM)
    uint32_t       qmf_off[2];              // FIFO write pointer (mod 512)
    uint8_t        prev_active_sb[2];       // High-water active subbands for overlap skipping
    uint8_t        mono_downmix;
    uint8_t        ch1_dirty;
} mp3_dec_t;

int mp3_init(mp3_dec_t *d, const uint8_t *buf, uint32_t len);
int mp3_decode_frame(mp3_dec_t *d, uint32_t *out_lr16);

#endif
