# SPEC-013: Panologic G2 Full-Parity Port (M20)

- **Status**: Planned (Milestone 20)
- **License**: `GPL-3.0-or-later`
- **Target**: Panologic Zero Client G2 (Xilinx Spartan-6 FPGA) + Full Feature Parity with Panologic G1

---

## 1. Purpose & Requirements (`REQ-G2-001`, `REQ-G2-002`)

Milestone 20 ports the complete PanoTune SoC gateware, bootloader, peripheral drivers, core firmware (`net_app`), Web UI, internal SPI FS / NTP / HTTPS / OTA features (`M16`–`M19`), and runtime `*.pmod` ecosystem to Panologic G2 hardware with full functional parity against Panologic G1, and establishes continuous G1/G2 parity as a standing project requirement for all subsequent work.

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-G2-001` | Gateware, constraints, bootloader, peripheral drivers, and firmware MUST support Panologic G2 hardware with **full feature parity** against Panologic G1 (CPU, memory controller, `WM8750` audio codec + I2S DMA/EQ/mono speaker routing, Ethernet + netboot + TCP/IP/mDNS/Web UI, USB host + FAT32 `/media`/`/pmods` + HID, internal 4 MB+ SPI LittleFS fallback, NTP/cron, HTTPS `tls.pmod`, GitHub OTA, display output + album art sprite, RGB hardware PWM lightshow, and all dynamic `*.pmod` protocol & codec plugins). | M20 |
| `REQ-G2-002` | **Ongoing Feature Parity Policy**: From completion of Milestone 20 onward, all future milestones, UI enhancements, audio/protocol features, bug fixes, and verification gates MUST maintain full feature parity between Panologic G1 and Panologic G2 until explicitly specified otherwise. | M20+ |

---

## 2. Architecture & Portability Scope

- **Shared Core (`rtl/`, `fw/`, `webui/`)**:
  - Retain the Hazard3 RV32IMC SoC bus map, `pmod_loader` ELF ABI v1 (`0x4010_0000` arena, `codec_scratch`), `stream_engine`, `net_stack` / `http_server`, `fat32` / `pmod_usb_mgr`, `led_fx`, and gzipped `webui/index.html` cleanly shared across both G1 and G2 targets.
  - Keep existing `*.pmod` modules (`icecast.pmod`, `slimproto.pmod`, `snapcast.pmod`, `rtp_udp.pmod`, `sendspin.pmod`, `mpd.pmod`, `maxmod.pmod`, `flac.pmod`, `mp3.pmod`, `opus.pmod`, `vorbis.pmod`) ABI-compatible across boards.
- **Board-Specific Target Support (`rtl/boards/g2/`, `ucf/panotune_g2.ucf`, `Makefile` targets)**:
  - Spartan-6 (`XC6SLX150` / G2 Rev) clock management (`PLL_BASE` / `DCM_SP`), pin constraints, and Spartan-6 DDR2/LPDDR memory PHY (`MCB` or clean-room HDL adapter matching `SPEC-002` AHB interface).
  - G2 Gigabit/RGMII or GMII Ethernet PHY (`KSZ9021RL` / `KSZ9031` or board-revision PHY) adapted cleanly to `eth_mac` RX/TX BRAM ring & MDIO interfaces.
  - G2 USB PHY / ULPI / hub strap initialization mapped behind the shared `usb_host_init` / `fat32` storage stack.
  - G2 display controller (`Chrontel CH7301C` DVI/HDMI / `VGA` bridge) exposing identical framebuffer + sprite semantics (`vga_console.c`) and EDID auto-detect.
  - G2 SPI flash layout (`PTCF`+`PTX2`, netboot loader, LZ4 compressed `net_app.ptfw`) and JTAG/flash build targets (`soc-g2-bit`, `test-g2-*`).

---

## 3. Verification Gates (Planned M20)

- Per-board RTL + full-SoC Verilator simulation covering G2 Ethernet/PHY, memory controller, audio, display, and USB `/pmods` paths.
- Timing-closed G2 Xilinx ISE bitstream build (`Score: 0`) alongside untouched G1 regression build (`make test-all`).
- Live Panologic G2 hardware parity sign-off across audio playback, speaker/headphone routing, Web UI routes, `/pmods` toggles & exclusive speaker protocol enforcement, display + album art sprite, RGB PWM lightshow, and SPI flash persistence.
