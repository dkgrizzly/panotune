// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit + Sanitizer Tests for M12b Loadable MP3 Codec Plugin (mp3.pmod)

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pmod_loader.h"
#include "codec_mp3.h"
#include "test_audio_clips.h"

int  mp3_pmod_init(const pmod_kernel_api_t *api);
void mp3_pmod_exit(void);

static int g_log_cpu_seen = 0;
static int g_test_mono    = 0;

static int m_get_mono(void)
{
    return g_test_mono;
}

static void m_log_puts(const char *s)
{
    if (s && strstr(s, "MP3 CPU=") != 0)
        g_log_cpu_seen = 1;
}

int main(void)
{
    /* Reference decode via direct codec_mp3 APIs across 4x g_clip_mp3 (16 frames) */
    const uint32_t copies = 4u;
    uint32_t raw_len = copies * (uint32_t)sizeof(g_clip_mp3);
    uint8_t *raw_mp3 = (uint8_t *)malloc(raw_len);
    assert(raw_mp3 != 0);
    for (uint32_t i = 0u; i < copies; i++)
        memcpy(raw_mp3 + i * sizeof(g_clip_mp3), g_clip_mp3, sizeof(g_clip_mp3));

    mp3_dec_t ref_dec;
    assert(mp3_init(&ref_dec, raw_mp3, raw_len) == 0);
    assert(ref_dec.sample_rate == 44100u && ref_dec.channels == 2u);

    uint32_t *ref_lr = (uint32_t *)malloc(32u * 1024u * sizeof(uint32_t));
    uint32_t *out_lr = (uint32_t *)malloc(32u * 1024u * sizeof(uint32_t));
    assert(ref_lr != 0 && out_lr != 0);

    uint32_t ref_n = 0u;
    while (ref_dec.pos < ref_dec.len && ref_n + MP3_MAX_SAMPLES_PER_FRAME <= 32u * 1024u) {
        int n = mp3_decode_frame(&ref_dec, ref_lr + ref_n);
        if (n <= 0)
            break;
        ref_n += (uint32_t)n;
    }
    assert(ref_n == 16u * 1152u);

    /* 1. Initialize mp3.pmod via kernel API & check registration/exts/fourccs/probe */
    pmod_mgr_t mgr;
    pmod_mgr_init(&mgr, m_log_puts);
    mgr.api.stream_get_mono_mode = m_get_mono;
    assert(mp3_pmod_init(&mgr.api) == 0);

    const pmod_codec_ops_t *ops = pmod_codec_find_by_fourcc(&mgr, "mp3");
    assert(ops != 0 && strcmp(ops->name, "MP3") == 0);
    assert(pmod_has_codec(&mgr, "MP3") == 1);
    assert(pmod_has_codec(&mgr, "mp3") == 1);
    assert(pmod_has_codec(&mgr, "mpeg") == 1);
    assert(pmod_codec_find_by_ext(&mgr, "track.mp3") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "SONG.MPEG") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "clip.mp2") == ops);
    assert(pmod_codec_probe(&mgr, g_clip_mp3, (uint32_t)sizeof(g_clip_mp3), 0) == ops);

    static const uint8_t bad_flac[16] = { 'f','L','a','C', 0,0,0,34 };
    static const uint8_t bad_ogg[16]  = { 'O','g','g','S', 0,2,0,0 };
    static const uint8_t bad_riff[16] = { 'R','I','F','F', 0,0,0,0 };
    assert(pmod_codec_probe(&mgr, bad_flac, sizeof(bad_flac), 0) == 0);
    assert(pmod_codec_probe(&mgr, bad_ogg, sizeof(bad_ogg), 0) == 0);
    assert(pmod_codec_probe(&mgr, bad_riff, sizeof(bad_riff), 0) == 0);

    /* 2. Prepend 300 KB ID3v2.3 tag and feed via 2048 B chunks into 16 KB window */
    const uint32_t id3_sz = 300u * 1024u;
    uint32_t big_len = 10u + id3_sz + raw_len;
    uint8_t *big_mp3 = (uint8_t *)malloc(big_len);
    assert(big_mp3 != 0);
    big_mp3[0] = 'I'; big_mp3[1] = 'D'; big_mp3[2] = '3';
    big_mp3[3] = 3u;  big_mp3[4] = 0u;  big_mp3[5] = 0u;
    big_mp3[6] = (uint8_t)((id3_sz >> 21) & 0x7Fu);
    big_mp3[7] = (uint8_t)((id3_sz >> 14) & 0x7Fu);
    big_mp3[8] = (uint8_t)((id3_sz >> 7)  & 0x7Fu);
    big_mp3[9] = (uint8_t)(id3_sz & 0x7Fu);
    memset(big_mp3 + 10u, 0x33, id3_sz);
    memcpy(big_mp3 + 10u + id3_sz, raw_mp3, raw_len);

    assert(pmod_codec_probe(&mgr, big_mp3, 1536u, 0) == ops);

    assert(ops->init(0u, 0u, 0u) == 0);
    g_log_cpu_seen = 0;

    uint32_t out_n = 0u, feed_pos = 0u, win_fill = 0u;
    uint8_t win[16384];
    for (int guard = 0; guard < 1000; guard++) {
        while (win_fill < sizeof(win) && feed_pos < big_len) {
            uint32_t chunk = big_len - feed_pos;
            if (chunk > 2048u) chunk = 2048u;
            if (chunk > sizeof(win) - win_fill) chunk = (uint32_t)(sizeof(win) - win_fill);
            memcpy(win + win_fill, big_mp3 + feed_pos, chunk);
            win_fill += chunk;
            feed_pos += chunk;
        }
        int eos = (feed_pos >= big_len) ? 1 : 0;
        pmod_codec_info_t info;
        memset(&info, 0, sizeof(info));
        static uint32_t tmp[4096];
        int n = ops->decode(win, win_fill, eos, tmp, 4096u, &info);
        assert(n >= 0);
        if (n > 0) {
            assert(info.sample_rate == 44100u && info.channels == 2u && info.bits == 16u);
            assert(out_n + (uint32_t)n <= 32u * 1024u);
            memcpy(out_lr + out_n, tmp, (uint32_t)n * sizeof(uint32_t));
            out_n += (uint32_t)n;
        }
        assert(info.consumed <= win_fill);
        if (info.consumed > 0u) {
            uint32_t rem = win_fill - info.consumed;
            if (rem > 0u)
                memmove(win, win + info.consumed, rem);
            win_fill = rem;
        }
        if (info.is_eof || (eos && win_fill == 0u && n == 0))
            break;
    }

    assert(out_n == ref_n);
    assert(memcmp(out_lr, ref_lr, ref_n * sizeof(uint32_t)) == 0);
    assert(g_log_cpu_seen == 1);

    /* 3. Verify internal-speaker mono fast-path (L == R + mono->stereo mid-stream transition) */
    assert(ops->init(0u, 0u, 0u) == 0);
    g_test_mono = 1;
    out_n = 0u; feed_pos = 0u; win_fill = 0u;
    for (int guard = 0; guard < 1000; guard++) {
        while (win_fill < sizeof(win) && feed_pos < raw_len) {
            uint32_t chunk = raw_len - feed_pos;
            if (chunk > 2048u) chunk = 2048u;
            if (chunk > sizeof(win) - win_fill) chunk = (uint32_t)(sizeof(win) - win_fill);
            memcpy(win + win_fill, raw_mp3 + feed_pos, chunk);
            win_fill += chunk;
            feed_pos += chunk;
        }
        int eos = (feed_pos >= raw_len) ? 1 : 0;
        pmod_codec_info_t info;
        memset(&info, 0, sizeof(info));
        static uint32_t tmp_m[4096];
        /* Toggle back to stereo halfway through to cover ch1 state clear */
        if (out_n >= ref_n / 2u) g_test_mono = 0;
        int n = ops->decode(win, win_fill, eos, tmp_m, 4096u, &info);
        assert(n >= 0);
        if (n > 0) {
            if (g_test_mono == 1) {
                assert(info.is_mono_out == 1u);
                for (int fi = 0; fi < n; fi++) {
                    int16_t l = (int16_t)(tmp_m[fi] & 0xFFFFu);
                    int16_t r = (int16_t)(tmp_m[fi] >> 16);
                    assert(l == r);
                }
            }
            out_n += (uint32_t)n;
        }
        if (info.consumed > 0u) {
            uint32_t rem = win_fill - info.consumed;
            if (rem > 0u) memmove(win, win + info.consumed, rem);
            win_fill = rem;
        }
        if (info.is_eof || (eos && win_fill == 0u && n == 0)) break;
    }
    assert(out_n == ref_n);
    g_test_mono = 0;

    mp3_pmod_exit();
    free(big_mp3);
    free(ref_lr);
    free(out_lr);
    free(raw_mp3);
    printf("ALL HOST M12b MP3.PMOD TESTS PASSED (frames=%u)\n", out_n);
    return 0;
}
