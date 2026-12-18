#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Loopback unit & protocol verification for bit2bin.py and panoflash.py."""

from __future__ import annotations

import builtins
import http.server
import json
import pathlib
import select
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import urllib.parse
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

import bit2bin
import mk_release
import pack_fw
import panoflash as pf


def make_synthetic_bit(payload: bytes) -> bytes:
    fields = [
        ("a", b"panotune_top.ncd\x00"),
        ("b", b"3s1600efg320\x00"),
        ("c", b"2026/12/09\x00"),
        ("d", b"15:00:00\x00"),
    ]
    out = bytearray(b"\x00\x09\x0f\xf0\x0f\xf0\x0f\xf0\x0f\xf0\x00\x00\x01")
    for k, v in fields:
        out.append(ord(k))
        out.extend(struct.pack(">H", len(v)))
        out.extend(v)
    out.append(ord("e"))
    out.extend(struct.pack(">I", len(payload)))
    out.extend(payload)
    return bytes(out)


def make_synthetic_ptfw(body: bytes) -> bytes:
    return pack_fw.build_ptfw(body, 0x40000000, 0x40000000, use_lz4=True, corrupt_crc=False)


class MockFactoryServer:
    """In-memory Panologic TNP/EP0 mock for testing factory discovery, probe & flash."""

    def __init__(self, mac: bytes = b"\x00\x1c\x02\x12\x34\x56",
                 board_id: int = 0x00050000, spi_bytes: int = 1024 * 1024):
        self.mac = mac
        self.board_id = board_id
        self.spi = bytearray(b"\xFF" * spi_bytes)
        self.write_enable = 0
        self.pending_spi_addr = 0
        self.disc_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.disc_sock.bind(("127.0.0.1", 0))
        self.disc_sock.settimeout(0.05)
        self.strm_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.strm_sock.bind(("127.0.0.1", 0))
        self.strm_sock.settimeout(0.05)
        self.stop_ev = threading.Event()
        self.peer_rx_seq = 0
        self.tx_seq = 100
        self.syn_ack_seen = False
        self.drop_next_data_ack = False
        self.protocol_errors: list[str] = []
        self.thr = threading.Thread(target=self._run, daemon=True)
        self.thr.start()

    def close(self) -> None:
        self.stop_ev.set()
        self.thr.join(timeout=2.0)
        self.disc_sock.close()
        self.strm_sock.close()

    def _run(self) -> None:
        while not self.stop_ev.is_set():
            readable, _, _ = select.select([self.disc_sock, self.strm_sock], [], [], 0.05)
            if self.disc_sock in readable:
                try:
                    raw, addr = self.disc_sock.recvfrom(2048)
                    flags, seq, _ack, _p, pay = pf.tnp_unpack_hdr(raw)
                    if flags & pf.TNP_FLAG_DGRAM:
                        for ep, emsg in pf.tnp_unpack_ep_msgs(pay):
                            if ep != 0:
                                continue
                            op, maddr, tid, _words = pf.ep0_unpack_msg(emsg)
                            if op == pf.EP0_OP_CFG_READ and maddr == 0:
                                ack_rsp = pf.tnp_pack_hdr(pf.TNP_FLAG_DGRAM | pf.TNP_FLAG_ACK, 0, seq)
                                self.disc_sock.sendto(ack_rsp, addr)
                                rsp = pf.tnp_pack_hdr(pf.TNP_FLAG_DGRAM, 0, 0) + pf.tnp_pack_ep_msg(
                                    0,
                                    struct.pack(">BBBBHI", (pf.EP0_OP_CFG_READ_RESP << 4), 0, 0, 0, tid, self.board_id),
                                )
                                self.disc_sock.sendto(rsp, addr)
                except ValueError:
                    pass

            if self.strm_sock not in readable:
                continue
            try:
                raw, addr = self.strm_sock.recvfrom(2048)
                flags, seq, ack, _p, pay = pf.tnp_unpack_hdr(raw)
            except ValueError:
                continue

            if flags & pf.TNP_FLAG_SYN:
                if seq != 0:
                    self.protocol_errors.append(f"SYN seq={seq} expected 0")
                self.peer_rx_seq = seq
                self.tx_seq = 100
                self.syn_ack_seen = False
                synack = pf.tnp_pack_hdr(pf.TNP_FLAG_SYN | pf.TNP_FLAG_ACK, self.tx_seq, self.peer_rx_seq)
                self.strm_sock.sendto(synack, addr)
                continue

            if flags & pf.TNP_FLAG_RST:
                continue

            if not pay:
                if (flags & pf.TNP_FLAG_ACK) and not self.syn_ack_seen:
                    if ack != self.tx_seq:
                        self.protocol_errors.append(f"Handshake ACK={ack} expected {self.tx_seq}")
                    else:
                        self.syn_ack_seen = True
                continue

            if not self.syn_ack_seen:
                self.protocol_errors.append("Data packet arrived before handshake ACK completed")

            diff = pf.tnp_seq_sub(seq, self.peer_rx_seq)
            if diff == 0:
                # Duplicate packet: Series 1 replies with cumulative last-received ACK
                self.strm_sock.sendto(
                    pf.tnp_pack_hdr(pf.TNP_FLAG_ACK, self.tx_seq, self.peer_rx_seq),
                    addr,
                )
                continue
            if diff != 1:
                self.protocol_errors.append(f"Out-of-order seq={seq} peer_rx_seq={self.peer_rx_seq}")
                continue

            self.peer_rx_seq = seq
            if self.drop_next_data_ack:
                self.drop_next_data_ack = False
                # Force client retransmit without advancing peer_rx_seq (roll back for test)
                self.peer_rx_seq = (seq - 1) & 0xFFF
                continue

            resp_ep = b""
            for ep, msg in pf.tnp_unpack_ep_msgs(pay):
                if ep != 0:
                    continue
                op, maddr, tid, words = pf.ep0_unpack_msg(msg)
                if op == pf.EP0_OP_CFG_READ:
                    val = 0
                    if maddr == 0:
                        val = self.board_id
                    elif maddr == 1:
                        val = 0x0004000E
                    elif maddr == 0x10:
                        val = struct.unpack(">H", self.mac[0:2])[0]
                    elif maddr == 0x11:
                        val = struct.unpack(">I", self.mac[2:6])[0]
                    resp_ep += pf.tnp_pack_ep_msg(
                        0,
                        struct.pack(">BBBBHI", (pf.EP0_OP_CFG_READ_RESP << 4),
                                    (maddr >> 16) & 0xFF, (maddr >> 8) & 0xFF, maddr & 0xFF, tid, val)
                    )
                elif op == pf.EP0_OP_MEM_WRITE:
                    val = words[0]
                    if maddr == 0xFC:
                        self.write_enable = val
                    elif maddr == 0x5001:
                        self.pending_spi_addr = val & 0x7FFFFFFF
                    elif maddr == 0x5002 and self.write_enable:
                        baddr = (self.pending_spi_addr << 2) & ~0xFFFF
                        self.spi[baddr:baddr + 0x10000] = b"\xFF" * 0x10000
                    elif maddr == 0x5000 and self.write_enable:
                        boff = self.pending_spi_addr << 2
                        self.spi[boff:boff + 4] = struct.pack(">I", val)
                elif op == pf.EP0_OP_MEM_READ:
                    boff = self.pending_spi_addr << 2
                    rval = struct.unpack(">I", self.spi[boff:boff + 4])[0] if maddr == 0x5000 else 0
                    resp_ep += pf.tnp_pack_ep_msg(
                        0,
                        struct.pack(">BBBBHI", (pf.EP0_OP_MEM_READ_RESP << 4),
                                    (maddr >> 16) & 0xFF, (maddr >> 8) & 0xFF, maddr & 0xFF, tid, rval)
                    )
            if resp_ep:
                self.tx_seq = (self.tx_seq + 1) & 0xFFF
                pkt = pf.tnp_pack_hdr(pf.TNP_FLAG_ACK, self.tx_seq, self.peer_rx_seq) + resp_ep
                self.strm_sock.sendto(pkt, addr)
            else:
                self.strm_sock.sendto(pf.tnp_pack_hdr(pf.TNP_FLAG_ACK, self.tx_seq, self.peer_rx_seq), addr)


def make_mock_http_server():
    state = {"spi": bytearray(b"\xFF" * (1024 * 1024)), "stage": bytearray(), "slot": "", "off": 0, "size": 0, "crc": 0, "rebooted": False}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def _send_json(self, code: int, obj: dict):
            b = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)

        def do_GET(self):
            u = urllib.parse.urlparse(self.path)
            if u.path == "/api/flash/info":
                self._send_json(200, {
                    "ok": True, "proto": "panotune-flash-v1", "rdid": "202014", "rdsr": 0, "flash_bytes": 0x100000,
                    "mac": "00:1C:02:12:34:56",
                    "gw_version": "0.8.0", "gw_git_rev": "1234abcd", "gw_dirty": 0,
                    "fw_version": "0.8.0", "fw_git_rev": "1234abcd", "fw_dirty": 0,
                    "slots": {"gateware": {"off": 0, "max": pf.GATEWARE_MAX_BYTES},
                              "app": {"off": pf.APP_BYTE_OFF, "max": pf.APP_MAX_BYTES}},
                })
            elif u.path == "/api/flash/read":
                q = urllib.parse.parse_qs(u.query)
                off = int(q["off"][0])
                rlen = int(q["len"][0])
                if off < 0 or rlen <= 0 or rlen > 4096 or off + rlen > len(state["spi"]):
                    self._send_json(404, {"ok": False})
                    return
                chunk = bytes(state["spi"][off:off + rlen])
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(chunk)))
                self.end_headers()
                self.wfile.write(chunk)
            else:
                self._send_json(404, {"ok": False})

        def do_POST(self):
            u = urllib.parse.urlparse(self.path)
            cl = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(cl) if cl > 0 else b""
            if u.path == "/api/flash/begin":
                d = json.loads(body.decode())
                state["slot"] = d["slot"]
                state["off"] = 0 if d["slot"] == "gateware" else pf.APP_BYTE_OFF
                state["size"] = int(d["size"])
                state["crc"] = int(d["crc32"], 16)
                state["stage"] = bytearray(state["size"])
                self._send_json(200, {"ok": True, "slot": state["slot"], "size": state["size"], "chunk_max": 65536})
            elif u.path == "/api/flash/chunk":
                q = urllib.parse.parse_qs(u.query)
                off = int(q["off"][0])
                state["stage"][off:off + len(body)] = body
                self._send_json(200, {"ok": True, "off": off, "len": len(body), "rcvd": off + len(body)})
            elif u.path == "/api/flash/commit":
                d = json.loads(body.decode())
                got_crc = zlib.crc32(state["stage"]) & 0xFFFFFFFF
                assert got_crc == state["crc"] == int(d["crc32"], 16)
                state["spi"][state["off"]:state["off"] + state["size"]] = state["stage"]
                self._send_json(200, {"ok": True, "slot": state["slot"], "size": state["size"],
                                      "crc32": f"{got_crc:08X}", "verified": True,
                                      "reboot_required": True, "power_cycle_required": state["slot"] == "gateware"})
            elif u.path == "/api/system/reboot":
                state["rebooted"] = True
                self._send_json(200, {"ok": True, "rebooting": True})
            else:
                self._send_json(404, {"ok": False})

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, state


def main() -> int:
    # 1. bit2bin roundtrip
    gw_raw = (b"\xFF" * 32) + b"\xAA\x99\x55\x66" + bytes(range(128))
    bit_bytes = make_synthetic_bit(gw_raw)
    meta, decoded = bit2bin.bit_to_bin(bit_bytes)
    assert meta["b"] == "3s1600efg320", meta
    assert decoded == gw_raw

    ptfw_blob = make_synthetic_ptfw(b"PANOTUNE_APP_PAYLOAD_" * 200)

    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        bit_p = tdp / "test.bit"
        gw_p = tdp / "gateware.bin"
        app_p = tdp / "net_app.ptfw"
        bit_p.write_bytes(bit_bytes)
        app_p.write_bytes(ptfw_blob)
        subprocess.check_call([sys.executable, str(ROOT / "tools/bit2bin.py"), str(bit_p), "-o", str(gw_p)])
        assert gw_p.read_bytes() == gw_raw

        # 2. Factory TNP/EP0 loopback test (including batched/unbatched backup & flash --backup)
        fac = MockFactoryServer()
        orig_fac_spi = bytes(((i * 7 + (i >> 8)) & 0xFF) for i in range(1024 * 1024))
        fac.spi[:] = orig_fac_spi
        try:
            assert pf.tnp_seq_sub(5, 3) == 2
            assert pf.tnp_seq_sub(0, 0xFFF) == 1
            assert pf.tnp_seq_sub(0xFFF, 0) == -1
            assert pf.tnp_seq_sub(100, 100) == 0

            disc_out = subprocess.check_output(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--tnp-discover-port", str(fac.disc_sock.getsockname()[1]),
                 "discover", "--broadcast", "127.0.0.1", "--timeout", "0.4"],
                text=True,
            )
            assert "127.0.0.1" in disc_out and "proto=factory" in disc_out and "0x00050000" in disc_out, disc_out

            prb_out = subprocess.check_output(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                 "probe", "127.0.0.1", "--proto", "factory"],
                text=True,
            )
            assert "00:1C:02:12:34:56" in prb_out, prb_out
            assert fac.syn_ack_seen, "Handshake ACK not seen"
            assert not fac.protocol_errors, fac.protocol_errors

            # Retransmit & duplicate-ACK recovery check via in-process FactoryTnpClient
            fac.drop_next_data_ack = True
            cli = pf.FactoryTnpClient("127.0.0.1", port=fac.strm_sock.getsockname()[1], timeout=2.0)
            try:
                cli.connect()
                assert cli.cfg_read(0) == 0x00050000
                assert not fac.drop_next_data_ack
                assert cli.cfg_read(1) == 0x0004000E
            finally:
                cli.close()
            assert not fac.protocol_errors, fac.protocol_errors

            # Partial backup with --batch 1 and --batch 32
            bk1_p = tdp / "fac_bk1.bin"
            subprocess.check_call(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                 "backup", "127.0.0.1", str(bk1_p), "--proto", "factory",
                 "--offset", "256", "--size", "512", "--batch", "1"]
            )
            assert bk1_p.read_bytes() == orig_fac_spi[256:768]
            assert fac.write_enable == 0

            bk32_p = tdp / "fac_bk32.bin"
            subprocess.check_call(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                 "backup", "127.0.0.1", str(bk32_p), "--proto", "factory", "--batch", "32"]
            )
            assert bk32_p.read_bytes() == orig_fac_spi
            assert fac.write_enable == 0

            pre_flash_bk = tdp / "fac_preflash.bin"
            subprocess.check_call(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                 "flash", "127.0.0.1", "--proto", "factory",
                 "--gateware", str(gw_p), "--app", str(app_p), "--write-ptcf",
                 "--backup", str(pre_flash_bk)]
            )
            assert pre_flash_bk.read_bytes() == orig_fac_spi
            assert fac.spi[0:len(gw_raw)] == gw_raw
            assert fac.spi[pf.APP_BYTE_OFF:pf.APP_BYTE_OFF + len(ptfw_blob)] == ptfw_blob
            ptcf_got = fac.spi[pf.CONFIG_BYTE_OFF:pf.CONFIG_BYTE_OFF + 32]
            assert ptcf_got == pf.build_ptcf_v1(b"\x00\x1c\x02\x12\x34\x56")
            assert not fac.protocol_errors, fac.protocol_errors
        finally:
            fac.close()

        # 2b. Factory flash on a G2 Rev B: gateware goes to the MultiBoot slot at 0x480000,
        # leaving the MultiBoot header (0x000000) and factory Golden (0x040000) untouched.
        fac = MockFactoryServer(board_id=0x08010000, spi_bytes=16 * 1024 * 1024)
        try:
            out = subprocess.check_output(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                 "flash", "127.0.0.1", "--proto", "factory", "--gateware", str(gw_p)],
                text=True,
            )
            assert "gateware max 4220212 B at 0x480000" in out, out
            assert fac.spi[0x480000:0x480000 + len(gw_raw)] == gw_raw
            assert fac.spi[0:0x480000] == b"\xFF" * 0x480000
            assert not fac.protocol_errors, fac.protocol_errors
        finally:
            fac.close()

        # 2c. Unaligned --gateware-offset on a G2 Rev C (8 MB, 64 KB sectors): needs --yes,
        # head is padded with 0xFF so the image lands at the exact byte offset.
        fac = MockFactoryServer(board_id=0x08010002, spi_bytes=8 * 1024 * 1024)
        try:
            base = [sys.executable, str(ROOT / "tools/panoflash.py"),
                    "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                    "flash", "127.0.0.1", "--proto", "factory", "--gateware", str(gw_p),
                    "--gateware-offset", "0x290002"]
            rc = subprocess.run(base, stdin=subprocess.DEVNULL, capture_output=True, text=True)
            assert rc.returncode == 1 and "erase size" in rc.stderr, rc.stderr
            assert fac.spi[0x290000:0x2A0000] == b"\xFF" * 0x10000
            subprocess.check_call(base + ["--yes"])
            assert fac.spi[0x290002:0x290002 + len(gw_raw)] == gw_raw
            assert fac.spi[0x290000:0x290002] == b"\xFF\xFF"
            assert not fac.protocol_errors, fac.protocol_errors

            # Answering "no" to the head-sector erase keeps the bytes before the offset.
            head = bytes(range(0x40, 0x50))
            fac.spi[0x2A0000 - 0x10:0x2A0000] = b"\xFF" * 0x10
            fac.spi[0x2A0000:0x2B0000] = b"\xFF" * 0x10000
            fac.spi[0x2A0000 - 0x100:0x2A0000 - 0x100 + len(head)] = head
            off = 0x2A0000 - 0x100 + len(head)
            fac.spi[off:0x2A0000] = b"\xFF" * (0x2A0000 - off)
            orig_argv, orig_input, orig_isatty = sys.argv, builtins.input, sys.stdin.isatty
            asked: list[str] = []
            try:
                sys.argv = ["panoflash.py", "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                            "flash", "127.0.0.1", "--proto", "factory", "--gateware", str(gw_p),
                            "--gateware-offset", hex(off)]
                builtins.input = lambda q: (asked.append(q), "n")[1]
                sys.stdin.isatty = lambda: True
                assert pf.main() == 0
            finally:
                sys.argv, builtins.input, sys.stdin.isatty = orig_argv, orig_input, orig_isatty
            assert asked and "Erase sector 0x290000 first?" in asked[0], asked
            assert fac.spi[0x2A0000 - 0x100:off] == head
            assert fac.spi[off:off + len(gw_raw)] == gw_raw
            assert not fac.protocol_errors, fac.protocol_errors

            # --no-erase over a head range that is not blank: abort before writing anything.
            off2 = 0x2B0000 - 0x40
            fac.spi[0x2B0000 - 0x80:0x2C0000] = b"\xFF" * (0x10000 + 0x80)
            fac.spi[off2 + 0x20] = 0x5A
            snap = bytes(fac.spi)
            nb = [sys.executable, str(ROOT / "tools/panoflash.py"),
                  "--tnp-port", str(fac.strm_sock.getsockname()[1]),
                  "flash", "127.0.0.1", "--proto", "factory", "--gateware", str(gw_p),
                  "--gateware-offset", hex(off2), "--no-erase"]
            rc = subprocess.run(nb, stdin=subprocess.DEVNULL, capture_output=True, text=True)
            assert rc.returncode == 1, (rc.stdout, rc.stderr)
            assert f"SPI 0x{off2 + 0x20:06X} reads 0x5A, not erased" in rc.stderr, rc.stderr
            assert bytes(fac.spi) == snap

            # --no-erase over a blank head range: no prompt, programs without erasing that sector.
            fac.spi[off2 + 0x20] = 0xFF
            fac.spi[0x2B0000 - 0x80] = 0x11  # before the offset: must survive
            subprocess.check_call(nb, stdin=subprocess.DEVNULL)
            assert fac.spi[0x2B0000 - 0x80] == 0x11
            assert fac.spi[off2:off2 + len(gw_raw)] == gw_raw
            assert not fac.protocol_errors, fac.protocol_errors
        finally:
            fac.close()

        # 3. Native PanoTune HTTP /api/flash/* loopback test (including backup & flash --backup)
        srv, hstate = make_mock_http_server()
        orig_http_spi = bytes(((i * 13 + 5) & 0xFF) for i in range(1024 * 1024))
        hstate["spi"][:] = orig_http_spi
        try:
            hport = srv.server_address[1]
            prb_pt = subprocess.check_output(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--http-port", str(hport), "probe", "127.0.0.1", "--proto", "panotune"],
                text=True,
            )
            assert "panotune-flash-v1" in prb_pt and "202014" in prb_pt, prb_pt
            assert "GW:    v0.8.0 (1234abcd)" in prb_pt and "FW:    v0.8.0 (1234abcd)" in prb_pt, prb_pt

            http_bk = tdp / "http_bk.bin"
            subprocess.check_call(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--http-port", str(hport),
                 "backup", "127.0.0.1", str(http_bk), "--proto", "panotune"]
            )
            assert http_bk.read_bytes() == orig_http_spi

            subprocess.check_call(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--http-port", str(hport),
                 "flash", "127.0.0.1", "--proto", "panotune",
                 "--gateware", str(gw_p),
                 "--chunk-size", "1024", "--reboot"]
            )
            assert hstate["spi"][0:len(gw_raw)] == gw_raw
            assert hstate["rebooted"] is False

            pre_app_bk = tdp / "http_pre_app.bin"
            subprocess.check_call(
                [sys.executable, str(ROOT / "tools/panoflash.py"),
                 "--http-port", str(hport),
                 "flash", "127.0.0.1", "--proto", "panotune",
                 "--app", str(app_p), "--backup", str(pre_app_bk),
                 "--chunk-size", "1024", "--reboot"]
            )
            assert pre_app_bk.read_bytes() == bytes(hstate["spi"][:0x0C0000]) + orig_http_spi[0x0C0000:]
            assert hstate["spi"][pf.APP_BYTE_OFF:pf.APP_BYTE_OFF + len(ptfw_blob)] == ptfw_blob
            assert hstate["rebooted"] is True
        finally:
            srv.shutdown()

        # 4. mk_release manifest.json & SHA256SUMS roundtrip
        rel_build = tdp / "rel_build"
        rel_out = tdp / "rel_out"
        rel_build.mkdir()
        (rel_build / "gateware.bin").write_bytes(gw_raw)
        (rel_build / "net_app.ptfw").write_bytes(ptfw_blob)
        for pmod_name in mk_release.PMOD_NAMES:
            (rel_build / f"{pmod_name}.pmod").write_bytes(b"PMOD\x01\x00\x00\x00" + pmod_name.encode())
        manifest = mk_release.build_release(
            version="0.8.0",
            git_rev="1234abcd",
            dirty=0,
            build_dir=rel_build,
            out_dir=rel_out,
        )
        assert manifest["version"] == "0.8.0" and manifest["git_rev"] == "1234abcd"
        assert len(manifest["pmods"]) == len(mk_release.PMOD_NAMES)
        assert (rel_out / "manifest.json").is_file()
        sums_txt = (rel_out / "SHA256SUMS").read_text(encoding="utf-8")
        assert "gateware.bin" in sums_txt and "net_app.ptfw" in sums_txt and "pmods/sendspin.pmod" in sums_txt

    print("ALL FLASH TOOL LOOPBACK TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
