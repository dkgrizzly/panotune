#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Post-process Yosys-emitted Xilinx EDIF for ISE 14.7 edif2ngd/ngdbuild:
1. Convert scalar 1-bit parity ports on RAMB16_* primitives to <0:0> vector buses.
2. Restore top-level port names on flattened nets wired directly to top-level ports
   (e.g. inout pads instantiated inside submodules).
"""

import re
import sys

PARITY_PORTS = ("DIP", "DOP", "DIPA", "DOPA", "DIPB", "DOPB")

CELL_START_RE = re.compile(r"\(cell\s+(RAMB16_[A-Za-z0-9_]+)\b")
PORT_RE = re.compile(
    r"\(port\s+(" + "|".join(PARITY_PORTS) + r")\s+\(direction\s+(INPUT|OUTPUT)\)\)"
)
INST_HDR_RE = re.compile(
    r"\(instance\s+(?:\(rename\s+([^\s()]+)\s+\"[^\"]*\"\)|([^\s()]+))\s+"
    r"\(viewRef\s+\S+\s+\(cellRef\s+(RAMB16_[A-Za-z0-9_]+)\s+\(libraryRef\s+LIB\)\)"
)
ARRAY_PORT_RE = re.compile(
    r"\(port\s+\(array\s+(?:\(rename\s+([^\s()]+)\s+\"([^\"]*)\"\)|([^\s()]+))\s+(\d+)\)\s+\(direction\s+(?:INPUT|OUTPUT|INOUT)\)\)"
)
RANGE_RE = re.compile(r"<(\d+):(\d+)>")
SCALAR_PORT_RE = re.compile(r"\(port\s+([^\s()]+)\s+\(direction\s+(?:INPUT|OUTPUT|INOUT)\)\)")
NET_RENAME_RE = re.compile(r"\(net\s+\(rename\s+([^\s()]+)\s+\"([^\"]*)\"\)\s+\(joined\b")
TOP_MEMBER_REF_RE = re.compile(r"\(portRef\s+\(member\s+([^\s()]+)\s+(\d+)\)\)(?!\s*\(instanceRef)")
TOP_SCALAR_REF_RE = re.compile(r"\(portRef\s+([^\s()]+)\)(?!\s*\(instanceRef)")


def find_matching_paren(text: str, start: int) -> int:
    """Return index of matching ')' for '(' at start, ignoring string literals."""
    depth = 0
    in_str = False
    i = start
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == '"':
            in_str = not in_str
        elif not in_str:
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    return i
        i += 1
    raise ValueError(f"Unmatched '(' at offset {start}")


def fix_ramb_parity_ports(text: str) -> tuple[str, list[str], int, int]:
    """Rewrite scalar RAMB16 parity ports to <0:0> vector ports."""
    affected_cells: dict[str, set[str]] = {}
    out_parts: list[str] = []
    pos = 0

    for m in CELL_START_RE.finditer(text):
        cell_start = m.start()
        if cell_start < pos:
            continue
        cell_name = m.group(1)
        cell_end = find_matching_paren(text, cell_start)
        cell_block = text[cell_start : cell_end + 1]

        found_ports: set[str] = set()

        def repl_port(pm: re.Match[str]) -> str:
            pname, pdir = pm.group(1), pm.group(2)
            found_ports.add(pname)
            return f'(port (array (rename {pname} "{pname}<0:0>") 1) (direction {pdir}))'

        new_block = PORT_RE.sub(repl_port, cell_block)
        if found_ports:
            affected_cells[cell_name] = found_ports
        out_parts.append(text[pos:cell_start])
        out_parts.append(new_block)
        pos = cell_end + 1

    out_parts.append(text[pos:])
    text = "".join(out_parts)

    if not affected_cells:
        return text, [], 0, 0

    affected_insts: dict[str, set[str]] = {}
    for m in INST_HDR_RE.finditer(text):
        inst_id = m.group(1) or m.group(2)
        cell_name = m.group(3)
        if cell_name in affected_cells:
            affected_insts[inst_id] = affected_cells[cell_name]

    portref_count = 0
    if affected_insts:
        inst_alt = "|".join(re.escape(k) for k in affected_insts)
        port_alt = "|".join(PARITY_PORTS)
        portref_re = re.compile(
            rf"\(portRef\s+({port_alt})\s+\(instanceRef\s+({inst_alt})\)\)"
        )

        def repl_portref(rm: re.Match[str]) -> str:
            nonlocal portref_count
            pname, inst_id = rm.group(1), rm.group(2)
            if pname not in affected_insts[inst_id]:
                return rm.group(0)
            portref_count += 1
            return f"(portRef (member {pname} 0) (instanceRef {inst_id}))"

        text = portref_re.sub(repl_portref, text)

    return text, sorted(affected_cells), len(affected_insts), portref_count


def fix_top_port_nets(text: str) -> tuple[str, int]:
    """Strip submodule prefixes from flattened nets wired to top-level ports."""
    lib_idx = text.find("(library DESIGN")
    if lib_idx < 0:
        return text, 0

    iface_idx = text.find("(interface", lib_idx)
    if iface_idx < 0:
        return text, 0
    iface_end = find_matching_paren(text, iface_idx)
    iface_block = text[iface_idx : iface_end + 1]

    top_ports: dict[str, int | None] = {}
    for m in ARRAY_PORT_RE.finditer(iface_block):
        pname = m.group(1) or m.group(3)
        rename_str = m.group(2) or ""
        width = int(m.group(4))
        rm = RANGE_RE.search(rename_str)
        top_ports[pname] = int(rm.group(1)) if rm else (width - 1)
    for m in SCALAR_PORT_RE.finditer(iface_block):
        if m.group(1) not in top_ports:
            top_ports[m.group(1)] = None

    if not top_ports:
        return text, 0

    contents_idx = text.find("(contents", iface_end)
    if contents_idx < 0:
        return text, 0

    renamed = 0
    out_parts: list[str] = [text[:contents_idx]]
    pos = contents_idx

    for m in NET_RENAME_RE.finditer(text, contents_idx):
        net_start = m.start()
        if net_start < pos:
            continue
        net_id, old_name = m.group(1), m.group(2)
        joined_start = m.end() - len("(joined")
        joined_end = find_matching_paren(text, joined_start)
        joined_block = text[joined_start : joined_end + 1]

        want: str | None = None
        for pm in TOP_MEMBER_REF_RE.finditer(joined_block):
            pname, member_idx = pm.group(1), int(pm.group(2))
            msb = top_ports.get(pname)
            if msb is not None:
                want = f"{pname}[{msb - member_idx}]"
                break

        if want is None:
            for pm in TOP_SCALAR_REF_RE.finditer(joined_block):
                pname = pm.group(1)
                if pname in top_ports and top_ports[pname] is None:
                    want = pname
                    break

        if want is not None and old_name != want:
            out_parts.append(text[pos:net_start])
            out_parts.append(f'(net (rename {net_id} "{want}") (joined')
            pos = m.end()
            renamed += 1

    out_parts.append(text[pos:])
    return "".join(out_parts), renamed


def patch_edif(path: str) -> None:
    """Apply all ISE 14.7 EDIF compatibility fixes in place."""
    with open(path, "r", encoding="utf-8") as f:
        text = f.read()

    text, cells, inst_cnt, portref_cnt = fix_ramb_parity_ports(text)
    text, renamed_nets = fix_top_port_nets(text)

    with open(path, "w", encoding="utf-8") as f:
        f.write(text)

    cells_str = ", ".join(cells) if cells else "none"
    print(
        f"fix_xilinx_edif: {path}: cells=[{cells_str}], "
        f"instances={inst_cnt}, portRefs={portref_cnt}, topPortNetsRenamed={renamed_nets}"
    )


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(f"Usage: {sys.argv[0]} <file.edif>")
    patch_edif(sys.argv[1])
