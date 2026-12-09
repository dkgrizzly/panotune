# SPEC-005: PanoTune 10/100 MII Ethernet MAC, Config Sector & Netboot (M5a)

- **Status**: Active (Milestone 5a)
- **License**: `GPL-3.0-or-later` (100% clean-room Verilog, C & Python)
- **PHY Device**: Micrel `KSZ8721BL` 10/100BASE-TX MII PHY on Panologic G1

---

## 1. Hardware Interface & Clocking (`KSZ8721BL`)

| Signal | FPGA Pin | I/O Standard | Direction | Notes |
| :--- | :--- | :--- | :--- | :--- |
| `eth_refclk` | `J1` | `LVCMOS33` | Output | `25.0 MHz` clock via `ODDR2` driven by `clk_25` |
| `eth_rst_n` | `K3` | `LVCMOS33` | Output | Active-low PHY reset from `GPIO_OUT[6]` |
| `eth_mdc` | `T2` | `LVCMOS33` | Output | Clause-22 MDIO clock (`clk_25 / 16 = 1.5625 MHz`) |
| `eth_mdio` | `M5` | `LVCMOS33` | Bidir | Open-drain/tristate MDIO data (`IOBUF` + `PULLUP`) |
| `eth_rxc` | `K4` | `LVCMOS33` | Input | PHY RX clock (`25 MHz` @ 100M / `2.5 MHz` @ 10M), `IBUF + BUFG`, `CLOCK_DEDICATED_ROUTE = FALSE` |
| `eth_rxdv` | `R1` | `LVCMOS33` | Input | Receive data valid |
| `eth_rxd[3:0]` | `K7, M1, N1, N2` | `LVCMOS33` | Input | Receive nibble |
| `eth_rxer` | `U1` | `LVCMOS33` | Input | Receive error |
| `eth_txc` | `K5` | `LVCMOS33` | Input | PHY TX clock (`25 MHz` @ 100M / `2.5 MHz` @ 10M), `IBUF + BUFG`, `CLOCK_DEDICATED_ROUTE = FALSE` |
| `eth_txen` | `R3` | `LVCMOS33` | Output | Transmit enable (`(* IOB = "TRUE" *)`) |
| `eth_txd[3:0]` | `P3, P2, P1, P4` | `LVCMOS33` | Output | Transmit nibble (`(* IOB = "TRUE" *)`) |
| `eth_txer` | `R2` | `LVCMOS33` | Output | Held LOW (`1'b0`) |
| `eth_col` | `N5` | `LVCMOS33` | Input | Collision sense (synchronized to status) |
| `eth_crs` | `N4` | `LVCMOS33` | Input | Carrier sense (synchronized to status) |
| `eth_int_n` | `T1` | `LVCMOS33` | Input | Active-low PHY interrupt (synchronized) |
| `eth_link` | `K2` | `LVCMOS33` | Input | Link status input from PHY |

---

## 2. Clean-Room MII MAC (`0x1000_5000`, `eth_mac.v`)

- **Buffer Topology**:
  - **4 × 2 KB RX ring** (`4 × RAMB16_S9_S36`) written byte-wise on `eth_rxc`, read 32-bit word-wise on `clk_25`.
  - **2 × 2 KB TX ring** (`2 × RAMB16_S9_S36`) written 32-bit word-wise on `clk_25`, read byte-wise on `eth_txc`.
  - Total BRAM usage: `6 × RAMB16` (`22 / 36` SoC total). Zero LPDDR bus arbiter contention.
- **Hardware Framing & FCS**:
  - IEEE 802.3 CRC-32 (`0xEDB88320`): generated on TX (residue inverted and appended LSB-first), verified on RX (`0xDEBB20E3` residue).
  - TX frames shorter than `60` bytes are automatically zero-padded to `60` bytes prior to appending the 4-byte FCS, followed by a `96-bit` (`24`-nibble) IFG.
  - RX frames with CRC errors, `eth_rxer`, length `< 60` bytes, length `> 1536` bytes, or full RX ring are dropped cleanly and increment `ETH_RX_DROPS`.

### Register Map (`0x1000_5000`, 32-bit Aligned Little-Endian)
| Offset | Name | Access | Description |
| :--- | :--- | :--- | :--- |
| `0x000` | `ETH_CTRL` | RW | Bit 0: `rx_en`; Bit 1: `tx_en`; Bit 2: `irq_rx_en`; Bit 3: `irq_tx_en`; Bit 31 (W1P): `soft_rst` |
| `0x004` | `ETH_STATUS` | R | Bit 0: `rx_avail`; Bit 1: `tx_ready`; Bit 2: `mdio_busy`; Bit 3: `phy_link`; Bit 4: `!eth_int_n`; Bit 5: `rx_full`; Bit 6: `tx_busy`; Bits [10:8]: `rx_fill_cnt`; Bits [13:12]: `tx_fill_cnt`; Bit 16: `rx_irq`; Bit 17: `tx_irq` |
| `0x008` | `ETH_RX_LEN` | R | Bits [10:0]: byte length of current head RX frame (FCS stripped); Bit 31: `rx_avail` |
| `0x00C` | `ETH_RX_POP` | W | Writing any value consumes the head RX frame and advances the RX ring |
| `0x010` | `ETH_TX_PUSH` | W | Writing frame length `[10:0]` (`1..1536`) submits the current TX buffer for transmission |
| `0x014` | `ETH_MDIO_CMD` | RW | Bits [4:0]: `reg`; Bits [9:5]: `phy`; Bit 10: `rw` (`1`=read, `0`=write); Bits [31:16]: `wdata` (write starts transfer) |
| `0x018` | `ETH_MDIO_DATA` | R | Bits [15:0]: last MDIO read value; Bit 16: `mdio_busy` |
| `0x01C` | `ETH_RX_DROPS` | R | Count of dropped RX frames (CRC/error/runt/oversize/overflow) |
| `0x020` | `ETH_TX_COUNT` | R | Total transmitted frames |
| `0x024` | `ETH_RX_COUNT` | R | Total valid received frames |
| `0x800..0xFFF` | `ETH_PKT_BUF` | RW | 2 KB active buffer window: reads return head RX slot (`RAMB16_S9_S36`); **32-bit aligned writes** populate current free TX slot |

---

## 3. SPI Flash Config Sector (`PTCF` at `0x0F0000`) & Netboot Protocol

### `PTCF` Config Sector (`panotune_cfg_t`, `32 B` V1 + `92 B` `PTX2` + `180 B` `PTX3` + `192 B` `PTX4` at `M25P80` `0x0F0000`)
| Offset | Size | Field | Description |
| :--- | ---: | :--- | :--- |
| `0x00` | 4 | `magic` | `0x46435450` (`"PTCF"` little-endian) |
| `0x04` | 2 | `version` | `1` |
| `0x06` | 2 | `flags` | Bit 0: static IP override |
| `0x08` | 6 | `mac[6]` | Ethernet MAC address (fallback if missing/invalid: built-in default MAC) |
| `0x0E` | 2 | `reserved0` | `0` |
| `0x10` | 4 | `static_ip` | Optional static IPv4 (`0` = DHCP/APIPA) |
| `0x14` | 4 | `static_mask` | Optional IPv4 netmask |
| `0x18` | 4 | `static_gw` | Optional IPv4 gateway |
| `0x1C` | 4 | `crc32` | IEEE CRC-32 of bytes `0x00..0x1B` |
| `0x20` | 8 | `ext_magic/size/flags` | `PTX2` header (`0x32585450`, `ext_size = 92`, `PTCF_EXT_F_LED`) |
| `0x28` | 48 | `led_states[6]` | Lightshow per-state presets (`8 B` × 6) |
| `0x58` | 4 | `ext_crc32` | IEEE CRC-32 of bytes `0x20..0x57` (`PTX2` backwards-compatible boundary at `92 B`) |
| `0x5C` | 4 | `ext3_magic` | `0x33585450` (`"PTX3"` little-endian) |
| `0x60` | 48 | `device_name[48]` | NUL-terminated rich Device Name (`""` defaults to `"PanoTune"`) |
| `0x90` | 32 | `hostname[32]` | NUL-terminated mDNS hostname (`""` auto-generates lowercase alphanumeric from `device_name`) |
| `0xB0` | 4 | `ext3_crc32` | IEEE CRC-32 of bytes `0x5C..0xAF` (`PTX3` boundary at `180 B`) |
| `0xB4` | 4 | `ext4_magic` | `0x34585450` (`"PTX4"` little-endian) |
| `0xB8` | 1 | `vga_vu_mode` | `0` = Full-Range Stereo (`L/R`), `1` = Bass / Treble Stereo (`BL/BR/TL/TR`) |
| `0xB9` | 1 | `vga_led_theme` | `0` = fixed VGA palette, `1` = VGA palette hue follows active Pano button LED hue |
| `0xBA` | 2 | `ext4_rsv[2]` | `0` |
| `0xBC` | 4 | `ext4_crc32` | IEEE CRC-32 of bytes `0xB4..0xBB` (`PTX4` boundary at `192 B`) |
| `0xC0` | 4 | `ext5_magic` | `0x35585450` (`"PTX5"` little-endian) |
| `0xC4` | 1 | `vga_vu_style` | `0` = solid, `1` = segmented LED (cols `0,3,4,7`), `2` = dot matrix (cols+rows `0,3,4,7`), `3` = twin stripe (rows `0,1,6,7`) |
| `0xC5` | 1 | `vga_vu_theme` | `0..11` VU meter RGB888 palette preset (`standard` .. `rainbow`, `green_phosphor_solid`, `gas_plasma_solid`) |
| `0xC6` | 1 | `vga_vu_hue` | `0..255` base hue slider for `gradient`/`rainbow` VU themes |
| `0xC7` | 1 | `vga_vu_led_theme` | `0` = fixed VU palette, `1` = VU palette (`32..63`) hue follows active LED hue |
| `0xC8` | 4 | `ext5_rsv[4]` | `0` |
| `0xCC` | 4 | `ext5_crc32` | IEEE CRC-32 of bytes `0xC0..0xCB` (`sizeof = 208 B`, fits in single `256 B` page program) |

*(Upgrading an older V1 `32 B`, V2 `92 B`, V3 `180 B`, or V4 `192 B` flash sector preserves MAC, `led_states`, `device_name`/`hostname`, and `vga_vu_mode`/`vga_led_theme` independently while initializing `PTX5` defaults until any `ptcf_save()` persists `208 B`.)*

### `boot_info_t` Handoff Struct (`0x41FF_F000`, passed as `a0` to netbooted apps)
Contains `magic` (`0x49425450` `"PTBI"`), `version` (`1`), `lpddr_rd_tap`, `mac[6]`, `ip_addr`, `netmask`, `gateway`, `console_ip`, and `console_port`.

### Two-Way Netboot & Console Protocol (`UDP/5054`, Beacon `UDP/5055`)
- **Discovery Beacon (`UDP/5055`)**: Sent broadcast on IP acquisition and every 5 s while idle, advertising MAC, IP, `rd_tap`, and uptime.
- **Control/Console (`UDP/5054`)**: Magic `0x5054` (`"PT"` req / `0x7074` `"pt"` resp), `seq`, `cmd`, `arg0`, `arg1`, `payload`:
  - `DISCOVER (0x01)`, `PEEK (0x02)`, `POKE (0x03)`, `MDIO_RD (0x04)`, `MDIO_WR (0x05)`, `MEMTEST (0x06)`
  - `BOOT_BEGIN (0x10)`, `BOOT_DATA (0x11)`, `BOOT_EXEC (0x12)`
  - `CONSOLE (0x20)` (host command text in -> target response/logs out)
