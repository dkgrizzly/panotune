// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit + Sanitizer Tests for M11 Dynamic Codec Plugin ABI & maxmod.pmod

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pmod_loader.h"

int  maxmod_pmod_init(const pmod_kernel_api_t *api);
void maxmod_pmod_exit(void);

static void log_cb(const char *s)
{
    (void)s;
}

static uint32_t dummy_crc32(const void *d, uint32_t len)
{
    (void)d;
    (void)len;
    return 0x12345678u;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static void wr16_be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static size_t build_test_mod(uint8_t *out, size_t cap)
{
    memset(out, 0, cap);
    const char *title = "UnitTest MOD Tune";
    memcpy(out, title, strlen(title));

    /* Sample 1: 64 bytes (32 words), square/triangle wave centered at 0 (signed 8-bit) */
    uint8_t *s1 = out + 20;
    memcpy(s1, "SquareWave1", 11);
    wr16_be(s1 + 22, 64u); /* 64 words = 128 samples */
    s1[24] = 0;            /* finetune */
    s1[25] = 64;           /* vol 64 */
    wr16_be(s1 + 26, 0u);  /* loop start (words) */
    wr16_be(s1 + 28, 64u); /* loop len 64 words */

    out[950] = 2u; /* song length = 2 orders */
    out[951] = 0u; /* restart */
    out[952] = 0u; /* order 0 = pat 0 */
    out[953] = 1u; /* order 1 = pat 1 */
    memcpy(out + 1080, "M.K.", 4);

    /* Pattern 0 & Pattern 1: 4ch * 64 rows * 4B = 1024B each */
    uint8_t *p0 = out + 1084;
    /* Row 0 ch 0: note C-2 (period 428 = 0x1AC), inst 1, fx F03 (speed 3) */
    p0[0] = (uint8_t)((0u & 0xF0u) | ((428u >> 8) & 0x0Fu));
    p0[1] = (uint8_t)(428u & 0xFFu);
    p0[2] = (uint8_t)(((1u & 0x0Fu) << 4) | 0x0Fu);
    p0[3] = 0x03u;
    /* Row 0 ch 1: note E-2 (period 339 = 0x153), inst 1, fx 8C0 (pan right) */
    p0[4] = (uint8_t)((339u >> 8) & 0x0Fu);
    p0[5] = (uint8_t)(339u & 0xFFu);
    p0[6] = (uint8_t)(((1u & 0x0Fu) << 4) | 0x08u);
    p0[7] = 0xD0u;
    /* Row 6 ch 0: D00 pattern break */
    p0[6 * 16 + 2] = 0x0Du;
    p0[6 * 16 + 3] = 0x00u;

    uint8_t *p1 = p0 + 1024;
    p1[0] = (uint8_t)((381u >> 8) & 0x0Fu);
    p1[1] = (uint8_t)(381u & 0xFFu);
    p1[2] = (uint8_t)(((1u & 0x0Fu) << 4) | 0x0Fu);
    p1[3] = 0x03u;
    p1[6 * 16 + 2] = 0x0Du;
    p1[6 * 16 + 3] = 0x00u;

    int8_t *sd = (int8_t *)(p1 + 1024);
    for (int i = 0; i < 128; i++)
        sd[i] = ((i & 31) < 16) ? 100 : -100;

    return 1084u + 2048u + 128u;
}

static size_t build_test_xm(uint8_t *out, size_t cap)
{
    memset(out, 0, cap);
    memcpy(out, "Extended Module: ", 17);
    memcpy(out + 17, "UnitTest XM Tune    ", 20);
    out[37] = 0x1Au;
    memcpy(out + 38, "PanoTuneTestTracker ", 20);
    wr16(out + 58, 0x0104u); /* v1.04 */
    wr32(out + 60, 276u);    /* header size from offset 60 */
    wr16(out + 64, 1u);      /* order_count */
    wr16(out + 66, 0u);      /* restart */
    wr16(out + 68, 4u);      /* 4 channels */
    wr16(out + 70, 1u);      /* 1 pattern */
    wr16(out + 72, 1u);      /* 1 instrument */
    wr16(out + 74, 1u);      /* linear freq */
    wr16(out + 76, 3u);      /* speed */
    wr16(out + 78, 125u);    /* tempo */
    out[80] = 0u;

    /* Pattern 0 at 60 + 276 = 336 */
    uint8_t *pat = out + 336;
    wr32(pat, 9u);     /* pat header len */
    pat[4] = 0u;       /* packing type */
    wr16(pat + 5, 8u); /* 8 rows */
    /* Packed pattern: ch 0 note 49 (C-4), inst 1, vol 0x50 (64), p1 pan 0xCC */
    uint8_t pdata[64];
    size_t pl = 0;
    pdata[pl++] = 0x80u | 0x0Fu; pdata[pl++] = 49u; pdata[pl++] = 1u; pdata[pl++] = 0x50u; pdata[pl++] = 0x08u;
    pdata[pl++] = 0x80u | 0x1Fu; pdata[pl++] = 53u; pdata[pl++] = 1u; pdata[pl++] = 0x50u; pdata[pl++] = 0x08u; pdata[pl++] = 0xE0u;
    /* rest of ch 2..3 empty */
    pdata[pl++] = 0x80u;
    pdata[pl++] = 0x80u;
    /* rows 1..7 empty */
    for (int r = 1; r < 8; r++) {
        for (int c = 0; c < 4; c++)
            pdata[pl++] = 0x80u;
    }
    wr16(pat + 7, (uint16_t)pl);
    memcpy(pat + 9, pdata, pl);

    /* Instrument 1 */
    uint8_t *inst = pat + 9 + pl;
    wr32(inst, 263u); /* inst header size */
    memcpy(inst + 4, "XM16bitSine", 11);
    wr16(inst + 27, 1u); /* 1 sample */
    wr32(inst + 29, 40u); /* sample header size */
    /* 96 note map = 0 */
    inst[33 + 96 + 48 + 48] = 0u;
    /* Skip to inst + 263 = sample header */
    uint8_t *sh = inst + 263;
    const uint32_t nsamp = 128u;
    wr32(sh + 0, nsamp * 2u); /* bytes */
    wr32(sh + 4, 0u);
    wr32(sh + 8, nsamp * 2u); /* loop len */
    sh[12] = 64u;             /* vol */
    sh[13] = 0u;              /* finetune */
    sh[14] = 16u | 1u;        /* 16-bit + forward loop */
    sh[15] = 128u;            /* pan */
    sh[16] = 0u;              /* relnote */

    uint8_t *sdata = sh + 40;
    int16_t prev = 0;
    for (uint32_t i = 0; i < nsamp; i++) {
        double ph = 2.0 * 3.14159265358979 * (double)i / 32.0;
        int16_t cur = (int16_t)(sin(ph) * 24000.0);
        int16_t delta = (int16_t)(cur - prev);
        wr16(sdata + i * 2u, (uint16_t)delta);
        prev = cur;
    }

    return (size_t)((sdata + nsamp * 2u) - out);
}

static size_t build_test_s3m(uint8_t *out, size_t cap)
{
    memset(out, 0, cap);
    memcpy(out, "UnitTest S3M Song", 17);
    out[28] = 0x1Au;
    out[29] = 16u; /* ST3 module */
    wr16(out + 32, 2u); /* ordnum (even) */
    wr16(out + 34, 1u); /* insnum */
    wr16(out + 36, 1u); /* patnum */
    wr16(out + 42, 2u); /* ffi=2 (unsigned) */
    memcpy(out + 44, "SCRM", 4);
    out[48] = 64u;  /* gv */
    out[49] = 3u;   /* initial speed */
    out[50] = 125u; /* initial tempo */
    out[51] = 0x80u | 64u; /* stereo */
    out[53] = 252u; /* dp absent or default */
    for (int i = 0; i < 32; i++)
        out[64 + i] = (i < 4) ? (uint8_t)i : 255u;

    /* Order table at 96: 0, 255 */
    out[96] = 0u;
    out[97] = 255u;
    /* Parapointers start at 98: inst[1] (offset 0x10 = 256), pat[1] (offset 0x20 = 512) */
    wr16(out + 98, 0x10u);
    wr16(out + 100, 0x20u);

    /* Instrument 0 at 256 */
    uint8_t *ins = out + 256;
    ins[0] = 1u; /* PCM */
    /* dataptr in parapointers: byte 13 hi, word 14..15 lo => offset 1024 (0x40 * 16) */
    ins[13] = 0u;
    wr16(ins + 14, 0x40u);
    wr32(ins + 16, 128u);  /* len */
    wr32(ins + 20, 0u);    /* loop beg */
    wr32(ins + 24, 128u);  /* loop end */
    ins[28] = 64u;         /* vol */
    ins[30] = 0u;          /* pack */
    ins[31] = 1u;          /* loop on */
    wr32(ins + 32, 8363u); /* c2spd */
    memcpy(ins + 48, "S3MSquare", 9);
    memcpy(ins + 76, "SCRS", 4);

    /* Pattern 0 at 512 */
    uint8_t *pat = out + 512;
    uint8_t *pd = pat + 2;
    size_t pl = 0;
    /* row 0: ch0 note C-4 (0x40), inst 1, vol 64; ch1 note E-4 (0x44), inst 1 */
    pd[pl++] = 0u | 32u | 64u; pd[pl++] = 0x40u; pd[pl++] = 1u; pd[pl++] = 64u;
    pd[pl++] = 1u | 32u | 64u; pd[pl++] = 0x44u; pd[pl++] = 1u; pd[pl++] = 64u;
    pd[pl++] = 0u;
    for (int r = 1; r < 6; r++)
        pd[pl++] = 0u;
    /* row 6: C00 break */
    pd[pl++] = 0u | 128u; pd[pl++] = 3u; pd[pl++] = 0x00u;
    pd[pl++] = 0u;
    wr16(pat, (uint16_t)pl);

    /* Sample at 1024 */
    uint8_t *sd = out + 1024;
    for (int i = 0; i < 128; i++)
        sd[i] = ((i & 31) < 16) ? 230u : 26u;

    return 1024u + 128u;
}

static size_t build_test_it(uint8_t *out, size_t cap, int compressed)
{
    memset(out, 0, cap);
    memcpy(out, "IMPM", 4);
    memcpy(out + 4, compressed ? "IT214 Compressed Tune" : "UnitTest IT Tune", compressed ? 21 : 16);
    wr16(out + 32, 2u); /* ordnum */
    wr16(out + 34, 0u); /* insnum */
    wr16(out + 36, 1u); /* smpnum */
    wr16(out + 38, 1u); /* patnum */
    wr16(out + 40, 0x0214u);
    wr16(out + 42, 0x0214u);
    wr16(out + 44, 1u | 8u); /* stereo + linear slides, sample mode */
    out[48] = 128u; /* gv */
    out[49] = 48u;  /* mv */
    out[50] = 3u;   /* speed */
    out[51] = 125u; /* tempo */
    for (int i = 0; i < 64; i++) {
        out[64 + i] = (i < 4) ? (uint8_t)(i == 0 ? 16u : 48u) : 128u;
        out[128 + i] = 64u;
    }

    size_t pos = 192u;
    out[pos++] = 0u;
    out[pos++] = 255u;

    uint32_t smp_hdr_off = 256u;
    uint32_t pat_off     = 384u;
    uint32_t smp_dat_off = 512u;
    wr32(out + pos, smp_hdr_off); pos += 4u;
    wr32(out + pos, pat_off);     pos += 4u;

    /* Sample 0 header (80 bytes) at 256 */
    uint8_t *sh = out + smp_hdr_off;
    memcpy(sh, "IMPS", 4);
    sh[17] = 64u; /* gvl */
    sh[18] = (uint8_t)(1u | 16u | (compressed ? 8u : 2u)); /* has_data | loop | (IT214 8b OR raw 16b) */
    sh[19] = 64u; /* vol */
    memcpy(sh + 20, "ITWave", 6);
    sh[46] = 1u; /* signed */
    sh[47] = 0u;
    wr32(sh + 48, 128u); /* len */
    wr32(sh + 52, 0u);
    wr32(sh + 56, 128u); /* loop end */
    wr32(sh + 60, 8363u);
    wr32(sh + 72, smp_dat_off);

    /* Pattern 0 at 384 */
    uint8_t *pat = out + pat_off;
    uint8_t *pd = pat + 8;
    size_t pl = 0;
    /* row 0: ch0 note 60 (C-5), inst 1, vol 64 */
    pd[pl++] = 1u | 128u; pd[pl++] = 1u | 2u | 4u; pd[pl++] = 60u; pd[pl++] = 1u; pd[pl++] = 64u;
    pd[pl++] = 2u | 128u; pd[pl++] = 1u | 2u | 4u; pd[pl++] = 64u; pd[pl++] = 1u; pd[pl++] = 64u;
    pd[pl++] = 0u;
    for (int r = 1; r < 6; r++)
        pd[pl++] = 0u;
    /* row 6: C00 break (IT effect 'C'=3 param 0) */
    pd[pl++] = 1u | 128u; pd[pl++] = 8u; pd[pl++] = 3u; pd[pl++] = 0u;
    pd[pl++] = 0u;
    wr16(pat + 0, (uint16_t)pl);
    wr16(pat + 2, 8u); /* 8 rows */

    if (!compressed) {
        int16_t *sd = (int16_t *)(out + smp_dat_off);
        for (int i = 0; i < 128; i++)
            sd[i] = (int16_t)(sin(2.0 * 3.14159265358979 * i / 32.0) * 26000.0);
        return smp_dat_off + 128u * 2u;
    }
    return smp_dat_off;
}

/* Helper to emit IT214 8-bit compressed block cleanly without nested GNU functions */
static size_t append_it214_8b(uint8_t *blk, int count)
{
    uint8_t *bs = blk + 2;
    memset(bs, 0, (size_t)(count * 2 + 16));
    uint32_t bitpos = 0u;
    /* width starts at 9; value 0x107 = (1<<8) | (8-1) switches bit_width -> 8 */
    uint32_t sw = 0x107u;
    for (uint32_t b = 0; b < 9u; b++) {
        if ((sw >> b) & 1u)
            bs[bitpos >> 3] |= (uint8_t)(1u << (bitpos & 7u));
        bitpos++;
    }
    int prev = 0;
    for (int i = 0; i < count; i++) {
        int cur = ((i & 31) < 16) ? 60 : -60;
        int8_t d = (int8_t)(cur - prev);
        prev = cur;
        uint8_t du = (uint8_t)d;
        for (uint32_t b = 0; b < 8u; b++) {
            if ((du >> b) & 1u)
                bs[bitpos >> 3] |= (uint8_t)(1u << (bitpos & 7u));
            bitpos++;
        }
    }
    uint16_t bbytes = (uint16_t)((bitpos + 7u) >> 3);
    wr16(blk, bbytes);
    return 2u + bbytes;
}

static size_t build_test_mas(uint8_t *out, size_t cap)
{
    /* Build minimal MAS_TYPE_SONG directly */
    memset(out, 0, cap);
    uint8_t *h = out + 8u; /* skip 8B prefix */
    wr16(h + 0, 1u);   /* order_count */
    wr16(h + 2, 1u);   /* instr_count */
    wr16(h + 4, 1u);   /* sampl_count */
    wr16(h + 6, 1u);   /* pattn_count */
    h[8] = 0x08u | 0x20u; /* XM | OLD */
    h[9] = 64u;        /* gv */
    wr16(h + 10, 3u);  /* speed */
    wr16(h + 12, 125u);/* tempo */
    wr16(h + 14, 0u);  /* repeat */
    for (int i = 0; i < 32; i++) {
        h[20 + i] = 64u;
        h[52 + i] = 128u;
    }
    h[84] = 0u;
    for (int i = 1; i < 200; i++)
        h[84 + i] = 255u;

    /* 3 tables of 1 dword at offset 284..295 */
    uint32_t inst_off = 296u;
    uint32_t samp_off = 312u;
    uint32_t pat_off  = 312u + 24u + 132u;
    wr32(h + 284, inst_off);
    wr32(h + 288, samp_off);
    wr32(h + 292, pat_off);

    /* Instrument (12B): single notemap sample 1 */
    uint8_t *inst = h + inst_off;
    inst[0] = 128u;
    wr16(inst + 8, 0x8001u);

    /* Sample info (12B) + mm_mas_gba_sample (12B) + 128B wave + 4B pad */
    uint8_t *sm = h + samp_off;
    sm[0] = 64u;
    wr16(sm + 2, 8363u / 4u);
    sm[7] = 64u;
    wr16(sm + 10, 0xFFFFu);
    uint8_t *gs = sm + 12;
    wr32(gs + 0, 128u);
    wr32(gs + 4, 128u);
    gs[8] = 0u; /* 8-bit */
    wr16(gs + 10, (8363u * 1024u) / 15768u);
    for (int i = 0; i < 132; i++)
        gs[12 + i] = ((i & 31) < 16) ? 230u : 26u;

    /* Pattern at pat_off: row_count - 1 = 7, row 0 plays note 60 inst 1, row 6 D00 */
    uint8_t *pt = h + pat_off;
    pt[0] = 7u;
    size_t p = 1u;
    pt[p++] = 1u | 0x80u; pt[p++] = 0x33u; pt[p++] = 60u; pt[p++] = 1u; /* note 60, inst 1 */
    pt[p++] = 0u;
    for (int r = 1; r < 6; r++)
        pt[p++] = 0u;
    pt[p++] = 1u | 0x80u; pt[p++] = 0x88u; pt[p++] = 3u; pt[p++] = 0u; /* pattern break */
    pt[p++] = 0u;
    while ((pat_off + p) & 3u)
        pt[p++] = 0u;

    uint32_t body_sz = pat_off + (uint32_t)p;
    wr32(out + 0, body_sz);
    out[4] = 0u; /* MAS_TYPE_SONG */
    out[5] = 0u;
    out[6] = 0xBAu;
    out[7] = 0xBAu;
    return 8u + body_sz;
}

static void verify_decode_fixture(const pmod_codec_ops_t *ops, const char *label,
                                  const uint8_t *data, size_t len, const char *expect_tag)
{
    assert(ops->probe(data, (uint32_t)len) > 0);
    assert(ops->init(44100u, 16u, 2u) == 0);

    size_t pos = 0u;
    uint32_t pcm_lr[512];
    pmod_codec_info_t info;
    double sum_sq_l = 0.0, sum_sq_r = 0.0;
    uint64_t total_frames = 0u;
    int32_t peak_l = 0, peak_r = 0;
    char got_title[64] = "";

    for (int iter = 0; iter < 5000; iter++) {
        uint32_t chunk = (pos < len) ? (uint32_t)((len - pos > 512u) ? 512u : (len - pos)) : 0u;
        int eos = (pos + chunk >= len) ? 1 : 0;
        int n = ops->decode(chunk ? (data + pos) : NULL, chunk, eos, pcm_lr, 512u, &info);
        pos += info.consumed;
        assert(n >= 0);
        if (info.title[0] && !got_title[0])
            snprintf(got_title, sizeof(got_title), "%s", info.title);
        for (int i = 0; i < n; i++) {
            int16_t l = (int16_t)(pcm_lr[i] & 0xFFFFu);
            int16_t r = (int16_t)(pcm_lr[i] >> 16);
            int32_t al = (l < 0) ? -l : l;
            int32_t ar = (r < 0) ? -r : r;
            if (al > peak_l) peak_l = al;
            if (ar > peak_r) peak_r = ar;
            sum_sq_l += (double)l * (double)l;
            sum_sq_r += (double)r * (double)r;
        }
        total_frames += (uint64_t)n;
        if (info.is_eof)
            break;
    }
    ops->reset();

    double rms_l = sqrt(sum_sq_l / (double)(total_frames ? total_frames : 1u));
    double rms_r = sqrt(sum_sq_r / (double)(total_frames ? total_frames : 1u));
    printf("[M11_UNIT] %-12s title=\"%s\" frames=%llu rms=(%.1f, %.1f) peak=(%d, %d)\n",
           label, got_title, (unsigned long long)total_frames, rms_l, rms_r, peak_l, peak_r);

    assert(total_frames >= 8000u);
    assert(strstr(got_title, expect_tag) != NULL);
    assert(rms_l > 500.0 && rms_r > 500.0);
    assert(peak_l > 1500 && peak_r > 1500);
}

static int g_unload_cb_hits = 0;
static void on_unload_cb(const pmod_codec_ops_t *ops)
{
    if (ops)
        g_unload_cb_hits++;
}

int main(void)
{
    pmod_mgr_t mgr;
    pmod_mgr_init(&mgr, log_cb);
    mgr.api.crc32 = dummy_crc32;

    void *scratch = malloc(8u * 1024u * 1024u);
    assert(scratch != NULL);

    pmod_kernel_api_t ext;
    memset(&ext, 0, sizeof(ext));
    ext.codec_scratch = scratch;
    ext.codec_scratch_size = 8u * 1024u * 1024u;
    pmod_mgr_set_net_api(&mgr, &ext);
    pmod_mgr_set_codec_unload_cb(&mgr, on_unload_cb);

    /* 1. Register minimal V1 sample codec: must bump override counter but NOT codecs[] */
    static const pmod_codec_ops_t v1_ops = { .name = "v1_compat", .probe = NULL };
    assert(mgr.api.register_codec(&v1_ops) == 0);
    assert(mgr.codec_overrides == 1u);
    assert(pmod_has_codec(&mgr, "v1_compat") == 0);

    /* 2. Register maxmod dynamic codec via kernel API */
    assert(maxmod_pmod_init(&mgr.api) == 0);
    assert(pmod_has_codec(&mgr, "maxmod") == 1);
    assert(pmod_has_codec(&mgr, "M.K.") == 1);
    assert(pmod_has_codec(&mgr, "SCRM") == 1);
    assert(pmod_has_codec(&mgr, "impm") == 1);

    const pmod_codec_ops_t *ops = pmod_codec_find_by_ext(&mgr, "/Music/Chiptune.MOD?t=1");
    assert(ops != NULL && strcmp(ops->name, "maxmod") == 0);
    assert(pmod_codec_find_by_ext(&mgr, "demo.Xm") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "song.s3m") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "tune.IT") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "bank.mas") == ops);
    assert(pmod_codec_find_by_ext(&mgr, "track.mp3") == NULL);

    char ext_list[128];
    assert(pmod_codec_list_exts(&mgr, ext_list, sizeof(ext_list)) > 0u);
    assert(strcmp(ext_list, "mod,xm,s3m,it,mas") == 0);

    /* 3. Verify MOD, XM (16-bit delta), S3M, IT (16-bit), IT214 (compressed 8-bit), MAS */
    uint8_t *fix = (uint8_t *)malloc(32768u);
    assert(fix != NULL);

    size_t mod_sz = build_test_mod(fix, 32768u);
    assert(pmod_codec_probe(&mgr, fix, (uint32_t)mod_sz, 1) == ops);
    verify_decode_fixture(ops, "MOD", fix, mod_sz, "[MOD]");

    size_t xm_sz = build_test_xm(fix, 32768u);
    assert(pmod_codec_probe(&mgr, fix, 64u, 0) == NULL); /* min_probe = 1084 when !eos */
    assert(pmod_codec_probe(&mgr, fix, (uint32_t)xm_sz, 1) == ops);
    verify_decode_fixture(ops, "XM", fix, xm_sz, "[XM]");

    size_t s3m_sz = build_test_s3m(fix, 32768u);
    verify_decode_fixture(ops, "S3M", fix, s3m_sz, "[S3M]");

    size_t it_sz = build_test_it(fix, 32768u, 0);
    verify_decode_fixture(ops, "IT-16b", fix, it_sz, "[IT]");

    size_t itc_off = build_test_it(fix, 32768u, 1);
    (void)itc_off;
    size_t blk_len = append_it214_8b(fix + 512u, 128);
    verify_decode_fixture(ops, "IT-214", fix, 512u + blk_len, "[IT]");

    size_t mas_sz = build_test_mas(fix, 32768u);
    verify_decode_fixture(ops, "MAS", fix, mas_sz, "[MAS]");

    maxmod_pmod_exit();
    free(fix);
    free(scratch);
    printf("ALL M11 HOST UNIT TESTS PASSED (Dynamic Codec ABI + MOD/XM/S3M/IT/IT214/MAS)\n");
    return 0;
}
