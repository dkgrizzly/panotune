# SPEC-007: Audio Subsystem (`IDT ICS307M`, `WM8750BL` & I2S LPDDR DMA)

- **Status**: Active (Milestone 3)
- **License**: `GPL-3.0-or-later`
- **AHB Bases**: `0x1000_3000` (`idt_i2c_ctrl`), `0x1000_4000` (`audio_i2s_dma`)

---

## 1. Hardware Clocking Architecture (`IDT ICS307M-02LF`)

- **Reference Input**: `idt_iclk` (`J2`, `LVCMOS33`) is driven at `24.000 MHz` from `DCM_SP #1` (`clk_24`) via `ODDR2`.
- **Synthesized MCLK**: `idt_clk1` (`J4`, `LVCMOS33`) feeds global clock `audio_mclk_bufg` (`IBUF` -> `BUFG`), which loops out via `ODDR2` to `audio_mclk` (`U9`, `WM8750BL` MCLK) and clocks the I2S TX domain.
- **24-bit Serial Control Word** (shifted MSB-first on `idt_sclk` (`F2`), `idt_data` (`F1`), latched by `idt_strobe` (`G5`)):
  - Bits `[23:22]` = `C[1:0]` (`00`), `[21]` = `TTL` (`1` = 3.3V), `[20:19]` = `F[1:0]` (`10` = `CLK2` off), `[18:16]` = `S[2:0]` (`OD`), `[15:7]` = `VDW[8:0]`, `[6:0]` = `RDW[6:0]`.
  - Formula: `F_CLK1 = F_in * 2 * (VDW + 8) / ((RDW + 2) * OD)`.

| Sample Rate Family | Target `MCLK` | `C,TTL,F` | `OD` (`S[2:0]`) | `VDW` | `RDW` | `24-bit Word` | Actual `MCLK` | Error |
| :--- | ---: | :---: | :---: | ---: | ---: | :---: | ---: | ---: |
| `48 kHz` (`256fs`) / `96 kHz` (`128fs`) | `12.2880 MHz` | `00, 1, 10` | `10` (`000`) | `56` | `23` | `0x301C17` | `12.288000 MHz` | `0.000 ppm` |
| `44.1 kHz` (`256fs`) / `88.2 kHz` (`128fs`) | `11.2896 MHz` | `00, 1, 10` | `8` (`010`) | `135` | `74` | `0x3243CA` | `11.289474 MHz` | `-11.2 ppm` |

---

## 2. `0x1000_3000`: `idt_i2c_ctrl` Register Map

| Offset | Name | Access | Reset | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0x00` | `IDT_WORD` | RW | `0x0000_0000` | Writing `[23:0]` shifts 24 bits MSB-first to `IDT ICS307M` (`clk_25 / 32` shift clock + strobe pulse) |
| `0x04` | `IDT_STATUS` | R | `0x0000_0000` | `[0] busy`; `[31:16] mclk_edge_cnt` (`audio_mclk_in` rising edges per 1024 `clk_25` cycles = `40.96 us`) |
| `0x10` | `I2C_CTRL` | RW | `0x0000_003E` | `[7:0] clk_div` (quarter-SCL divider in `clk_25` cycles; default `62` -> ~99 kHz open-drain I2C) |
| `0x14` | `I2C_CMD` | RW | `0x0000_0000` | `[7:0] tx_byte`, `[10:8] op` (`1=START`, `2=STOP`, `3=WRITE`, `4=READ`), `[11] ack_out` (`0=ACK`, `1=NACK`) |
| `0x18` | `I2C_STATUS` | R | — | `[7:0] rx_byte`, `[8] busy`, `[9] ack_err`, `[10] scl_in`, `[11] sda_in` |

- **Audio I2C Target**: Wolfson `WM8750BL` at 7-bit address `0x1A` (8-bit write `0x34`), mapped on `audio_scl` (`R10`) and `audio_sda` (`T3`).

---

## 3. `0x1000_4000`: `audio_i2s_dma` Register Map & I2S Format

| Offset | Name | Access | Reset | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0x00` | `AUD_CTRL` | RW | `0x0000_0000` | `[0] tx_en`, `[1] dma_en`, `[2] fmt_24b` (`0`=16b `{R16,L16}`, `1`=24b 2 words/frame), `[3] rate_2x` (`0`=`MCLK/4` 256fs, `1`=`MCLK/2` 128fs), `[4] mute`, `[5] fifo_clr` (W1P), `[6] irq_half_en`, `[7] irq_wrap_en`, `[8] irq_underrun_en`, `[9] mono_en` (`0.7071*(L+R)` saturating hw mono downmix) |
| `0x04` | `AUD_STATUS` | R | — | `[10:0] fifo_level` (`0..1024`), `[11] fifo_empty`, `[12] fifo_full`, `[13] dma_busy`, `[14] underrun_lat` |
| `0x08` | `AUD_DMA_BASE` | RW | `0x0000_0000` | Physical LPDDR ring base byte address (`[3:0]` forced 0, 16 B burst aligned) |
| `0x0C` | `AUD_DMA_LEN` | RW | `0x0000_0000` | Ring buffer byte length (`[3:0]` forced 0, must be `>= 32`) |
| `0x10` | `AUD_DMA_RD_OFF` | R | `0x0000_0000` | Current DMA read byte offset within `[0, AUD_DMA_LEN)` |
| `0x14` | `AUD_IRQ_STAT` | RW1C | `0x0000_0000` | `[0] half`, `[1] wrap`, `[2] underrun`; ORed -> `timer_irq.irq_in[3]` |
| `0x18` | `AUD_FRAMES_PLAYED` | R | `0x0000_0000` | Monotonic stereo I2S frames clocked out in `audio_mclk` domain |
| `0x1C` | `AUD_UNDERRUN_CNT` | R | `0x0000_0000` | Stereo frames played with empty FIFO (zero-padded without stalling `BCLK`/`LRC`) |
| `0x20` | `AUD_PEAK_LR` | R/W1C | `0x0000_0000` | `[15:0] peak_l`, `[31:16] peak_r` (pre-mono unsigned 16-bit magnitude `|sample[23:8]|`); writing resets peak hold |
| `0x24` | `AUD_SLIP_CTRL` | RW | `0x0000_0000` | Write `bit 0 = 1` requests 1-frame slip (`bit 1`: `0` = drop `-1`, `1` = dup `+1`); read `[0]` = busy |
| `0x28` | `AUD_SLIP_COUNT` | R | `0x0000_0000` | `[15:0] drop_cnt`, `[31:16] dup_cnt` |
| `0x2C` | `AUD_PEAK_BASS_LR` | R/W1C | `0x0000_0000` | `[15:0] peak_bass_l`, `[31:16] peak_bass_r` (`~300 Hz` 1st-order LP on pre-mono DAC tap); writing resets peak hold |
| `0x30` | `AUD_PEAK_TREB_LR` | R/W1C | `0x0000_0000` | `[15:0] peak_treb_l`, `[31:16] peak_treb_r` (`~3 kHz` 1st-order bilinear HP on pre-mono DAC tap); writing resets peak hold |
| `0x34` | `AUD_FIFO_PUSH` | WO | — | Direct 32-bit FIFO push word when `dma_en == 0` |

### I2S Timing, CDC, Hardware VU DSP & Equal-Power Mono Downmixer Rules
- **Async BRAM FIFO**: Dual `RAMB16_S18_S18` (`dp_bram_1024x32_cdc`, `1024 x 32-bit` = `4 KB`, holding `1,024` 16-bit stereo frames / `21.3 ms` @ 48 kHz or `512` 24-bit stereo frames) with 11-bit Gray-coded pointers (`gray2bin11`) across `clk_25` <-> `audio_mclk`.
- **DMA Arbitration**: Highest priority on PanoTune memory bus (`ARB_AUD > ARB_VGA > ARB_DC > ARB_IC`) issuing 4-word (`16 B`) aligned burst reads whenever `(1024 - fifo_level) >= 8`.
- **Philips I2S**: `64 BCLK`s per stereo frame (`32` left with `daclrc=0`, `32` right with `daclrc=1`), MSB-first with 1-BCLK delay after `daclrc` edge, launched on `BCLK` falling edge for clean rising-edge sampling by `WM8750BL`.
- **Hardware Micro-Slip**: Toggle-synchronized across domains and applied atomically at the next stereo frame boundary (`+1` re-emits last stereo frame without popping FIFO; `-1` pops 1 extra stereo frame).
- **Hardware Bass/Treble VU DSP (`clk_25` domain, `2 × MULT18X18SIO`, `0` BRAM)**: Taps the pre-mono DAC stereo frame (`cur_l16`/`cur_r16`), executing fixed-point Q16.8/Q17.8 1st-order IIR filters (`~300 Hz` LP + `~3 kHz` bilinear HP, coefficients automatically switched via `AUD_CTRL[3]` `rate_2x` between `44.1/48 kHz` and `88.2/96 kHz`) to feed `AUD_PEAK_BASS_LR` (`0x2C`) and `AUD_PEAK_TREB_LR` (`0x30`), keeping L/R stereo VU separation intact even when `mono_en == 1`.
- **Hardware Equal-Power Mono Downmixer (`audio_mclk` domain, `1 × MULT18X18SIO`)**: When `AUD_CTRL[9]` (`mono_en`) is set, prefetches compute `clamp(0.7071 * (L + R))` prior to I2S TX serialization for PCM/WAV, Opus (`opus.pmod`, unlocking direct-to-DMA in mono mode), Maxmod, and speaker streams, while keeping algorithmic channel-skipping codec fast-paths (`mp3.pmod`, `vorbis.pmod`, `flac.pmod`) with `mono_en = 0`.
