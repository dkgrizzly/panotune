#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""PanoTune Ethernet Netboot & Two-Way UDP Console Client (UDP 5054 / 5055)."""

import argparse
import os
import socket
import struct
import sys
import time
import zlib

UDP_PORT_CTRL = 5054
UDP_PORT_BEACON = 5055

CMD_DISCOVER = 0x01
CMD_PEEK = 0x02
CMD_POKE = 0x03
CMD_MDIO_RD = 0x04
CMD_MDIO_WR = 0x05
CMD_MEMTEST = 0x06
CMD_BOOT_BEGIN = 0x10
CMD_BOOT_DATA = 0x11
CMD_BOOT_EXEC = 0x12
CMD_CONSOLE = 0x20

HDR_FMT = "<2sBBIII"
HDR_SIZE = struct.calcsize(HDR_FMT)


def fmt_ip(u32: int) -> str:
    return ".".join(str((u32 >> s) & 0xFF) for s in (24, 16, 8, 0))


def parse_discover_payload(pay: bytes) -> dict:
    mac = pay[0:6]
    rd_tap, link, ip, mask, gw, uptime_us, rx_cnt, tx_cnt = struct.unpack("<BBIIIIII", pay[6:32])
    return {
        "mac": ":".join(f"{b:02X}" for b in mac),
        "rd_tap": rd_tap,
        "link": bool(link),
        "ip": fmt_ip(ip),
        "mask": fmt_ip(mask),
        "gw": fmt_ip(gw),
        "uptime_ms": uptime_us / 1000.0,
        "rx_cnt": rx_cnt,
        "tx_cnt": tx_cnt,
    }


def rpc_call(sock: socket.socket, host: str, port: int, cmd: int, arg0: int = 0,
             arg1: int = 0, payload: bytes = b"", seq: int = 1, retries: int = 4) -> tuple[int, int, int, bytes]:
    pkt = struct.pack(HDR_FMT, b"PT", cmd, 0, seq, arg0, arg1) + payload
    for _ in range(retries):
        sock.sendto(pkt, (host, port))
        deadline = time.monotonic() + 0.75
        while time.monotonic() < deadline:
            sock.settimeout(max(0.05, deadline - time.monotonic()))
            try:
                data, _ = sock.recvfrom(2048)
            except socket.timeout:
                break
            if len(data) < HDR_SIZE:
                continue
            magic, rcmd, status, rseq, rarg0, rarg1 = struct.unpack(HDR_FMT, data[:HDR_SIZE])
            if magic == b"pt" and rcmd == cmd and rseq == seq:
                return status, rarg0, rarg1, data[HDR_SIZE:]
    raise TimeoutError(f"Timeout waiting for cmd=0x{cmd:02X} seq={seq} from {host}:{port}")


def cmd_discover(args: argparse.Namespace) -> int:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.bind(("", UDP_PORT_BEACON if args.listen_beacon else 0))
    pkt = struct.pack(HDR_FMT, b"PT", CMD_DISCOVER, 0, 1, 0, 0)
    if not args.listen_beacon:
        sock.sendto(pkt, ("255.255.255.255", args.port))
    seen = set()
    end = time.monotonic() + args.timeout
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            data, addr = sock.recvfrom(2048)
        except socket.timeout:
            break
        if len(data) < HDR_SIZE + 32:
            continue
        magic, rcmd, _, _, phy, _ = struct.unpack(HDR_FMT, data[:HDR_SIZE])
        if magic == b"pt" and rcmd == CMD_DISCOVER and addr[0] not in seen:
            seen.add(addr[0])
            info = parse_discover_payload(data[HDR_SIZE:HDR_SIZE + 32])
            print(f"{addr[0]}  mac={info['mac']}  phy={phy}  link={info['link']}  "
                  f"tap={info['rd_tap']}  rx={info['rx_cnt']}  tx={info['tx_cnt']}  "
                  f"uptime={info['uptime_ms']:.1f}ms")
    return 0 if seen else 1


def main() -> int:
    ap = argparse.ArgumentParser(description="PanoTune M5a Ethernet Netboot & Console CLI")
    ap.add_argument("--host", default=None, help="Target IPv4 address (required except for discover)")
    ap.add_argument("--port", type=int, default=UDP_PORT_CTRL, help="Target UDP control port")
    sub = ap.add_subparsers(dest="subcmd", required=True)

    p_disc = sub.add_parser("discover", help="Broadcast-discover PanoTune boards")
    p_disc.add_argument("--timeout", type=float, default=2.0)
    p_disc.add_argument("--listen-beacon", action="store_true")

    sub.add_parser("info", help="Query target status and network configuration")

    p_peek = sub.add_parser("peek", help="Read 32-bit words from target memory/MMIO")
    p_peek.add_argument("addr", type=lambda x: int(x, 0))
    p_peek.add_argument("words", type=int, nargs="?", default=1)

    p_poke = sub.add_parser("poke", help="Write 32-bit word to target memory/MMIO")
    p_poke.add_argument("addr", type=lambda x: int(x, 0))
    p_poke.add_argument("val", type=lambda x: int(x, 0))

    p_mdio = sub.add_parser("mdio", help="Read or write KSZ8721BL MDIO register")
    p_mdio.add_argument("reg", type=lambda x: int(x, 0))
    p_mdio.add_argument("val", type=lambda x: int(x, 0), nargs="?", default=None)
    p_mdio.add_argument("--phy", type=int, default=None)

    sub.add_parser("memtest", help="Run full 32 MB Mobile LPDDR self-test")

    p_con = sub.add_parser("console", help="Interactive or one-shot two-way UDP console")
    p_con.add_argument("--cmd", default=None, help="Send one command and print reply")

    p_boot = sub.add_parser("boot", help="Upload raw firmware binary into LPDDR and jump")
    p_boot.add_argument("file", help="Path to raw RV32 binary (.bin)")
    p_boot.add_argument("--load", type=lambda x: int(x, 0), default=0x40000000)
    p_boot.add_argument("--entry", type=lambda x: int(x, 0), default=0x40000000)

    args = ap.parse_args()
    if args.subcmd == "discover":
        return cmd_discover(args)
    if not args.host:
        ap.error("--host is required for this command (run 'discover' to find target IP)")

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    seq = 1

    if args.subcmd == "info":
        st, _, phy, pay = rpc_call(sock, args.host, args.port, CMD_DISCOVER, seq=seq)
        if st != 0 or len(pay) < 32:
            print(f"ERROR: status={st}", file=sys.stderr)
            return 1
        info = parse_discover_payload(pay[:32])
        info["phy_addr"] = phy
        for k, v in info.items():
            print(f"{k}: {v}")
        return 0

    if args.subcmd == "peek":
        rem = args.words
        cur = args.addr
        while rem > 0:
            n = min(rem, 128)
            st, _, _, pay = rpc_call(sock, args.host, args.port, CMD_PEEK, cur, n, seq=seq)
            seq += 1
            if st != 0 or len(pay) < n * 4:
                print(f"ERROR: peek 0x{cur:08X} status={st}", file=sys.stderr)
                return 1
            for i in range(n):
                val, = struct.unpack("<I", pay[i * 4:(i + 1) * 4])
                print(f"0x{cur + i * 4:08X}: 0x{val:08X}")
            cur += n * 4
            rem -= n
        return 0

    if args.subcmd == "poke":
        st, _, _, _ = rpc_call(sock, args.host, args.port, CMD_POKE, args.addr, args.val, seq=seq)
        print(f"poke 0x{args.addr:08X} = 0x{args.val:08X} -> status={st}")
        return 0 if st == 0 else 1

    if args.subcmd == "mdio":
        phy = args.phy
        if phy is None:
            _, _, phy, _ = rpc_call(sock, args.host, args.port, CMD_DISCOVER, seq=seq)
            seq += 1
        if args.val is None:
            st, _, val, _ = rpc_call(sock, args.host, args.port, CMD_MDIO_RD, phy, args.reg, seq=seq)
            print(f"MDIO phy={phy} reg=0x{args.reg:02X} -> 0x{val:04X} (status={st})")
        else:
            st, _, _, _ = rpc_call(sock, args.host, args.port, CMD_MDIO_WR, (phy << 8) | args.reg, args.val, seq=seq)
            print(f"MDIO phy={phy} reg=0x{args.reg:02X} <- 0x{args.val:04X} (status={st})")
        return 0 if st == 0 else 1

    if args.subcmd == "memtest":
        st, _, _, pay = rpc_call(sock, args.host, args.port, CMD_MEMTEST, seq=seq)
        if st == 0:
            print("LPDDR 32MB SELFTEST PASS")
            return 0
        if len(pay) >= 16:
            stage, addr, exp, got = struct.unpack("<IIII", pay[:16])
            print(f"LPDDR FAIL stage={stage} addr=0x{addr:08X} exp=0x{exp:08X} got=0x{got:08X}", file=sys.stderr)
        return 1

    if args.subcmd == "console":
        if args.cmd is not None:
            b = args.cmd.encode("utf-8")
            st, _, _, pay = rpc_call(sock, args.host, args.port, CMD_CONSOLE, len(b), 0, b, seq=seq)
            sys.stdout.write(pay.decode("utf-8", errors="replace"))
            sys.stdout.flush()
            return 0 if st == 0 else 1
        print(f"Connected to PanoTune UDP console at {args.host}:{args.port} (type 'quit' to exit)")
        while True:
            try:
                line = input("panotune> ")
            except EOFError:
                break
            if line.strip() in ("quit", "exit"):
                break
            b = line.encode("utf-8")
            st, _, _, pay = rpc_call(sock, args.host, args.port, CMD_CONSOLE, len(b), 0, b, seq=seq)
            seq += 1
            sys.stdout.write(pay.decode("utf-8", errors="replace"))
            sys.stdout.flush()
        return 0

    if args.subcmd == "boot":
        with open(args.file, "rb") as f:
            data = f.read()
        crc = zlib.crc32(data) & 0xFFFFFFFF
        total = len(data)
        st, _, _, _ = rpc_call(sock, args.host, args.port, CMD_BOOT_BEGIN, args.load, total, seq=seq)
        seq += 1
        if st != 0:
            print(f"BOOT_BEGIN failed status={st}", file=sys.stderr)
            return 1
        off = 0
        while off < total:
            chunk = data[off:off + 1024]
            st, _, _, _ = rpc_call(sock, args.host, args.port, CMD_BOOT_DATA, off, len(chunk), chunk, seq=seq)
            seq += 1
            if st != 0:
                print(f"BOOT_DATA failed at off=0x{off:X} status={st}", file=sys.stderr)
                return 1
            off += len(chunk)
        st, _, _, _ = rpc_call(sock, args.host, args.port, CMD_BOOT_EXEC, args.entry, crc, seq=seq)
        if st != 0:
            print(f"BOOT_EXEC failed status={st}", file=sys.stderr)
            return 1
        print(f"Netbooted {total} bytes to 0x{args.load:08X} (entry=0x{args.entry:08X}, crc=0x{crc:08X})")
        return 0

    return 1


if __name__ == "__main__":
    sys.exit(main())
