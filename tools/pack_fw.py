#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""PanoTune Firmware Packer: LZ4 block compression, PTFW header, and M25P80 flash image builder."""

import argparse
import struct
import sys
import zlib

PTFW_MAGIC = 0x57465450  # "PTFW"
PTFW_VERSION = 1
PTFW_HEADER_SIZE = 32
MAX_FW_SLOT_BYTES = 192 * 1024  # 196,608 bytes (sectors 12..14 of M25P80)
FW_FLASH_OFFSET = 0x0C0000
FLASH_SIZE = 1024 * 1024


def lz4_compress_block(src: bytes) -> bytes:
    """Clean-room pure-Python LZ4 raw block compressor (compatible with standard LZ4 block decoder)."""
    n = len(src)
    if n == 0:
        return b""
    if n < 13:
        # Emit single literal sequence
        out = bytearray()
        token = min(n, 15) << 4
        out.append(token)
        if n >= 15:
            rem = n - 15
            while rem >= 255:
                out.append(255)
                rem -= 255
            out.append(rem)
        out.extend(src)
        return bytes(out)

    out = bytearray()
    ht = {}
    anchor = 0
    pos = 0
    limit = n - 12  # Last 5 bytes must be literals, min match 4

    def write_len(buf: bytearray, length: int) -> None:
        while length >= 255:
            buf.append(255)
            length -= 255
        buf.append(length)

    while pos <= limit:
        seq = src[pos:pos + 4]
        ref = ht.get(seq)
        ht[seq] = pos
        if ref is not None and 0 < (pos - ref) <= 65535 and src[ref:ref + 4] == seq:
            # Found match; extend forward up to n - 5
            match_len = 4
            max_end = n - 5
            while (pos + match_len) < max_end and src[ref + match_len] == src[pos + match_len]:
                match_len += 1

            lit_len = pos - anchor
            offset = pos - ref

            lit_nib = 15 if lit_len >= 15 else lit_len
            ml_minus4 = match_len - 4
            ml_nib = 15 if ml_minus4 >= 15 else ml_minus4
            out.append((lit_nib << 4) | ml_nib)
            if lit_len >= 15:
                write_len(out, lit_len - 15)
            out.extend(src[anchor:pos])
            out.extend(struct.pack("<H", offset))
            if ml_minus4 >= 15:
                write_len(out, ml_minus4 - 15)

            pos += match_len
            anchor = pos
            if pos <= limit:
                ht[src[pos - 2:pos + 2]] = pos - 2
        else:
            pos += 1

    # Trailing literals (required by LZ4 block spec)
    lit_len = n - anchor
    lit_nib = 15 if lit_len >= 15 else lit_len
    out.append(lit_nib << 4)
    if lit_len >= 15:
        write_len(out, lit_len - 15)
    out.extend(src[anchor:n])
    return bytes(out)


def lz4_decompress_block(src: bytes, expected_len: int) -> bytes:
    """Reference verifier for LZ4 raw block format."""
    out = bytearray()
    i = 0
    n = len(src)
    while i < n:
        token = src[i]
        i += 1
        lit_len = token >> 4
        if lit_len == 15:
            while True:
                b = src[i]
                i += 1
                lit_len += b
                if b != 255:
                    break
        out.extend(src[i:i + lit_len])
        i += lit_len
        if i >= n:
            break
        offset = struct.unpack_from("<H", src, i)[0]
        i += 2
        if offset == 0 or offset > len(out):
            raise ValueError(f"Invalid LZ4 offset {offset}")
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while True:
                b = src[i]
                i += 1
                match_len += b
                if b != 255:
                    break
        for _ in range(match_len):
            out.append(out[-offset])
    if len(out) != expected_len:
        raise ValueError(f"LZ4 length mismatch: got {len(out)}, expected {expected_len}")
    return bytes(out)


def build_ptfw(fw_bytes: bytes, load_addr: int, entry_addr: int,
               use_lz4: bool, corrupt_crc: bool) -> bytes:
    if not fw_bytes:
        raise ValueError("Empty firmware binary")
    if len(fw_bytes) > 1024 * 1024:
        raise ValueError("Uncompressed firmware exceeds 1 MB LPDDR boot window")

    payload = lz4_compress_block(fw_bytes) if use_lz4 else fw_bytes
    if use_lz4:
        # Self-verify round-trip before packing
        check = lz4_decompress_block(payload, len(fw_bytes))
        if check != fw_bytes:
            raise AssertionError("LZ4 round-trip mismatch")

    total_slot = PTFW_HEADER_SIZE + len(payload)
    if total_slot > MAX_FW_SLOT_BYTES:
        raise ValueError(
            f"Compressed firmware ({total_slot} B) exceeds 192 KB SPI slot ({MAX_FW_SLOT_BYTES} B)"
        )

    flags = 1 if use_lz4 else 0
    payload_crc = zlib.crc32(fw_bytes) & 0xFFFFFFFF
    if corrupt_crc:
        payload_crc ^= 0x12345678

    hdr_wo_crc = struct.pack(
        "<IHHIIIII",
        PTFW_MAGIC,
        PTFW_VERSION,
        flags,
        len(payload),
        len(fw_bytes),
        load_addr,
        entry_addr,
        payload_crc,
    )
    header_crc = zlib.crc32(hdr_wo_crc) & 0xFFFFFFFF
    return hdr_wo_crc + struct.pack("<I", header_crc) + payload


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack PanoTune firmware into PTFW & M25P80 flash image.")
    ap.add_argument("input", help="Input raw firmware .bin")
    ap.add_argument("-o", "--output", required=True, help="Output .ptfw file")
    ap.add_argument("--load-addr", type=lambda x: int(x, 0), default=0x40000000)
    ap.add_argument("--entry-addr", type=lambda x: int(x, 0), default=0x40000000)
    ap.add_argument("--raw", action="store_true", help="Disable LZ4 compression")
    ap.add_argument("--corrupt-crc", action="store_true", help="Flip payload CRC32 for negative tests")
    ap.add_argument("--flash-bin", help="Optional 1 MB M25P80 binary output with PTFW at 0x0C0000")
    ap.add_argument("--flash-hex", help="Optional M25P80 byte hex output (1 byte/line) for $readmemh")
    ap.add_argument("--g2", action="store_true", help="Emit sparse G2 16 MB M25P128 $readmemh (@8c000d MAC + @900000 PTFW)")
    ap.add_argument("--factory-mac", default="ca:fe:02", help="3-byte G2 factory MAC suffix (hex colon-separated)")
    args = ap.parse_args()

    with open(args.input, "rb") as f:
        fw_bytes = f.read()

    ptfw = build_ptfw(
        fw_bytes,
        load_addr=args.load_addr,
        entry_addr=args.entry_addr,
        use_lz4=not args.raw,
        corrupt_crc=args.corrupt_crc,
    )

    with open(args.output, "wb") as f:
        f.write(ptfw)

    ratio = 100.0 * len(ptfw) / len(fw_bytes)
    print(
        f"Packed {args.input}: raw={len(fw_bytes)} B -> ptfw={len(ptfw)} B "
        f"({ratio:.1f}%), limit={MAX_FW_SLOT_BYTES} B"
    )

    if args.flash_bin or args.flash_hex:
        if args.g2:
            if args.flash_hex:
                mac_parts = [int(x, 16) for x in args.factory_mac.replace("-", ":").split(":")]
                if len(mac_parts) != 3:
                    raise SystemExit("--factory-mac must have 3 bytes (e.g. ca:fe:02)")
                with open(args.flash_hex, "w", encoding="ascii") as f:
                    f.write("@8c000d\n")
                    for b in mac_parts:
                        f.write(f"{b:02x}\n")
                    f.write("@900000\n")
                    for b in ptfw:
                        f.write(f"{b:02x}\n")
        else:
            flash = bytearray([0xFF] * FLASH_SIZE)
            flash[FW_FLASH_OFFSET:FW_FLASH_OFFSET + len(ptfw)] = ptfw
            if args.flash_bin:
                with open(args.flash_bin, "wb") as f:
                    f.write(flash)
            if args.flash_hex:
                # Emit full 1 MB byte-per-line hex for Verilog M25P80 model
                with open(args.flash_hex, "w", encoding="ascii") as f:
                    for b in flash:
                        f.write(f"{b:02x}\n")

    return 0


if __name__ == "__main__":
    sys.exit(main())
