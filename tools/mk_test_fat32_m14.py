#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate a 34 MB FAT32 + MBR disk image with /media/tone_a.wav & /media/tone_b.wav (no /playlists yet) for M14 Verilator testing."""

import argparse
import math
import os
import struct


def sfn_checksum(sfn11: bytes) -> int:
    s = 0
    for b in sfn11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def make_sfn_entry(name11: bytes, attr: int, first_clus: int, size: int) -> bytes:
    assert len(name11) == 11
    return struct.pack(
        "<11sBBBHHHHHHHI",
        name11,
        attr,
        0,
        0,
        0,
        0,
        0,
        (first_clus >> 16) & 0xFFFF,
        0,
        0,
        first_clus & 0xFFFF,
        size,
    )


def make_lfn_entries(long_name: str, sfn11: bytes) -> bytes:
    csum = sfn_checksum(sfn11)
    u = long_name.encode("utf-16-le") + b"\x00\x00"
    while len(u) % 26 != 0:
        u += b"\xFF\xFF"
    n = len(u) // 26
    out = bytearray()
    for seq in range(n, 0, -1):
        ord_b = seq | (0x40 if seq == n else 0x00)
        chunk = u[(seq - 1) * 26 : seq * 26]
        out += struct.pack(
            "<B10sBBB12sH4s",
            ord_b,
            chunk[0:10],
            0x0F,
            0,
            csum,
            chunk[10:22],
            0,
            chunk[22:26],
        )
    return bytes(out)


def make_sine_wav(freq_hz: float, frames: int = 1200, sr: int = 48000, amp: int = 14000) -> bytes:
    pcm = bytearray()
    for i in range(frames):
        s = int(round(amp * math.sin(2.0 * math.pi * freq_hz * i / sr)))
        pcm += struct.pack("<hh", s, s)
    hdr = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + len(pcm),
        b"WAVE",
        b"fmt ",
        16,
        1,
        2,
        sr,
        sr * 4,
        4,
        16,
        b"data",
        len(pcm),
    )
    return hdr + bytes(pcm)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--output", default="build/test_usb_m14.img")
    args = ap.parse_args()

    files = [
        ("tone_a.wav", b"TONE_A  WAV", make_sine_wav(1000.0, frames=1200)),
        ("tone_b.wav", b"TONE_B  WAV", make_sine_wav(2000.0, frames=1200)),
    ]

    part_lba = 2048
    part_secs = 67584
    total_secs = part_lba + part_secs
    rsvd_secs = 32
    num_fats = 2
    fat_secs = 520
    data_lba = part_lba + rsvd_secs + num_fats * fat_secs

    os.makedirs(os.path.dirname(args.output) or ".", exist_ok=True)
    with open(args.output, "wb") as f:
        f.truncate(total_secs * 512)

        def write_sec(lba: int, data: bytes) -> None:
            assert len(data) == 512
            f.seek(lba * 512)
            f.write(data)

        mbr = bytearray(512)
        mbr[446 + 4] = 0x0C
        struct.pack_into("<II", mbr, 446 + 8, part_lba, part_secs)
        mbr[510] = 0x55
        mbr[511] = 0xAA
        write_sec(0, bytes(mbr))

        vbr = bytearray(512)
        vbr[0:3] = b"\xEB\x58\x90"
        vbr[3:11] = b"PANOTUNE"
        struct.pack_into("<HBHBHHBHHHIII", vbr, 11, 512, 1, rsvd_secs, num_fats, 0, 0, 0xF8, 0, 63, 255, part_lba, part_secs, fat_secs)
        struct.pack_into("<HHIHH", vbr, 40, 0, 0, 2, 1, 6)
        vbr[66] = 0x29
        vbr[82:90] = b"FAT32   "
        vbr[510] = 0x55
        vbr[511] = 0xAA
        write_sec(part_lba, bytes(vbr))

        # Cluster 2: root, Cluster 3: /media (intentionally no /playlists so firmware creates it)
        fat = bytearray(fat_secs * 512)
        struct.pack_into("<IIII", fat, 0, 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF, 0x0FFFFFFF)

        next_clus = 4
        placed = []
        for name, sfn11, data in files:
            nclus = max(1, (len(data) + 511) // 512)
            first_c = next_clus
            for k in range(nclus):
                c = first_c + k
                nxt = (c + 1) if (k + 1 < nclus) else 0x0FFFFFFF
                struct.pack_into("<I", fat, c * 4, nxt)
                chunk = data[k * 512 : (k + 1) * 512].ljust(512, b"\x00")
                write_sec(data_lba + (c - 2), chunk)
            next_clus += nclus
            placed.append((name, sfn11, first_c, len(data)))

        for fidx in range(num_fats):
            fat_base = part_lba + rsvd_secs + fidx * fat_secs
            for s in range(fat_secs):
                sec_slice = bytes(fat[s * 512 : (s + 1) * 512])
                if any(sec_slice):
                    write_sec(fat_base + s, sec_slice)

        root = bytearray(512)
        e_media = make_lfn_entries("media", b"MEDIA      ") + make_sfn_entry(b"MEDIA      ", 0x10, 3, 0)
        root[0 : len(e_media)] = e_media
        write_sec(data_lba + (2 - 2), bytes(root))

        d_media = bytearray(512)
        d_media[0:32] = make_sfn_entry(b".          ", 0x10, 3, 0)
        d_media[32:64] = make_sfn_entry(b"..         ", 0x10, 2, 0)
        pos = 64
        for name, sfn11, first_c, sz in placed:
            ent = make_lfn_entries(name, sfn11) + make_sfn_entry(sfn11, 0x20, first_c, sz)
            d_media[pos : pos + len(ent)] = ent
            pos += len(ent)
        write_sec(data_lba + (3 - 2), bytes(d_media))

    print(f"Generated {args.output} ({len(files)} WAV files in /media)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
