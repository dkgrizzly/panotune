# SPEC-002: PanoTune SoC Bus, Hazard3 Core & Memory Map

- **Status**: Active (Milestone 1)
- **License**: `GPL-3.0-or-later` (Hazard3 core: `Apache-2.0` in `rtl/third_party/hazard3/`)

---

## 1. Processor Core Configuration (Hazard3)
- **Module**: `hazard3_cpu_2port` (dual AHB-Lite masters: Instruction `i_*`, Data `d_*`)
- **System Clock**: `clk_25` = `25.0 MHz` (`40.0 ns` period, generated synchronously via `DCM_SP` `CLKDV=2.0` from `50.0 MHz`, which feeds the M2 4-phase LPDDR PHY)
- **ISA & Extensions**: RV32IMC (`EXTENSION_C=1`, `EXTENSION_M=1`, `MUL_FAST=1`, `MUL_FASTER=1`, `MULH_FAST=1`, `EXTENSION_ZBA=0`, `EXTENSION_ZBB=0`, `EXTENSION_ZBC=0`, `EXTENSION_ZBS=0`, `EXTENSION_ZIFENCEI=1`)
- **CSRs & Traps**: `CSR_M_MANDATORY=1`, `CSR_M_TRAP=1`, `CSR_COUNTER=1`, `NUM_IRQS=16`, `DEBUG_SUPPORT=0`, `RESET_VECTOR=32'h0000_0000`
- **Pipeline / Timing**: `BRANCH_PREDICTOR=1`, `FAST_BRANCHCMP=1`, `REDUCED_BYPASS=0`, `MULDIV_UNROLL=1`, `HAZARD3_REGFILE_RAM_STYLE_DISTRIBUTED`, registered `fence.i`/`fence` handshake (closes 25 MHz with 4.59 ns slack on Spartan-3E `-5`)

---

## 2. AHB-Lite Address Map & Slave Decode

| Region | Base | Size | Slave | Notes |
| :--- | :--- | :--- | :--- | :--- |
| Boot SRAM | `0x0000_0000` | 8 KB | `boot_sram` (`PORTB_SHARED_RW=1`) | Dual-port `4x RAMB16` (Port A = I-bus, Port B = shared R/W D-bus with 1-cycle write-to-read stall), initialized from `build/boot.hex` |
| Timer / IRQ / Sys | `0x1000_0000` | 4 KB | `timer_irq` | `SYS_ID`, `CACHE_CTRL`, 64-bit 1 us `MTIME`, `MTIMECMP`, 16-bit IRQ controller |
| GPIO & Debug UART | `0x1000_1000` | 4 KB | `gpio_ctrl` + `uart_dbg` | RGB LEDs, button, reset lines, 115200-8N1 UART |
| SPI Flash Master | `0x1000_2000` | 4 KB | `spi_master` | `M25P80` SPI Mode 0 controller (8-bit & 32-bit transfers) |
| IDT + Audio I2C | `0x1000_3000` | 4 KB | `idt_i2c_ctrl` | `IDT ICS307M` 24-bit clock prog + `WM8750BL` I2C master (SPEC-007) |
| Audio I2S + DMA | `0x1000_4000` | 4 KB | `audio_i2s_dma` | Philips I2S TX, 1024x32 (4 KB, `2x RAMB16_S18_S18`) CDC BRAM FIFO, LPDDR burst DMA (`irq_in[3]`), VU & slip (SPEC-007) |
| Ethernet 10/100 MII | `0x1000_5000` | 4 KB | `eth_mac` | `KSZ8721BL` MII MAC, MDIO (`irq_in[1]`), 4x RX + 2x TX BRAM rings (SPEC-005) |
| Text-Only VGA (`THS8135`) | `0x1000_6000` | 8 KB | `vga_text_ctrl` | `640×480` 4096-color `80×30` text DMA (`ARB_VGA`), DDC I2C, `irq_in[4]`, `0x1000_7000` 2 KB font BRAM (`2x RAMB16`) |
| USB Host (`ISP1760`+`USB2513`) | `0x2000_0000` | 512 KB | `isp1760_bridge` | 16-bit async `ISP1760BE` window (`0x2000_0000`) + bridge/I2C regs (`0x2004_0000`), `irq_in[2]` (SPEC-006) |
| Scratchpad SRAM | `0x3000_0000` | 16 KB | `boot_sram` (`u_scratch_sram`, `PORTB_SHARED_RW=0`) | Zero-wait-state data BRAM scratchpad (`8x RAMB16`, `mp3.pmod` direct scratchpad state `0x3000_0000..0x3000_39CC` + temporary `0x3000_4000` inner-loop stack trampoline; main stack lives in cached LPDDR `>650 KB`) |
| LPDDR (Cached) | `0x4000_0000` | 32 MB | `icache` / `dcache` | I-bus -> `icache`, D-bus -> `dcache` |
| LPDDR (Uncached) | `0x6000_0000` | 32 MB | `dcache` (bypass) | Direct uncached access on `mem_*`; coherent with `dcache` lines on writes |

---

## 3. Register Maps (32-bit Aligned Little-Endian)

### `0x1000_0000`: `timer_irq`
| Offset | Name | Access | Description |
| :--- | :--- | :--- | :--- |
| `0x00` | `SYS_ID` | R | `32'h5054_0001` (`"PT"` v0.1) |
| `0x04` | `SYS_STATUS` | R | Bit 0: `dcm_locked`, Bit 1: `mem_ready_init`, Bits 15:8: `CLK_MHZ` (`25`) |
| `0x08` | `CACHE_CTRL` | W1P | Bit 0: `flush_i` (1-cycle I$ invalidate), Bit 1: `flush_d` (1-cycle D$ invalidate) |
| `0x0C` | `SOFT_RESET` | W | Writing `32'h5253_5401` pulses system soft reset |
| `0x10` | `TIME_US_LO` | R | Lower 32 bits of 64-bit 1 us counter; reading latches `TIME_US_HI_SNAP` |
| `0x14` | `TIME_US_HI` | R | Latched upper 32 bits from prior `TIME_US_LO` read (atomic 64-bit read) |
| `0x18` | `MTIMECMP_LO` | RW | Lower 32 bits of timer compare (default `0xFFFF_FFFF`) |
| `0x1C` | `MTIMECMP_HI` | RW | Upper 32 bits of timer compare (default `0xFFFF_FFFF`) |
| `0x20` | `IRQ_PENDING` | R | Raw 16-bit external IRQ inputs (Bit 0: `gpio_btn_irq`, Bits 15:1 reserved for M3–M7) |
| `0x24` | `IRQ_ENABLE` | RW | 16-bit external IRQ enable mask (maps to Hazard3 `irq[15:0]`) |
| `0x28` | `LPDDR_CAL` | RW | Bits 2:0: LPDDR PHY read capture tap select (`0..6`, default `4`; `10 ns`/tap) |
| `0x2C` | `GW_VERSION` | R | Stamped SemVer at synthesis: `{major[7:0], minor[7:0], patch[7:0], flags[7:0]}` (`flags[0]=dirty`, default `0x0008_0000`) |
| `0x30` | `GW_GIT_REV` | R | Stamped 32-bit short git commit hash (`PT_GIT_REV`) at synthesis |

*Note*: `timer_irq` also drives Hazard3 `timer_irq` directly when `{time_us_hi, time_us_lo} >= {mtimecmp_hi, mtimecmp_lo}`.

### `0x1000_1000`: `gpio_ctrl` + `uart_dbg`
| Offset | Name | Access | Description |
| :--- | :--- | :--- | :--- |
| `0x00` | `GPIO_OUT` | RW | Bit 0: `led_red`, Bit 1: `led_green`, Bit 2: `led_blue` (logical active-high; inverted on pad); Bits 4..6: `usb_rst_n`, `uhub_rst_n`, `eth_rst_n` |
| `0x04` | `GPIO_IN` | R | Bit 0: debounced/synchronized `button` (`R7`, 1=pressed) |
| `0x08` | `GPIO_IRQ_EN` | RW | Bit 0: enable rising-edge button IRQ |
| `0x0C` | `GPIO_IRQ_STAT` | RW1C | Bit 0: button rising-edge latched status |
| `0x10` | `UART_DATA` | RW | Write pushes TX byte (if not full); Read pops RX byte (bit 8 = valid) |
| `0x14` | `UART_STATUS` | R | Bit 0: `tx_full`, Bit 1: `tx_empty`, Bit 2: `rx_empty`, Bit 3: `rx_full` |
| `0x18` | `UART_BAUD_DIV` | RW | `clk_25 / baud - 1` (default `216` for `115200` baud @ 25 MHz) |

### `0x1000_2000`: `spi_master` (`M25P80` Mode 0)
| Offset | Name | Access | Description |
| :--- | :--- | :--- | :--- |
| `0x00` | `SPI_CTRL` | RW | Bit 0: `cs_assert` (`1` drives `spi_cs_n=0`); Bits 15:8: `clk_div` (`spi_clk = clk_25 / (2*(clk_div+1))`, default `1` = `6.25 MHz`) |
| `0x04` | `SPI_STATUS` | R | Bit 0: `busy`, Bit 1: `rx_valid` |
| `0x08` | `SPI_TXRX` | RW | Write starts 8-bit MSB-first transfer (`wdata[7:0]`); Read returns last `rdata[7:0]` |
| `0x0C` | `SPI_TXRX32` | RW | Write starts 32-bit MSB-first transfer (byte 3..0); Read returns last 32-bit word |

### `0x1000_6000`: `vga_text_ctrl` (Optional 4096-Color Text VGA + `0x1000_7000` Font BRAM)
Memory-bus arbiter priority is strict **`ARB_AUD > ARB_VGA > ARB_DC > ARB_IC`** so audio DMA is never delayed by video row prefetches.
| Offset | Name | Access | Description |
| :--- | :--- | :--- | :--- |
| `0x00` | `VGA_CTRL` | RW | Bit 0: `EN` (0 = headless DPMS sleep), Bit 1: `BLANK`, Bit 2: `TEST_PAT` (color bars + RGB ramps), Bit 3: `VSYNC_IRQ_EN` |
| `0x04` | `VGA_STATUS` | R/W1C | Bit 0: `VBLANK_IRQ` (W1C), Bit 1: `IN_VBLANK`, Bit 2: `DMA_BUSY`, Bit 3: `DMA_OVERRUN` (W1C), `[15:8]=80`, `[23:16]=30`, `[31:24]=frame_cnt` |
| `0x08` | `VGA_FB_BASE` | RW | Physical LPDDR page offset (`[24:4]`, reset `0x00F8_0000`; latched cleanly on VBlank) |
| `0x0C` | `VGA_CURSOR` | RW | `[6:0]` col, `[12:8]` row, Bit 16 `en` |
| `0x10` | `VGA_DDC` | RW | Bit 0: `scl_oe_n`, Bit 1: `sda_oe_n`; Read `[9:8]`: synchronized `{sda_in, scl_in}` |
| `0x14` | `VGA_HV_CNT` | R | `{6'd0, v_cnt[9:0], 6'd0, h_cnt[9:0]}` |
| `0x1000..0x17FC` | `VGA_FONT` | RW | `512 × 32-bit` (`128 × 16 B`) writable `8×16` glyph bitmap (`dp_bram_8x32` Port B, 1 read wait state) |

---

## 4. Cache & PanoTune Memory Bus (`mem_*`) Specification

### Cache Geometry
- **I-Cache (`icache.v`)**: `16 KB` direct-mapped (`1024` lines × `4` words/line = `16 B/line`).
  - Address split (`HADDR[24:0]`): offset `[3:2]`, index `[13:4]` (10 bits), tag `[24:14]` (11 bits).
  - Storage: `4096 x 32` data in `8 RAMB16` (`RAMB16_S4_S4`) + `1024 x 11` tag (`1 RAMB16_S18_S18`) + `1024`-bit FF valid array (single-cycle `flush_i`; `9 RAMB16` total).
  - Line fill: 4-beat `mem_burst=1` read on `mem_*`.
- **D-Cache (`dcache.v`)**: `8 KB` direct-mapped **write-through** (`512` lines × `16 B/line`).
  - Address split (`HADDR[24:0]`): offset `[3:2]`, index `[12:4]` (9 bits), tag `[24:13]` (12 bits).
  - Storage: `2048 x 32` data in `4 RAMB16` (`RAMB16_S9_S9`) + `512 x 12` tag (`1 RAMB16_S18_S18`) + `512`-bit FF valid array (`5 RAMB16` total; zero extra BRAMs over `4 KB`).
  - Cached range (`HADDR[29] == 0`, `0x4000_0000`–`0x41FF_FFFF`): reads hit in 1 cycle or trigger a 4-word line fill; writes update the cached word (via `mem_wstrb`) if the line is valid *and* write through to `mem_*`.
  - Uncached range (`HADDR[29] == 1`, `0x6000_0000`–`0x61FF_FFFF`): reads bypass cache directly to `mem_*`; writes forward to `mem_*` *and* invalidate any matching valid cache line so cached/uncached views stay coherent.

### PanoTune Memory Bus (`mem_*`, 25 MHz synchronous)
- `mem_req` (out): Request valid (held high until `mem_ready` for non-burst, or through all 4 beats if slave accepts per-beat)
- `mem_we` (out): `1` = write, `0` = read
- `mem_burst` (out): `1` = 4-word aligned burst read (starting at `{mem_addr[24:4], 2'b00}`), `0` = single 32-bit word
- `mem_addr[24:2]` (out): 32-bit word address covering 32 MB (`8M x 32`)
- `mem_wdata[31:0]` (out): Write data
- `mem_wstrb[3:0]` (out): Byte write strobes
- `mem_rdata[31:0]` (in): Read data word
- `mem_rvalid` (in): Read data beat valid (asserts 1 cycle per returned word: 1 pulse for single read, 4 pulses for 4-word burst)
- `mem_ready` (in): Slave ready to accept command (and ready for next request after transaction completes)
