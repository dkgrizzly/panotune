#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Patch Yosys-emitted Xilinx EDIF 1-bit parity ports on RAMB16_* primitives
so ISE 14.7 edif2ngd/ngdbuild recognizes them as 1-bit vector buses (<0:0>).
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


def patch_edif(path: str) -> None:
    """Rewrite scalar RAMB16 parity ports to <0:0> vector ports in EDIF file."""
    with open(path, "r", encoding="utf-8") as f:
        text = f.read()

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
        print(f"fix_xilinx_edif: {path}: no scalar RAMB16 parity ports found")
        return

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

    with open(path, "w", encoding="utf-8") as f:
        f.write(text)

    cells_str = ", ".join(sorted(affected_cells))
    print(
        f"fix_xilinx_edif: {path}: patched cells=[{cells_str}], "
        f"instances={len(affected_insts)}, portRefs={portref_count}"
    )


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(f"Usage: {sys.argv[0]} <file.edif>")
    patch_edif(sys.argv[1])
