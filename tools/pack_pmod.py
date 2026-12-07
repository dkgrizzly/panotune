#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Wrap an RV32IMC relocatable ELF (.o) into a PanoTune .pmod container with CRC32."""

import argparse
import struct
import zlib

PMOD_MAGIC = 0x444F4D50  # "PMOD"
PMOD_ABI_VER = 1


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack RV32 ELF object into .pmod")
    ap.add_argument("input", help="Input ELF32 ET_REL (.o)")
    ap.add_argument("-o", "--output", required=True, help="Output .pmod file")
    args = ap.parse_args()

    with open(args.input, "rb") as f:
        elf = f.read()

    crc = zlib.crc32(elf) & 0xFFFFFFFF
    hdr = struct.pack("<IHHII", PMOD_MAGIC, PMOD_ABI_VER, 0, len(elf), crc)
    with open(args.output, "wb") as f:
        f.write(hdr)
        f.write(elf)

    print(f"Packed {args.input}: elf={len(elf)} B -> pmod={len(hdr) + len(elf)} B crc=0x{crc:08X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
