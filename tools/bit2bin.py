#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Extract raw FPGA configuration binary (gateware.bin) from a Xilinx .bit file."""

import argparse
import pathlib
import struct
import sys


def bit_to_bin(bit_bytes: bytes) -> tuple[dict[str, str], bytes]:
    if len(bit_bytes) < 16:
        raise ValueError("Input .bit file is too short")
    hdr_len = struct.unpack(">H", bit_bytes[0:2])[0]
    pos = 2 + hdr_len
    if pos + 2 > len(bit_bytes) or bit_bytes[pos:pos + 2] != b"\x00\x01":
        raise ValueError("Invalid Xilinx .bit header marker")
    pos += 2

    meta: dict[str, str] = {}
    raw: bytes | None = None
    while pos < len(bit_bytes):
        tag = chr(bit_bytes[pos])
        pos += 1
        if tag == "e":
            if pos + 4 > len(bit_bytes):
                raise ValueError("Truncated payload length in .bit")
            plen = struct.unpack(">I", bit_bytes[pos:pos + 4])[0]
            pos += 4
            if pos + plen > len(bit_bytes):
                raise ValueError("Truncated payload in .bit")
            raw = bit_bytes[pos:pos + plen]
            break
        if pos + 2 > len(bit_bytes):
            raise ValueError(f"Truncated TLV field '{tag}'")
        flen = struct.unpack(">H", bit_bytes[pos:pos + 2])[0]
        pos += 2
        if pos + flen > len(bit_bytes):
            raise ValueError(f"Truncated TLV data for '{tag}'")
        meta[tag] = bit_bytes[pos:pos + flen].rstrip(b"\x00").decode("ascii", errors="replace")
        pos += flen

    if raw is None or len(raw) < 64:
        raise ValueError("Missing bitstream payload field 'e'")
    if (len(raw) % 4) != 0:
        raise ValueError(f"Bitstream length {len(raw)} is not 32-bit word aligned")
    if b"\xaa\x99\x55\x66" not in raw[:256]:
        raise ValueError("Missing Xilinx sync word 0xAA995566 in bitstream header")
    return meta, raw


def main() -> int:
    ap = argparse.ArgumentParser(description="Extract raw gateware.bin from Xilinx .bit")
    ap.add_argument("input", help="Input Xilinx .bit file")
    ap.add_argument("-o", "--output", required=True, help="Output raw .bin path")
    args = ap.parse_args()

    meta, raw = bit_to_bin(pathlib.Path(args.input).read_bytes())
    out_p = pathlib.Path(args.output)
    out_p.parent.mkdir(parents=True, exist_ok=True)
    out_p.write_bytes(raw)
    print(f"Extracted {out_p}: {len(raw)} B (part={meta.get('b', '?')}, date={meta.get('c', '?')} {meta.get('d', '')})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
