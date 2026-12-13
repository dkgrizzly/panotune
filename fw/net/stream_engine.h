// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Shared Streaming Codec + Circular LPDDR I2S DMA Engine

#ifndef STREAM_ENGINE_H
#define STREAM_ENGINE_H

#include <stdint.h>
#include "pmod_loader.h"

typedef enum {
    STREAM_IDLE = 0,
    STREAM_BUFFERING,
    STREAM_PLAYING,
    STREAM_PAUSED,
    STREAM_STANDBY
} stream_state_t;

typedef enum {
    STREAM_CODEC_AUTO = 0,
    STREAM_CODEC_PCM,
    STREAM_CODEC_WAV,
    STREAM_CODEC_FLAC,
    STREAM_CODEC_MP3,
    STREAM_CODEC_DYNAMIC
} stream_codec_t;

void stream_init(void);
void stream_bind_pmod(pmod_mgr_t *mgr);
void stream_on_codec_unload(const pmod_codec_ops_t *ops);
void stream_reset(const char *proto_name, const char *url);
void stream_set_title(const char *title);
void stream_set_artist(const char *artist);
void stream_set_album(const char *album);
void stream_set_eos(void);
void stream_set_hint(stream_codec_t codec, uint32_t sample_rate,
                     uint8_t bits, uint8_t channels, uint8_t big_endian);
void stream_set_hint_name(const char *codec_or_fourcc, uint32_t sample_rate,
                          uint8_t bits, uint8_t channels, uint8_t big_endian);
uint32_t stream_push_bytes(const uint8_t *data, uint32_t len);
uint32_t stream_in_free(void);
uint32_t stream_in_avail(void);
void stream_pump(void);

void stream_pause(int pause_on);
void stream_stop(void);
void stream_set_start_hold(int hold);
void stream_sync_adjust(int32_t delta_frames);
uint32_t stream_get_pipeline_frames(void);
void stream_set_mono_mode(int mono_en);
int  stream_get_mono_mode(void);
int  stream_play_clip(const char *name);

stream_state_t stream_get_state(void);
stream_codec_t stream_get_codec(void);
const char    *stream_codec_name(void);
const char    *stream_state_name(void);
const char    *stream_get_proto(void);
const char    *stream_get_url(void);
const char    *stream_get_title(void);
const char    *stream_get_artist(void);
const char    *stream_get_album(void);
uint32_t       stream_get_rate(void);
uint32_t       stream_get_bytes_in(void);
uint32_t       stream_get_frames_decoded(void);
uint32_t       stream_get_dma_fill(void);
uint32_t       stream_get_dma_size(void);

#endif
