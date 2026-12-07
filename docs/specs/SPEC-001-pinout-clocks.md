# SPEC-001: Panologic G1 Pinout, Polarities & Clock Tree

- **Status**: Active (Milestone 1)
- **Constraint File**: `constraints/pano_g1.ucf`
- **FPGA Package**: `XC3S1600E-5FGG320C`

---

## 1. Clock Tree Architecture

```text
100 MHz osc_clk (U10, LVCMOS33)
 ├──> DCM_SP #0 (CLKIN_DIVIDE_BY_2 = TRUE -> 50 MHz internal)
 │     ├── CLK0 / CLK90 / CLK180 / CLK270 (50 MHz) ──> LPDDR Controller & PHY
 │     └── CLKDV (25 MHz, sync 1:2) ─────────────────> CPU, AHB-Lite, eth_refclk (J1), VGA 640x480
 ├──> DCM_SP #1 (CLKFX 12/25 from 50 MHz -> 24 MHz)
 │     ├── 24 MHz ───────────────────────────────────> uhub_clkin (L2, SMSC USB2513) & idt_iclk (J2)
 │     └── /2 (12 MHz via ODDR2) ────────────────────> usb_clkin (K6, NXP ISP1760)
 └──> Optional VGA 800x600 pixel clock (40 MHz via CLKFX 2/5)

IDT ICS307M-02LF (fed by idt_iclk = 24 MHz)
 └── idt_clk1 (J4, LVCMOS33) ──> BUFG ──> audio_mclk (U9) & I2S TX Engine
      ├── 11.2895 MHz (for 44.1 / 88.2 kHz)
      └── 12.2880 MHz (for 48.0 / 96.0 kHz)
```

---

## 2. Signal Polarities & Hardware Quirks

| Signal | Pin | I/O Standard | Polarity / Hardware Notes |
| :--- | :--- | :--- | :--- |
| `button` | `R7` | `LVCMOS33` | **Active-HIGH** (`1` = 3.3V when pressed, `0` = released). |
| `led_green` | `H1` | `LVCMOS33` | **Active-LOW** (`0` = LED ON, `1` = LED OFF). |
| `led_blue` | `L1` | `LVCMOS33` | **Active-LOW** (`0` = LED ON, `1` = LED OFF). |
| `led_red` | `L3` | `LVCMOS33` | **Active-LOW** (`0` = LED ON, `1` = LED OFF). Note: routed via external board network (~4.8V rail, 3.3V-safe at FPGA); drive `1` (or `Z`) when off. |
| `spi_cs_n`, `spi_clk`, `spi_mosi`, `spi_miso` | `U3, U16, T4, N10` | `LVCMOS33` | `M25P80` SPI flash; `spi_miso` uses internal `PULLUP`. |
| `audio_sda`, `audio_scl` | `T3, R10` | `LVCMOS33` | `WM8750BL` I2C (`MODE=0`, `CSB=0` -> 7-bit addr `0x1A` / 8-bit `0x34`). |
| `lpddr_*` | Bank 1/2 (`1.8V`) | `LVCMOS18` | All LPDDR signals require `LVCMOS18` and `SLEW = FAST`; `lpddr_dqs[3:0]` have `PULLDOWN`. |
| `vga_r/g/b`, `vga_clk`, `vga_blank_n` | `1.8V` bank | `LVCMOS18` | `TI THS8135` video DAC runs at 1.8V; `vga_hsync`/`vga_vsync`/`vga_scl`/`vga_sda` are `LVCMOS33`. **Verify `vga_b[2:1]` (`B6` vs `C5`) in M7 color-bar test** (reference repos swap `B6`/`C5`). |

---

## 3. Pinout Summary by Subsystem

All pin assignments are codified in `constraints/pano_g1.ucf` and cross-verified against `tomverbeure-panologic/shared/top.ucf` and `panopticon/fpga/pano.ucf`:
- **Oscillator & IDT**: `osc_clk` (`U10`), `idt_sclk` (`F2`), `idt_strobe` (`G5`), `idt_data` (`F1`), `idt_iclk` (`J2`), `idt_clk1` (`J4`)
- **SPI Flash**: `spi_cs_n` (`U3`), `spi_clk` (`U16`), `spi_mosi` (`T4`), `spi_miso` (`N10`)
- **UI & Debug UART**: `button` (`R7`), `led_green` (`H1`), `led_blue` (`L1`), `led_red` (`L3`), `uart_txd` (`E1`), `uart_rxd` (`E2`)
- **Audio Codec (`WM8750BL`)**: `audio_mclk` (`U9`), `audio_bclk` (`P10`), `audio_dacdat` (`U15`), `audio_daclrc` (`N12`), `audio_adcdat` (`V3`), `audio_adclrc` (`V15`), `audio_sda` (`T3`), `audio_scl` (`R10`)
- **LPDDR (`MT46H8M32LFB5-6`)**: 12-bit `lpddr_a`, 2-bit `lpddr_ba`, diff `lpddr_ck_p`/`ck_n` (`J17`/`J16`), `lpddr_cke` (`E15`), `lpddr_we_n` (`P16`), `lpddr_cas_n` (`M14`), `lpddr_ras_n` (`H14`), 4-bit `lpddr_dm`, 32-bit `lpddr_dq`, 4-bit `lpddr_dqs`
- **Ethernet (`KSZ8721BL`)**: full 4-bit MII (`eth_txd[3:0]`, `eth_rxd[3:0]`, `eth_txen`, `eth_txer`, `eth_txc`, `eth_rxdv`, `eth_rxer`, `eth_rxc`, `eth_col`, `eth_crs`, `eth_mdio`, `eth_mdc`, `eth_int_n`, `eth_link`, `eth_refclk`, `eth_rst_n`)
- **USB (`ISP1760` + `USB2513`)**: 16-bit `usb_d[15:0]`, `usb_a[17:1]`, `usb_cs_n`/`rd_n`/`wr_n`/`irq`/`reset_n`/`clkin`, `uhub_clkin`/`sda`/`scl`/`reset_n`/`hs_ind`
- **VGA (`THS8135`)**: `vga_clk`, `vga_blank_n`, `vga_hsync`, `vga_vsync`, `vga_scl`, `vga_sda`, 24-bit `vga_r/g/b[7:0]`
