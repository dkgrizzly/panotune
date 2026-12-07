# PanoTune

**PanoTune** is a GNU GPLv3-licensed streaming and standalone USB music player built in clean-room Verilog gateware and RISC-V firmware for the unmodified **Panologic G1** zero client (`XC3S1600E-5FGG320C`).

## Features (Target Architecture)
- **Audio Hardware**: Wolfson `WM8750BL` stereo codec clocked via the onboard `IDT ICS307M` programmable synthesizer (bit-exact `11.2896 MHz` and `12.288 MHz` MCLKs for 44.1 / 48 / 88.2 / 96 kHz, 16/24-bit I2S DMA), hardware volume, bass/treble EQ, and headphone/speaker routing.
- **Audio Formats (Built-in)**: WAV/PCM (16/24-bit), MP3 (fixed-point), FLAC (fixed-point lossless).
- **Network Streaming (10/100 MII `KSZ8721BL`)**:
  - Built-in: HTTP/Icecast/Shoutcast (ICY metadata, M3U/PLS), SlimProto/Squeezelite (Lyrion Music Server).
  - Runtime-loadable `*.pmod` modules: Snapcast client (PCM/FLAC multi-room sync), MPD control server (port 6600), Raw UDP/RTP PCM sink.
- **Standalone FAT32 USB Mode**: Local playback from USB flash drives (`ISP1760` + `USB2513`), runtime `*.pmod` module loading from `/panotune/modules/` (or uploaded over HTTP), Pano button + RGB LED controls, and optional USB HID keyboard media keys.
- **Web UI & Optional VGA**: Headless-first gzip-compressed Web UI + JSON REST/SSE API, plus optional 640x480 / 800x600 VGA tile/text UI with live VU/spectrum bars on `TI THS8135`.

## Toolchain
- **Simulation**: Icarus Verilog (`iverilog`), Verilator (`verilator`)
- **Synthesis**: Yosys (`synth_xilinx -family xc3se -ise -flatten`)
- **P&R / Bitstream**: Xilinx ISE 14.7 CLI (`/opt/Xilinx/14.7/ISE_DS`: `ngdbuild`, `map`, `par`, `trce`, `bitgen`)
- **Firmware**: `riscv64-unknown-elf-gcc` (`-march=rv32imc -mabi=ilp32`) + `picolibc`
- **Programmer**: `openFPGALoader` (`/home/grizzly/.local/bin/openFPGALoader`) with DirtyJTAG (`1209:c0ca`)

## Quick Start (Milestone 0)
```sh
make check-tools
make check-licenses
make smoke-sim
make smoke-synth
make smoke-bit
make smoke-prog      # Loads SRAM only via DirtyJTAG (does not touch SPI flash)
make rv32-check
```

## License
GNU General Public License v3.0 or later (`GPL-3.0-or-later`). See [LICENSE](LICENSE).
