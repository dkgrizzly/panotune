# Contributing to PanoTune

Thank you for contributing to **PanoTune**. This document covers the full developer toolchain, project rules, required verification tests before submitting a Pull Request, and diagnostic information to include when filing an issue.

Regular end users who only want to build and run the firmware should follow the minimal instructions in [README.md](README.md).

---

## Developer Toolchain Setup

In addition to the user build tools (`yosys`, Xilinx ISE 14.7 WebPACK CLI, `riscv64-unknown-elf-gcc`, `python3`, `openFPGALoader`), contributors running the full simulation and codec test suite need:

- **HDL Simulation**: Icarus Verilog (`iverilog >= 12.0`) and Verilator (`verilator >= 5.0`)
- **Host C Compiler & Audio Tools**: `gcc`, `picolibc` (for `rv32-check`), `ffmpeg`, and `python3-numpy`
- **Hardware Audio Capture (optional)**: `alsa-utils` (`amixer`, `arecord`) when verifying live Panologic G1 analog audio output

Verify all developer tools are installed and discoverable:

```sh
make check-tools
```

---

## Project Rules

1. **Strict `GPL-3.0-or-later` Licensing (`REQ-LIC-001`)**
   - All first-party `.v`, `.vh`, `.sv`, `.c`, `.h`, `.S`, `.py`, `.sh`, `.html`, `.ld`, and `Makefile` files MUST carry an `SPDX-License-Identifier: GPL-3.0-or-later` header.
   - Do not introduce GPLv2-only or proprietary code. Verify with `make check-licenses`.

2. **Strict Privacy & Test Network Addressing**
   - Never commit private LAN IPv4 addresses or real test-harness MAC addresses into source files, documentation, test harnesses, or commit messages.
   - Simulation harnesses and documentation examples MUST use RFC 5737 documentation addresses (`192.0.2.0/24`).

3. **Non-Destructive FPGA Programming During Development**
   - Always load development bitstreams into FPGA SRAM (`make soc-prog`, without `-f`) rather than overwriting SPI flash during iterative testing.

4. **Resource & Timing Budgets (`XC3S1600E-5FGG320C`)**
   - `make soc-bit` MUST close static timing (`0 timing errors` in `build/panotune_top.twr`).
   - Fit within `36` `RAMB16` blocks and `build/panotune_top.bit <= 786,432` bytes.
   - Compressed firmware slots (`build/*.ptfw`) MUST stay `<= 196,608` bytes (`192 KB`).

---

## Tests to Run Before Submitting a Pull Request

Run the complete verification suite cleanly from a clean or updated build:

```sh
# 1. Verify toolchain & SPDX license compliance
make check-tools
make check-licenses
make rv32-check

# 2. Run the full M0-M15 RTL, codec, host sanitizer, flash-tool & Verilator SoC regression suite
make test-all

# Individual milestone targets remain available (plus test-m12*..test-m15*, test-img-unit, test-hid-unit, test-flash-tools)
```

If your PR modifies Verilog RTL, constraints (`constraints/*.ucf`), or clocking, you MUST also rebuild the FPGA bitstream and verify `0 timing errors`:

```sh
make soc-bit
```

If your change adds or fulfills specification requirements, update [docs/specs/COMPLIANCE.md](docs/specs/COMPLIANCE.md) and the corresponding `docs/specs/SPEC-*.md` file in the same PR.

### Per-Subsystem Quick Targets

| Change Area | Recommended Target(s) |
| :--- | :--- |
| CPU, caches, SPI, timers, UART | `make test-m1-unit test-m2-boot` |
| Mobile LPDDR controller / PHY | `make test-m2-lpddr test-m2-boot` |
| Audio I2S DMA / IDT / WM8750 RTL | `make test-m3-rtl test-m3-audio` |
| WAV / FLAC / MP3 decoders | `make test-m3-codecs test-m3-audio` |
| ISP1760 bridge / USB / FAT32 / `.pmod` | `make test-m4-bridge test-m4-usb` |
| 10/100 MII Ethernet MAC / netboot | `make test-m5a-mac test-m5a-netboot` |
| TCP/IP, Web UI, REST/SSE, streaming | `make test-m5b-unit test-m5b-net` |
| Loadable streaming modules (`snapcast.pmod`, `rtp_udp.pmod`) | `make test-m6-unit test-m6-verilator` |
| Optional text-only VGA (`vga_text_ctrl`, `vga_console`) | `make test-m7-rtl test-m7-verilator` |
| Loadable Sendspin player (`sendspin.pmod`) | `make test-m9-unit test-m9-verilator` |
| Loadable MPD control server (`mpd.pmod`, TCP 6600) | `make test-m10-unit test-m10-verilator` |
| Dynamic Codec ABI & Maxmod (`maxmod.pmod`) | `make test-m11-unit test-m11-verilator` |
| Dynamic codecs (`flac`/`mp3`/`opus`/`vorbis`) | `make test-m12a-verilator test-m12b-verilator test-m12c-verilator test-m13-verilator` |
| Playlists & USB `/pmods` management | `make test-m14-verilator test-m15-verilator` |
| JPEG/PNG artwork, USB HID & `panoflash.py` | `make test-img-unit test-hid-unit test-flash-tools` |

---

## Before Opening an Issue

1. Confirm your local tree builds and check whether the failure reproduces in simulation (`make test-m5b-net`, etc.).
2. Include the following diagnostics (redacting any private LAN IPv4 or MAC addresses):
   - Exact commit hash (`git rev-parse --short HEAD`)
   - Toolchain summary (`make check-tools`)
   - Failing command and full error output (or `build/panotune_top.twr` summary for ISE timing/PAR issues)
   - On Panologic G1 hardware issues: `python3 tools/panotool.py --host <BOARD_IP> info` and `python3 tools/panotool.py --host <BOARD_IP> console --cmd log`
