# PanoTune

**PanoTune** is a GNU GPLv3-licensed network audio receiver and standalone USB music player implemented in clean-room Verilog gateware and RISC-V firmware for the unmodified **Panologic G1** (`XC3S1600E-5FGG320C`) and **Panologic G2** (`XC6SLX150-2-FGG484` / `XC6SLX100-3-FGG484`) zero clients.

## Milestone Status

| Milestone | Scope | Status |
| :--- | :--- | :--- |
| **M0** | Toolchain, Pin Constraints, DirtyJTAG SRAM Smoke Test | Complete (Hardware Verified) |
| **M1** | Hazard3 RV32IMC SoC, 16 KB I$/8 KB D$, 16 KB Scratchpad SRAM, SPI Bootloader | Complete (Hardware Verified) |
| **M2** | Clean-Room Verilog Mobile LPDDR Controller (32 MB `MT46H8M32LFB5-6`) | Complete (Hardware Verified) |
| **M3** | Audio Subsystem (`IDT ICS307M`, `WM8750BL`, I2S DMA + VU/Slip) & WAV/FLAC/MP3 Codecs | Complete (Hardware Verified) |
| **M4** | USB Host (`ISP1760` + `USB2513`), FAT32, HID Media Keys & `*.pmod` Module Loader | Complete (Hardware Verified) |
| **M5a** | 10/100 MII Ethernet MAC (`KSZ8721BL`), MDIO, `PTCF` Config & UDP Netboot/Console | Complete (Hardware Verified) |
| **M5b** | Bare-Metal TCP/IP, mDNS (`panotune.local`), Gzipped Web UI & REST/SSE API | Complete (Hardware Verified) |
| **M6** | Loadable Streaming Protocol Modules (`icecast.pmod`, `slimproto.pmod`, `snapcast.pmod`, `rtp_udp.pmod`) | Complete (Hardware Verified) |
| **M7** | Optional Text-Only 640×480 4096-Color VGA Display (`TI THS8135`, `2 RAMB16` / 32 KB LPDDR) | Complete (Hardware Verified) |
| **M8** | Unified SPI Flash Production Image, Full Integration & Final Release | Complete (Hardware Verified) |
| **M9** | Loadable Sendspin Synchronized Multi-Room Player Module (`sendspin.pmod`) | Complete (Hardware Verified) |
| **M10** | Loadable MPD Control Server Module (`mpd.pmod`, port 6600) | Complete (Hardware Verified) |
| **M11** | Dynamic Codec Plugin ABI (`exts`/`fourccs`) & Loadable Maxmod Tracker Player (`maxmod.pmod`: `.MOD`, `.XM`, `.S3M`, `.IT`) | Complete (Hardware Verified) |
| **M12** | Breakout `flac.pmod` / `mp3.pmod` + Loadable Opus Codec Module (`opus.pmod`) | Complete (Hardware Verified) |
| **M13** | Loadable Ogg Vorbis Codec Module (`vorbis.pmod`) | Complete (Hardware Verified) |
| **M14** | Local Playlists (Creation, Editing, Mixed USB Paths/URLs, Multi-Select USB Media Builder) | Complete (Hardware Verified) |
| **M15** | USB `/pmods` + `/pmods-disabled` Storage, Toggle/Load Controls & Exclusive Speaker Protocol | Complete (Hardware Verified) |
| **M16** | 4 MB (`32 Mbit`) SPI Flash Internal LittleFS, USB Fallback & `/factory` Provisioning | Complete (Hardware Verified) |
| **M17** | SNTPv4 NTP Clock Sync, Cron-Like Task Scheduler & Optional VGA Banner Clock | Complete (Hardware Verified) |
| **M18** | Hardware-Accelerated HTTPS/TLS (`tls.pmod` + `mbedTLS` + `secworks`) | Complete (Hardware Verified) |
| **M19** | Opt-In GitHub Releases OTA Updates (`manifest.json` + `/configuration` Card) | Complete (Host, Sim & Live G1 `v0.8.0 -> v0.8.2` OTA Verified) |
| **M20** | Port to Panologic G2 Hardware with Full Feature Parity (Maintained Onward) | Complete (Hardware Verified) |

See [docs/specs/COMPLIANCE.md](docs/specs/COMPLIANCE.md) for per-requirement verification details.

---

## Features

- **Audio Hardware**: PanoTune plays 16-bit and 24-bit stereo audio through the onboard Wolfson `WM8750BL` codec and `IDT ICS307M` clock generator at `44.1`, `48`, `88.2`, and `96 kHz`. You can adjust master volume, bass EQ, treble EQ, and headphone or internal speaker routing. When the internal speaker is active or **Force Mono** is on, PanoTune uses hardware or codec mono downmix. A hardware DSP measures full-range stereo and split bass/treble VU levels without adding CPU load.
- **Audio Codecs**: WAV/PCM (`16/24-bit`) is built into the core firmware. Additional codecs load as `*.pmod` modules from USB or SPI flash: `flac.pmod`, `mp3.pmod`, `opus.pmod`, `vorbis.pmod`, and `maxmod.pmod` (`.MOD`, `.XM`, `.S3M`, `.IT`, `.MAS`). See [docs/Benchmarks.md](docs/Benchmarks.md) for measured CPU usage and module sizes.
- **Network Streaming**: A `10/100` MII (G1) or `10/100/1000` GMII (G2) Ethernet interface and bare-metal TCP/IP stack connect PanoTune to your LAN. Loadable protocol modules support HTTP/Icecast/Shoutcast streams (`icecast.pmod`), SlimProto/Squeezelite (`slimproto.pmod`), Snapcast (`snapcast.pmod`), RTP/UDP PCM (`rtp_udp.pmod`), Sendspin synchronized multi-room audio (`sendspin.pmod`), and MPD server control on port `6600` (`mpd.pmod`). Hardware-accelerated TLS 1.2/1.3 (`tls.pmod`) supports HTTPS streams and releases.
- **Web Control**: Open `http://panotune.local/` (or the board IP) in any browser to control playback, playlists, EQ, device name, theme settings, LED lightshow presets, clock sync, and OTA updates. Dedicated pages organize `/`, `/files`, `/playlists`, `/lightshow`, `/configuration`, `/diag`, and `/factory`.
- **VGA / DVI Console & Themes**: An optional `640×480` 60 Hz display shows live playback info, a `256×256` album art sprite, stereo or bass/treble VU meters, and an optional banner clock. You can pick from four UI themes, four hardware VU bar styles, and twelve VU color themes, or sync screen colors to the front-button LED. See [docs/Themes.md](docs/Themes.md) for screenshots of all themes.
- **USB Storage & Controls**: Attach a FAT32 USB drive to play local audio files, manage Extended M3U playlists (`/playlists/*.m3u`), and store or toggle `/pmods` runtime modules. A built-in RGB PWM engine drives the front Pano button LED, and attached USB HID keyboards control playback with media keys.
- **Clock, SPI Storage & Updates**: Daily SNTPv4 clock sync, an 8-slot UTC cron scheduler, `3 MB` (G1) or `6.25 MB` (G2) internal LittleFS fallback on `32 Mbit`+ SPI flash chips, and opt-in GitHub Releases OTA updates keep the player standalone.

---

## Building & Running (Users)

### Prerequisites

Install only the build and programming tools needed to build the FPGA image and firmware:

- **FPGA Synthesis & Place/Route**: `yosys` and Xilinx ISE 14.7 WebPACK CLI (`/opt/Xilinx/14.7/ISE_DS/settings64.sh`)
- **RISC-V Firmware Compiler**: `riscv64-unknown-elf-gcc` (RV32IMC bare-metal toolchain)
- **Utilities**: `python3`, GNU `make`
- **JTAG Programmer**: `openFPGALoader` connected to a DirtyJTAG cable (`1209:c0ca`)

### Build & Run

```sh
# 1. Build the XC3S1600E FPGA gateware, firmware, *.pmod modules & release manifest
make release

# Or build components individually:
make soc-bit       # build/panotune_top.bit + build/gateware.bin
make fw-net        # build/net_app.ptfw (Web UI, core firmware)
make fw-modules    # build/*.pmod (protocols, codecs, artwork decoders)

# 2. Initial JTAG-free Ethernet installation onto a stock Panologic G1:
python3 tools/panoflash.py discover
python3 tools/panoflash.py backup <BOARD_IP> backup-factory.bin
python3 tools/panoflash.py flash <BOARD_IP> \
  --gateware build/gateware.bin --app build/net_app.ptfw --write-ptcf
# Power-cycle the board once to boot PanoTune from SPI flash, then copy build/*.pmod to USB /pmods/.

# Upgrading an already-running PanoTune unit (or inspect versions & flash ID):
python3 tools/panoflash.py probe <BOARD_IP>
python3 tools/panoflash.py flash <BOARD_IP> --gateware build/gateware.bin --app build/net_app.ptfw --reboot

# Development SRAM-only workflow (does not touch SPI flash):
make soc-prog
python3 tools/panotool.py --host <BOARD_IP> boot build/net_app.bin
```

Once booted, open `http://panotune.local/` (or `http://<BOARD_IP>/`) in your browser to control playback, EQ, streams, runtime modules, and network settings.

Other standalone firmware images available:
- `make fw-audio` -> builds `build/audio_app.bin` (audio codec & I2S test/playback firmware)
- `make fw-usb` -> builds `build/usb_app.bin` (standalone FAT32 USB host & HID firmware)

Run `make help` for a summary of build targets, or `make clean` to remove `build/`.

---

## Developers & Contributors

Full developer toolchain setup, licensing/privacy rules, and the mandatory pre-PR / pre-issue verification suite live in [CONTRIBUTING.md](CONTRIBUTING.md).

Browse the full documentation in [docs/README.md](docs/README.md), including [docs/Benchmarks.md](docs/Benchmarks.md) and [docs/Themes.md](docs/Themes.md).

---

## License

GNU General Public License v3.0 or later (`GPL-3.0-or-later`). See [LICENSE](LICENSE).
