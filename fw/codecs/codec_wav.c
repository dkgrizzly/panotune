// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Fixed-Point RIFF/WAVE PCM Decoder (16/24-bit, Mono/Stereo)

#include "codec_wav.h"

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int wav_init(wav_dec_t *d, const uint8_t *buf, uint32_t len)
{
    if (!d || !buf || len < 44u)
        return -1;
    if (rd32le(buf + 0) != 0x46464952u || rd32le(buf + 8) != 0x45564157u) // "RIFF" / "WAVE"
        return -2;

    uint16_t fmt_tag = 0u, ch = 0u, bps = 0u;
    uint32_t sr = 0u;
    int got_fmt = 0, got_data = 0;

    uint32_t pos = 12u;
    while ((pos + 8u) <= len) {
        uint32_t cid  = rd32le(buf + pos);
        uint32_t csz  = rd32le(buf + pos + 4u);
        uint32_t body = pos + 8u;
        if (body + csz > len) {
            if (cid == 0x61746164u) // Allow truncated "data" chunk size up to buffer end
                csz = len - body;
            else
                break;
        }

        if (cid == 0x20746D66u && csz >= 16u) { // "fmt "
            fmt_tag = rd16le(buf + body + 0u);
            ch      = rd16le(buf + body + 2u);
            sr      = rd32le(buf + body + 4u);
            bps     = rd16le(buf + body + 14u);
            if (fmt_tag == 0xFFFEu && csz >= 40u) {
                uint16_t valid_bps = rd16le(buf + body + 18u);
                uint16_t sub_pcm   = rd16le(buf + body + 24u);
                if (sub_pcm == 1u) {
                    fmt_tag = 1u;
                    if (valid_bps == 16u || valid_bps == 24u)
                        bps = valid_bps;
                }
            }
            got_fmt = 1;
        } else if (cid == 0x61746164u) { // "data"
            d->data_ptr  = buf + body;
            d->data_size = csz;
            got_data     = 1;
            break;
        }

        uint32_t step = 8u + ((csz + 1u) & ~1u);
        if (step <= 8u && csz > 0u)
            break;
        pos += step;
    }

    if (!got_fmt || !got_data || fmt_tag != 1u || (ch != 1u && ch != 2u) ||
        (bps != 16u && bps != 24u) || sr == 0u)
        return -3;

    d->data_pos        = 0u;
    d->sample_rate     = sr;
    d->channels        = ch;
    d->bits_per_sample = bps;
    uint32_t bpf       = (uint32_t)ch * (uint32_t)(bps >> 3);
    d->total_frames    = d->data_size / bpf;
    return 0;
}

uint32_t wav_decode_16b(wav_dec_t *d, uint32_t *out_lr16, uint32_t max_frames)
{
    if (!d || !out_lr16 || !d->data_ptr)
        return 0u;

    uint32_t bpf = (uint32_t)d->channels * (uint32_t)(d->bits_per_sample >> 3);
    uint32_t avail = (d->data_size - d->data_pos) / bpf;
    uint32_t n = (avail < max_frames) ? avail : max_frames;

    const uint8_t *p = d->data_ptr + d->data_pos;
    if (d->bits_per_sample == 16u) {
        if (d->channels == 2u) {
            for (uint32_t i = 0u; i < n; i++, p += 4u)
                out_lr16[i] = rd32le(p);
        } else {
            for (uint32_t i = 0u; i < n; i++, p += 2u) {
                uint32_t s = (uint32_t)rd16le(p);
                out_lr16[i] = s | (s << 16);
            }
        }
    } else {
        if (d->channels == 2u) {
            for (uint32_t i = 0u; i < n; i++, p += 6u) {
                uint32_t l = (uint32_t)rd16le(p + 1u);
                uint32_t r = (uint32_t)rd16le(p + 4u);
                out_lr16[i] = l | (r << 16);
            }
        } else {
            for (uint32_t i = 0u; i < n; i++, p += 3u) {
                uint32_t s = (uint32_t)rd16le(p + 1u);
                out_lr16[i] = s | (s << 16);
            }
        }
    }
    d->data_pos += n * bpf;
    return n;
}

static uint32_t rd24_to_u24(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

uint32_t wav_decode_24b(wav_dec_t *d, uint32_t *out_lr24, uint32_t max_frames)
{
    if (!d || !out_lr24 || !d->data_ptr)
        return 0u;

    uint32_t bpf = (uint32_t)d->channels * (uint32_t)(d->bits_per_sample >> 3);
    uint32_t avail = (d->data_size - d->data_pos) / bpf;
    uint32_t n = (avail < max_frames) ? avail : max_frames;

    const uint8_t *p = d->data_ptr + d->data_pos;
    if (d->bits_per_sample == 24u) {
        if (d->channels == 2u) {
            for (uint32_t i = 0u; i < n; i++, p += 6u) {
                out_lr24[2u * i]      = rd24_to_u24(p);
                out_lr24[2u * i + 1u] = rd24_to_u24(p + 3u);
            }
        } else {
            for (uint32_t i = 0u; i < n; i++, p += 3u) {
                uint32_t s = rd24_to_u24(p);
                out_lr24[2u * i]      = s;
                out_lr24[2u * i + 1u] = s;
            }
        }
    } else {
        if (d->channels == 2u) {
            for (uint32_t i = 0u; i < n; i++, p += 4u) {
                out_lr24[2u * i]      = ((uint32_t)rd16le(p) << 8) & 0xFFFFFFu;
                out_lr24[2u * i + 1u] = ((uint32_t)rd16le(p + 2u) << 8) & 0xFFFFFFu;
            }
        } else {
            for (uint32_t i = 0u; i < n; i++, p += 2u) {
                uint32_t s = ((uint32_t)rd16le(p) << 8) & 0xFFFFFFu;
                out_lr24[2u * i]      = s;
                out_lr24[2u * i + 1u] = s;
            }
        }
    }
    d->data_pos += n * bpf;
    return n;
}
