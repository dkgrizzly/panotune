#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unified Network Flash & Discovery Utility for Pano Logic G1 / PanoTune.

Supports:
  1. Panologic factory TNP/EP0 UDP protocol (:8320 source -> :8321 DGRAM discovery,
     :8321 reliable stream) for initial installation of build/gateware.bin (+ net_app.ptfw
     / PTCF) onto stock factory thin clients without JTAG.
  2. Native PanoTune HTTP REST flash protocol (/api/flash/*) for upgrading
     gateware (board-specific offset) and/or application firmware (0x0C0000) over Ethernet,
     preserving the 0x0F0000 PTCF config sector.
  3. PanoTune UDP :5054 netboot (net_boot) for RAM-booted / flashless devices.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import select
import socket
import struct
import sys
import time
import urllib.error
import urllib.request
import zlib

# PanoTune UDP :5054 / :5055 constants (matches fw/boot/eth_netboot.c)
PT_UDP_PORT = 5054
PT_CMD_DISCOVER = 0x01
PT_CMD_BOOT_BEGIN = 0x10
PT_CMD_BOOT_DATA = 0x11
PT_CMD_BOOT_EXEC = 0x12
PT_HDR_FMT = "<2sBBIII"
PT_HDR_SIZE = struct.calcsize(PT_HDR_FMT)

# Panologic factory TNP / EP0 constants (:8320 source -> :8321 target)
TNP_DISCOVER_SRC_PORT = 8320
TNP_STREAM_PORT = 8321
TNP_DISCOVER_PORT = TNP_STREAM_PORT

TNP_FLAG_SYN = 0x80
TNP_FLAG_ACK = 0x40
TNP_FLAG_NACK = 0x20
TNP_FLAG_RST = 0x10
TNP_FLAG_DGRAM = 0x08

EP0_OP_CFG_READ = 0
EP0_OP_CFG_WRITE = 1
EP0_OP_CFG_READ_RESP = 2
EP0_OP_MEM_READ = 3
EP0_OP_MEM_WRITE = 4
EP0_OP_MEM_READ_RESP = 5

PTFW_MAGIC = 0x57465450  # "PTFW"
PTFW_HEADER_SIZE = 32
PTCF_MAGIC = 0x46435450  # "PTCF"
PTCF_VERSION = 1

GATEWARE_BYTE_OFF = 0x000000
GATEWARE_MAX_BYTES = 0x0C0000
APP_BYTE_OFF = 0x0C0000
APP_MAX_BYTES = 0x030000
CONFIG_BYTE_OFF = 0x0F0000


def fmt_ip(u32: int) -> str:
    return ".".join(str((u32 >> s) & 0xFF) for s in (24, 16, 8, 0))


def parse_mac_str(s: str) -> bytes:
    cleaned = s.strip().replace("-", ":")
    parts = cleaned.split(":")
    if len(parts) != 6:
        raise ValueError(f"Invalid MAC address: {s!r}")
    out = bytes(int(p, 16) for p in parts)
    if (out[0] & 0x01) != 0 or out == b"\x00" * 6:
        raise ValueError(f"Invalid unicast non-zero MAC address: {s!r}")
    return out


def fmt_mac(b: bytes) -> str:
    return ":".join(f"{x:02X}" for x in b[:6])


def parse_bit_header(data: bytes):
    """Parse a Xilinx .bit file header (from panog2_ldr tools/s6_multiboot_dump.py).

    Return (info dict, offset of raw config data), or (None, 0) if data has no
    valid .bit header. info holds design/part/date/time and data_length."""
    if len(data) < 13 or data[0:2] != b"\x00\x09":
        return None, 0
    pos = 2 + 9          # 16-bit length 9, then 9 bytes of magic
    pos += 2             # 16-bit 0x0001
    info = {}
    names = {b"a": "design", b"b": "part", b"c": "date", b"d": "time"}
    while pos < len(data):
        key = data[pos:pos + 1]
        pos += 1
        if key == b"e":
            if pos + 4 > len(data):
                return None, 0
            (n,) = struct.unpack(">I", data[pos:pos + 4])
            pos += 4
            info["data_length"] = n
            return info, pos
        if key not in names or pos + 2 > len(data):
            return None, 0
        (n,) = struct.unpack(">H", data[pos:pos + 2])
        pos += 2
        info[names[key]] = data[pos:pos + n].rstrip(b"\x00").decode("latin-1")
        pos += n
    return None, 0


def validate_gateware(data: bytes, max_bytes: int = GATEWARE_MAX_BYTES, hdr_len: int = 0) -> None:
    if len(data) < 64 or len(data) > max_bytes:
        raise ValueError(f"Gateware size {len(data)} out of range [64, {max_bytes}]")
    if b"\xaa\x99\x55\x66" not in data[hdr_len:hdr_len + 256]:
        raise ValueError("Gateware image missing Xilinx sync word 0xAA995566 (pass build/gateware.bin, not .bit)")


def _lz4_decompress_block(src: bytes, expected_len: int) -> bytes:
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
        raise ValueError(f"PTFW LZ4 size mismatch: got {len(out)}, expected {expected_len}")
    return bytes(out)


def validate_ptfw(data: bytes, max_bytes: int = APP_MAX_BYTES) -> tuple[int, int]:
    if len(data) < PTFW_HEADER_SIZE or len(data) > max_bytes:
        raise ValueError(f"App image size {len(data)} out of range [{PTFW_HEADER_SIZE}, {max_bytes}]")
    magic, ver, flags, comp_sz, uncomp_sz, load_addr, entry_addr, pay_crc, hdr_crc = struct.unpack(
        "<IHHIIIIII", data[:PTFW_HEADER_SIZE]
    )
    if magic != PTFW_MAGIC or ver != 1:
        raise ValueError(f"Invalid PTFW magic/version (0x{magic:08X} v{ver})")
    if (zlib.crc32(data[:PTFW_HEADER_SIZE - 4]) & 0xFFFFFFFF) != hdr_crc:
        raise ValueError("PTFW header CRC32 mismatch")
    if comp_sz == 0 or PTFW_HEADER_SIZE + comp_sz != len(data):
        raise ValueError(f"PTFW length mismatch (hdr comp_size={comp_sz}, file={len(data)})")
    if uncomp_sz == 0 or uncomp_sz > 0x100000 or (load_addr & 3) != 0 or entry_addr < load_addr:
        raise ValueError("Invalid PTFW uncomp_size/load/entry metadata")
    payload = data[PTFW_HEADER_SIZE:]
    raw = _lz4_decompress_block(payload, uncomp_sz) if (flags & 1) else payload
    if (zlib.crc32(raw) & 0xFFFFFFFF) != pay_crc:
        raise ValueError("PTFW decompressed payload CRC32 mismatch")
    return comp_sz, uncomp_sz


def build_ptcf_v1(mac: bytes, flags: int = 0, ip: int = 0, mask: int = 0, gw: int = 0) -> bytes:
    if len(mac) != 6 or (mac[0] & 0x01) != 0 or mac == b"\x00" * 6:
        raise ValueError("Invalid MAC for PTCF")
    head = struct.pack("<IHH6sHIII", PTCF_MAGIC, PTCF_VERSION, flags, mac, 0, ip, mask, gw)
    crc = zlib.crc32(head) & 0xFFFFFFFF
    return head + struct.pack("<I", crc)


# ---------------------------------------------------------------------------
# Panologic TNP / EP0 Codec
# ---------------------------------------------------------------------------
def tnp_pack_hdr(flags: int, seq: int, ack: int, param: int = 0) -> bytes:
    w1 = ((seq & 0xFFF) << 4) | ((ack >> 8) & 0xF)
    w2 = ((ack & 0xFF) << 8) | ((param >> 16) & 0xFF)
    w3 = param & 0xFFFF
    return struct.pack(">BBHHH", 1, flags & 0xFF, w1, w2, w3)


def tnp_unpack_hdr(pkt: bytes) -> tuple[int, int, int, int, bytes]:
    if len(pkt) < 8:
        raise ValueError("Short TNP packet")
    ver, flags, w1, w2, w3 = struct.unpack(">BBHHH", pkt[:8])
    if ver != 1:
        raise ValueError(f"Unsupported TNP version {ver}")
    seq = (w1 >> 4) & 0xFFF
    ack = ((w1 & 0xF) << 8) | ((w2 >> 8) & 0xFF)
    param = ((w2 & 0xFF) << 16) | w3
    return flags, seq, ack, param, pkt[8:]


def tnp_seq_sub(a: int, b: int) -> int:
    d = (a - b) & 0xFFF
    return d - 0x1000 if d > 0x7FF else d


def tnp_pack_ep_msg(ep: int, payload: bytes) -> bytes:
    hdr = ((ep & 0x1F) << 11) | (len(payload) & 0x7FF)
    return struct.pack(">H", hdr) + payload


def tnp_unpack_ep_msgs(buf: bytes) -> list[tuple[int, bytes]]:
    out = []
    pos = 0
    while pos + 2 <= len(buf):
        hdr = struct.unpack(">H", buf[pos:pos + 2])[0]
        pos += 2
        ep = (hdr >> 11) & 0x1F
        mlen = hdr & 0x7FF
        if pos + mlen > len(buf):
            break
        out.append((ep, buf[pos:pos + mlen]))
        pos += mlen
    return out


def ep0_pack_msg(op: int, addr: int, tid: int, words: list[int] | None = None) -> bytes:
    nwords = len(words) if words else 1
    if nwords < 1 or nwords > 16:
        raise ValueError("EP0 nwords must be 1..16")
    b0 = ((op & 0xF) << 4) | ((nwords - 1) & 0xF)
    hdr = struct.pack(
        ">BBBBH",
        b0,
        (addr >> 16) & 0xFF,
        (addr >> 8) & 0xFF,
        addr & 0xFF,
        tid & 0xFFFF,
    )
    if words and op in (EP0_OP_CFG_WRITE, EP0_OP_MEM_WRITE):
        hdr += struct.pack(f">{len(words)}I", *(w & 0xFFFFFFFF for w in words))
    return hdr


def ep0_unpack_msg(msg: bytes) -> tuple[int, int, int, list[int]]:
    if len(msg) < 6:
        raise ValueError("Short EP0 message")
    b0, a2, a1, a0, tid = struct.unpack(">BBBBH", msg[:6])
    op = (b0 >> 4) & 0xF
    nwords = (b0 & 0xF) + 1
    addr = (a2 << 16) | (a1 << 8) | a0
    words: list[int] = []
    pos = 6
    while len(words) < nwords and pos + 4 <= len(msg):
        words.append(struct.unpack(">I", msg[pos:pos + 4])[0])
        pos += 4
    return op, addr, tid, words


class FactoryTnpClient:
    """Clean-room Panologic TNP stream + EP0 register client (UDP :8321)."""

    def __init__(self, host: str, port: int = TNP_STREAM_PORT, timeout: float = 2.0):
        self.host = host
        self.port = port
        self.timeout = timeout
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(0.25)
        self.tx_seq = 0
        self.rx_seq = 0
        self.tid = 1
        self.connected = False
        self._stash: list[tuple[int, bytes]] = []

    def close(self) -> None:
        if self.connected:
            try:
                pkt = tnp_pack_hdr(TNP_FLAG_RST, self.tx_seq, self.rx_seq)
                self.sock.sendto(pkt, (self.host, self.port))
            except OSError:
                pass
            self.connected = False
        self.sock.close()

    def connect(self) -> None:
        deadline = time.monotonic() + self.timeout
        syn_seq = self.tx_seq
        while time.monotonic() < deadline:
            pkt = tnp_pack_hdr(TNP_FLAG_SYN, syn_seq, 0)
            self.sock.sendto(pkt, (self.host, self.port))
            try:
                raw, _ = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            try:
                flags, rseq, _rack, _, _ = tnp_unpack_hdr(raw)
            except ValueError:
                continue
            if (flags & (TNP_FLAG_SYN | TNP_FLAG_ACK)) == (TNP_FLAG_SYN | TNP_FLAG_ACK):
                self.tx_seq = (syn_seq + 1) & 0xFFF
                self.rx_seq = rseq
                ack_pkt = tnp_pack_hdr(TNP_FLAG_ACK, self.tx_seq, self.rx_seq)
                self.sock.sendto(ack_pkt, (self.host, self.port))
                self.connected = True
                return
            if flags & TNP_FLAG_RST:
                raise RuntimeError("Peer rejected TNP connection (RST)")
            # Clear stale session state if a non-SYN, non-RST packet arrives in SYN_SENT
            self.sock.sendto(tnp_pack_hdr(TNP_FLAG_RST, syn_seq, 0), (self.host, self.port))
        raise TimeoutError(f"TNP SYN timeout connecting to {self.host}:{self.port}")

    def _recv_tnp_step(self, pkt_seq: int, acked: bool, wait_until: float) -> tuple[bool, list[tuple[int, bytes]]]:
        """Receive one UDP packet and update cumulative ACK / rx_seq state."""
        self.sock.settimeout(max(0.02, wait_until - time.monotonic()))
        raw, _ = self.sock.recvfrom(2048)
        flags, rseq, rack, _, payload = tnp_unpack_hdr(raw)
        if flags & TNP_FLAG_RST:
            self.connected = False
            raise RuntimeError("Peer sent TNP RST")
        if not acked and (flags & TNP_FLAG_ACK) and tnp_seq_sub(rack, pkt_seq) >= 0:
            acked = True
        if not payload:
            return acked, []
        diff = tnp_seq_sub(rseq, self.rx_seq)
        if diff == 1:
            self.rx_seq = rseq
            self.sock.sendto(tnp_pack_hdr(TNP_FLAG_ACK, self.tx_seq, self.rx_seq), (self.host, self.port))
            return acked, tnp_unpack_ep_msgs(payload)
        if diff <= 0:
            # Duplicate packet: re-ack with last contiguous rx_seq
            self.sock.sendto(tnp_pack_hdr(TNP_FLAG_ACK, self.tx_seq, self.rx_seq), (self.host, self.port))
        else:
            # Out-of-order packet: request retransmission starting after rx_seq
            self.sock.sendto(
                tnp_pack_hdr(TNP_FLAG_NACK, self.tx_seq, (self.rx_seq + 1) & 0xFFF),
                (self.host, self.port),
            )
        return acked, []

    def _ep0_tx_rx(self, op: int, addr: int, words: list[int] | None = None, want_resp: bool = False) -> list[int]:
        if not self.connected:
            raise RuntimeError("Not connected")
        tid = self.tid
        self.tid = (self.tid + 1) & 0xFFFF
        req = ep0_pack_msg(op, addr, tid, words)
        seq = self.tx_seq
        self.tx_seq = (seq + 1) & 0xFFF
        pkt = tnp_pack_hdr(TNP_FLAG_ACK, seq, self.rx_seq) + tnp_pack_ep_msg(0, req)

        deadline = time.monotonic() + self.timeout
        acked = False
        matched_rwords: list[int] | None = None
        while time.monotonic() < deadline:
            if not acked:
                self.sock.sendto(pkt, (self.host, self.port))
            wait_until = min(deadline, time.monotonic() + 0.25)
            while time.monotonic() < wait_until:
                if want_resp:
                    if matched_rwords is None:
                        for idx, (ep, emsg) in enumerate(self._stash):
                            if ep != 0:
                                continue
                            rop, _raddr, rtid, rwords = ep0_unpack_msg(emsg)
                            if rtid == tid and rop in (EP0_OP_CFG_READ_RESP, EP0_OP_MEM_READ_RESP):
                                self._stash.pop(idx)
                                matched_rwords = rwords
                                break
                    if acked and matched_rwords is not None:
                        return matched_rwords
                elif acked:
                    return []

                try:
                    acked, msgs = self._recv_tnp_step(seq, acked, wait_until)
                except socket.timeout:
                    break
                except ValueError:
                    continue

                for ep, emsg in msgs:
                    if ep != 0:
                        self._stash.append((ep, emsg))
                        continue
                    rop, _raddr, rtid, rwords = ep0_unpack_msg(emsg)
                    if want_resp and matched_rwords is None and rtid == tid and rop in (
                        EP0_OP_CFG_READ_RESP, EP0_OP_MEM_READ_RESP
                    ):
                        matched_rwords = rwords
                    else:
                        self._stash.append((ep, emsg))

                if want_resp:
                    if acked and matched_rwords is not None:
                        return matched_rwords
                elif acked:
                    return []
        raise TimeoutError(f"EP0 timeout op={op} addr=0x{addr:X} tid={tid}")

    def cfg_read(self, reg: int) -> int:
        res = self._ep0_tx_rx(EP0_OP_CFG_READ, reg, want_resp=True)
        return res[0] if res else 0

    def mem_read(self, addr: int) -> int:
        res = self._ep0_tx_rx(EP0_OP_MEM_READ, addr, want_resp=True)
        return res[0] if res else 0

    def mem_write(self, addr: int, val: int) -> None:
        self._ep0_tx_rx(EP0_OP_MEM_WRITE, addr, [val & 0xFFFFFFFF], want_resp=False)

    def get_mac(self) -> bytes:
        hi = self.cfg_read(0x10)
        lo = self.cfg_read(0x11)
        return struct.pack(">HI", hi & 0xFFFF, lo & 0xFFFFFFFF)

    def spi_read_word(self, word_addr: int) -> int:
        self.mem_write(0x5001, 0x80000000 | (word_addr & 0xFFFFFF))
        return self.mem_read(0x5000)

    def spi_read_words(self, start_word: int, count: int, batch: int = 32) -> list[int]:
        if not self.connected:
            raise RuntimeError("Not connected")
        batch = max(1, min(64, int(batch)))
        out: list[int] = []
        pos = 0
        while pos < count:
            n = min(batch, count - pos)
            tid_to_idx: dict[int, int] = {}
            ep_chunks = bytearray()
            for i in range(n):
                waddr = 0x80000000 | ((start_word + pos + i) & 0xFFFFFF)
                tid_w = self.tid
                self.tid = (self.tid + 1) & 0xFFFF
                tid_r = self.tid
                self.tid = (self.tid + 1) & 0xFFFF
                tid_to_idx[tid_r] = i
                ep_chunks.extend(tnp_pack_ep_msg(0, ep0_pack_msg(EP0_OP_MEM_WRITE, 0x5001, tid_w, [waddr])))
                ep_chunks.extend(tnp_pack_ep_msg(0, ep0_pack_msg(EP0_OP_MEM_READ, 0x5000, tid_r, None)))

            seq = self.tx_seq
            self.tx_seq = (seq + 1) & 0xFFF
            pkt = tnp_pack_hdr(TNP_FLAG_ACK, seq, self.rx_seq) + bytes(ep_chunks)
            results: list[int | None] = [None] * n
            remaining = n
            deadline = time.monotonic() + max(self.timeout, 3.0)
            acked = False
            while (remaining > 0 or not acked) and time.monotonic() < deadline:
                if not acked:
                    self.sock.sendto(pkt, (self.host, self.port))
                wait_until = min(deadline, time.monotonic() + 0.25)
                while (remaining > 0 or not acked) and time.monotonic() < wait_until:
                    try:
                        acked, msgs = self._recv_tnp_step(seq, acked, wait_until)
                    except socket.timeout:
                        break
                    except ValueError:
                        continue
                    for ep, emsg in msgs:
                        if ep != 0:
                            self._stash.append((ep, emsg))
                            continue
                        rop, _raddr, rtid, rwords = ep0_unpack_msg(emsg)
                        if rop == EP0_OP_MEM_READ_RESP and rtid in tid_to_idx and rwords:
                            ridx = tid_to_idx[rtid]
                            if results[ridx] is None:
                                results[ridx] = rwords[0]
                                remaining -= 1
                        else:
                            self._stash.append((ep, emsg))
            if remaining > 0:
                raise TimeoutError(f"Batched SPI read timeout at word 0x{start_word + pos:06X} (missing {remaining}/{n})")
            out.extend(int(x) for x in results)  # type: ignore[arg-type]
            pos += n
        return out

    def _ep0_send_writes(self, writes: list[tuple[int, int]]) -> None:
        if not self.connected:
            raise RuntimeError("Not connected")
        ep_chunks = bytearray()
        for addr, val in writes:
            tid = self.tid
            self.tid = (self.tid + 1) & 0xFFFF
            ep_chunks.extend(tnp_pack_ep_msg(0, ep0_pack_msg(EP0_OP_MEM_WRITE, addr, tid, [val & 0xFFFFFFFF])))
        seq = self.tx_seq
        self.tx_seq = (seq + 1) & 0xFFF
        pkt = tnp_pack_hdr(TNP_FLAG_ACK, seq, self.rx_seq) + bytes(ep_chunks)

        deadline = time.monotonic() + self.timeout
        acked = False
        while not acked and time.monotonic() < deadline:
            self.sock.sendto(pkt, (self.host, self.port))
            wait_until = min(deadline, time.monotonic() + 0.25)
            while not acked and time.monotonic() < wait_until:
                try:
                    acked, msgs = self._recv_tnp_step(seq, acked, wait_until)
                except socket.timeout:
                    break
                except ValueError:
                    continue
                if msgs:
                    self._stash.extend(msgs)
        if not acked:
            raise TimeoutError(f"EP0 batched write ACK timeout ({len(writes)} writes)")

    def spi_write_word(self, word_addr: int, word_val: int) -> None:
        self._ep0_send_writes([
            (0x5001, 0x80000000 | (word_addr & 0xFFFFFF)),
            (0x5000, word_val & 0xFFFFFFFF),
        ])

    def spi_erase_sector(self, word_addr: int, wait_s: float = 6.0) -> None:
        self.mem_write(0x5001, 0x80000000 | (word_addr & 0xFFFFFF))
        self.mem_write(0x5002, 0x00000000)
        time.sleep(0.02 if self.host == "127.0.0.1" else 3.0)
        deadline = time.monotonic() + wait_s
        while time.monotonic() < deadline:
            if self.spi_read_word(word_addr) == 0xFFFFFFFF:
                return
            time.sleep(0.1)
        raise TimeoutError(f"Factory SPI erase timeout at word 0x{word_addr:06X}")


# ---------------------------------------------------------------------------
# PanoTune HTTP + UDP :5054 Helpers
# ---------------------------------------------------------------------------
def http_json(url: str, method: str = "GET", obj: dict | None = None,
              raw_data: bytes | None = None, timeout: float = 15.0) -> dict:
    if obj is not None:
        data = json.dumps(obj).encode("utf-8")
        ctype = "application/json"
    elif raw_data is not None:
        data = raw_data
        ctype = "application/octet-stream"
    else:
        data = None
        ctype = None
    req = urllib.request.Request(url, data=data, method=method)
    if ctype:
        req.add_header("Content-Type", ctype)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8", errors="replace"))
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", errors="replace")
        try:
            err = json.loads(body)
        except json.JSONDecodeError:
            err = {"ok": False, "http_status": e.code, "body": body}
        raise RuntimeError(f"HTTP {e.code} {url}: {err}") from e


def http_raw(url: str, timeout: float = 15.0) -> bytes:
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.read()
    except urllib.error.HTTPError as e:
        raise RuntimeError(f"HTTP {e.code} {url}") from e


def pt_udp_call(sock: socket.socket, host: str, port: int, cmd: int,
                arg0: int = 0, arg1: int = 0, payload: bytes = b"",
                seq: int = 1, retries: int = 4) -> tuple[int, int, int, bytes]:
    pkt = struct.pack(PT_HDR_FMT, b"PT", cmd, 0, seq, arg0, arg1) + payload
    for _ in range(retries):
        sock.sendto(pkt, (host, port))
        deadline = time.monotonic() + 0.75
        while time.monotonic() < deadline:
            sock.settimeout(max(0.05, deadline - time.monotonic()))
            try:
                data, _ = sock.recvfrom(2048)
            except socket.timeout:
                break
            if len(data) < PT_HDR_SIZE:
                continue
            magic, rcmd, status, rseq, rarg0, rarg1 = struct.unpack(PT_HDR_FMT, data[:PT_HDR_SIZE])
            if magic == b"pt" and rcmd == cmd and rseq == seq:
                return status, rarg0, rarg1, data[PT_HDR_SIZE:]
    raise TimeoutError(f"PanoTune UDP timeout cmd=0x{cmd:02X} host={host}:{port}")


# ---------------------------------------------------------------------------
# Subcommands
# ---------------------------------------------------------------------------
def cmd_discover(args: argparse.Namespace) -> int:
    pt_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    tnp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    tnp_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if args.tnp_discover_src_port > 0 and args.broadcast != "127.0.0.1":
        try:
            tnp_sock.bind(("", args.tnp_discover_src_port))
        except OSError:
            pass
    for s in (pt_sock, tnp_sock):
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        s.settimeout(0.05)

    pt_pkt = struct.pack(PT_HDR_FMT, b"PT", PT_CMD_DISCOVER, 0, 1, 0, 0)
    tnp_pkt = tnp_pack_hdr(TNP_FLAG_DGRAM, 0x123, 0) + tnp_pack_ep_msg(0, b"\x00\x00\x00\x00\x00\x01")

    seen_pt: dict[str, dict] = {}
    seen_factory: set[str] = set()
    now = time.monotonic()
    end = now + args.timeout
    next_probe = now
    while now < end:
        if now >= next_probe:
            pt_sock.sendto(pt_pkt, (args.broadcast, args.pt_port))
            tnp_sock.sendto(tnp_pkt, (args.broadcast, args.tnp_discover_port))
            next_probe = now + 0.5
        wait_s = min(0.05, max(0.005, end - now))
        readable, _, _ = select.select([pt_sock, tnp_sock], [], [], wait_s)
        for sock in readable:
            try:
                data, addr = sock.recvfrom(2048)
            except OSError:
                continue
            ip = addr[0]
            if sock is pt_sock and len(data) >= PT_HDR_SIZE + 32 and data[:2] == b"pt" and ip not in seen_pt:
                pay = data[PT_HDR_SIZE:PT_HDR_SIZE + 32]
                mac = fmt_mac(pay[0:6])
                seen_pt[ip] = {"mac": mac}
                print(f"{ip:15s}  proto=panotune  mac={mac}")
            elif sock is tnp_sock and ip not in seen_factory:
                try:
                    flags, _seq, _ack, _p, pay = tnp_unpack_hdr(data)
                except ValueError:
                    continue
                if not (flags & TNP_FLAG_DGRAM):
                    continue
                for ep, emsg in tnp_unpack_ep_msgs(pay):
                    if ep != 0:
                        continue
                    try:
                        rop, _raddr, _rtid, rwords = ep0_unpack_msg(emsg)
                    except ValueError:
                        continue
                    if rop == EP0_OP_CFG_READ_RESP:
                        seen_factory.add(ip)
                        if rwords:
                            print(f"{ip:15s}  proto=factory   (TNP :8321, board_id=0x{rwords[0]:08X}, "
                                  f"{factory_board_name(rwords[0])})")
                        else:
                            print(f"{ip:15s}  proto=factory   (TNP :8321)")
                        break
        now = time.monotonic()

    pt_sock.close()
    tnp_sock.close()
    return 0 if (seen_pt or seen_factory) else 1


def probe_panotune(host: str, port: int, timeout: float = 2.5) -> dict | None:
    try:
        info = http_json(f"http://{host}:{port}/api/flash/info", timeout=timeout)
        return info if info.get("ok") else None
    except Exception:
        return None


def _probe_factory_strict(host: str, port: int = TNP_STREAM_PORT, timeout: float = 2.0) -> dict:
    cli = FactoryTnpClient(host, port=port, timeout=timeout)
    try:
        cli.connect()
        board_id = cli.cfg_read(0)
        fpga_rev = cli.cfg_read(1)
        mac = cli.get_mac()
        spi0 = cli.spi_read_word(0)
        spi1 = cli.spi_read_word(1)
        return {
            "proto": "factory",
            "board_id": board_id,
            "fpga_rev": fpga_rev,
            "mac": fmt_mac(mac),
            "spi0": spi0,
            "spi1": spi1,
        }
    finally:
        cli.close()


def probe_factory(host: str, port: int = TNP_STREAM_PORT, timeout: float = 2.0) -> dict | None:
    try:
        return _probe_factory_strict(host, port=port, timeout=timeout)
    except Exception:
        return None


def cmd_probe(args: argparse.Namespace) -> int:
    mode = args.proto
    res_pt = None
    res_fac = None
    if mode in ("auto", "panotune"):
        res_pt = probe_panotune(args.host, args.http_port)
        if res_pt is not None:
            print(f"Protocol: PanoTune ({res_pt.get('proto')})")
            if "board" in res_pt:
                print(f"  Board: {res_pt.get('board')}  Chip: {res_pt.get('chip_name', '?')}")
            print(f"  MAC:   {res_pt.get('mac')}")
            print(f"  RDID:  0x{res_pt.get('rdid')}  RDSR: 0x{res_pt.get('rdsr', 0):02X}")
            if res_pt.get("spifs_supported"):
                sp_tot = int(res_pt.get("spifs_total", 0))
                sp_off = int(res_pt.get("spifs_offset", 0))
                print(f"  SPIFS: {sp_tot / 1048576.0:.1f} MB @ 0x{sp_off:06X} (mounted={res_pt.get('spifs_mounted')})")
            if "gw_version" in res_pt:
                gw_d = "+dirty" if res_pt.get("gw_dirty") else ""
                print(f"  GW:    v{res_pt.get('gw_version')} ({res_pt.get('gw_git_rev', '?')}{gw_d})")
            if "fw_version" in res_pt:
                fw_d = "+dirty" if res_pt.get("fw_dirty") else ""
                print(f"  FW:    v{res_pt.get('fw_version')} ({res_pt.get('fw_git_rev', '?')}{fw_d})")
            return 0
        if mode == "panotune":
            print(f"ERROR: {args.host}:{args.http_port} did not respond to /api/flash/info", file=sys.stderr)
            return 1
    if mode in ("auto", "factory"):
        fac_err: Exception | None = None
        try:
            res_fac = _probe_factory_strict(args.host, args.tnp_port)
        except Exception as e:
            fac_err = e
        if res_fac is not None:
            maj = (res_fac["fpga_rev"] >> 16) & 0xFFFF
            minr = res_fac["fpga_rev"] & 0xFFFF
            print("Protocol: Panologic Factory (TNP/EP0 :8321)")
            print(f"  Board:    {factory_board_name(res_fac['board_id'])}")
            print(f"  Board ID: 0x{res_fac['board_id']:08X}  FPGA Rev: {maj}.{minr} (0x{res_fac['fpga_rev']:08X})")
            print(f"  MAC:      {res_fac['mac']}")
            print(f"  SPI[0..1]: 0x{res_fac['spi0']:08X} 0x{res_fac['spi1']:08X}")
            return 0
        if mode == "factory" and fac_err is not None:
            print(f"ERROR: Failed to probe {args.host} via factory: {fac_err}", file=sys.stderr)
            return 1
    print(f"ERROR: Failed to probe {args.host} via {mode}", file=sys.stderr)
    return 1


def flash_via_panotune(args: argparse.Namespace, gw_data: bytes | None, app_data: bytes | None) -> int:
    base = f"http://{args.host}:{args.http_port}"
    info = http_json(f"{base}/api/flash/info", timeout=5.0)
    rdid = info.get("rdid", "")
    if rdid in ("", "000000", "FFFFFF"):
        raise RuntimeError(f"Invalid target SPI RDID: {rdid!r} (no SPI flash present?)")
    print(f"[{args.host}] PanoTune Flash API ready (MAC={info.get('mac')} RDID=0x{rdid})")

    if args.dry_run:
        print(f"[{args.host}] Dry run OK: would flash"
              + (f" gateware={len(gw_data)} B" if gw_data else "")
              + (f" app={len(app_data)} B" if app_data else ""))
        return 0

    need_power_cycle = False
    for slot, blob in (("gateware", gw_data), ("app", app_data)):
        if blob is None:
            continue
        crc = zlib.crc32(blob) & 0xFFFFFFFF
        crc_s = f"{crc:08X}"
        beg = http_json(f"{base}/api/flash/begin", "POST",
                        {"slot": slot, "size": len(blob), "crc32": crc_s}, timeout=10.0)
        if not beg.get("ok"):
            raise RuntimeError(f"/api/flash/begin failed: {beg}")
        chunk_sz = min(args.chunk_size, int(beg.get("chunk_max", 32768)))
        off = 0
        while off < len(blob):
            part = blob[off:off + chunk_sz]
            rc = http_json(f"{base}/api/flash/chunk?off={off}", "POST", raw_data=part, timeout=15.0)
            if not rc.get("ok"):
                raise RuntimeError(f"/api/flash/chunk failed at {off}: {rc}")
            off += len(part)
            pct = (off * 100) // len(blob)
            print(f"[{args.host}] uploading {slot}: {off}/{len(blob)} B ({pct}%)", end="\r", flush=True)
        print(f"[{args.host}] committing {slot} ({len(blob)} B, crc=0x{crc_s}) to SPI flash...")
        res = http_json(f"{base}/api/flash/commit", "POST",
                        {"slot": slot, "size": len(blob), "crc32": crc_s}, timeout=300.0)
        if not res.get("ok") or not res.get("verified"):
            raise RuntimeError(f"/api/flash/commit failed: {res}")
        if res.get("power_cycle_required"):
            need_power_cycle = True
        print(f"[{args.host}] {slot} flashed & verified cleanly.")

    if args.reboot:
        if need_power_cycle:
            print(f"[{args.host}] NOTE: Gateware changed, a full power cycle is required to reload FPGA SRAM.")
        else:
            rb = http_json(f"{base}/api/system/reboot", "POST", {}, timeout=10.0)
            print(f"[{args.host}] reboot triggered -> {rb}")
    elif need_power_cycle:
        print(f"[{args.host}] Power cycle target to load updated gateware.")
    return 0


def _pad_words_ff(data: bytes) -> bytes:
    rem = len(data) % 4
    return data if rem == 0 else data + (b"\xFF" * (4 - rem))


def _fmt_secs(t: float) -> str:
    """'X mins, Y seconds' (minutes omitted under one minute)."""
    t = int(t + 0.5)
    m, sec = divmod(t, 60)
    s_txt = f"{sec} second" + ("" if sec == 1 else "s")
    return f"{m} min" + ("" if m == 1 else "s") + f", {s_txt}" if m else s_txt


class _Eta:
    """Remaining-time estimate from the running average time per finished block."""

    def __init__(self, total_blocks: int):
        self.total = total_blocks
        self.done = 0
        self.t0 = time.monotonic()

    def block_done(self) -> None:
        self.done += 1

    def text(self) -> str:
        if self.done == 0:
            return ""
        avg = (time.monotonic() - self.t0) / self.done
        return f", {_fmt_secs(avg * (self.total - self.done))} remaining"


def _factory_program_region(cli: FactoryTnpClient, byte_off: int, data: bytes, label: str,
                            erase_size: int = 0x10000, erase_head: bool = True) -> None:
    """Erase the sectors the region touches, then program it. erase_head=False skips
    erasing a partially covered first sector (the region there must already read 0xFF)."""
    padded = _pad_words_ff(data)
    start_sec = byte_off - (byte_off % erase_size)
    end_sec = (byte_off + len(padded) - 1) // erase_size * erase_size
    sectors = list(range(start_sec, end_sec + 1, erase_size))
    if sectors and sectors[0] != byte_off and not erase_head:
        print(f"  Not erasing SPI sector 0x{sectors[0]:06X} for {label} (partial head sector)")
        sectors = sectors[1:]
    eta = _Eta(len(sectors))
    for i, sec in enumerate(sectors):
        print(f"  Erasing {label}: {i * 100 // len(sectors)}%{eta.text()}" + " " * 10,
              end="\r", flush=True)
        cli.spi_erase_sector(sec >> 2)
        eta.block_done()
    if sectors:
        print(f"  Erasing {label}: 100%, {len(sectors)} x {erase_size // 1024} KB sectors in "
              f"{_fmt_secs(time.monotonic() - eta.t0)}" + " " * 20)

    total_words = len(padded) // 4
    base_word = byte_off >> 2
    # Blocks are the 256-byte SPI pages (64 words) the region touches.
    eta = _Eta((base_word + total_words - 1) // 64 - base_word // 64 + 1 if total_words else 0)
    last_pct, last_t = -1, 0.0
    for idx in range(total_words):
        w = struct.unpack_from(">I", padded, idx * 4)[0]
        waddr = base_word + idx
        cli.spi_write_word(waddr, w)
        if (waddr & 0x3F) == 0x3F:
            time.sleep(0.01)
        if (waddr & 0x3F) == 0x3F or idx + 1 == total_words:
            eta.block_done()
        pct = (idx + 1) * 100 // total_words
        now = time.monotonic()
        if pct != last_pct or now - last_t >= 0.5:
            last_pct, last_t = pct, now
            print(f"  Programming {label}: {pct}%{eta.text() if pct < 100 else ''}" + " " * 10,
                  end="\r", flush=True)
    time.sleep(0.01)
    if total_words:
        print(f"  Programming {label}: 100% in {_fmt_secs(time.monotonic() - eta.t0)}" + " " * 20)


def _factory_verify_region(cli: FactoryTnpClient, byte_off: int, data: bytes, label: str, batch: int = 32) -> None:
    padded = _pad_words_ff(data)
    total_words = len(padded) // 4
    base_word = byte_off >> 2
    chunk_words = max(1, min(64, int(batch))) * 16
    done = 0
    while done < total_words:
        nwords = min(chunk_words, total_words - done)
        words = cli.spi_read_words(base_word + done, nwords, batch=batch)
        for i, got in enumerate(words):
            w_idx = done + i
            exp = struct.unpack_from(">I", padded, w_idx * 4)[0]
            if got != exp:
                raise RuntimeError(
                    f"Verify mismatch {label} word 0x{base_word + w_idx:06X}: got=0x{got:08X} exp=0x{exp:08X}"
                )
        done += nwords
        pct = (done * 100) // total_words
        print(f"  Verifying {label}: {pct}%", end="\r", flush=True)
    print()


def flash_via_factory(args: argparse.Namespace, gw_data: bytes | None, app_data: bytes | None,
                      gw_off: int = GATEWARE_BYTE_OFF, erase_size: int = 0x10000,
                      gw_erase_head: bool = True) -> int:
    # Head-sector bytes the gateware will program without an erase: [gw_off, end of sector or image).
    blank_check = None
    if gw_data is not None and not gw_erase_head and gw_off % erase_size:
        sec_end = gw_off - (gw_off % erase_size) + erase_size
        blank_check = (gw_off, min(sec_end, gw_off + len(gw_data)))
    if gw_data is not None and gw_off % 4:
        # SPI writes are word-granular: pad the head with 0xFF (erased state, a no-op to program).
        lead = gw_off % 4
        gw_data = b"\xFF" * lead + gw_data
        gw_off -= lead
    cli = FactoryTnpClient(args.host, port=args.tnp_port, timeout=3.0)
    try:
        cli.connect()
        board_id = cli.cfg_read(0)
        fpga_rev = cli.cfg_read(1)
        if fpga_rev <= 0x3000C:
            raise RuntimeError(f"Unsupported legacy FPGA rev 0x{fpga_rev:08X} (need > 0x3000C)")
        mac_bytes = parse_mac_str(args.mac) if args.mac else cli.get_mac()
        print(f"[{args.host}] Factory TNP connected (board=0x{board_id:08X} rev=0x{fpga_rev:08X} MAC={fmt_mac(mac_bytes)})")

        if blank_check is not None:
            b_start, b_end = blank_check
            w_start = b_start & ~3
            nwords = (b_end - w_start + 3) // 4
            print(f"[{args.host}] Checking 0x{b_start:06X}..0x{b_end - 1:06X} is erased (head sector not erased)...")
            raw = b"".join(struct.pack(">I", w)
                           for w in cli.spi_read_words(w_start >> 2, nwords, batch=args.batch))
            span = raw[b_start - w_start:b_end - w_start]
            bad = next((i for i, b in enumerate(span) if b != 0xFF), None)
            if bad is not None:
                print(f"ERROR: SPI 0x{b_start + bad:06X} reads 0x{span[bad]:02X}, not erased: cannot program "
                      f"0x{b_start:06X}..0x{b_end - 1:06X} without erasing its sector. Aborted, nothing written.",
                      file=sys.stderr)
                return 1

        ptcf_data = build_ptcf_v1(mac_bytes) if args.write_ptcf else None
        if args.dry_run:
            print(f"[{args.host}] Dry run OK (factory TNP): MAC={fmt_mac(mac_bytes)}"
                  + (f" gateware={len(gw_data)} B @0x{gw_off:06X}" if gw_data else "")
                  + (f" app={len(app_data)} B" if app_data else "")
                  + (f" ptcf={len(ptcf_data)} B" if ptcf_data else ""))
            return 0

        regions: list[tuple[int, bytes, str]] = []
        if gw_data is not None:
            regions.append((gw_off, gw_data, "gateware"))
        if app_data is not None:
            regions.append((APP_BYTE_OFF, app_data, "app"))
        if ptcf_data is not None:
            regions.append((CONFIG_BYTE_OFF, ptcf_data, "ptcf"))

        cli.mem_write(0xFC, 1)
        try:
            for byte_off, blob, label in regions:
                _factory_program_region(cli, byte_off, blob, label, erase_size,
                                        erase_head=gw_erase_head if label == "gateware" else True)
        finally:
            cli.mem_write(0xFC, 0)

        for byte_off, blob, label in regions:
            _factory_verify_region(cli, byte_off, blob, label, batch=args.batch)

        print(f"[{args.host}] Programming and verification complete, power cycle device to restart")
        return 0
    finally:
        cli.close()


FACTORY_SPI_MAX_BYTES = 0x1000000  # 24-bit SPI addressing limit

# Full uncompressed bitstream size per FPGA part (largest gateware image it can take).
GATEWARE_BYTES_G1 = GATEWARE_MAX_BYTES  # XC3S1600E: 786432 (G1 0x000000..0x0BFFFF slot)
GATEWARE_BYTES_LX150 = 4220212          # XC6SLX150
GATEWARE_BYTES_LX100 = 3317908          # XC6SLX100

# Gateware SPI offset per flash layout (matches fw/boot/panotune_regs.h).
GATEWARE_OFF_G1 = GATEWARE_BYTE_OFF  # 0x000000
GATEWARE_OFF_G2 = 0x480000           # G2_GATEWARE_FLASH_OFFSET (MultiBoot, after factory Golden)
GATEWARE_OFF_G2C = 0x280000          # G2C_GATEWARE_FLASH_OFFSET

# Factory board ID (TNP cfg reg 0, as reported by discovery)
#   -> (name, SPI flash bytes, max gateware bytes, gateware SPI offset).
FACTORY_BOARDS = {
    0x00050000: ("Pano G1",        0x0100000, GATEWARE_BYTES_G1,    GATEWARE_OFF_G1),   # 1 MB
    0x10010001: ("Pano G1+",       0x0800000, GATEWARE_BYTES_G1,    GATEWARE_OFF_G1),   # 8 MB
    0x08010000: ("Pano G2 Rev B",  0x1000000, GATEWARE_BYTES_LX150, GATEWARE_OFF_G2),   # 16 MB, XC6SLX150
    0x08010002: ("Pano G2 Rev C",  0x0800000, GATEWARE_BYTES_LX100, GATEWARE_OFF_G2C),  # 8 MB, XC6SLX100
    0x08011000: ("Fujitsu DZ22-2", 0x1000000, GATEWARE_BYTES_LX150, GATEWARE_OFF_G2),   # 16 MB, XC6SLX150
}


def flash_erase_size(flash_bytes: int | None) -> int:
    """SPI erase sector size: 256 KB on 16 MB parts (M25P128), 64 KB on smaller ones.
    Unknown size: assume the larger sector."""
    if flash_bytes is None or flash_bytes >= 0x1000000:
        return 0x40000
    return 0x10000


def ask_yes_no(args: argparse.Namespace, question: str) -> bool | None:
    """Ask a y/N question. --yes or --dry-run answers yes; None if no terminal to ask on."""
    if args.yes or args.dry_run:
        return True
    if not sys.stdin.isatty():
        print(f"ERROR: Need an answer to \"{question}\" but stdin is not a terminal; "
              "pass --yes to answer yes", file=sys.stderr)
        return None
    try:
        ans = input(f"{question} [y/N] ")
    except EOFError:
        return None
    return ans.strip().lower() in ("y", "yes")


def confirm(args: argparse.Namespace, warnings: list[str]) -> bool:
    """Print warnings and ask to continue. --yes or --dry-run skips the prompt."""
    for w in warnings:
        print(f"WARNING: {w}", file=sys.stderr)
    if not warnings:
        return True
    return bool(ask_yes_no(args, "Continue?"))


def factory_board_name(board_id: int) -> str:
    entry = FACTORY_BOARDS.get(board_id)
    return entry[0] if entry else "unknown board"


def detect_proto(args: argparse.Namespace) -> tuple[str, dict | None]:
    """Return (mode, probe). probe is the /api/flash/info or factory probe result
    from auto-detection, or None when --proto was given explicitly (not probed)."""
    mode = args.proto
    if mode != "auto":
        return mode, None
    info = probe_panotune(args.host, args.http_port, timeout=1.5)
    if info is not None:
        return "panotune", info
    fac = probe_factory(args.host, args.tnp_port, timeout=1.5)
    if fac is not None:
        return "factory", fac
    raise RuntimeError(f"{args.host} unreachable via PanoTune HTTP or Factory TNP")


def _write_backup_report(out_path: pathlib.Path, data: bytes, host: str, mac: str, proto: str) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(data)
    crc = zlib.crc32(data) & 0xFFFFFFFF
    sha = hashlib.sha256(data).hexdigest()
    print(f"\n[{host}] Backup saved ({proto}): {out_path} ({len(data)} B, MAC={mac})")
    print(f"[{host}]   CRC32=0x{crc:08X}  SHA256={sha}")


def backup_via_factory(args: argparse.Namespace, out_path: pathlib.Path,
                       offset: int, size: int, batch: int) -> int:
    if (offset % 4) != 0 or (size % 4) != 0:
        raise ValueError("Factory SPI backup requires 4-byte aligned offset and size")
    cli = FactoryTnpClient(args.host, port=args.tnp_port, timeout=3.0)
    try:
        cli.connect()
        board_id = cli.cfg_read(0)
        fpga_rev = cli.cfg_read(1)
        if fpga_rev <= 0x3000C:
            raise RuntimeError(f"Unsupported legacy FPGA rev 0x{fpga_rev:08X} (need > 0x3000C)")
        mac = fmt_mac(cli.get_mac())
        cli.mem_write(0xFC, 0)  # Read-only guarantee: keep SPI write lock disabled
        print(f"[{args.host}] Backing up {size} B from 0x{offset:06X} via Factory TNP (board=0x{board_id:08X} rev=0x{fpga_rev:08X} MAC={mac})...")

        buf = bytearray()
        word_off = offset >> 2
        total_words = size >> 2
        done = 0
        chunk_words = max(1, min(64, batch)) * 16
        while done < total_words:
            nwords = min(chunk_words, total_words - done)
            words = cli.spi_read_words(word_off + done, nwords, batch=batch)
            for w in words:
                buf.extend(struct.pack(">I", w))
            done += nwords
            pct = (done * 100) // total_words
            print(f"[{args.host}] reading factory SPI: {done * 4}/{size} B ({pct}%)", end="\r", flush=True)

        _write_backup_report(out_path, bytes(buf), args.host, mac, "factory TNP")
        return 0
    finally:
        cli.close()


def backup_via_panotune(args: argparse.Namespace, out_path: pathlib.Path,
                        offset: int, size: int) -> int:
    base = f"http://{args.host}:{args.http_port}"
    info = http_json(f"{base}/api/flash/info", timeout=5.0)
    rdid = info.get("rdid", "")
    if rdid in ("", "000000", "FFFFFF"):
        raise RuntimeError(f"Invalid target SPI RDID: {rdid!r} (no SPI flash present?)")
    mac = info.get("mac", "?")
    print(f"[{args.host}] Backing up {size} B from 0x{offset:06X} via PanoTune HTTP (MAC={mac} RDID=0x{rdid})...")

    buf = bytearray()
    got = 0
    while got < size:
        take = min(4096, size - got)
        chunk = http_raw(f"{base}/api/flash/read?off={offset + got}&len={take}", timeout=15.0)
        if len(chunk) != take:
            raise RuntimeError(f"Short read from /api/flash/read at 0x{offset + got:06X}: got {len(chunk)}, expected {take}")
        buf.extend(chunk)
        got += take
        pct = (got * 100) // size
        print(f"[{args.host}] reading SPI: {got}/{size} B ({pct}%)", end="\r", flush=True)

    _write_backup_report(out_path, bytes(buf), args.host, mac, "panotune HTTP")
    return 0


def target_flash_bytes(args: argparse.Namespace, mode: str, probe: dict | None = None) -> int | None:
    """SPI flash size of the target, or None if it cannot be determined (unknown
    factory board ID, or PanoTune firmware not recognising the flash part).
    probe is the result from detect_proto, reused to avoid probing again."""
    if mode == "panotune":
        info = probe if probe is not None else probe_panotune(args.host, args.http_port, timeout=2.5)
        if info is None:
            raise RuntimeError(f"{args.host}:{args.http_port} did not answer /api/flash/info; "
                               "cannot determine flash size")
        fbytes = int(info.get("flash_bytes", 0) or 0)
        if fbytes <= 0:
            print(f"[{args.host}] PanoTune did not report a flash size (RDID=0x{info.get('rdid', '?')})",
                  file=sys.stderr)
            return None
        return fbytes
    # Factory TNP has no RDID query: derive the flash size from the board ID.
    fac = probe
    if fac is None:
        try:
            fac = _probe_factory_strict(args.host, args.tnp_port)
        except Exception as e:
            raise RuntimeError(f"Factory probe of {args.host} failed: {e}") from e
    board_id = int(fac["board_id"])
    entry = FACTORY_BOARDS.get(board_id)
    if entry is None:
        print(f"[{args.host}] Factory board ID 0x{board_id:08X} is not a known board", file=sys.stderr)
        return None
    name, fbytes = entry[0], entry[1]
    print(f"[{args.host}] Factory board ID 0x{board_id:08X} ({name}): {fbytes // 0x100000} MB SPI flash")
    return fbytes


def cmd_backup(args: argparse.Namespace) -> int:
    offset = int(args.offset)
    size = None if args.size is None else int(args.size)
    if offset < 0 or (size is not None and size <= 0):
        print("ERROR: Backup offset must be >= 0 and size > 0", file=sys.stderr)
        return 1
    try:
        mode, probe = detect_proto(args)
    except RuntimeError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 1
    try:
        max_bytes = target_flash_bytes(args, mode, probe)
    except RuntimeError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 1
    if max_bytes is None:
        if size is None:
            print("ERROR: Flash size cannot be determined, specify --size", file=sys.stderr)
            return 1
        max_bytes = FACTORY_SPI_MAX_BYTES
    if size is None:
        size = max_bytes - offset
        if size <= 0:
            print(f"ERROR: Backup offset 0x{offset:X} is beyond flash size 0x{max_bytes:X}", file=sys.stderr)
            return 1
    if (offset + size) > max_bytes:
        print(f"ERROR: Backup range [0x{offset:X}, 0x{offset + size:X}) exceeds flash size 0x{max_bytes:X}", file=sys.stderr)
        return 1
    out_path = pathlib.Path(args.output)
    if mode == "panotune":
        return backup_via_panotune(args, out_path, offset, size)
    return backup_via_factory(args, out_path, offset, size, args.batch)


def cmd_flash(args: argparse.Namespace) -> int:
    if not args.gateware and not args.app:
        print("ERROR: Specify at least one of --gateware or --app", file=sys.stderr)
        return 1

    try:
        mode, probe = detect_proto(args)
    except RuntimeError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 1

    gw_max = GATEWARE_MAX_BYTES
    app_max = APP_MAX_BYTES
    if mode == "panotune":
        if probe is None:
            probe = probe_panotune(args.host, args.http_port, timeout=2.5)
        info = probe
        if info is not None:
            slots = info.get("slots", {})
            gw_max = int(slots.get("gateware", {}).get("max", gw_max))
            app_max = int(slots.get("app", {}).get("max", app_max))
    gw_off = GATEWARE_BYTE_OFF
    gw_erase_head = True
    flash_bytes_fac = None
    multiboot = True  # flash layout keeps a MultiBoot header at 0x000000 (G2 family / unknown)
    if mode == "factory":
        # Factory TNP: gateware limit, SPI offset and erase size come from the board ID.
        if probe is None:
            try:
                probe = _probe_factory_strict(args.host, args.tnp_port)
            except Exception as e:
                print(f"ERROR: Factory probe of {args.host} failed: {e}", file=sys.stderr)
                return 1
        board_id = int(probe["board_id"])
        entry = FACTORY_BOARDS.get(board_id)
        if entry is not None:
            _, flash_bytes_fac, gw_max, gw_off = entry
            multiboot = gw_off != 0
            if args.gateware:
                print(f"[{args.host}] Factory board ID 0x{board_id:08X} ({entry[0]}): "
                      f"gateware max {gw_max} B at 0x{gw_off:06X}")
        elif args.gateware and (args.gateware_max is None or args.gateware_offset is None):
            print(f"ERROR: Factory board ID 0x{board_id:08X} is not a known board, "
                  "specify --gateware-max and --gateware-offset", file=sys.stderr)
            return 1
    erase_size = flash_erase_size(flash_bytes_fac)
    if args.gateware_max is not None:
        gw_max = int(args.gateware_max)
    if args.gateware_offset is not None:
        gw_off = int(args.gateware_offset)
        if gw_off < 0:
            print(f"ERROR: --gateware-offset 0x{gw_off:X} must not be negative", file=sys.stderr)
            return 1

    gw_data = None
    app_data = None
    if args.gateware:
        gw_data = pathlib.Path(args.gateware).read_bytes()
        hdr_len = 0
        if pathlib.Path(args.gateware).suffix.lower() == ".bit":
            info, hdr_len = parse_bit_header(gw_data)
            if info is None:
                print(f"WARNING: {args.gateware}: .bit file header did not parse", file=sys.stderr)
            else:
                for k in ("design", "part", "date", "time"):
                    if k in info:
                        print(f"{k:>10}: {info[k]}")
                print(f"header len: {hdr_len} Bytes")
                if hdr_len + info["data_length"] != len(gw_data):
                    print(f"WARNING: header length says {info['data_length']} B, file has "
                          f"{len(gw_data) - hdr_len} B after header", file=sys.stderr)
                gw_max += hdr_len
        validate_gateware(gw_data, gw_max, hdr_len)
    if args.app:
        app_data = pathlib.Path(args.app).read_bytes()
        validate_ptfw(app_data, app_max)

    if mode == "panotune" and args.write_ptcf:
        print("ERROR: --write-ptcf is only for factory installs (use /api/config/factory for PanoTune)", file=sys.stderr)
        return 1

    if mode == "factory" and gw_data is not None:
        # Erases are sector granular, so compare sector-rounded spans.
        gw_raw_end = gw_off + len(gw_data)
        if gw_raw_end > (flash_bytes_fac if flash_bytes_fac is not None else FACTORY_SPI_MAX_BYTES):
            limit = flash_bytes_fac if flash_bytes_fac is not None else FACTORY_SPI_MAX_BYTES
            print(f"ERROR: Gateware at 0x{gw_off:06X} ({len(gw_data)} B) runs past end of flash 0x{limit:X}",
                  file=sys.stderr)
            return 1
        er_start = gw_off - (gw_off % erase_size)
        er_end = -(-gw_raw_end // erase_size) * erase_size
        others = ((APP_BYTE_OFF, APP_MAX_BYTES, "--app", app_data is not None),
                  (CONFIG_BYTE_OFF, 0x10000, "--write-ptcf", args.write_ptcf))
        for off, size, label, used in others:
            if used and er_start < off + size and off < er_end:
                print(f"ERROR: Gateware at 0x{gw_off:06X} ({len(gw_data)} B, erasing "
                      f"0x{er_start:06X}..0x{er_end - 1:06X}) overlaps {label} region at 0x{off:06X}; "
                      f"flash them separately", file=sys.stderr)
                return 1

        if gw_off == 0 and multiboot:
            if not confirm(args, ["Gateware offset 0x000000 overwrites the MultiBoot header; "
                                  "the board will no longer boot through it"]):
                print("Aborted.", file=sys.stderr)
                return 1
        if gw_off % erase_size:
            print(f"WARNING: Gateware offset 0x{gw_off:06X} is not a multiple of the "
                  f"{erase_size // 1024} KB erase size. Erasing sector 0x{er_start:06X} first also wipes "
                  f"the {gw_off - er_start} B before the gateware; not erasing it only works if the "
                  f"gateware's part of that sector already reads 0xFF.", file=sys.stderr)
            if args.no_erase:
                ans = False
                print(f"[{args.host}] --no-erase: not erasing sector 0x{er_start:06X}")
            else:
                ans = ask_yes_no(args, f"Erase sector 0x{er_start:06X} first?")
                if ans is None:
                    return 1
                if args.dry_run:
                    print(f"[{args.host}] Dry run: would erase sector 0x{er_start:06X} first "
                          "(pass --no-erase to check the skip path; asked when not a dry run)")
            gw_erase_head = ans

    if args.backup:
        bpath = pathlib.Path(args.backup)
        try:
            flash_bytes = target_flash_bytes(args, mode, probe)
        except RuntimeError as e:
            print(f"ERROR: {e}", file=sys.stderr)
            return 1
        if args.backup_size is not None:
            bk_size = int(args.backup_size)
            limit = flash_bytes if flash_bytes is not None else FACTORY_SPI_MAX_BYTES
            if bk_size <= 0 or bk_size > limit:
                print(f"ERROR: --backup-size 0x{bk_size:X} must be in 1..0x{limit:X} (flash size)", file=sys.stderr)
                return 1
        elif flash_bytes is None:
            print("ERROR: Flash size cannot be determined, specify --backup-size", file=sys.stderr)
            return 1
        else:
            bk_size = flash_bytes
        if args.dry_run:
            print(f"[{args.host}] Dry run OK: would back up {bk_size} B SPI flash to {bpath} ({mode}) before flashing")
        else:
            rc = (backup_via_panotune(args, bpath, 0, bk_size)
                  if mode == "panotune"
                  else backup_via_factory(args, bpath, 0, bk_size, args.batch))
            if rc != 0:
                return rc

    if mode == "panotune":
        return flash_via_panotune(args, gw_data, app_data)
    return flash_via_factory(args, gw_data, app_data, gw_off, erase_size, gw_erase_head)


def cmd_netboot(args: argparse.Namespace) -> int:
    data = pathlib.Path(args.file).read_bytes()
    crc = zlib.crc32(data) & 0xFFFFFFFF
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        seq = 1
        st, _, _, _ = pt_udp_call(sock, args.host, args.pt_port, PT_CMD_BOOT_BEGIN,
                                  args.load, len(data), seq=seq)
        seq += 1
        if st != 0:
            raise RuntimeError(f"BOOT_BEGIN failed status={st}")
        off = 0
        while off < len(data):
            chunk = data[off:off + 1024]
            st, _, _, _ = pt_udp_call(sock, args.host, args.pt_port, PT_CMD_BOOT_DATA,
                                      off, len(chunk), chunk, seq=seq)
            seq += 1
            if st != 0:
                raise RuntimeError(f"BOOT_DATA failed at 0x{off:X} status={st}")
            off += len(chunk)
        st, _, _, _ = pt_udp_call(sock, args.host, args.pt_port, PT_CMD_BOOT_EXEC,
                                  args.entry, crc, seq=seq)
        if st != 0:
            raise RuntimeError(f"BOOT_EXEC failed status={st}")
        print(f"[{args.host}] Netbooted {len(data)} B (crc=0x{crc:08X} entry=0x{args.entry:08X})")
        return 0
    finally:
        sock.close()


def main() -> int:
    ap = argparse.ArgumentParser(description="PanoTune Unified Network Flash & Discovery Utility")
    ap.add_argument("--http-port", type=int, default=80)
    ap.add_argument("--pt-port", type=int, default=PT_UDP_PORT)
    ap.add_argument("--tnp-port", type=int, default=TNP_STREAM_PORT)
    ap.add_argument("--tnp-discover-port", type=int, default=TNP_DISCOVER_PORT)
    ap.add_argument("--tnp-discover-src-port", type=int, default=TNP_DISCOVER_SRC_PORT)
    sub = ap.add_subparsers(dest="subcmd", required=True)

    p_disc = sub.add_parser("discover", help="Discover PanoTune and stock Factory Pano boards")
    p_disc.add_argument("--timeout", type=float, default=2.0)
    p_disc.add_argument("--broadcast", default="255.255.255.255")

    p_prb = sub.add_parser("probe", help="Inspect board protocol, MAC, revision, and SPI status")
    p_prb.add_argument("host")
    p_prb.add_argument("--proto", choices=("auto", "factory", "panotune"), default="auto")

    p_bk = sub.add_parser("backup", help="Read full or partial SPI flash image non-destructively")
    p_bk.add_argument("host")
    p_bk.add_argument("output", help="Output .bin backup file path")
    p_bk.add_argument("--proto", choices=("auto", "factory", "panotune"), default="auto")
    p_bk.add_argument("--offset", type=lambda x: int(x, 0), default=0)
    p_bk.add_argument("--size", type=lambda x: int(x, 0), default=None,
                      help="Bytes to read (default: whole flash from --offset; required for unknown factory board IDs)")
    p_bk.add_argument("--batch", type=int, default=32, help="Pipelined words per TNP packet in factory mode (1..64)")

    p_fl = sub.add_parser("flash", help="Flash gateware.bin and/or net_app.ptfw over Ethernet")
    p_fl.add_argument("host")
    p_fl.add_argument("--proto", choices=("auto", "factory", "panotune"), default="auto")
    p_fl.add_argument("--gateware", default=None, help="Path to raw gateware.bin (offset: PanoTune slot, or --gateware-offset / board default)")
    p_fl.add_argument("--gateware-offset", type=lambda x: int(x, 0), default=None,
                      help="SPI byte offset for gateware in factory mode (default: from the factory board ID: "
                           "G1 0x000000, G2 Rev B / DZ22-2 0x480000, G2 Rev C 0x280000). For an offset that is not a "
                           "multiple of the erase size (256 KB on 16 MB flash, 64 KB otherwise), asks whether to erase "
                           "the partially covered first sector")
    p_fl.add_argument("--app", default=None, help="Path to net_app.ptfw (0x0C0000)")
    p_fl.add_argument("--gateware-max", type=lambda x: int(x, 0), default=None,
                      help="Max gateware bytes (default: from PanoTune slot info, or from the factory "
                           "board ID: G1 786432, XC6SLX150 4220212, XC6SLX100 3317908)")
    p_fl.add_argument("--backup", default=None, help="Save a full SPI flash backup to file before flashing")
    p_fl.add_argument("--backup-size", type=lambda x: int(x, 0), default=None,
                      help="Bytes for --backup (default: detected flash size; required for unknown factory board IDs)")
    p_fl.add_argument("--batch", type=int, default=32, help="Pipelined words per TNP packet for --backup in factory mode")
    p_fl.add_argument("--mac", default=None, help="Explicit MAC override for --write-ptcf in factory mode")
    p_fl.add_argument("--write-ptcf", action="store_true", help="Write V1 PTCF sector (0x0F0000) in factory mode")
    p_fl.add_argument("--chunk-size", type=int, default=32768)
    p_fl.add_argument("--reboot", action="store_true", help="Reboot PanoTune target after app flash")
    p_fl.add_argument("--dry-run", action="store_true")
    p_fl.add_argument("--no-erase", action="store_true",
                      help="For an unaligned --gateware-offset, do not erase the partially covered first sector "
                           "(no prompt); the range to program there must already read 0xFF, or flashing aborts")
    p_fl.add_argument("-y", "--yes", action="store_true",
                      help="Answer yes to every question: flash offset 0 on MultiBoot boards, and erase the partial "
                           "head sector of an unaligned --gateware-offset")

    p_nb = sub.add_parser("netboot", help="Upload raw firmware .bin over UDP :5054 to net_boot")
    p_nb.add_argument("host")
    p_nb.add_argument("file")
    p_nb.add_argument("--load", type=lambda x: int(x, 0), default=0x40000000)
    p_nb.add_argument("--entry", type=lambda x: int(x, 0), default=0x40000000)

    args = ap.parse_args()
    if args.subcmd == "discover":
        return cmd_discover(args)
    if args.subcmd == "probe":
        return cmd_probe(args)
    if args.subcmd == "backup":
        return cmd_backup(args)
    if args.subcmd == "flash":
        return cmd_flash(args)
    if args.subcmd == "netboot":
        return cmd_netboot(args)
    return 1


if __name__ == "__main__":
    sys.exit(main())
