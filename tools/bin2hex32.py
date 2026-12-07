#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a raw little-endian binary into a padded 32-bit word hex file for $readmemh."""

import argparse
import struct
import sys


def main() -> int:
    ap = argparse.ArgumentParser(description="Convert .bin to 32-bit word .hex for Verilog BRAM init.")
    ap.add_argument("input", help="Input binary file")
    ap.add_argument("-o", "--output", required=True, help="Output hex file")
    ap.add_argument("--words", type=int, default=2048, help="Total 32-bit words (default 2048 = 8 KB)")
    args = ap.parse_args()

    with open(args.input, "rb") as f:
        data = f.read()

    max_bytes = args.words * 4
    if len(data) > max_bytes:
        print(f"ERROR: {args.input} is {len(data)} bytes, exceeds {max_bytes} bytes", file=sys.stderr)
        return 1

    padded = data + b"\x00" * (max_bytes - len(data))
    with open(args.output, "w", encoding="ascii") as f:
        for i in range(0, max_bytes, 4):
            word = struct.unpack_from("<I", padded, i)[0]
            f.write(f"{word:08x}\n")

    print(f"Generated {args.output}: {len(data)} / {max_bytes} bytes used ({100.0 * len(data) / max_bytes:.1f}%)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
