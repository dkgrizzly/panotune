// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit + Sanitizer Tests for M12a Loadable FLAC Codec Plugin (flac.pmod)

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pmod_loader.h"
#include "codec_flac.h"
#include "test_audio_clips.h"

int  flac_pmod_init(const pmod_kernel_api_t *api);
void flac_pmod_exit(void);

static const pmod_codec_ops_t *g_reg_codec = 0;
static int g_yield_cnt = 0;
static uint8_t g_codec_scratch[256u * 1024u];

static void m_log_puts(const char *s)
{
    (void)s;
}

static uint32_t m_crc32(const void *d, uint32_t len)
{
    (void)d;
    (void)len;
    return 0x12345678u;
}

static void m_net_poll_rx(void)
{
    g_yield_cnt++;
}

static uint32_t find_flac_frames_off(const uint8_t *buf, uint32_t len)
{
    assert(len >= 4u && memcmp(buf, "fLaC", 4u) == 0);
    uint32_t pos = 4u;
    while (pos + 4u <= len) {
        uint8_t hdr = buf[pos];
        uint32_t blen = ((uint32_t)buf[pos + 1u] << 16) |
                        ((uint32_t)buf[pos + 2u] << 8) |
                         (uint32_t)buf[pos + 3u];
        pos += 4u + blen;
        if (hdr & 0x80u)
            return pos;
    }
    return 0u;
}

int main(void)
{
    /* Reference decode via direct codec_flac APIs */
    flac_dec_t ref_dec;
    assert(flac_init(&ref_dec, g_clip_flac, (uint32_t)sizeof(g_clip_flac)) == 0);
    assert(ref_dec.sample_rate == 44100u && ref_dec.channels == 2u && ref_dec.bits_per_sample == 16u);

    uint32_t ref_lr[4096];
    uint32_t ref_n = 0u;
    while (ref_dec.pos < ref_dec.len && ref_n < 4096u) {
        int n = flac_decode_frame_16b(&ref_dec, ref_lr + ref_n, 4096u - ref_n);
        assert(n > 0);
        ref_n += (uint32_t)n;
    }
    assert(ref_n == 2304u);

    /* 1. Initialize flac.pmod through kernel API & verify registration/exts/fourccs/probe */
    pmod_mgr_t mgr;
    pmod_mgr_init(&mgr, m_log_puts);
    pmod_kernel_api_t net_api;
    memset(&net_api, 0, sizeof(net_api));
    net_api.net_poll_rx        = m_net_poll_rx;
    net_api.codec_scratch      = g_codec_scratch;
    net_api.codec_scratch_size = (uint32_t)sizeof(g_codec_scratch);
    pmod_mgr_set_net_api(&mgr, &net_api);

    assert(flac_pmod_init(&mgr.api) == 0);
    const pmod_codec_ops_t *ops = pmod_codec_find_by_fourcc(&mgr, "fLaC");
    assert(ops != 0);
    g_reg_codec = ops;

    assert(strcmp(ops->name, "FLAC") == 0);
    assert(pmod_has_codec(&mgr, "FLAC") == 1);
    assert(pmod_has_codec(&mgr, "flac") == 1);
    assert(pmod_has_codec(&mgr, "fLaC") == 1);
    assert(pmod_has_codec(&mgr, "flc") == 1);
    assert(pmod_codec_find_by_ext(&mgr, "track.flac") == g_reg_codec);
    assert(pmod_codec_find_by_ext(&mgr, "/USB/ALBUM/SONG.FLC") == g_reg_codec);
    assert(pmod_codec_find_by_ext(&mgr, "tune.fla") == g_reg_codec);
    assert(pmod_codec_probe(&mgr, g_clip_flac, 16u, 0) == g_reg_codec);

    char exts[128];
    (void)pmod_codec_list_exts(&mgr, exts, sizeof(exts));
    assert(strstr(exts, "flac") != 0 && strstr(exts, "flc") != 0);

    /* 2. Build stream with 300 KB PICTURE metadata block & decode via 2048 B chunks */
    uint32_t foff = find_flac_frames_off(g_clip_flac, (uint32_t)sizeof(g_clip_flac));
    assert(foff > 42u);
    const uint32_t pic_sz = 300u * 1024u;
    size_t big_cap = 4u + 4u + 34u + 4u + pic_sz + (sizeof(g_clip_flac) - foff);
    uint8_t *big_flac = (uint8_t *)malloc(big_cap);
    assert(big_flac != 0);

    size_t wp = 0u;
    memcpy(big_flac + wp, "fLaC", 4u); wp += 4u;
    /* Copy STREAMINFO from g_clip_flac[4..42], clear LAST bit (0x80) */
    memcpy(big_flac + wp, g_clip_flac + 4u, 38u);
    big_flac[wp] &= 0x7Fu;
    wp += 38u;
    /* Insert LAST=1 PICTURE block (type=6, 300 KB payload) */
    big_flac[wp + 0u] = 0x86u;
    big_flac[wp + 1u] = (uint8_t)((pic_sz >> 16) & 0xFFu);
    big_flac[wp + 2u] = (uint8_t)((pic_sz >> 8) & 0xFFu);
    big_flac[wp + 3u] = (uint8_t)(pic_sz & 0xFFu);
    wp += 4u;
    memset(big_flac + wp, 0x5Au, pic_sz);
    wp += pic_sz;
    memcpy(big_flac + wp, g_clip_flac + foff, sizeof(g_clip_flac) - foff);
    wp += sizeof(g_clip_flac) - foff;

    assert(ops->init(0u, 0u, 0u) == 0);
    g_yield_cnt = 0;

    /* Feed using a sliding 16 KB window to exercise cross-buffer metadata skip & framing */
    uint32_t out_lr[4096];
    uint32_t out_n = 0u;
    uint32_t feed_pos = 0u;
    uint8_t win[16384];
    uint32_t win_fill = 0u;

    for (int guard = 0; guard < 1000; guard++) {
        while (win_fill < sizeof(win) && feed_pos < wp) {
            uint32_t chunk = (uint32_t)(wp - feed_pos);
            if (chunk > 2048u) chunk = 2048u;
            if (chunk > sizeof(win) - win_fill) chunk = (uint32_t)(sizeof(win) - win_fill);
            memcpy(win + win_fill, big_flac + feed_pos, chunk);
            win_fill += chunk;
            feed_pos += chunk;
        }
        int eos = (feed_pos >= wp) ? 1 : 0;
        pmod_codec_info_t info;
        memset(&info, 0, sizeof(info));
        static uint32_t tmp[FLAC_MAX_BLOCKSIZE];
        int n = ops->decode(win, win_fill, eos, tmp, FLAC_MAX_BLOCKSIZE, &info);
        assert(n >= 0);
        if (n > 0) {
            assert(info.sample_rate == 44100u && info.channels == 2u && info.bits == 16u);
            assert(out_n + (uint32_t)n <= 4096u);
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
    assert(g_yield_cnt > 0);
    free(big_flac);

    /* 3. Verify headerless raw FLAC frame decode (init with hints + FF F8 frames) */
    assert(ops->init(44100u, 16u, 2u) == 0);
    uint32_t raw_pos = foff;
    uint32_t raw_n = 0u;
    while (raw_pos < (uint32_t)sizeof(g_clip_flac)) {
        pmod_codec_info_t info;
        memset(&info, 0, sizeof(info));
        static uint32_t tmp[FLAC_MAX_BLOCKSIZE];
        int n = ops->decode(g_clip_flac + raw_pos, (uint32_t)sizeof(g_clip_flac) - raw_pos,
                            1, tmp, FLAC_MAX_BLOCKSIZE, &info);
        assert(n >= 0);
        if (n > 0) {
            assert(raw_n + (uint32_t)n <= 4096u);
            memcpy(out_lr + raw_n, tmp, (uint32_t)n * sizeof(uint32_t));
            raw_n += (uint32_t)n;
        }
        if (info.consumed == 0u || info.is_eof)
            break;
        raw_pos += info.consumed;
    }
    assert(raw_n == ref_n);
    assert(memcmp(out_lr, ref_lr, ref_n * sizeof(uint32_t)) == 0);

    /* 4. Unload cleanly */
    flac_pmod_exit();
    (void)m_crc32;
    printf("ALL HOST M12a FLAC.PMOD TESTS PASSED (frames=%u, yields=%d)\n", out_n, g_yield_cnt);
    return 0;
}
