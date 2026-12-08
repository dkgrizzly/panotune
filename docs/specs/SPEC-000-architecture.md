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
| `REQ-AUD-003` | `WM8750BL` I2C driver (`0x34`) MUST support master volume, mute, bass/treble EQ, and headphone-detect / software-override routing (headphone vs internal speaker). | M3 |
| `REQ-AUD-004` | Built-in fixed-point codecs MUST decode **WAV/PCM** (16/24-bit), **MP3**, and **FLAC** in real time at `< 75%` CPU utilization at 25 MHz. | M3 |
| `REQ-AUD-005` | Loadable **Maxmod tracker player module** (`maxmod.pmod`, using `blocksds/maxmod`) MUST play `.MOD`, `.XM`, `.S3M`, and `.IT` music files in real time at `< 75%` CPU @ 25 MHz via in-memory conversion and fixed-point software mixing. | M11 |

### USB Storage & Runtime Module Loader (`REQ-USB`, `REQ-MOD`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-USB-001` | Clean-room GPLv3 `ISP1760` + `USB2513` host controller + FatFs MUST enumerate all 3 USB ports, mount FAT32 USB drives, and support USB HID keyboard media keys. | M4 |
| `REQ-USB-002` | Standalone controls via Pano push button (`R7`) and RGB LEDs MUST support auto-play on FAT32 mount and local play/pause/next/prev/mode control without Ethernet or VGA. | M4 |
| `REQ-MOD-001` | Runtime ELF module loader (`*.pmod`) MUST dynamically load, link against the kernel export table, verify ABI/CRC, and unload/override codecs and protocols in LPDDR from `/panotune/modules/` OR Web UI HTTP upload. | M4–M5 |

### Network Streaming & Web UI (`REQ-NET`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-NET-001` | Clean-room GPLv3 10/100 MII Ethernet MAC + MDIO + dual-port BRAM rings (`KSZ8721BL`) with BRAM DHCP/APIPA/ARP/ICMP netboot + two-way UDP console (`M5a`), extended with lwIP (DHCP, AutoIP, DNS, mDNS `panotune.local`) (`M5b`). | M5a–M5b |
| `REQ-NET-002` | Built-in gzip-compressed Web UI + JSON REST/SSE API MUST expose transport, volume/EQ, output routing, USB browser, URL/radio presets, protocol switching, `.pmod` upload, and Factory Config `PTCF` SPI flash save (MAC address `0x0F0000`, with built-in fallback MAC). | M5a–M5b |
| `REQ-NET-003` | Built-in streaming protocols MUST support **HTTP/Icecast/Shoutcast** (ICY metadata, M3U/PLS) and **SlimProto/Squeezelite** (Lyrion Music Server). | M5 |
| `REQ-NET-004` | Loadable protocol modules MUST provide **Snapcast client** (`snapcast.pmod`, PCM/FLAC time-synced) and **UDP/RTP PCM sink** (`rtp_udp.pmod`). | M6 |
| `REQ-NET-005` | Loadable **Sendspin player module** (`sendspin.pmod`) MUST implement `player@v1` (plus optional `metadata@v1`/`controller@v1`) over WebSocket + mandatory Noise `KKpsk2`, `_sendspin._tcp` mDNS discovery, and 2D Kalman + hardware micro-slip sync passing `Sendspin/conformance`. | M9 |
| `REQ-NET-006` | Loadable **MPD control server module** (`mpd.pmod`, TCP port 6600) MUST expose standard MPD client protocol control for playback, queue, library, and volume. | M10 |

### Optional VGA Display (`REQ-VGA`)
| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-VGA-001` | Optional BRAM tile/text VGA controller (`640x480@60Hz` / `800x600@60Hz` on `THS8135`) MUST display Now Playing, network/protocol status, live VU/spectrum bars, and USB browser, sleeping cleanly when headless. | M7 |

---

## 2. FPGA Resource Budget (`XC3S1600E-5FGG320C`)

| Subsystem | LUT4 (of 29,504) | `RAMB16` (of 36) | `MULT18X18` (of 36) | `DCM_SP` (of 8) |
| :--- | ---: | ---: | ---: | ---: |
| Hazard3 RV32IMC + I$/D$ (4 KB + 4 KB) + AHB | ~3,400 | 6 | 4 | — |
| Boot ROM/SRAM (8 KB) + SPI Flash Master | ~400 | 4 | — | — |
| Clean Verilog LPDDR Controller (`MT46H8M32LFB5-6`) | ~1,500 | 1 | — | 1 |
| Audio I2S TX + DMA FIFO + VU + IDT + I2C | ~1,000 | 2 | 0–4 | — |
| 10/100 MII Ethernet MAC + MDIO + TX/RX DMA | ~1,800 | 4 | — | — |
| USB `ISP1760` Bridge + Clock/Reset Gen | ~700 | — | — | 2 |
| Optional VGA Tile/Text + Font + Palette + VU | ~1,200 | 5 | — | — |
| GPIO / Timers / IRQ / Debug UART | ~400 | — | — | — |
| **Total Planned** | **~10,400 (35%)** | **22 (61%)** | **4–8 (22%)** | **3 (38%)** |

---

## 3. Memory & Flash Maps

### M25P80 SPI Flash (1 MB = 16 x 64 KB Sectors)
| Offset Range | Size | Contents |
| :--- | ---: | :--- |
| `0x000000 – 0x0BFFFF` | 768 KB | XC3S1600E Bitstream (~746 KB uncompressed) |
| `0x0C0000 – 0x0EFFFF` | 192 KB | LZ4-compressed core firmware + gzipped Web UI (~400 KB uncompressed) |
| `0x0F0000 – 0x0FFFFF` | 64 KB | Persistent configuration sector (network, presets, EQ, default protocol) |

### MT46H8M32LFB5-6 Mobile LPDDR (32 MB at `0x4000_0000`, uncached `0x6000_0000`)
| Address Range | Size | Purpose |
| :--- | ---: | :--- |
| `0x4000_0000 – 0x400F_FFFF` | 1 MB | Decompressed core firmware `.text`/`.rodata`/`.data`/`.bss` & heap |
| `0x4010_0000 – 0x402F_FFFF` | 2 MB | Dynamically loaded `*.pmod` modules (USB or HTTP upload) |
| `0x4030_0000 – 0x403F_FFFF` | 1 MB | Ethernet DMA descriptor rings & lwIP packet pools |
| `0x4040_0000 – 0x40FF_FFFF` | 12 MB | Compressed stream ring buffer & FAT32 playlist index cache |
| `0x4100_0000 – 0x41FF_FFFF` | 16 MB | Decoded PCM / Snapcast & SlimProto time-synchronized jitter buffer |

### AHB-Lite SoC Address Map
| Base Address | Size | Target |
| :--- | :--- | :--- |
| `0x0000_0000` | 8 KB | Internal Boot ROM / Tightly Coupled SRAM (`4x RAMB16`) |
| `0x1000_0000` | 4 KB | System Control, 1 us Monotonic Sync Timer, IRQ Controller |
| `0x1000_1000` | 4 KB | GPIO (Button, RGB LEDs, Resets) & Debug UART (115200-8N1) |
| `0x1000_2000` | 4 KB | SPI Flash Master (`M25P80`) |
| `0x1000_3000` | 4 KB | IDT ICS307M Controller + I2C Master (`WM8750BL` @ `0x34`, VGA DDC) |
| `0x1000_4000` | 4 KB | Audio I2S TX, DMA Engine, Sample Counter, Hardware Peak/VU |
| `0x1000_5000` | 4 KB | Ethernet 10/100 MII MAC, MDIO, TX/RX DMA |
| `0x1000_6000` | 64 KB | Optional VGA Tile/Text Registers, Palette, Tilemap, Font RAM |
| `0x2000_0000` | 512 KB | NXP `ISP1760` 16-bit Async Parallel Host Window |
| `0x4000_0000` | 32 MB | Mobile LPDDR SDRAM (cached; uncached alias at `0x6000_0000`) |

---

## 4. Toolchain & Build Flow

- **Simulation**: Icarus Verilog (`iverilog 12.0`) + Verilator (`5.032`)
- **Open Synthesis**: Yosys (`0.52`, `synth_xilinx -family xc3se -ise -flatten`)
- **Place, Route, Static Timing & Bitstream**: Xilinx ISE 14.7 WebPACK CLI (`/opt/Xilinx/14.7/ISE_DS`: `ngdbuild`, `map`, `par`, `trce`, `bitgen`) targeting `xc3s1600e-5-fg320`
- **Firmware Toolchain**: `riscv64-unknown-elf-gcc 14.2.0` (`-march=rv32imc -mabi=ilp32`) + `picolibc`
- **JTAG Programmer**: `openFPGALoader` with DirtyJTAG (`1209:c0ca`)

---

## 5. Milestone Roadmap

- **M0**: Toolchain setup, repo scaffolding, master specs, DirtyJTAG + smoke test
- **M1**: Hazard3 RV32IMC SoC, I$/D$, SPI flash master, LZ4 bootloader
- **M2**: Clean-room Verilog Mobile LPDDR controller (`MT46H8M32LFB5-6`)
- **M3**: Audio subsystem (`WM8750BL` + `IDT ICS307M` + I2S DMA/VU) & WAV/MP3/FLAC decoders
- **M4**: USB host (`ISP1760` + `USB2513`), FAT32, local controls & runtime `*.pmod` ELF loader
- **M5a**: 10/100 MII Ethernet MAC (`KSZ8721BL`), MDIO, `PTCF` SPI config reader, DHCP/APIPA/ARP/ICMP, and two-way UDP console & LPDDR netboot
- **M5b**: lwIP TCP/IP stack, Web UI + Factory Config writer (`PTCF` MAC), REST/SSE API, HTTP/Icecast & SlimProto
- **M6**: Loadable protocol modules (`snapcast.pmod`, `rtp_udp.pmod`)
- **M7**: Optional VGA tile/text display & VU visualizer (`TI THS8135`)
- **M8**: Flash packer, full automated regression (`make test-all`), timing closure & hardware bringup kit
- **M9**: Loadable Sendspin synchronized multi-room player module (`sendspin.pmod`, WebSocket + Noise `KKpsk2` + Kalman micro-slip sync, verified with `Sendspin/conformance`)
- **M10**: Loadable MPD control server module (`mpd.pmod`, TCP port 6600)
- **M11**: Loadable Maxmod tracker music player module (`maxmod.pmod` via `blocksds/maxmod` for `.MOD`, `.XM`, `.S3M`, and `.IT` playback)
