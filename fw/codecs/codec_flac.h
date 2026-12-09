// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Fixed-Point RFC 9639 FLAC Decoder (16/24-bit, Mono/Stereo)

#ifndef CODEC_FLAC_H
#define CODEC_FLAC_H

#include <stdint.h>

#define FLAC_MAX_BLOCKSIZE 8192u

typedef struct {
    const uint8_t *buf;
    uint32_t       len;
    uint32_t       pos;

    uint32_t       sample_rate;
    uint8_t        channels;
    uint8_t        bits_per_sample;
    uint32_t       min_blocksize;
    uint32_t       max_blocksize;
    uint64_t       total_samples;

    // Decoded subframe workspace (ch 0 padded by 64 words to avoid 4 KB D-cache set aliasing)
    int32_t        ch0[FLAC_MAX_BLOCKSIZE + 64u];
    int32_t        ch1[FLAC_MAX_BLOCKSIZE];
    uint8_t        mono_downmix;
} flac_dec_t;

typedef void (*flac_yield_cb_t)(void);
void flac_set_yield_cb(flac_yield_cb_t cb);

int  flac_init(flac_dec_t *d, const uint8_t *buf, uint32_t len);
int  flac_decode_frame(flac_dec_t *d, int32_t *out_l, int32_t *out_r, uint32_t max_frames);
int  flac_decode_frame_16b(flac_dec_t *d, uint32_t *out_lr16, uint32_t max_frames);
void flac_pack_16b(const int32_t *l, const int32_t *r, uint32_t n, uint8_t bps, uint32_t *out_lr16);
void flac_pack_24b(const int32_t *l, const int32_t *r, uint32_t n, uint8_t bps, uint32_t *out_lr24);

#endif
