#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate embedded Ogg Opus (CELT stereo + SILK mono) test clips for Milestone 12c."""

import argparse
import math
import os
import struct
import subprocess
import wave

WORK_DIR = "/tmp/panotune_m12c_clips"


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
    celt_wav = os.path.join(WORK_DIR, "celt_48k_stereo.wav")
    celt_opus = os.path.join(WORK_DIR, "celt_48k_stereo.opus")
    silk_wav = os.path.join(WORK_DIR, "silk_48k_mono.wav")
    silk_opus = os.path.join(WORK_DIR, "silk_48k_mono.opus")

    write_sine_wav(celt_wav, 48000, 2, 24000, 440.0, 880.0)
    write_sine_wav(silk_wav, 48000, 1, 24000, 440.0, 440.0)

    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", celt_wav, "-c:a", "libopus", "-b:a", "64k",
         "-vbr", "off", "-metadata", "artist=PanoTune", "-metadata", "title=OpusCELT", celt_opus],
        check=True,
    )
    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", silk_wav, "-c:a", "libopus", "-b:a", "24k",
         "-application", "voip", "-metadata", "title=OpusSILK", silk_opus],
        check=True,
    )

    celt_bytes = open(celt_opus, "rb").read()
    silk_bytes = open(silk_opus, "rb").read()

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write("// SPDX-License-Identifier: GPL-3.0-or-later\n")
        f.write("// Auto-generated Milestone 12c embedded Ogg Opus test clips\n\n")
        f.write("#ifndef TEST_OPUS_CLIP_H\n#define TEST_OPUS_CLIP_H\n\n#include <stdint.h>\n\n")
        emit_bytes(f, "g_clip_opus_celt", celt_bytes)
        emit_bytes(f, "g_clip_opus_silk", silk_bytes)
        f.write("#endif\n")
    print(f"Generated {args.output} (celt={len(celt_bytes)} B, silk={len(silk_bytes)} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
