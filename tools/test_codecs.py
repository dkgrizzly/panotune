#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Milestone 3 Codec Test Suite: compares fixed-point WAV/FLAC/MP3 decoders against ffmpeg."""

import math
import os
import struct
import subprocess
import sys
import wave

REPO_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODEC_DIR = os.path.join(REPO_DIR, "fw", "codecs")
WORK_DIR = "/tmp/panotune_codec_test"


HARNESS_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "codec_wav.h"
#include "codec_flac.h"
#include "codec_mp3.h"

static uint8_t *read_all(const char *path, uint32_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *out_len = (uint32_t)sz;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "Usage: %s <wav16|wav24|flac16|flac24|mp3> <in> <out.raw>\n", argv[0]);
        return 2;
    }
    const char *mode = argv[1];
    uint32_t in_len = 0;
    uint8_t *in_buf = read_all(argv[2], &in_len);
    if (!in_buf) { fprintf(stderr, "read failed\n"); return 1; }
    FILE *fout = fopen(argv[3], "wb");
    if (!fout) { fprintf(stderr, "open out failed\n"); return 1; }

    if (strcmp(mode, "wav16") == 0) {
        wav_dec_t d;
        if (wav_init(&d, in_buf, in_len) != 0) return 3;
        uint32_t tmp[1024];
        while (1) {
            uint32_t n = wav_decode_16b(&d, tmp, 1024);
            if (!n) break;
            fwrite(tmp, sizeof(uint32_t), n, fout);
        }
    } else if (strcmp(mode, "wav24") == 0) {
        wav_dec_t d;
        if (wav_init(&d, in_buf, in_len) != 0) return 3;
        uint32_t tmp[2048];
        while (1) {
            uint32_t n = wav_decode_24b(&d, tmp, 1024);
            if (!n) break;
            for (uint32_t i = 0; i < n; i++) {
                int32_t l = (int32_t)(tmp[i * 2] << 8) >> 8;
                int32_t r = (int32_t)(tmp[i * 2 + 1] << 8) >> 8;
                int32_t pair[2] = { l, r };
                fwrite(pair, sizeof(int32_t), 2, fout);
            }
        }
    } else if (strcmp(mode, "flac16") == 0 || strcmp(mode, "flac24") == 0) {
        static flac_dec_t d;
        if (flac_init(&d, in_buf, in_len) != 0) {
            fprintf(stderr, "flac_init failed\n");
            return 4;
        }
        static int32_t l[FLAC_MAX_BLOCKSIZE], r[FLAC_MAX_BLOCKSIZE];
        while (1) {
            int n = flac_decode_frame(&d, l, r, FLAC_MAX_BLOCKSIZE);
            if (n < 0) { fprintf(stderr, "flac_decode_frame err=%d\n", n); return 5; }
            if (n == 0) break;
            for (int i = 0; i < n; i++) {
                if (strcmp(mode, "flac16") == 0) {
                    int16_t pair[2] = { (int16_t)l[i], (int16_t)r[i] };
                    fwrite(pair, sizeof(int16_t), 2, fout);
                } else {
                    int32_t pair[2] = { l[i], r[i] };
                    fwrite(pair, sizeof(int32_t), 2, fout);
                }
            }
        }
    } else if (strcmp(mode, "mp3") == 0) {
        static mp3_dec_t d;
        if (mp3_init(&d, in_buf, in_len) != 0) {
            fprintf(stderr, "mp3_init failed\n");
            return 6;
        }
        uint32_t out[MP3_MAX_SAMPLES_PER_FRAME];
        while (1) {
            int n = mp3_decode_frame(&d, out);
            if (n < 0) { fprintf(stderr, "mp3_decode_frame err=%d\n", n); return 7; }
            if (n == 0) break;
            fwrite(out, sizeof(uint32_t), (size_t)n, fout);
        }
    } else {
        return 2;
    }

    fclose(fout);
    free(in_buf);
    return 0;
}
"""


def run(cmd, extra_env=None):
    env = None
    if extra_env:
        env = os.environ.copy()
        env.update(extra_env)
    subprocess.run(cmd, check=True, env=env)


def write_test_wav(path, sr, dur_s, bps, with_impulses=False):
    n = int(sr * dur_s)
    buf = bytearray()
    for i in range(n):
        t = i / sr
        if with_impulses:
            # Multi-tone sweep + periodic transient burst to trigger MP3 short/mixed blocks
            f = 220.0 + 3800.0 * (t / dur_s)
            vl = 0.45 * math.sin(2.0 * math.pi * f * t) + 0.15 * math.sin(2.0 * math.pi * 1000.0 * t)
            vr = 0.45 * math.cos(2.0 * math.pi * f * t) + 0.15 * math.sin(2.0 * math.pi * 1500.0 * t)
            if (i % 11025) in (2000, 2001):
                vl = 0.85 if (i % 2 == 0) else -0.85
                vr = -0.80 if (i % 2 == 0) else 0.80
        else:
            vl = 0.55 * math.sin(2.0 * math.pi * 440.0 * t) + 0.20 * math.sin(2.0 * math.pi * 1320.0 * t)
            vr = 0.50 * math.sin(2.0 * math.pi * 554.37 * t) + 0.25 * math.cos(2.0 * math.pi * 880.0 * t)

        if bps == 16:
            sl = max(-32768, min(32767, int(round(vl * 32000.0))))
            sr_v = max(-32768, min(32767, int(round(vr * 32000.0))))
            buf += struct.pack("<hh", sl, sr_v)
        else:
            sl = max(-(1 << 23), min((1 << 23) - 1, int(round(vl * ((1 << 23) - 1024)))))
            sr_v = max(-(1 << 23), min((1 << 23) - 1, int(round(vr * ((1 << 23) - 1024)))))
            buf += int(sl).to_bytes(3, "little", signed=True)
            buf += int(sr_v).to_bytes(3, "little", signed=True)

    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(bps // 8)
        wf.setframerate(sr)
        wf.writeframes(bytes(buf))


def load_s16le(path):
    with open(path, "rb") as f:
        data = f.read()
    cnt = len(data) // 4
    vals = struct.unpack("<" + "hh" * cnt, data[:cnt * 4])
    return vals[0::2], vals[1::2]


def load_s24le_from_s24(path):
    with open(path, "rb") as f:
        data = f.read()
    l, r = [], []
    for off in range(0, len(data) - 5, 6):
        l.append(int.from_bytes(data[off:off + 3], "little", signed=True))
        r.append(int.from_bytes(data[off + 3:off + 6], "little", signed=True))
    return l, r


def load_s32le_pair(path):
    with open(path, "rb") as f:
        data = f.read()
    cnt = len(data) // 8
    vals = struct.unpack("<" + "ii" * cnt, data[:cnt * 8])
    return vals[0::2], vals[1::2]


def check_exact(name, dec_l, dec_r, ref_l, ref_r):
    assert len(dec_l) == len(ref_l), f"{name}: length mismatch {len(dec_l)} vs {len(ref_l)}"
    err_l = max(abs(a - b) for a, b in zip(dec_l, ref_l))
    err_r = max(abs(a - b) for a, b in zip(dec_r, ref_r))
    max_err = max(err_l, err_r)
    print(f"  [PASS] {name:18s}: {len(dec_l):6d} frames, max_err = {max_err} LSB")
    assert max_err == 0, f"{name}: non-zero error {max_err} LSB"


def find_best_lag(dec, ref, max_lag=4096):
    # Coarse search on step 16, then fine +/-32 around peak
    n = min(len(dec), len(ref))
    start = min(8192, n // 4)
    end = min(start + 16384, n - max_lag - 1)
    best_lag = 0
    best_corr = -1e30
    for lag in range(-max_lag, max_lag + 1, 8):
        s = 0.0
        for i in range(start, end, 4):
            j = i + lag
            if 0 <= j < len(dec):
                s += dec[j] * ref[i]
        if s > best_corr:
            best_corr = s
            best_lag = lag
    center = best_lag
    best_corr = -1e30
    for lag in range(center - 16, center + 17):
        s = 0.0
        for i in range(start, end):
            j = i + lag
            if 0 <= j < len(dec):
                s += dec[j] * ref[i]
        if s > best_corr:
            best_corr = s
            best_lag = lag
    return best_lag


def compute_snr(dec, ref, lag):
    trim = 4096
    sig_p = 0.0
    err_p = 0.0
    max_d = 0
    cnt = 0
    for i in range(trim, len(ref) - trim):
        j = i + lag
        if 0 <= j < len(dec):
            r = ref[i]
            d = dec[j] - r
            sig_p += r * r
            err_p += d * d
            if abs(d) > max_d:
                max_d = abs(d)
            cnt += 1
    assert cnt > 8000, f"Too few overlapping samples ({cnt})"
    snr = 10.0 * math.log10(sig_p / max(err_p, 1e-12))
    return snr, max_d


def main() -> int:
    os.makedirs(WORK_DIR, exist_ok=True)
    harness_src = os.path.join(WORK_DIR, "harness.c")
    harness_bin = os.path.join(WORK_DIR, "harness")
    with open(harness_src, "w") as f:
        f.write(HARNESS_C)

    san_env = {
        "ASAN_OPTIONS": "detect_leaks=1",
        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
    }
    run([
        "gcc", "-O2", "-Wall", "-Werror",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-g",
        f"-I{CODEC_DIR}",
        harness_src,
        os.path.join(CODEC_DIR, "codec_wav.c"),
        os.path.join(CODEC_DIR, "codec_flac.c"),
        os.path.join(CODEC_DIR, "codec_mp3.c"),
        "-o", harness_bin,
    ])

    # 1. Generate clean reference WAVs
    wav16_in = os.path.join(WORK_DIR, "src_16b_48k.wav")
    wav24_in = os.path.join(WORK_DIR, "src_24b_44k.wav")
    flac16_wav = os.path.join(WORK_DIR, "src_16b_44k.wav")
    mp3_src_44 = os.path.join(WORK_DIR, "src_mp3_44k.wav")
    mp3_src_48 = os.path.join(WORK_DIR, "src_mp3_48k.wav")

    write_test_wav(wav16_in, 48000, 0.5, 16, False)
    write_test_wav(wav24_in, 44100, 0.5, 24, False)
    write_test_wav(flac16_wav, 44100, 0.5, 16, False)
    write_test_wav(mp3_src_44, 44100, 1.5, 16, True)
    write_test_wav(mp3_src_48, 48000, 1.5, 16, True)

    # 2. WAV 16b & 24b tests
    wav16_ref = os.path.join(WORK_DIR, "ref_wav16.s16")
    wav16_dec = os.path.join(WORK_DIR, "dec_wav16.s16")
    run(["ffmpeg", "-y", "-v", "error", "-i", wav16_in, "-f", "s16le", wav16_ref])
    run([harness_bin, "wav16", wav16_in, wav16_dec], san_env)
    check_exact("WAV 16b 48kHz", *load_s16le(wav16_dec), *load_s16le(wav16_ref))

    wav24_ref = os.path.join(WORK_DIR, "ref_wav24.s24")
    wav24_dec = os.path.join(WORK_DIR, "dec_wav24.s32")
    run(["ffmpeg", "-y", "-v", "error", "-i", wav24_in, "-f", "s24le", wav24_ref])
    run([harness_bin, "wav24", wav24_in, wav24_dec], san_env)
    check_exact("WAV 24b 44.1kHz", *load_s32le_pair(wav24_dec), *load_s24le_from_s24(wav24_ref))

    # 3. FLAC 16b & 24b tests
    flac16_in = os.path.join(WORK_DIR, "test_16b_44k.flac")
    flac16_ref = os.path.join(WORK_DIR, "ref_flac16.s16")
    flac16_dec = os.path.join(WORK_DIR, "dec_flac16.s16")
    run(["ffmpeg", "-y", "-v", "error", "-i", flac16_wav, "-c:a", "flac", flac16_in])
    run(["ffmpeg", "-y", "-v", "error", "-i", flac16_in, "-f", "s16le", flac16_ref])
    run([harness_bin, "flac16", flac16_in, flac16_dec], san_env)
    check_exact("FLAC 16b 44.1kHz", *load_s16le(flac16_dec), *load_s16le(flac16_ref))

    flac24_in = os.path.join(WORK_DIR, "test_24b_48k.flac")
    flac24_src = os.path.join(WORK_DIR, "src_24b_48k.wav")
    write_test_wav(flac24_src, 48000, 0.5, 24, False)
    flac24_ref = os.path.join(WORK_DIR, "ref_flac24.s24")
    flac24_dec = os.path.join(WORK_DIR, "dec_flac24.s32")
    run(["ffmpeg", "-y", "-v", "error", "-i", flac24_src, "-c:a", "flac", flac24_in])
    run(["ffmpeg", "-y", "-v", "error", "-i", flac24_in, "-f", "s24le", flac24_ref])
    run([harness_bin, "flac24", flac24_in, flac24_dec], san_env)
    check_exact("FLAC 24b 48kHz", *load_s32le_pair(flac24_dec), *load_s24le_from_s24(flac24_ref))

    # 4. MP3 128k 44.1kHz joint-stereo & 192k 48kHz stereo tests
    for label, src, br, js, fname in [
        ("MP3 128k 44.1kHz", mp3_src_44, "128k", "1", "test_128k_44k.mp3"),
        ("MP3 192k 48kHz",   mp3_src_48, "192k", "0", "test_192k_48k.mp3"),
    ]:
        mp3_path = os.path.join(WORK_DIR, fname)
        ref_path = mp3_path + ".ref.s16"
        dec_path = mp3_path + ".dec.s16"
        run(["ffmpeg", "-y", "-v", "error", "-i", src, "-c:a", "libmp3lame",
             "-b:a", br, "-joint_stereo", js, mp3_path])
        run(["ffmpeg", "-y", "-v", "error", "-i", mp3_path, "-f", "s16le", ref_path])
        run([harness_bin, "mp3", mp3_path, dec_path], san_env)
        dec_l, dec_r = load_s16le(dec_path)
        ref_l, ref_r = load_s16le(ref_path)
        lag = find_best_lag(dec_l, ref_l)
        snr_l, max_dl = compute_snr(dec_l, ref_l, lag)
        snr_r, max_dr = compute_snr(dec_r, ref_r, lag)
        print(f"  [PASS] {label:18s}: lag={lag:+5d}, SNR_L={snr_l:6.2f} dB (maxdiff={max_dl}), SNR_R={snr_r:6.2f} dB (maxdiff={max_dr})")
        assert snr_l >= 60.0 and snr_r >= 60.0, f"{label}: SNR below 60 dB ({snr_l:.2f}, {snr_r:.2f})"

    print("ALL CODEC TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
