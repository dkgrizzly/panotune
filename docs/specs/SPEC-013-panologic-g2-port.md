# SPEC-013: Panologic G2 Full-Parity Port (M20)

- **Status**: Complete (Milestone 20 — Live Panologic G2 Rev B Hardware Verified; Rev C `XC6SLX100-3` Supported)
- **License**: `GPL-3.0-or-later`
- **Target**: Panologic Zero Client G2 (`XC6SLX150-2-FGG484` Rev A/B, `XC6SLX100-3-FGG484` Rev C) + Full Feature Parity with Panologic G1

---

## 1. Purpose & Requirements (`REQ-G2-001`, `REQ-G2-002`)

Milestone 20 ports the complete PanoTune SoC gateware, bootloader, peripheral drivers, core firmware (`net_app`), Web UI, internal SPI FS / NTP / HTTPS / OTA features (`M16`–`M19`), and runtime `*.pmod` ecosystem to Panologic G2 hardware with full functional parity against Panologic G1, and establishes continuous G1/G2 parity as a standing project requirement for all subsequent work.

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-G2-001` | Gateware, constraints, bootloader, peripheral drivers, and firmware MUST support Panologic G2 hardware with **full feature parity** against Panologic G1 (CPU, memory controller, `WM8750` audio codec + I2S DMA/EQ/mono speaker routing, Ethernet + netboot + TCP/IP/mDNS/Web UI, USB host + FAT32 `/media`/`/pmods` + HID, internal SPI LittleFS fallback, NTP/cron, HTTPS `tls.pmod`, GitHub OTA, display output + album art sprite, RGB hardware PWM lightshow, and all dynamic `*.pmod` protocol & codec plugins). | M20 |
| `REQ-G2-002` | **Ongoing Feature Parity Policy**: From completion of Milestone 20 onward, all future milestones, UI enhancements, audio/protocol features, bug fixes, and verification gates MUST maintain full feature parity between Panologic G1 and Panologic G2 until explicitly specified otherwise. | M20+ |

---

## 2. Locked G2 Hardware Architecture

- **CPU & System Clock (`rtl/boards/g2/g2_clock_reset.v`)**:
  - `osc_clk` (`Y13`, `125 MHz`) sourced from Marvell `88E1119R` `CLK125` output. `panotune_g2_top` holds `eth_rst_n` (`R11`) deasserted (`1'b1`) continuously so `Y13` stays locked at `125 MHz` (firmware uses MDIO `BMCR[15]` soft reset on G2).
  - Main Spartan-6 `PLL_BASE` (`1000 MHz` VCO): `clk_100` (`100 MHz` `0°`), `clk_100_90` (`100 MHz` `90°`), `clk_50` (`50 MHz` SoC/Hazard3 CPU clock — 2× G1 speed with binary-identical `*.pmod` ABI), `clk_25` (`25 MHz` `0°`), `clk_25_90` (`25 MHz` `90°`), `clk_125` (`125 MHz` GMII TX).
  - Secondary `PLL_BASE` (`600 MHz` VCO): `clk_24` (`24.000 MHz` for `SMSC USB2514` hub).
- **Memory Subsystem (`128 MB` Dual-Bank Lockstep DDR2 — `rtl/mem/ddr2_ctrl.v`, `rtl/mem/ddr2_phy_s6.v`)**:
  - Clean-room GPLv3 soft controller driving `DDR2A` (`Bank 3`, `DQ[15:0]`, `DM[1:0]`, `DQS[1:0]`) and `DDR2B` (`Bank 1`, `DQ[31:16]`, `DM[3:2]`, `DQS[3:2]`) in 32-bit lockstep (`2 x MT47H32M16NF-25E`: `4 banks` `BA[1:0]` with `BA[2]=0`, `13 rows`, `10 cols` = `128 MB`, word address `[26:2]`, `100 MHz` DDR2 / `50 MHz` SoC bus, `BL=4`, `CL=3`, `tREFI=7.8 us`).
  - Lower `32 MB` (`0x4000_0000` cached / `0x6000_0000` uncached) mirrors the exact G1 firmware/VGA/DMA layout for single-binary `net_app.ptfw` + `*.pmod` compatibility.
- **Ethernet (`Marvell 88E1119R`, `rtl/net/eth_mac.v` `SUPPORT_GMII=1`)**:
  - Supports both `1000BASE-T` `8-bit` `125 MHz` GMII (`ETH_CTRL_GMII`, `REG_ETH_CTRL[4]`) and `10/100` `4-bit` MII using the same `0x1000_5000` 4×2 KB RX + 1×2 KB TX BRAM ring register interface.
  - Firmware reads Marvell PHY specific status register (`MDIO Reg 17 [15:14]`) to toggle `ETH_CTRL_GMII` automatically.
- **USB Host (`SMSC USB3300` ULPI PHY + `USB2514` 4-Port Hub — `rtl/usb/ulpi_usb_host.v`, `fw/drivers/usb_ulpi.c`)**:
  - Clean-room `60 MHz` `ulpi_clk` Full-Speed (`12 Mbps`) + Low-Speed (`PRE` PID `0x3C`) USB host controller mapped at `0x2000_0000` when `USB_MODE_ULPI=1`.
  - Dispatched dynamically via `BOARD_IS_G2()` (`REG_SYS_ID == 0x50540002`) behind the shared `usb_isp1760.h` API so `usb_msc.c`, `fat32.c`, `usb_hid.c`, and `vfs.c` operate identically across G1 and G2.
- **Audio Subsystem (`WM8750BG` + `rtl/boards/g2/g2_audio_clkgen.v`)**:
  - Dual Spartan-6 `DCM_CLKGEN` synthesizers (`48 kHz` family: `M=29, D=59` -> `12.288136 MHz`, `+11 ppm`; `44.1 kHz` family: `M=14, D=31` -> `11.290323 MHz`, `+64 ppm`) muxed through `BUFGMUX` (`mclk_sel_44k1` from `idt_i2c_ctrl.v` `INTERNAL_MCLK_SEL=1`).
- **Display Output (`Chrontel CH7301C` DVI0 + micro-HDMI DVI1 — `rtl/vga/dvi_ch7301_tx.v`)**:
  - Shared `vga_text_ctrl.v` (`PIX_DIV=2` at `50 MHz` -> `25.0 MHz` `640×480@60Hz` text + `256×256` LPDDR DMA sprite) outputting `IDF=0` `12-bit` DDR video + `90°`-shifted differential DVI clock to both `DVI0` and `DVI1`.
  - `REG_VGA_DDC` bits `[3:2]/[11:10]` expose the `CH7301C` encoder I2C bus (`E8`/`D9`, 7-bit addresses `0x75`/`0x76`) so `vga_console.c` wakes and configures `CH7301C` automatically when `BOARD_IS_G2()`.
- **SPI Flash Map (`16 MB M25P128`, `256 KB` sectors, preserving MultiBoot Golden)**:
  - `0x000000..0x47FFFF`: Stock MultiBoot header (`0x000000`) & factory Golden bitstream (`0x040000`) — untouched.
  - `0x480000..0x8BFFFF` (`4.25 MB`, `17 × 256 KB` sectors): PanoTune G2 MultiBoot gateware (`gateware_g2.bin`).
  - `0x8C0000..0x8FFFFF` (`256 KB`): Factory config/MAC region — read-only fallback MAC `[0x8C000D..0x8C000F]` (with `00:1C:02` Pano OUI) when `PTCF` is unwritten; never erased.
  - `0x900000..0x93FFFF` (`256 KB`): Compressed application firmware (`net_app.ptfw`).
  - `0x940000..0x97FFFF` (`256 KB`): `PTCF` + `PTX8` configuration sector (`256 KB` `0xD8` erase).
  - `0x980000..0xFBFFFF` (`6.25 MB`, `25 × 256 KB` erase blocks): Internal LittleFS SPIFS (`block_size = 262144`); `0xFC0000..0xFFFFFF` (`256 KB`) preserved for `panog2_ldr` settings.

---

## 3. Shared Codebase Layout & Verification Gates

- **G2 Hardware Files**: `constraints/pano_g2.ucf`, `rtl/boards/g2/{g2_clock_reset.v,g2_audio_clkgen.v,panotune_g2_top.v}`, `rtl/mem/{ddr2_phy_s6.v,ddr2_ctrl.v}`, `rtl/net/eth_crc32_8b.v`, `rtl/usb/ulpi_usb_host.v`, `rtl/vga/dvi_ch7301_tx.v`, `fw/drivers/usb_ulpi.{h,c}`.
- **Simulation & Host Tests**:
  - `make test-g2-ddr2`: Icarus dual-chip `MT47H32M16` JEDEC DDR2 controller verification (`128 MB`, bursts, byte masks, refresh).
  - `make test-g2-eth`: Icarus GMII (`1000M`) + MII (`100M`) MAC loopback, CRC-32 & mode switch verification.
  - `make test-g2-ulpi`: Icarus `USB3300` ULPI reg R/W, SOF, SETUP/IN/OUT bulk & Low-Speed `PRE` verification.
  - `make test-g2-dvi`: Icarus `CH7301C` DDR `ODDR2` pixel reconstruction verification across `DVI0`/`DVI1`.
  - `make test-g2-unit`: Host ASan/LSan/UBSan tests for `16 MB` `M25P128` flash partitioning, `0x8C000D` factory MAC fallback, `256 KB` LittleFS mount, `CH7301C` setup, and Marvell `88E1119R` GMII switching.
  - `make test-g2-verilator`: Full `50 MHz` Verilator G2 SoC simulation (`boot_main` + `net_app`, GMII `1000M`, ULPI USB + `/pmods`, `CH7301C` DVI + sprite, `WM8750` audio, `16 MB` MultiBoot-preserving SPIFS).
  - `make soc-g2-synth`: Clean Yosys `synth_xilinx -family xc6s` synthesis netlist check for `XC6SLX150`.
  - `make soc-g2-bit`, `make soc-g2c-bit` & `make soc-g2-prog`: ISE 14.7 bitstream generation (`XC6SLX150-2` Rev B & `XC6SLX100-3` Rev C) & `xc3sprog -c xpc` live hardware sign-off.
- **Verified Live G2 Rev B Hardware Results**:
  - `make soc-g2-bit` (`XC6SLX150-2-FGG484`): `Timing errors: 0` (`Score: 0`, `24.958 ns` / `40.067 MHz`), `0` DRC errors, MultiBoot CRC check passed (`0x480000` MultiBoot preserving `panog2_ldr` Golden).
  - `make soc-g2c-bit` (`XC6SLX100-3-FGG484` Rev C): `Timing errors: 0` (`Score: 0`, `21.844 ns` / `45.779 MHz`, `clk_50` `19.800 ns`), `0` DRC errors, `2,974,518 B` bitstream, MultiBoot CRC check passed.
  - `128 MB` DDR2 (`50 MHz` SoC bus, `100 MHz` DDR2), `1000BASE-T` GMII Ethernet (`eth_mac`), `CH7301C` DVI/HDMI console (`640×480` + sprite), `WM8750BG` audio + headphone detect, `6.25 MB` SPI LittleFS fallback, and OTA/SNTP/HTTPS `*.pmod` stack verified live.
  - `USB3300` ULPI + `USB2514` 4-port hub (`0424:2514`): enumerates downstream devices (`devs=3`), mounts physical FAT32 USB flash storage (`60,620,800` blocks), parses USB HID report descriptors (`73/73` & `61/61`), autoloads all `9` enabled `*.pmod` modules from USB, and plays live USB MP3 audio cleanly (`MP3 CPU=38.2%`, zero underruns).
