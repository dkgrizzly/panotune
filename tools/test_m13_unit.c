// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit + Sanitizer Tests for M13 Loadable Fixed-Point Ogg Vorbis Codec Plugin (vorbis.pmod)

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pmod_loader.h"
#include "test_vorbis_clips.h"

int  vorbis_pmod_init(const pmod_kernel_api_t *api);
void vorbis_pmod_exit(void);

static int g_log_cpu_seen = 0;
static int g_test_mono    = 0;

static int m_get_mono(void)
{
    return g_test_mono;
}

static void m_log_puts(const char *s)
{
    if (s && strstr(s, "VORBIS CPU=") != 0)
        g_log_cpu_seen = 1;
}

static uint32_t m_ogg_crc32(const uint8_t *buf, uint32_t len)
{
    uint32_t crc = 0u;
    for (uint32_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)buf[i] << 24;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
    }
    return crc;
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Rebuild Ogg Vorbis replacing packet 1 (\x03vorbis) with a >300 KB comment packet while keeping packet 2 (\x05vorbis). */
static uint8_t *make_300k_tags_vorbis(const uint8_t *src, uint32_t src_len, uint32_t *out_len)
{
    assert(src_len > 128u && memcmp(src, "OggS", 4) == 0);
    uint32_t p0_len = 27u + src[26];
    for (uint32_t s = 0u; s < src[26]; s++) p0_len += src[27u + s];

    /* Page 1+ hold packets 1 (\x03vorbis) and 2 (\x05vorbis). Extract original packets from page 1..until audio page! */
    uint32_t off = p0_len;
    assert(off + 27u <= src_len && memcmp(src + off, "OggS", 4) == 0);
    uint32_t serial = (uint32_t)src[off + 14] | ((uint32_t)src[off + 15] << 8) |
                      ((uint32_t)src[off + 16] << 16) | ((uint32_t)src[off + 17] << 24);

    /* Collect raw setup packet (\x05vorbis) by scanning segments starting from page 1 */
    uint8_t *setup_pkt = (uint8_t *)malloc(64u * 1024u);
    assert(setup_pkt != 0);
    uint32_t setup_len = 0u;
    int pkt_idx = 1; /* 1=comment, 2=setup */
    uint8_t *cur_pkt = (uint8_t *)malloc(64u * 1024u);
    assert(cur_pkt != 0);
    uint32_t cur_len = 0u;
    uint32_t audio_off = 0u;

    while (off + 27u <= src_len && memcmp(src + off, "OggS", 4) == 0) {
        uint32_t nseg = src[off + 26];
        uint32_t body = off + 27u + nseg;
        uint32_t pg_tot = 27u + nseg;
        for (uint32_t s = 0u; s < nseg; s++) pg_tot += src[off + 27u + s];
        for (uint32_t s = 0u; s < nseg; s++) {
            uint32_t sl = src[off + 27u + s];
            memcpy(cur_pkt + cur_len, src + body, sl);
            cur_len += sl;
            body += sl;
            if (sl < 255u) {
                if (pkt_idx == 2) {
                    memcpy(setup_pkt, cur_pkt, cur_len);
                    setup_len = cur_len;
                }
                pkt_idx++;
                cur_len = 0u;
            }
        }
        off += pg_tot;
        if (pkt_idx >= 3) {
            audio_off = off;
            break;
        }
    }
    free(cur_pkt);
    assert(setup_len >= 16u && memcmp(setup_pkt, "\x05vorbis", 7u) == 0);
    assert(audio_off > 0u && audio_off < src_len);

    const char *vstr   = "PanoTuneTest";
    const char *c0_str = "ARTIST=PanoArt";
    const char *c1_str = "TITLE=Vorbis300k";
    uint32_t art_val_len = 300u * 1024u;
    uint32_t c2_len = 23u + art_val_len;
    uint32_t tag_pkt_len = 7u + 4u + (uint32_t)strlen(vstr) + 4u +
                           (4u + (uint32_t)strlen(c0_str)) +
                           (4u + (uint32_t)strlen(c1_str)) +
                           (4u + c2_len) + 1u;
    uint8_t *tag_pkt = (uint8_t *)malloc(tag_pkt_len);
    assert(tag_pkt != 0);
    uint32_t o = 0u;
    memcpy(tag_pkt + o, "\x03vorbis", 7u); o += 7u;
    wr32le(tag_pkt + o, (uint32_t)strlen(vstr)); o += 4u;
    memcpy(tag_pkt + o, vstr, strlen(vstr)); o += (uint32_t)strlen(vstr);
    wr32le(tag_pkt + o, 3u); o += 4u;
    wr32le(tag_pkt + o, (uint32_t)strlen(c0_str)); o += 4u;
    memcpy(tag_pkt + o, c0_str, strlen(c0_str)); o += (uint32_t)strlen(c0_str);
    wr32le(tag_pkt + o, (uint32_t)strlen(c1_str)); o += 4u;
    memcpy(tag_pkt + o, c1_str, strlen(c1_str)); o += (uint32_t)strlen(c1_str);
    wr32le(tag_pkt + o, c2_len); o += 4u;
    memcpy(tag_pkt + o, "METADATA_BLOCK_PICTURE=", 23u); o += 23u;
    memset(tag_pkt + o, 'A', art_val_len); o += art_val_len;
    tag_pkt[o++] = 1u; /* framing bit */
    assert(o == tag_pkt_len);

    uint32_t max_out = p0_len + tag_pkt_len + setup_len + 16384u + (src_len - audio_off);
    uint8_t *out = (uint8_t *)malloc(max_out);
    assert(out != 0);
    uint32_t wo = 0u;
    memcpy(out + wo, src, p0_len); wo += p0_len;

    uint32_t seq = 1u;
    const uint8_t *pkts[2] = { tag_pkt, setup_pkt };
    uint32_t plens[2]      = { tag_pkt_len, setup_len };
    for (int pi = 0; pi < 2; pi++) {
        uint32_t toff = 0u;
        while (toff < plens[pi]) {
            uint32_t rem = plens[pi] - toff;
            uint32_t segs = (rem >= 200u * 255u) ? 200u : (rem / 255u + 1u);
            uint32_t take = (segs == 200u && rem >= 200u * 255u) ? (200u * 255u) : rem;
            uint8_t *pg = out + wo;
            memset(pg, 0, 27u);
            memcpy(pg, "OggS", 4u);
            pg[5] = (toff > 0u) ? 1u : 0u;
            memset(pg + 6, (pi == 1 && toff + take == plens[pi]) ? 0u : 0xFFu, 8u);
            wr32le(pg + 14, serial);
            wr32le(pg + 18, seq++);
            pg[26] = (uint8_t)segs;
            uint32_t r2 = take;
            for (uint32_t s = 0u; s < segs; s++) {
                uint8_t sv = (r2 >= 255u) ? 255u : (uint8_t)r2;
                pg[27u + s] = sv;
                r2 -= sv;
            }
            memcpy(pg + 27u + segs, pkts[pi] + toff, take);
            wr32le(pg + 22, m_ogg_crc32(pg, 27u + segs + take));
            wo += 27u + segs + take;
            toff += take;
        }
    }

    uint32_t aoff = audio_off;
    while (aoff + 27u <= src_len && memcmp(src + aoff, "OggS", 4) == 0) {
        uint32_t alen = 27u + src[aoff + 26];
        for (uint32_t s = 0u; s < src[aoff + 26]; s++) alen += src[aoff + 27u + s];
        uint8_t *pg = out + wo;
        memcpy(pg, src + aoff, alen);
        wr32le(pg + 18, seq++);
        wr32le(pg + 22, 0u);
        wr32le(pg + 22, m_ogg_crc32(pg, alen));
        wo += alen;
        aoff += alen;
    }

    free(tag_pkt);
    free(setup_pkt);
    *out_len = wo;
    return out;
}

static uint32_t run_stream_decode(const pmod_codec_ops_t *ops, const uint8_t *data, uint32_t len,
                                  uint32_t exp_sr, uint8_t exp_ch, double *rms_out, char title_out[64])
{
    assert(ops->init(0u, 0u, 0u) == 0);
    g_log_cpu_seen = 0;
    title_out[0] = 0;

    uint32_t cap_frames = 96u * 1024u;
    uint32_t *out_lr = (uint32_t *)malloc(cap_frames * sizeof(uint32_t));
    assert(out_lr != 0);

    uint32_t out_n = 0u, feed_pos = 0u, win_fill = 0u;
    uint8_t *win = (uint8_t *)malloc(128u * 1024u);
    assert(win != 0);

    for (int guard = 0; guard < 2000; guard++) {
        while (win_fill < 128u * 1024u && feed_pos < len) {
            uint32_t chunk = len - feed_pos;
            if (chunk > 4096u) chunk = 4096u;
            if (chunk > (128u * 1024u - win_fill)) chunk = (128u * 1024u) - win_fill;
            memcpy(win + win_fill, data + feed_pos, chunk);
            win_fill += chunk;
            feed_pos += chunk;
        }
        int eos = (feed_pos >= len) ? 1 : 0;
        pmod_codec_info_t info;
        memset(&info, 0, sizeof(info));
        static uint32_t tmp[4096];
        int n = ops->decode(win, win_fill, eos, tmp, 4096u, &info);
        assert(n >= 0);
        if (info.title[0])
            snprintf(title_out, 64, "%s", info.title);
        if (n > 0) {
            assert(info.sample_rate == exp_sr && info.channels == exp_ch && info.bits == 16u);
            if (g_test_mono && exp_ch == 2u) {
                assert(info.is_mono_out == 1u);
                for (int fi = 0; fi < n; fi++) {
                    int16_t l = (int16_t)(tmp[fi] & 0xFFFFu);
                    int16_t r = (int16_t)(tmp[fi] >> 16);
                    assert(l == r);
                }
            }
            assert(out_n + (uint32_t)n <= cap_frames);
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
        if (info.is_eof || (eos && win_fill == 0u && n == 0 && info.consumed == 0u))
            break;
    }

    double sum = 0.0;
    for (uint32_t i = 0u; i < out_n; i++) {
        int16_t l = (int16_t)(out_lr[i] & 0xFFFFu);
        sum += (double)l * (double)l;
    }
    *rms_out = out_n ? sqrt(sum / (double)out_n) : 0.0;

    free(win);
    free(out_lr);
    return out_n;
}

int main(void)
{
    uint8_t *scratch = (uint8_t *)malloc(2048u * 1024u);
    assert(scratch != 0);

    pmod_mgr_t mgr;
    pmod_mgr_init(&mgr, m_log_puts);
    mgr.api.codec_scratch      = scratch;
    mgr.api.codec_scratch_size = 2048u * 1024u;
    mgr.api.stream_get_mono_mode = m_get_mono;
    assert(vorbis_pmod_init(&mgr.api) == 0);

    /* 1. Verify FourCC, extensions, and strict OggS+\x01vorbis probe vs Opus/FLAC/WAV/ID3 */
    const pmod_codec_ops_t *ops = pmod_codec_find_by_fourcc(&mgr, "vorbis");
    assert(ops != 0 && strcmp(ops->name, "Vorbis") == 0);
    assert(pmod_codec_find_by_fourcc(&mgr, "ogg") == ops);
    assert(pmod_has_codec(&mgr, "Vorbis") == 1 && pmod_has_codec(&mgr, "vorbis") == 1);
    assert(pmod_codec_find_by_ext(&mgr, "track.ogg") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "RADIO.OGA") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "track.opus") == 0);
    assert(pmod_codec_probe(&mgr, g_clip_vorbis_stereo, (uint32_t)sizeof(g_clip_vorbis_stereo), 0) == ops);

    static const uint8_t opus_ogg[48] = {
        'O','g','g','S', 0,2, 0,0,0,0,0,0,0,0, 1,0,0,0, 0,0,0,0, 0,0,0,0, 1, 19,
        'O','p','u','s','H','e','a','d', 1,2, 0,0, 0x80,0xBB,0,0, 0,0,0
    };
    static const uint8_t bad_flac[40] = { 'f','L','a','C', 0,0,0,34 };
    static const uint8_t bad_riff[40] = { 'R','I','F','F', 0,0,0,0 };
    static const uint8_t bad_id3[40]  = { 'I','D','3', 3,0,0, 0,0,0,10 };
    assert(pmod_codec_probe(&mgr, opus_ogg, sizeof(opus_ogg), 0) == 0);
    assert(pmod_codec_probe(&mgr, bad_flac, sizeof(bad_flac), 0) == 0);
    assert(pmod_codec_probe(&mgr, bad_riff, sizeof(bad_riff), 0) == 0);
    assert(pmod_codec_probe(&mgr, bad_id3, sizeof(bad_id3), 0) == 0);

    /* 2. Decode 44.1 kHz stereo Vorbis */
    double rms44 = 0.0;
    char title[64];
    uint32_t n44 = run_stream_decode(ops, g_clip_vorbis_stereo, (uint32_t)sizeof(g_clip_vorbis_stereo),
                                     44100u, 2u, &rms44, title);
    printf("[M13] Vorbis 44.1k stereo: frames=%u rms=%.1f title=\"%s\"\n", n44, rms44, title);
    assert(n44 >= 50000u && rms44 > 5000.0);
    assert(strcmp(title, "PanoTune - VorbisStereo") == 0);
    assert(g_log_cpu_seen == 1);

    /* 3. Decode 48 kHz stereo Vorbis */
    double rms48 = 0.0;
    uint32_t n48 = run_stream_decode(ops, g_clip_vorbis_48k, (uint32_t)sizeof(g_clip_vorbis_48k),
                                     48000u, 2u, &rms48, title);
    printf("[M13] Vorbis 48k   stereo: frames=%u rms=%.1f title=\"%s\"\n", n48, rms48, title);
    assert(n48 >= 30000u && rms48 > 5000.0);
    assert(strcmp(title, "PanoTune - Vorbis48k") == 0);

    /* 4. Decode 44.1 kHz mono Vorbis */
    double rms_mo = 0.0;
    uint32_t n_mo = run_stream_decode(ops, g_clip_vorbis_mono, (uint32_t)sizeof(g_clip_vorbis_mono),
                                      44100u, 1u, &rms_mo, title);
    printf("[M13] Vorbis 44.1k mono  : frames=%u rms=%.1f title=\"%s\"\n", n_mo, rms_mo, title);
    assert(n_mo >= 30000u && rms_mo > 5000.0);
    assert(strcmp(title, "VorbisMono") == 0);

    /* 5. Inject 300 KB VorbisComment album art packet spanning multiple Ogg pages */
    uint32_t big_len = 0u;
    uint8_t *big_ogg = make_300k_tags_vorbis(g_clip_vorbis_stereo, (uint32_t)sizeof(g_clip_vorbis_stereo), &big_len);
    double rms_big = 0.0;
    uint32_t n_big = run_stream_decode(ops, big_ogg, big_len, 44100u, 2u, &rms_big, title);
    printf("[M13] 300K Tags          : frames=%u rms=%.1f title=\"%s\"\n", n_big, rms_big, title);
    assert(n_big == n44 && fabs(rms_big - rms44) < 1.0);
    assert(strcmp(title, "PanoArt - Vorbis300k") == 0);

    /* 6. Verify internal-speaker mono fast-path on stereo Vorbis stream */
    g_test_mono = 1;
    double rms_mono = 0.0;
    uint32_t n_mono = run_stream_decode(ops, g_clip_vorbis_stereo, (uint32_t)sizeof(g_clip_vorbis_stereo),
                                        44100u, 2u, &rms_mono, title);
    printf("[M13] Vorbis mono fastpath: frames=%u rms=%.1f\n", n_mono, rms_mono);
    assert(n_mono == n44 && rms_mono > 4000.0);
    g_test_mono = 0;

    vorbis_pmod_exit();
    free(big_ogg);
    free(scratch);
    printf("ALL HOST M13 VORBIS.PMOD TESTS PASSED (44k=%u, 48k=%u, mono=%u)\n", n44, n48, n_mo);
    return 0;
}
