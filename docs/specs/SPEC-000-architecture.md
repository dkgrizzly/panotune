# SPEC-000: PanoTune System Architecture & Requirements

- **Status**: Active (Milestone 5b)
- **Target Hardware**: Panologic G1 Zero Client (unmodified PCB) — Xilinx Spartan-3E `XC3S1600E-5FGG320C`
- **License**: GNU General Public License v3.0 or later (`GPL-3.0-or-later`)

---

## 1. Requirements Specification

### System & Licensing (`REQ-SYS`, `REQ-LIC`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-LIC-001` | All first-party gateware, firmware, modules, and tooling MUST be licensed `GPL-3.0-or-later` with SPDX headers; zero GPLv2-only code permitted. | M0 |
| `REQ-SYS-001` | Target unmodified Panologic G1 hardware (`XC3S1600E-5FGG320C`), programmed exclusively via bitstream/firmware updates. | M0 |
| `REQ-SYS-002` | SoC CPU MUST be pure-Verilog **Hazard3 RV32IMC** (`MULT18X18` hardware multiply, compressed ISA, IRQ controller) clocked at 25 MHz (synchronous 1:2 to 50 MHz LPDDR PHY) with I-cache and D-cache. | M1 |
| `REQ-SYS-003` | System MUST boot diskless (no USB drive required) from internal `M25P80` SPI flash using an 8 KB BRAM bootloader with CRC32-verified LZ4 decompression into LPDDR. | M1–M2 |
| `REQ-SYS-004` | System MUST operate both in Ethernet network mode and standalone FAT32 USB mode (headless, with optional VGA display). | M4–M5 |

### Memory & Storage (`REQ-MEM`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-MEM-001` | Gateware MUST fit within `XC3S1600E` limits (`<= 29,504 LUT4`, `<= 36 RAMB16`, `<= 36 MULT18X18`, `<= 8 DCM_SP`) and meet static timing across all clock domains. | M0–M8 |
| `REQ-MEM-002` | Clean-room Verilog Mobile LPDDR controller (`MT46H8M32LFB5-6`, 32 MB) MUST support JEDEC init, auto-refresh (`tREFI <= 7.8 us`), burst cache-line reads/writes, and byte-lane masking (`DM[3:0]`). | M2 |
| `REQ-MEM-003` | `M25P80` 1 MB SPI flash partitioning MUST enforce `bitstream <= 768 KB`, `lz4_fw <= 192 KB`, and `64 KB` persistent config sector. | M1, M8 |

### Audio Subsystem & Codecs (`REQ-AUD`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-AUD-001` | `IDT ICS307M` MUST generate bit-exact audio MCLKs (`11.2896 MHz` for 44.1/88.2 kHz and `12.288 MHz` for 48/96 kHz). | M3 |
| `REQ-AUD-002` | I2S TX + LPDDR DMA engine MUST support 16-bit and 24-bit stereo PCM at 44.1 / 48 / 88.2 / 96 kHz with async BRAM FIFO, hardware micro-slip sync, and L/R VU/peak metering. | M3 |
| `REQ-AUD-003` | `WM8750BL` I2C driver (`0x34`) MUST support master volume, mute, bass/treble EQ, `ROUT2INV=1` BTL internal mono speaker output (`LOUT2/ROUT2`), and continuous `RINPUT3` I2S ADC headphone-jack auto-detection (`auto` default route, activating forced mono automatically when the internal speaker is active, with manual `both`/`hp`/`spk` overrides). | M3 |
| `REQ-AUD-004` | Built-in fixed-point **WAV/PCM** (16/24-bit) remains internal in the base firmware, while all other codecs (`FLAC`, `MP3`, `Maxmod`, `Opus`, `Vorbis`, etc.) are loadable `*.pmod` codec plugins decoding in real time at `< 75%` CPU utilization at 25 MHz. | M3, M11–M13 |
| `REQ-AUD-005` | Loadable **Maxmod tracker player module** (`maxmod.pmod`, using `blocksds/maxmod`) MUST play `.MOD`, `.XM`, `.S3M`, and `.IT` music files in real time at `< 75%` CPU @ 25 MHz via in-memory conversion and fixed-point software mixing. | M11 |
| `REQ-AUD-006` | Dynamic Codec Plugin ABI (`exts` + `fourcc` + `probe`/`init`/`decode`/`reset`) MUST decouple codec registration from the base firmware (`flac.pmod` and `mp3.pmod` broken out from core in M12a/M12b, plus loadable **Opus** `opus.pmod` in M12c at `< 75%` CPU @ 25 MHz) so new codecs load without recompiling base firmware. | M12 |
| `REQ-AUD-007` | Loadable **Ogg Vorbis decoder module** (`vorbis.pmod`) MUST decode `.ogg`/`.oga` (`OggS`/`vorbis`) streams and files cleanly via the dynamic codec plugin ABI at `< 75%` CPU @ 25 MHz. | M13 |

### USB Storage & Runtime Module Loader (`REQ-USB`, `REQ-MOD`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-USB-001` | Clean-room GPLv3 `ISP1760` + `USB2513` host controller + FatFs MUST enumerate all 3 USB ports, mount FAT32 USB drives, and support USB HID keyboard media keys. | M4 |
| `REQ-USB-002` | Standalone controls via Pano push button (`R7`) and RGB LEDs MUST support auto-play on FAT32 mount and local play/pause/next/prev/mode control without Ethernet or VGA. | M4 |
| `REQ-MOD-001` | Runtime ELF module loader (`*.pmod`) MUST dynamically load, link against the kernel export table, verify ABI/CRC, and unload/override codecs (`Codec`), image artwork decoders (`Artwork`, via `pmod_image_ops_t` `decode_begin`/`decode_step`), and protocols (`Speaker`/`Stream`) in LPDDR from USB storage OR Web UI upload without recompiling base firmware. | M4–M5, M11–M13 |
| `REQ-MOD-002` | Boot/USB `*.pmod` manager MUST store enabled modules in `/pmods` and disabled modules in `/pmods-disabled`, with Web UI Android/iOS-style Enable/Disable toggles (unload + move) and a separate single stateful `Load`/`Unload` button (temporary runtime action without moving files). | M15 |
| `REQ-MOD-003` | Firmware MUST enforce a single active streaming speaker protocol across `{slimproto, snapcast, sendspin, mpd, rtp_udp}` (while `icecast` HTTP and local playback remain always available); enabling another speaker protocol disables and unloads the current one, whereas temporarily loading a disabled speaker protocol unloads the other without disabling it. | M15 |
| `REQ-PL-001` | Local playlist manager MUST support creating, editing, saving, deleting, and playing FAT32-stored Extended M3U playlists (`/playlists/*.m3u` via `fw/kernel/playlist.c` and `GET`/`POST /api/playlists*`) containing local file paths and/or HTTP URLs, with multi-select checkboxes next to recognized audio file types in Web UI `/files` and `/playlists` manager. | M14 |

### Network Streaming & Web UI (`REQ-NET`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-NET-001` | Clean-room GPLv3 10/100 MII Ethernet MAC + MDIO + dual-port BRAM rings (`KSZ8721BL`) with BRAM DHCP/APIPA/ARP/ICMP netboot + two-way UDP console (`M5a`), extended with clean-room bare-metal TCP/IPv4 (DHCP, AutoIP/APIPA, DNS, mDNS `panotune.local` + DNS-SD) (`M5b`, `M9`). | M5a–M5b, M9 |
| `REQ-NET-002` | Built-in gzip-compressed Web UI + JSON REST/SSE/raw-artwork API MUST expose yellow SVG eighth-note logo/favicon, 3-col desktop + direct `<900px` 1-col reflow (`Player` `/` with live **Album Art** `<canvas>` via `GET /api/vga/art` & `art_rev`, `General Configuration` `/configuration` with **Device Name** & `<hostname>.local` configuration, `USB Files` `/files`), transport, volume/EQ, output routing, USB browser, URL/radio presets, protocol switching, `.pmod` upload/toggles, and Factory Config `PTCF` (`PTX2` Lightshow + `PTX3` Device Identity) SPI flash save (MAC address `0x0F0000`, with built-in fallback MAC). | M5a–M5b |
| `REQ-NET-003` | Loadable protocol modules MUST support **HTTP/Icecast/Shoutcast** (`icecast.pmod`: ICY metadata, M3U/PLS, chunked HTTP) and **SlimProto/Squeezelite** (`slimproto.pmod`: Lyrion Music Server). | M5 |
| `REQ-NET-004` | Loadable protocol modules MUST provide **Snapcast client** (`snapcast.pmod`, PCM/FLAC time-synced) and **UDP/RTP PCM sink** (`rtp_udp.pmod`). | M6 |
| `REQ-NET-005` | Loadable **Sendspin player module** (`sendspin.pmod`) MUST implement `player@v1` (plus optional `metadata@v1`/`controller@v1`) over WebSocket + mandatory Noise `KKpsk2`, `_sendspin._tcp` mDNS discovery, and 2D Kalman + hardware micro-slip sync passing `Sendspin/conformance`. | M9 |
| `REQ-NET-006` | Loadable **MPD control server module** (`mpd.pmod`, TCP port 6600) MUST expose standard MPD client protocol control for playback, queue, library, and volume. | M10 |

### Optional VGA Display, Internal FS, Security & Multi-Board Parity (`REQ-VGA`, `REQ-SPIFS`, `REQ-CLK`, `REQ-TLS`, `REQ-OTA`, `REQ-G2`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-VGA-001` | Optional text-only VGA controller (`640x480@60Hz`, 4096-color RGB444 / 256-entry RGB888 palette, up to 32 KB LPDDR-backed or `<= 3 RAMB16` BRAM budget on `THS8135`) MUST display Now Playing, Album Art sprite, network/protocol status, live VU/spectrum bars, and USB status, sleeping cleanly when headless. | M7 |
| `REQ-SPIFS-001` | Detect `>= 4 MB` (`32 Mbit`) SPI flash via JEDEC RDID (`0x16`), mount `3 MB` LittleFS (`0x100000..0x3FFFFF`, auto-format if blank), and fall back safely on `1 MB` boards (`SPEC-014`). | M16 |
| `REQ-SPIFS-002` | VFS dispatcher prefers USB FAT32 when mounted and falls back seamlessly to internal LittleFS when USB is absent; `/factory` card reports flash chip & `GW`/`FW` versions, mirror-syncs `/pmods`, `/pmods-disabled`, and `/ssl` from USB, and exposes confirm-gated Format (`SPEC-014`). | M16 |
| `REQ-CLK-001` | SNTPv4 (`RFC 4330`) UTC clock sync + cron-like task scheduler persisted in append-only `PTCF` (`disabled` default, `pool.ntp.org` default, `/configuration` Clock & NTP card with **Display clock on VGA** & **24h/12h** checkboxes displaying the clock on the VGA banner once Network & USB status are hidden, `SPEC-015`). | M17 |
| `REQ-TLS-001` | Integrate `secworks` hardware AES-128-GCM / ChaCha20-Poly1305 offload within `36 RAMB16` (via BRAM claw-back) + loadable `tls.pmod` (`mbedTLS`, TLS 1.2/1.3, `/ssl` CA store, `>= 128 kbps` MP3 over HTTPS, `SPEC-016`). | M18 |
| `REQ-OTA-001` | Opt-in GitHub Releases OTA updater (`manifest.json`, `/configuration` `Updates` dropdown, `/updates` staging, idle-only SHA-256 apply + power-cycle notice for gateware, `SPEC-017`). | M19 |
| `REQ-G2-001` | PanoTune SoC gateware, bootloader, drivers, firmware, Web UI, and `*.pmod` ecosystem MUST port to Panologic G2 hardware with full feature parity against Panologic G1. | M20 |
| `REQ-G2-002` | Full feature parity between Panologic G1 and Panologic G2 MUST be maintained across all future changes from completion of M20 onward until specified otherwise. | M20+ |

---

## 2. FPGA Resource Usage (`XC3S1600E-5FGG320C`)

Measured post-MAP/PAR utilization for current SoC gateware (M0–M7 + M9–M11):

| Subsystem / Resource | Slice FF (of 29,504) | LUT4 (of 29,504) | `RAMB16` (of 36) | `MULT18X18` (of 36) | `DCM_SP` (of 8) | Notes |
| :--- | ---: | ---: | ---: | ---: | ---: | :--- |
| Hazard3 RV32IMC + `icache` (16 KB) + `dcache` (8 KB WT) | — | — | 14 | 4 | — | `u_icache=9` (`8` data + `1` tag), `u_dcache=5` (`4` data + `1` tag) |
| Zero-Wait Scratchpad (`u_scratch_sram`, 16 KB) | — | — | 8 | — | — | `PORTB_SHARED_RW=0`; exclusive to active codec plugin (`mp3.pmod` hot state + inner stack trampoline; `opus.pmod` `0x3000_0000` fixed-point pseudostack & decode stack trampoline; `vorbis.pmod` Tremor `work`/`mdctright` + decode stack trampoline) |
| 10/100 MII Ethernet MAC (`u_eth_mac`) | — | — | 6 | — | — | `4 × 2 KB` RX ring + `2 × 2 KB` TX ring (`RAMB16_S9_S36`) |
| Boot SRAM (`u_boot_sram`, 8 KB) | — | — | 4 | — | — | `PORTB_SHARED_RW=1` (saves `4 RAMB16` vs dual-port read duplication) |
| `Audio I2S TX + DMA CDC FIFO (`u_audio_i2s`)` | — | — | 2 | 3 | — | `1024 × 32` (`4 KB`) async CDC BRAM (`2 × RAMB16_S18_S18`) + 2× `MULT18X18` Bass/Treble VU DSP + 1× `MULT18X18` equal-power `0.7071*(L+R)` hw mono downmixer |
| Optional VGA Text+Sprite (`u_vga`, `640×480` 4096/256×RGB888 text + RGB565 sprite) | — | — | 2 | — | — | `1` shared ping-pong row/sprite BRAM (`dp_bram_512x32_cdc`) + `1` writable `8×16` font BRAM (`dp_bram_8x32`) + `256×24` distributed LUT-RAM palette |
| LPDDR Controller/PHY + Clocks (`u_clk_rst`) + Bridge/GPIO/UART/SPI | — | — | 0 | — | 2 | `u_dcm_sys` (100/50/25 MHz) + `u_dcm_usb` (24 MHz) |
| **Total Actual Used (M0–M7 + M9–M15 + VU DSP + PAL256 + I2S ADC)** | **6,610 (22%)** | **15,862 (53%)** | **36 (100%)** | **7 (19%)** | **2 (25%)** | **10,198 occupied slices (69%)** (`16,759` total LUT4 w/ route-thrus), **0 timing errors (`Score: 0`, 28.511 MHz max @ 25 MHz)** |
| **Available Margin** | **22,894** | **13,642** | **0** | **29** | **6** | — |

---

## 3. Memory & Flash Maps

### M25P80 SPI Flash (1 MB = 16 x 64 KB Sectors)
| Offset Range | Size | Contents |
| :--- | ---: | :--- |
| `0x000000 – 0x0BFFFF` | 768 KB | XC3S1600E Bitstream (~746 KB uncompressed) |
| `0x0C0000 – 0x0EFFFF` | 192 KB | LZ4-compressed core firmware + gzipped Web UI (`net_app.ptfw` with `flac.pmod`, `mp3.pmod`, `opus.pmod`, & `vorbis.pmod` external codecs and `jpeg.pmod`/`png.pmod` external artwork decoders; only WAV/PCM internal) |
| `0x0F0000 – 0x0FFFFF` | 64 KB | Persistent configuration sector (`PTCF` 32 B V1 network/MAC + backwards-compatible `PTX2` `/lightshow` LED presets to `92 B` + `PTX3` `device_name`/`hostname` tail to `180 B` + `PTX4` `vga_vu_mode` [`0..2` incl. Disabled] / `vga_led_theme` tail to `192 B` + `PTX5` VU style/theme/hue/LED-sync tail to `208 B` + `PTX6` `vga_ui_theme` [`0..3`: Default, Cable Music, Green Phosphor, Gas Plasma] tail to `220 B`) |

### MT46H8M32LFB5-6 Mobile LPDDR (32 MB at `0x4000_0000`, uncached `0x6000_0000`)
| Address Range | Size | Purpose |
| :--- | ---: | :--- |
| `0x4000_0000 – 0x400F_FFFF` | 1 MB | Decompressed core firmware `.text`/`.rodata`/`.data`/`.bss` & main downward stack (`__stack_top = 0x4010_0000`, `>650 KB` free) |
| `0x4010_0000 – 0x402F_FFFF` | 2 MB | Dynamically loaded `*.pmod` modules (USB or WebSocket upload) |
| `0x4030_0000 – 0x4037_7FFF` | 480 KB | Bare-metal TCP RX/TX socket rings (`10 × 48 KB`: `32 KB` RX + `16 KB` TX per socket) |
| `0x4038_0000 – 0x403B_FFFF` | 256 KB | HTTP / WebSocket `.pmod` upload staging buffer |
| `0x4040_0000 – 0x4043_FFFF` | 256 KB | Power-of-2 compressed streaming input ring (`stream_engine`) |
| `0x4044_0000 – 0x4044_7FFF` | 32 KB | Streaming ring wrap-tail mirror zone (`stream_engine` contiguous decoder view across ring wrap, eliminating `memmove` compaction) |
| `0x4048_0000 – 0x40C7_FFFF` | 8 MB | Dynamic codec scratchpad & decoded sample/state arena (`codec_scratch`) |
| `0x40C8_0000 – 0x40E7_FFFF` | 2 MB | Dedicated image artwork partition: `128 KB` full-color master RGB565 (`ART_OUT_ADDR`), `256 KB` staged JPEG/PNG (`ART_STAGE_ADDR`), and `1.625 MB` incremental decoder scratchpad (`ART_WORK_ADDR`, isolated from audio `codec_scratch`) |
| `0x40F8_0000 – 0x40F8_7FFF` | 32 KB | Optional VGA `80×30` 4096-color double-buffered text framebuffer (`0x60F8_0000` uncached) |
| `0x40FA_0000 – 0x40FB_FFFF` | 128 KB | Optional VGA `256×256` / `128×128` 2×2 RGB565 album art sprite buffer (`0x60FA_0000` uncached) |
| `0x4100_0000 – 0x4100_FFFF` | 64 KB | Audio I2S DMA circular PCM buffer (uncached alias `0x6100_0000`) |
| `0x41FF_C000 – 0x41FF_FFFF` | 16 KB | Netboot RX/TX scratch (`0x61FF_C000`) & `boot_info_t` handoff (`0x61FF_F000`) |

### Firmware Performance & Scheduling Rules
- **Ring-Buffer-First Policy**: All streaming/networking RX and protocol framing buffers (`stream_engine`, `sendspin.pmod`, `slimproto.pmod`, `http_server` WebSocket RX, `net_stack` TCP RX/TX) use O(1) power-of-2 ring buffers (with wrap-tail mirror or 2-slice transfers) rather than `memmove` buffer shifting/compaction.
- **32-Bit Aligned Write-Through LPDDR Stores**: Because Hazard3 uses an 8 KB write-through D-cache (`dcache.v`) over LPDDR, every byte store (`sb`) incurs a full LPDDR write transaction; hot copy and WebSocket unmask loops must align destinations to 4 bytes and issue 32-bit `sw` word stores (via shift-combine on unaligned sources).
- **Audio-Highest-Priority Cooperative Loop**: `app_main()` prioritizes audio decoding strictly highest (pumping until the DMA ring is full or input is exhausted, re-pumping immediately after protocol/USB feeders), serves HTTP/HID/VGA/LED next, and runs artwork decode/blit (`art_service_pump()`) at lowest priority when Ethernet RX is quiet, deduplicated by CRC32 (`~0` CPU when unchanged) and throttled to `<= 33%` decode duty cycle during playback.

### AHB-Lite SoC Address Map
| Base Address | Size | Target |
| :--- | :--- | :--- |
| `0x0000_0000` | 8 KB | Internal Boot ROM / Tightly Coupled SRAM (`4x RAMB16`, `PORTB_SHARED_RW=1`) |
| `0x1000_0000` | 4 KB | System Control, 1 us Monotonic Sync Timer, IRQ Controller |
| `0x1000_1000` | 4 KB | GPIO (Button, 6.1 kHz RGB Hardware PWM `REG_GPIO_LED_PWM` @ `0x1000_101C`, Resets) & Debug UART (115200-8N1) |
| `0x1000_2000` | 4 KB | SPI Flash Master (`M25P80`) |
| `0x1000_3000` | 4 KB | IDT ICS307M Controller + I2C Master (`WM8750BL` @ `0x34`, VGA DDC) |
| `0x1000_4000` | 4 KB | Audio I2S TX/RX (`0x1000_4038` `REG_AUD_ADC_LR`, `0x1000_403C` `REG_AUD_ADC_CNT`), DMA Engine, Sample Counter, Hardware Peak/VU |
| `0x1000_5000` | 4 KB | Ethernet 10/100 MII MAC, MDIO, TX/RX BRAM Rings (`6x RAMB16`) |
| `0x1000_6000` | 8 KB | Optional Text-Only VGA Controller (`640×480` 4096-color, `2x RAMB16`, `0x1000_7000` font BRAM, M7) |
| `0x2000_0000` | 512 KB | NXP `ISP1760` 16-bit Async Parallel Host Window + USB2513 Bridge |
| `0x3000_0000` | 16 KB | Zero-Wait Scratchpad SRAM (`8x RAMB16`; active codec plugin scratchpad & `0x3000_4000` stack trampoline for `mp3.pmod`/`opus.pmod`/`vorbis.pmod`) |
| `0x4000_0000` | 32 MB | Mobile LPDDR SDRAM (cached via `16 KB I$` / `8 KB WT D$`; uncached alias at `0x6000_0000`) |

---

## 4. Toolchain & Build Flow

- **Simulation**: Icarus Verilog (`iverilog 12.0`) + Verilator (`5.032`)
- **Open Synthesis**: Yosys (`0.52`, `synth_xilinx -family xc3se -ise -flatten`)
- **Place, Route, Static Timing & Bitstream**: Xilinx ISE 14.7 WebPACK CLI (`/opt/Xilinx/14.7/ISE_DS`: `ngdbuild`, `map`, `par`, `trce`, `bitgen -g Binary:Yes`) targeting `xc3s1600e-5-fg320`, emitting standalone `build/gateware.bin` via `tools/bit2bin.py` (`make gateware-bin`)
- **Firmware Toolchain**: `riscv64-unknown-elf-gcc 14.2.0` (`-march=rv32imc -mabi=ilp32`) + `picolibc`
- **Network Flashing**: `tools/panoflash.py` (clean-room GPLv3 utility supporting stock Panologic factory TNP/EP0 `:8320/:8321` for initial `build/gateware.bin` + `net_app.ptfw` + `PTCF` installation, native HTTP `/api/flash/*` upgrades, and UDP `:5054` netboot)
- **JTAG Programmer**: `openFPGALoader` with DirtyJTAG (`1209:c0ca`)

---

## 5. Milestone Roadmap

- **M0**: Toolchain setup, repo scaffolding, master specs, DirtyJTAG + smoke test
- **M1**: Hazard3 RV32IMC SoC, I$/D$, SPI flash master, LZ4 bootloader
- **M2**: Clean-room Verilog Mobile LPDDR controller (`MT46H8M32LFB5-6`)
- **M3**: Audio subsystem (`WM8750BL` + `IDT ICS307M` + I2S DMA/VU) & WAV/MP3/FLAC decoders
- **M4**: USB host (`ISP1760` + `USB2513`), FAT32, local controls & runtime `*.pmod` ELF loader
- **M5a**: 10/100 MII Ethernet MAC (`KSZ8721BL`), MDIO, `PTCF` SPI config reader, DHCP/APIPA/ARP/ICMP, and two-way UDP console & LPDDR netboot
- **M5b**: Clean-room bare-metal TCP/IPv4 stack, Web UI + Factory Config writer (`PTCF` MAC), REST/SSE API, HTTP/Icecast & SlimProto
- **M6**: Loadable protocol modules (`snapcast.pmod`, `rtp_udp.pmod`)
- **M7**: Optional VGA tile/text display & VU visualizer (`TI THS8135`)
- **M8**: Release packager (`make release`, `manifest.json` + SemVer `REG_GW_VERSION`/`FW_VERSION`), full automated regression (`make test-all`), timing closure & stock-to-PanoTune network flash installer (`tools/panoflash.py`)
- **M9**: Loadable Sendspin synchronized multi-room player module (`sendspin.pmod`, WebSocket + Noise `KKpsk2` + Kalman micro-slip sync)
- **M10**: Loadable MPD control server module (`mpd.pmod`, TCP port 6600)
- **M11**: Dynamic Codec Plugin ABI (recognized extensions + FourCCs, zero base-fw recompile) + loadable Maxmod tracker music player module (`maxmod.pmod` via `blocksds/maxmod` for `.MOD`, `.XM`, `.S3M`, and `.IT` playback)
- **M12**: Breakout `flac.pmod` and `mp3.pmod` dynamic codec modules + loadable Opus decoder (`opus.pmod`), keeping only PCM/WAV internal
- **M13**: Loadable Ogg Vorbis decoder module (`vorbis.pmod`) via dynamic codec registration
- **M14**: Local playlists (create, edit, mixed USB paths & URLs) + multi-select checkboxes on recognized USB audio files (`SPEC-011`)
- **M15**: USB `/pmods` & `/pmods-disabled` module storage, iOS/Android-style enable/disable toggles + temporary `Load`/`Unload` button, and single active speaker protocol enforcement (`SPEC-012`)
- **M16**: 4 MB (`32 Mbit`) SPI Flash internal LittleFS filesystem (`0x100000..0x3FFFFF`), USB-primary / SPI-fallback VFS, & `/factory` provisioning card (`SPEC-014`)
- **M17**: SNTPv4 NTP clock sync, cron-like task scheduler, & persistent `PTCF` configuration (`SPEC-015`)
- **M18**: Hardware-accelerated HTTPS/TLS 1.2 & 1.3 client (`tls.pmod` via `mbedTLS` + `secworks` AES/ChaCha20-Poly1305 offload + BRAM claw-back) targeting `128 kbps` MP3 over HTTPS & GitHub OTA (`SPEC-016`)
- **M19**: Opt-in OTA updates via GitHub Releases `manifest.json` & `/configuration` `Updates` card (`SPEC-017`)
- **M20**: Panologic G2 hardware port with full feature parity, maintained across all subsequent changes (`SPEC-013`)
