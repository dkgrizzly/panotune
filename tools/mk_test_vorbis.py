#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate embedded Ogg Vorbis (44.1 kHz stereo, 48 kHz stereo, 44.1 kHz mono) test clips for Milestone 13."""

import argparse
import math
import os
import struct
import subprocess
import wave

WORK_DIR = "/tmp/panotune_m13_clips"


def write_sine_wav(path: str, sr: int, ch: int, n_frames: int, fl: float, fr: float) -> None:
    buf = bytearray()
    for i in range(n_frames):
        t = i / sr
        sl = int(round(0.45 * 32767.0 * math.sin(2.0 * math.pi * fl * t)))
        if ch == 1:
            buf += struct.pack("<h", sl)
        else:
            sr_v = int(round(0.45 * 32767.0 * math.sin(2.0 * math.pi * fr * t)))
            buf += struct.pack("<hh", sl, sr_v)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(ch)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(bytes(buf))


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
    st44_wav = os.path.join(WORK_DIR, "vorbis_44k_stereo.wav")
    st44_ogg = os.path.join(WORK_DIR, "vorbis_44k_stereo.ogg")
    st48_wav = os.path.join(WORK_DIR, "vorbis_48k_stereo.wav")
    st48_ogg = os.path.join(WORK_DIR, "vorbis_48k_stereo.ogg")
    mo44_wav = os.path.join(WORK_DIR, "vorbis_44k_mono.wav")
    mo44_ogg = os.path.join(WORK_DIR, "vorbis_44k_mono.ogg")

    write_sine_wav(st44_wav, 44100, 2, 44100 + 22050, 440.0, 880.0)
    write_sine_wav(st48_wav, 48000, 2, 38400, 523.25, 1046.5)
    write_sine_wav(mo44_wav, 44100, 1, 35280, 660.0, 660.0)

    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", st44_wav, "-c:a", "libvorbis", "-b:a", "128k",
         "-metadata", "artist=PanoTune", "-metadata", "title=VorbisStereo", st44_ogg],
        check=True,
    )
    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", st48_wav, "-c:a", "libvorbis", "-b:a", "160k",
         "-metadata", "artist=PanoTune", "-metadata", "title=Vorbis48k", st48_ogg],
        check=True,
    )
    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", mo44_wav, "-c:a", "libvorbis", "-b:a", "64k",
         "-metadata", "title=VorbisMono", mo44_ogg],
        check=True,
    )

    b_st44 = open(st44_ogg, "rb").read()
    b_st48 = open(st48_ogg, "rb").read()
    b_mo44 = open(mo44_ogg, "rb").read()

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write("// SPDX-License-Identifier: GPL-3.0-or-later\n")
        f.write("// Auto-generated Milestone 13 embedded Ogg Vorbis test clips\n\n")
        f.write("#ifndef TEST_VORBIS_CLIPS_H\n#define TEST_VORBIS_CLIPS_H\n\n#include <stdint.h>\n\n")
        emit_bytes(f, "g_clip_vorbis_stereo", b_st44)
        emit_bytes(f, "g_clip_vorbis_48k", b_st48)
        emit_bytes(f, "g_clip_vorbis_mono", b_mo44)
        f.write("#endif\n")
    print(f"Generated {args.output} (44k_st={len(b_st44)} B, 48k_st={len(b_st48)} B, 44k_mo={len(b_mo44)} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
