#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate embedded WAV/FLAC/MP3 test clips header for Milestone 3 verification."""

import argparse
import math
import os
import struct
import subprocess
import wave

WORK_DIR = "/tmp/panotune_m3_clips"


def write_sine_wav(path: str, sr: int, n_frames: int, fl: float, fr: float) -> None:
    buf = bytearray()
    for i in range(n_frames):
        t = i / sr
        sl = int(round(0.45 * 32767.0 * math.sin(2.0 * math.pi * fl * t)))
        sr_v = int(round(0.45 * 32767.0 * math.sin(2.0 * math.pi * fr * t)))
        buf += struct.pack("<hh", sl, sr_v)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(bytes(buf))


def extract_first_mp3_frames(data: bytes, n_frames: int) -> bytes:
    pos = 0
    if data[:3] == b"ID3" and len(data) >= 10:
        sz = ((data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) | ((data[8] & 0x7F) << 7) | (data[9] & 0x7F)
        pos = 10 + sz
    br_m1 = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0]
    sr_b = [44100, 48000, 32000]
    out = bytearray()
    count = 0
    while pos + 4 <= len(data) and count < n_frames:
        if data[pos] == 0xFF and (data[pos + 1] & 0xE0) == 0xE0:
            br = br_m1[data[pos + 2] >> 4]
            sr = sr_b[(data[pos + 2] >> 2) & 3]
            pad = (data[pos + 2] >> 1) & 1
            fb = (144000 * br) // sr + pad
            if pos + fb <= len(data):
                out += data[pos:pos + fb]
                pos += fb
                count += 1
                continue
        pos += 1
    assert count == n_frames, f"Expected {n_frames} MP3 frames, found {count}"
    return bytes(out)


def emit_bytes(f, name: str, data: bytes) -> None:
    f.write(f"static const uint8_t {name}[{len(data)}] = {{\n")
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        s = ", ".join(f"0x{b:02X}" for b in chunk)
        comma = "," if (i + 16) < len(data) else ""
        f.write(f"    {s}{comma}\n")
    f.write("};\n\n")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    os.makedirs(WORK_DIR, exist_ok=True)
    wav_path = os.path.join(WORK_DIR, "clip_48k.wav")
    flac_src = os.path.join(WORK_DIR, "clip_44k_src.wav")
    flac_path = os.path.join(WORK_DIR, "clip_44k.flac")
    mp3_src = os.path.join(WORK_DIR, "clip_mp3_src.wav")
    mp3_path = os.path.join(WORK_DIR, "clip_44k.mp3")

    write_sine_wav(wav_path, 48000, 1024, 468.75, 937.5)
    write_sine_wav(flac_src, 44100, 2304, 440.0, 880.0)
    write_sine_wav(mp3_src, 44100, 44100 // 2, 440.0, 880.0)

    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", flac_src, "-c:a", "flac", "-blocksize", "1152", flac_path], check=True)
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", mp3_src, "-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0", mp3_path], check=True)

    wav_bytes = open(wav_path, "rb").read()
    flac_bytes = open(flac_path, "rb").read()
    mp3_bytes = extract_first_mp3_frames(open(mp3_path, "rb").read(), 4)

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write("// SPDX-License-Identifier: GPL-3.0-or-later\n")
        f.write("// Auto-generated Milestone 3 embedded WAV/FLAC/MP3 test clips\n\n")
        f.write("#ifndef TEST_AUDIO_CLIPS_H\n#define TEST_AUDIO_CLIPS_H\n\n#include <stdint.h>\n\n")
        emit_bytes(f, "g_clip_wav", wav_bytes)
        emit_bytes(f, "g_clip_flac", flac_bytes)
        emit_bytes(f, "g_clip_mp3", mp3_bytes)
        f.write("#endif\n")
    print(f"Generated {args.output} (wav={len(wav_bytes)} B, flac={len(flac_bytes)} B, mp3={len(mp3_bytes)} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
