#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate a spec-compliant MBR + FAT32 test disk image with LFN and sample.pmod."""

import argparse
import os
import struct


def sfn_checksum(sfn11: bytes) -> int:
    s = 0
    for b in sfn11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def make_lfn_entries(name: str, sfn11: bytes) -> bytes:
    cksum = sfn_checksum(sfn11)
    u16 = [ord(c) for c in name] + [0x0000]
    while len(u16) % 13 != 0:
        u16.append(0xFFFF)
    n_ents = len(u16) // 13
    out = bytearray()
    for seq in range(n_ents, 0, -1):
        ord_b = seq | (0x40 if seq == n_ents else 0x00)
        chunk = u16[(seq - 1) * 13 : seq * 13]
        ent = bytearray(32)
        ent[0] = ord_b
        ent[11] = 0x0F
        ent[12] = 0x00
        ent[13] = cksum
        struct.pack_into("<H", ent, 26, 0)
        offs = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)
        for i, o in enumerate(offs):
            struct.pack_into("<H", ent, o, chunk[i])
        out.extend(ent)
    return bytes(out)


def make_sfn_entry(sfn11: bytes, attr: int, clus: int, size: int) -> bytes:
    ent = bytearray(32)
    ent[0:11] = sfn11
    ent[11] = attr
    struct.pack_into("<H", ent, 20, (clus >> 16) & 0xFFFF)
    struct.pack_into("<H", ent, 26, clus & 0xFFFF)
    struct.pack_into("<I", ent, 28, size)
    return bytes(ent)


def main() -> int:
    ap = argparse.ArgumentParser(description="Create FAT32 test disk image")
    ap.add_argument("--pmod", required=True, help="Path to sample_codec.pmod")
    ap.add_argument("-o", "--output", required=True, help="Output disk image path")
    args = ap.parse_args()

    with open(args.pmod, "rb") as f:
        pmod_bytes = f.read()

    # 34 MB FAT32 partition: 69632 sectors @ 512 B, 1 sector/cluster (>= 65525 clusters)
    part_lba = 2048
    part_secs = 67584
    total_secs = part_lba + part_secs
    rsvd_secs = 32
    num_fats = 2
    fat_secs = 528  # 528 * 128 = 67584 FAT entries

    os.makedirs(os.path.dirname(args.output) or ".", exist_ok=True)
    with open(args.output, "wb") as img:
        img.truncate(total_secs * 512)

        def write_sec(lba: int, data: bytes) -> None:
            img.seek(lba * 512)
            img.write(data)

        # MBR
        mbr = bytearray(512)
        struct.pack_into("<BBBBBBBBII", mbr, 446, 0x00, 0x20, 0x21, 0x00, 0x0C, 0xFE, 0xFF, 0xFF, part_lba, part_secs)
        struct.pack_into("<H", mbr, 510, 0xAA55)
        write_sec(0, bytes(mbr))

        # FAT32 VBR
        vbr = bytearray(512)
        vbr[0:3] = b"\xEB\x58\x90"
        vbr[3:11] = b"PANOTUNE"
        struct.pack_into("<HBHBHHBHHHIIII", vbr, 11,
                         512, 1, rsvd_secs, num_fats, 0, 0, 0xF8, 0, 63, 255, part_lba, part_secs, fat_secs, 0)
        struct.pack_into("<HHIHH", vbr, 40, 0, 0, 2, 1, 6)
        vbr[66] = 0x29
        struct.pack_into("<I11s8s", vbr, 67, 0x50540004, b"PANOTUNEUSB", b"FAT32   ")
        struct.pack_into("<H", vbr, 510, 0xAA55)
        write_sec(part_lba, bytes(vbr))

        # FAT table (1st sector covers clusters 0..127)
        fat_sec0 = bytearray(512)
        struct.pack_into("<IIII", fat_sec0, 0,
                         0x0FFFFFF8,  # 0: media
                         0x0FFFFFFF,  # 1: EOC
                         0x0FFFFFFF,  # 2: Root dir
                         0x0FFFFFFF)  # 3: /test_track1.wav (1 cluster)

        # Clusters 4..7 allocated for Long Track, panotune dir, modules dir, sample.pmod (maybe >1 cluster)
        wav_data = b"RIFF" + struct.pack("<I", 248) + b"WAVEfmt " + bytes((i & 0xFF) for i in range(240))
        flac_data = b"fLaC\x00\x00\x00\x22" + b"PANOTUNE_LFN_TEST_PAYLOAD"
        pmod_clus = (len(pmod_bytes) + 511) // 512

        # Cluster map:
        # 2: Root dir
        # 3: /test_track1.wav
        # 4: /Long Track Name Two.flac
        # 5: /panotune
        # 6: /panotune/modules
        # 7..(7+pmod_clus-1): /panotune/modules/sample.pmod
        struct.pack_into("<I", fat_sec0, 4 * 4, 0x0FFFFFFF)
        struct.pack_into("<I", fat_sec0, 5 * 4, 0x0FFFFFFF)
        struct.pack_into("<I", fat_sec0, 6 * 4, 0x0FFFFFFF)
        for k in range(pmod_clus):
            nxt = (7 + k + 1) if (k + 1 < pmod_clus) else 0x0FFFFFFF
            struct.pack_into("<I", fat_sec0, (7 + k) * 4, nxt)

        for fidx in range(num_fats):
            write_sec(part_lba + rsvd_secs + fidx * fat_secs, bytes(fat_sec0))

        data_lba = part_lba + rsvd_secs + num_fats * fat_secs

        # Cluster 2: Root Directory
        root = bytearray(512)
        pos = 0
        sfn1 = b"TEST_T~1WAV"
        e1 = make_lfn_entries("test_track1.wav", sfn1) + make_sfn_entry(sfn1, 0x20, 3, len(wav_data))
        root[pos:pos + len(e1)] = e1
        pos += len(e1)

        sfn2 = b"LONGTR~1FLA"
        e2 = make_lfn_entries("Long Track Name Two.flac", sfn2) + make_sfn_entry(sfn2, 0x20, 4, len(flac_data))
        root[pos:pos + len(e2)] = e2
        pos += len(e2)

        sfn3 = b"PANOTUNE   "
        e3 = make_sfn_entry(sfn3, 0x10, 5, 0)
        root[pos:pos + len(e3)] = e3
        write_sec(data_lba + (2 - 2), bytes(root))

        # Cluster 5: /panotune
        pdir = bytearray(512)
        pdir[0:32] = make_sfn_entry(b".          ", 0x10, 5, 0)
        pdir[32:64] = make_sfn_entry(b"..         ", 0x10, 2, 0)
        pdir[64:96] = make_sfn_entry(b"MODULES    ", 0x10, 6, 0)
        write_sec(data_lba + (5 - 2), bytes(pdir))

        # Cluster 6: /panotune/modules
        mdir = bytearray(512)
        mdir[0:32] = make_sfn_entry(b".          ", 0x10, 6, 0)
        mdir[32:64] = make_sfn_entry(b"..         ", 0x10, 5, 0)
        sfn_mod = b"SAMPLE  PMO"
        emod = make_lfn_entries("sample.pmod", sfn_mod) + make_sfn_entry(sfn_mod, 0x20, 7, len(pmod_bytes))
        mdir[64:64 + len(emod)] = emod
        write_sec(data_lba + (6 - 2), bytes(mdir))

        # File payloads
        write_sec(data_lba + (3 - 2), wav_data.ljust(512, b"\x00"))
        write_sec(data_lba + (4 - 2), flac_data.ljust(512, b"\x00"))
        for k in range(pmod_clus):
            chunk = pmod_bytes[k * 512 : (k + 1) * 512].ljust(512, b"\x00")
            write_sec(data_lba + (7 + k - 2), chunk)

    print(f"Generated {args.output} ({total_secs * 512 // (1024 * 1024)} MB FAT32, pmod={len(pmod_bytes)} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
