# PanoTune

**PanoTune** is a GNU GPLv3-licensed network audio receiver and standalone USB music player implemented in clean-room Verilog gateware and RISC-V firmware for the unmodified **Panologic G1** zero client (`XC3S1600E-5FGG320C`).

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
| **M20** | Port to Panologic G2 Hardware with Full Feature Parity (Maintained Onward) | Planned |

See [docs/specs/COMPLIANCE.md](docs/specs/COMPLIANCE.md) for per-requirement verification details.

---

## Features

- **Audio Hardware**: Wolfson `WM8750BL` stereo codec clocked via `IDT ICS307M` (`11.2896 MHz` and `12.288 MHz` MCLKs for 44.1 / 48 / 88.2 / 96 kHz, 16/24-bit I2S DMA with a 4 KB `1024×32` async CDC BRAM FIFO), master volume, bass/treble EQ, micro-slip clock sync, headphone/speaker routing, hardware `MULT18X18SIO` pre-mono Bass (`~300 Hz`) / Treble (`~3 kHz`) stereo VU DSP, and equal-power `0.7071*(L+R)` hardware/codec mono downmix (enabled automatically on `route=spk` or explicitly on any route via **Force Mono** in **Audio & EQ**).
- **Built-in Codecs**: Fixed-point **WAV/PCM** (16/24-bit internal, `3.7%` CPU @ 48 kHz); all other codecs (`flac.pmod`, `mp3.pmod`, `opus.pmod`, `vorbis.pmod`, `maxmod.pmod`) are dynamically loadable `*.pmod` modules running in real time `< 75%` CPU at 25 MHz.
- **Network Streaming (`10/100` MII)**:
  - Dynamic **Web UI** (`http://panotune.local/`, yellow `#ffd24c` SVG eighth-note logo + SVG favicon, 3-column natural-height desktop grid collapsing directly `< 900px` to 1 column: `Player` `/` with live **Album Art** `<canvas>` synced via `GET /api/vga/art` & `art_rev` in col 1, **Now Playing** stacked over dedicated **Icecast** card in col 2, and **Audio & EQ** (including **Force Mono** override) in col 3 [`1`-col collapse order: `Album Art → Now Playing → Audio & EQ → Icecast`]; `General Configuration` `/configuration` with **Device Name** card (`"device name"` rich speaker-protocol discovery name + `"hostname"` `<hostname>.local` mDNS name, auto-defaulting blank to `"PanoTune"` / lowercased alphanumeric stripped hostname, persisted in SPI flash `PTCF` `PTX3`) stacked directly above dynamic single-speaker Streaming card and **VGA Display** card (Display mode, persisted `PTX6` UI Theme `PanoTune Default` / `Cable Music`, persisted `PTX4` VU Meter Mode `Full-Range Stereo` / `Bass / Treble Stereo` / `Disabled`, and persisted `PTX5` VU Bar Style `0..3` + 12 VU Color Themes incl. solid & gradient Green Phosphor / Gas Plasma Phosphor + Gradient Hue slider) in col 1 and 2-col **Runtime Modules** in cols 2–3 [grouped/sorted alphabetically by `Speaker`/`Stream`/`Codec`, `.pmod` hidden, right-aligned badges, Android/iOS Enable/Disable toggles, uniform `Load`/`Unload` buttons; `1`-col collapse order: `Device Name → Speaker Protocol → VGA Display → Clock & NTP → Runtime Modules`] with **Clock & NTP** stacked below **VGA Display** (`GET/POST /api/clock`, `POST /api/clock/sync`, non-blocking DNS + SNTPv4 `pool.ntp.org` disabled by default, 8-slot cron scheduler, UTC schedule, timezone selector, persisted `PTX7` multi-page flash checkboxes for **Display clock on VGA** and **24-hour time**); `USB Files` `/files` with 1-col **Now Playing** on the left (top-aligned) beside 2-col **USB Library** defaulting to auto-created `/media` (with recognized audio file selection checkboxes and bulk `Add to Playlist` toolbar) on the right [`1`-col collapse order: `Now Playing → USB Library`]; `Playlists` `/playlists` Extended M3U playlist manager (`Play`/`Prev`/`Next`/`Repeat`/`Shuffle`, create/rename/delete, reorder, mixed USB paths + `http://` URLs) paired with **Now Playing**; `/lightshow` LED preset & per-state mapper plus independent persisted `"VGA Theme follows LED Color"` (`PTX4`, palette `0..31`) & `"VU Meters follow LED Color"` (`PTX5`, palette `32..63`) sync checkboxes; unlisted `/diag` [6 stereo VU bars `L/R/BL/BR/TL/TR` + live 30 s Total/Audio CPU load graph via `GET /api/diag/cpu` + 5 Hz SSE] and `/factory` [`PTCF` config + SPI Flash info/sync/format + direct **SPI Flash Files** browser for 3 MB LittleFS upload/mkdir/delete even while USB is mounted]), JSON REST API, live SSE telemetry, and background DHCP retry after APIPA fallback.
  - Loadable **`*.pmod` streaming, control & codec modules**: `icecast.pmod` (**HTTP / Icecast / Shoutcast**, `ICY` metadata, chunked HTTP, `.m3u` / `.pls`), `slimproto.pmod` (**SlimProto / Squeezelite** for Lyrion Music Server), `snapcast.pmod` (Snapcast Binary Protocol v2), `rtp_udp.pmod` (RFC 3550 RTP & raw UDP PCM), `sendspin.pmod` (Sendspin synchronized multi-room audio + `_sendspin._tcp` mDNS + 2D Kalman micro-slip), `mpd.pmod` (MPD control server on TCP port 6600), `flac.pmod` (`13.0 KB` RFC 9639 lossless `.flac`/`.flc`/`.fla` codec plugin), `mp3.pmod` (`31.7 KB` clean-room fixed-point `.mp3`/`.mp2`/`.mpeg` codec plugin @ `72.0%` live hardware CPU), `opus.pmod` (`129.1 KB` fixed-point `libopus v1.4` CELT/SILK `.opus` codec plugin @ `72.6%` live hardware CPU), `vorbis.pmod` (`89.9 KB` fixed-point Xiph Tremor `.ogg`/`.oga` codec plugin @ `63.1%` live hardware CPU), and `maxmod.pmod` (**Dynamic Codec Plugin ABI** tracker player for `.MOD`, `.XM`, `.S3M`, `.IT`, `.MAS`), plus `jpeg.pmod` (`10.2 KB` baseline/progressive JPEG) and `png.pmod` (`9.9 KB` RGB/RGBA/Palette/Gray/Adam7 PNG) dynamic artwork decoder plugins (paired with Sendspin `device_info` `"David Kuder"` / `"PanoTune"` and `artwork@v1` pre-scaled `256×256` album art).
- **Optional Text+Sprite VGA Console (`TI THS8135`)**: `640×480@60Hz` `80×30` UI driven by a 256-entry 24-bit RGB888 distributed-RAM hardware text palette (`0` extra `RAMB16`, split UI `0..31` / VU `32..63` across 12 VU color themes incl. solid & gradient Green Phosphor / Gas Plasma Phosphor + Hue slider / fixed `64..255`, with automatic RGB444 fallback), hardware VU glyph render modes (`0..3`: solid, segmented LED columns, dot matrix, twin horizontal stripes — including unlit placeholder cells & peak markers in Modes `1..3`), and smooth ~33 Hz independent HSL palette rotation synced to the active Pano button LED hue when `"VGA Theme follows LED Color"` or `"VU Meters follow LED Color"` is enabled, `#001122` overscan border (or `#000000` background & card borders with 1-row downshift for Now Playing & VU cards in `Cable Music` theme), 3-row (`rows 3..5`) full 80-column Title Banner (`row 4`: `♪ PanoTune`, 15-second fixed-width `IP:`/`MAC:` on link-up or IP change, and col-77 right-aligned `USB:` green `✓`/red `✗` auto-hiding 15 seconds after mount and remaining visible while unmounted, plus optional `24h`/`12h` clock when both Network and USB banners have hidden), 1-row gap (`row 6`), 35-col Album Art frame (`rows 7..24`) with centered `256×256` RGB565 LPDDR DMA sprite (`x=28, y=128` sharing `u_row_bram`, `0` extra `RAMB16`, default vinyl disc featuring a tapered-top flat-bottom yellow eighth-note) and dynamic scrolling album-name top border title when known (hidden when unknown/idle), adjacent zero-gap Now Playing (`rows 7..18` [`8..19` in `Cable Music`]: `"Idle"` title & blank interior when idle/waiting on a speaker protocol, otherwise scrolling `Title:`, `Artist:`, `Source:`, `Protocol:`, `Codec:`) & padded live untitled stereo VU bars (`rows 19..24` [`20..25` in `Cable Music`], standard 2-bar `L/R`, side-by-side center-out mirrored `T`/`B` Bass/Treble, or `Disabled` hiding the VU card), EDID DDC auto-detect (sleeping cleanly when headless), and Web UI `/api/vga` dropdowns + live `/api/vga/art` JPEG/PNG/RGB565 sprite sync (`2 RAMB16` + `32 KB` text FB + `0x60FA_0000` sprite buffer).
- **Standalone FAT32 USB Mode**: Local playback from USB flash drives (`ISP1760` High-Speed PING + USB BOT Reset Recovery + `USB2513` + 8-sector batched FAT32 writes), Extended M3U `/playlists/*.m3u` persistent playlists (`Prev`/`Next`/`Repeat`/`Shuffle`, EOS auto-advance, mixed USB paths + `http://` URLs, `/files` multi-select checkboxes + `/playlists` manager), `/pmods` auto-loading & `/pmods-disabled` management, Pano button + fixed-point 6.1 kHz RGB hardware PWM LED effect engine (`10` presets including constant-luminosity Slow/Fast Plasma blend, warm-lick Flickering Candle, per-state speed override, with binary GPIO fallback), and USB HID keyboard media keys.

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

### Documentation Index

- [CONTRIBUTING.md](CONTRIBUTING.md) — Developer environment setup, PR test checklist, and issue reporting guidelines
- [docs/specs/COMPLIANCE.md](docs/specs/COMPLIANCE.md) — Automated and hardware compliance matrix
- [docs/specs/SPEC-000-architecture.md](docs/specs/SPEC-000-architecture.md) — System architecture, requirements, resource budget, and roadmap
- [docs/specs/SPEC-001-pinout-clocks.md](docs/specs/SPEC-001-pinout-clocks.md) — Pinout and clocking architecture
- [docs/specs/SPEC-002-soc-bus-memory.md](docs/specs/SPEC-002-soc-bus-memory.md) — AHB-Lite bus, caches, and memory map
- [docs/specs/SPEC-003-boot-flash-lz4.md](docs/specs/SPEC-003-boot-flash-lz4.md) — SPI flash partitioning and LZ4 bootloader
- [docs/specs/SPEC-004-lpddr-controller.md](docs/specs/SPEC-004-lpddr-controller.md) — Clean-room Mobile LPDDR controller
- [docs/specs/SPEC-005-ethernet-mac.md](docs/specs/SPEC-005-ethernet-mac.md) — 10/100 MII Ethernet MAC, `PTCF` config, and netboot protocol
- [docs/specs/SPEC-006-usb-host-storage.md](docs/specs/SPEC-006-usb-host-storage.md) — `ISP1760` + `USB2513` USB host & FAT32 subsystem
- [docs/specs/SPEC-007-audio-subsystem.md](docs/specs/SPEC-007-audio-subsystem.md) — `IDT ICS307M`, `WM8750BL`, and I2S DMA subsystem
- [docs/specs/SPEC-008-network-webui-streaming.md](docs/specs/SPEC-008-network-webui-streaming.md) — Bare-metal TCP/IP, Web UI REST/SSE API, and streaming engines
- [docs/specs/SPEC-009-sendspin-module.md](docs/specs/SPEC-009-sendspin-module.md) — Loadable Sendspin synchronized multi-room player module (`sendspin.pmod`)
- [docs/specs/SPEC-010-maxmod-tracker-module.md](docs/specs/SPEC-010-maxmod-tracker-module.md) — Loadable Maxmod tracker music player module (`maxmod.pmod`: `.MOD`, `.XM`, `.S3M`, `.IT`)
- [docs/specs/SPEC-011-local-playlists.md](docs/specs/SPEC-011-local-playlists.md) — Local playlists & multi-select USB Media Files playlist builder (M14)
- [docs/specs/SPEC-012-usb-pmods-management.md](docs/specs/SPEC-012-usb-pmods-management.md) — USB `/pmods` storage, enable/disable toggles & single active speaker protocol enforcement (M15)
- [docs/specs/SPEC-013-panologic-g2-port.md](docs/specs/SPEC-013-panologic-g2-port.md) — Panologic G2 hardware port with full & ongoing feature parity (M20)
- [docs/specs/SPEC-014-spi-flash-internal-fs.md](docs/specs/SPEC-014-spi-flash-internal-fs.md) — 4 MB (`32 Mbit`) SPI flash internal LittleFS & `/factory` provisioning (M16)
- [docs/specs/SPEC-015-ntp-cron-scheduler.md](docs/specs/SPEC-015-ntp-cron-scheduler.md) — SNTPv4 NTP clock sync, cron-like task scheduler & VGA banner clock (M17)
- [docs/specs/SPEC-016-https-tls-client.md](docs/specs/SPEC-016-https-tls-client.md) — Hardware-accelerated HTTPS/TLS client (`tls.pmod` + `mbedTLS` + `secworks`, M18)
- [docs/specs/SPEC-017-ota-updates.md](docs/specs/SPEC-017-ota-updates.md) — Opt-in GitHub Releases OTA updates (M19)

---

## License

GNU General Public License v3.0 or later (`GPL-3.0-or-later`). See [LICENSE](LICENSE).
