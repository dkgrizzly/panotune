#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate an ephemeral RSA-2048 test PKI and a 34 MB FAT32 + MBR USB image for M18 Verilator."""

import argparse
import os
import struct
import subprocess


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


def generate_ephemeral_pki(cert_dir: str) -> bytes:
    os.makedirs(cert_dir, exist_ok=True)
    ca_key = os.path.join(cert_dir, "ca.key")
    ca_crt = os.path.join(cert_dir, "ca.pem")
    srv_key = os.path.join(cert_dir, "srv.key")
    srv_csr = os.path.join(cert_dir, "srv.csr")
    srv_crt = os.path.join(cert_dir, "srv.pem")
    ext_cfg = os.path.join(cert_dir, "srv.ext")

    if not (os.path.exists(ca_crt) and os.path.exists(srv_crt) and os.path.exists(srv_key)):
        subprocess.run(
            ["openssl", "genrsa", "-out", ca_key, "2048"],
            check=True,
        )
        subprocess.run(
            [
                "openssl", "req", "-x509", "-new", "-key", ca_key,
                "-sha256", "-days", "3650",
                "-subj", "/CN=PanoTune M18 Verilator CA",
                "-addext", "basicConstraints=critical,CA:TRUE",
                "-addext", "keyUsage=critical,keyCertSign,cRLSign",
                "-out", ca_crt,
            ],
            check=True,
        )
        subprocess.run(
            ["openssl", "genrsa", "-out", srv_key, "2048"],
            check=True,
        )
        subprocess.run(
            [
                "openssl", "req", "-new", "-key", srv_key,
                "-subj", "/CN=radio.panotune.test",
                "-out", srv_csr,
            ],
            check=True,
        )
        with open(ext_cfg, "w") as ef:
            ef.write(
                "basicConstraints=critical,CA:FALSE\n"
                "keyUsage=critical,digitalSignature,keyAgreement\n"
                "extendedKeyUsage=serverAuth\n"
                "subjectAltName=DNS:radio.panotune.test\n"
            )
        subprocess.run(
            [
                "openssl", "x509", "-req", "-in", srv_csr,
                "-CA", ca_crt, "-CAkey", ca_key, "-CAcreateserial",
                "-out", srv_crt, "-days", "3650", "-sha256", "-extfile", ext_cfg,
            ],
            check=True,
        )

    with open(ca_crt, "rb") as cf:
        return cf.read()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--output", default="build/test_usb_m18.img")
    ap.add_argument("--build-dir", default="build")
    args = ap.parse_args()

    cert_dir = os.path.join(args.build_dir, "m18_certs")
    ca_pem = generate_ephemeral_pki(cert_dir)

    file_specs = [
        ("enabled", "tls.pmod",     b"TLS     PMO", open(os.path.join(args.build_dir, "tls.pmod"), "rb").read()),
        ("enabled", "icecast.pmod", b"ICECAST PMO", open(os.path.join(args.build_dir, "icecast.pmod"), "rb").read()),
        ("enabled", "mp3.pmod",     b"MP3     PMO", open(os.path.join(args.build_dir, "mp3.pmod"), "rb").read()),
        ("ssl",     "test-ca.pem",  b"TEST-CA PEM", ca_pem),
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

        fat = bytearray(fat_secs * 512)
        struct.pack_into("<IIIIII", fat, 0, 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF, 0x0FFFFFFF, 0x0FFFFFFF, 0x0FFFFFFF)

        next_clus = 6
        placed = []
        for folder, name, sfn11, data in file_specs:
            nclus = max(1, (len(data) + 511) // 512)
            first_c = next_clus
            for k in range(nclus):
                c = first_c + k
                nxt = (c + 1) if (k + 1 < nclus) else 0x0FFFFFFF
                struct.pack_into("<I", fat, c * 4, nxt)
                chunk = data[k * 512 : (k + 1) * 512].ljust(512, b"\x00")
                write_sec(data_lba + (c - 2), chunk)
            next_clus += nclus
            placed.append((folder, name, sfn11, first_c, len(data)))

        for fidx in range(num_fats):
            fat_base = part_lba + rsvd_secs + fidx * fat_secs
            for s in range(fat_secs):
                sec_slice = bytes(fat[s * 512 : (s + 1) * 512])
                if any(sec_slice):
                    write_sec(fat_base + s, sec_slice)

        root = bytearray(512)
        e_en = make_lfn_entries("pmods", b"PMODS      ") + make_sfn_entry(b"PMODS      ", 0x10, 3, 0)
        e_dis = make_lfn_entries("pmods-disabled", b"PMODS-~1   ") + make_sfn_entry(b"PMODS-~1   ", 0x10, 4, 0)
        e_ssl = make_lfn_entries("ssl", b"SSL        ") + make_sfn_entry(b"SSL        ", 0x10, 5, 0)
        root[0 : len(e_en)] = e_en
        p = len(e_en)
        root[p : p + len(e_dis)] = e_dis
        p += len(e_dis)
        root[p : p + len(e_ssl)] = e_ssl
        write_sec(data_lba + (2 - 2), bytes(root))

        def init_dir(cnum: int) -> bytearray:
            d = bytearray(512)
            d[0:32] = make_sfn_entry(b".          ", 0x10, cnum, 0)
            d[32:64] = make_sfn_entry(b"..         ", 0x10, 2, 0)
            return d

        dirs = {"enabled": init_dir(3), "disabled": init_dir(4), "ssl": init_dir(5)}
        pos = {"enabled": 64, "disabled": 64, "ssl": 64}
        cnum_map = {"enabled": 3, "disabled": 4, "ssl": 5}

        for folder, name, sfn11, first_c, sz in placed:
            ent = make_lfn_entries(name, sfn11) + make_sfn_entry(sfn11, 0x20, first_c, sz)
            p = pos[folder]
            dirs[folder][p : p + len(ent)] = ent
            pos[folder] = p + len(ent)

        for folder, d in dirs.items():
            write_sec(data_lba + (cnum_map[folder] - 2), bytes(d))

    print(f"Generated {args.output} ({len(file_specs)} M18 test files across /pmods, /ssl; ca={len(ca_pem)} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
