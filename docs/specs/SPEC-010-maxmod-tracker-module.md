# SPEC-010: Maxmod Tracker Music Player Module (M11)

- **Status**: Implemented & Verified (Milestone 11)
- **License**: `GPL-3.0-or-later` (first-party `maxmod.pmod` wrapper & codec glue) + `ISC` (vendored `blocksds/maxmod` engine under `fw/third_party/maxmod/`, GPLv3-compatible)
- **Target**: Hazard3 RV32IMC @ 25 MHz + 32 MB LPDDR + `pmod_loader` (`0x4010_0000`) + I2S DMA (`0x1000_4000`)
- **Upstream Reference**: <https://github.com/blocksds/maxmod> (BlocksDS portable C Maxmod library & `mmutil` format conversion pipeline)

---

## 1. Purpose & Module Packaging (`maxmod.pmod`)

Milestone 11 delivers a tracker music player implemented as a dynamically loadable RV32IMC `ET_REL` module (`maxmod.pmod`, loaded from FAT32 `/panotune/modules/maxmod.pmod` or Web UI WebSocket upload via `/ws/upload` into the `0x4010_0000` 2 MB module arena), keeping the core SPI flash firmware well inside its 192 KB (`0x0C0000..0x0EFFFF`) partition budget.

Once loaded, `maxmod.pmod` registers `.mod`, `.xm`, `.s3m`, and `.it` (case-insensitive, plus optional `.mas`) player/codec handlers through `pmod_loader` kernel exports (`audio_dma_*`, `stream_*`, and FAT32/memory stream read callbacks).

---

## 2. Supported Formats & On-Device In-Memory Loader (`REQ-AUD-005`)

- **Supported Tracker Formats**:
  - **`.MOD`**: ProTracker / NoiseTracker / FastTracker 4–32 channel modules.
  - **`.XM`**: FastTracker II Extended Modules.
  - **`.S3M`**: Scream Tracker 3 modules.
  - **`.IT`**: Impulse Tracker 2.x modules (compressed and uncompressed samples).
  - **`.MAS`**: Optional direct passthrough for pre-converted Maxmod audio song binaries.
- **On-Device Conversion in LPDDR**:
  - Because Maxmod's runtime sequencer plays compiled `.MAS` song and sample-bank structures rather than raw disk files directly, `maxmod.pmod` embeds a bare-metal, zero-POSIX in-memory converter (adapted from `mmutil`'s ISC-licensed C parsers under `fw/third_party/maxmod/mmutil/`) backed by the 8 MB LPDDR `codec_scratch` arena (`0x4048_0000 – 0x40C7_FFFF`: `2 MB` raw input + `3 MB` `.MAS` + `3 MB` bump heap).
  - Users can select and play standard `.MOD`, `.XM`, `.S3M`, and `.IT` files directly from USB storage (`/files`) or HTTP downloads without running host-side conversion utilities.
- **Metadata & Transport Integration**:
  - Extracts song title, format tag, channel count, and pattern/order length into `stream_set_title()` for live Web UI SSE telemetry and M7 VGA display.
  - Integrates with PanoTune transport controls (`Play`, `Pause`, `Stop`, `Next`, `Prev`, order-list seek, and configurable single-pass vs. loop playback).

---

## 3. Portable C Fixed-Point Mixer & 25 MHz CPU Budget

- **Fixed-Point Mixer Engine**:
  - Uses `blocksds/maxmod`'s portable C headless software mixer compiled with integer/fixed-point arithmetic only (zero FPU instructions), taking advantage of Hazard3's single-cycle `MULT18X18` hardware multiplier.
  - Renders interleaved stereo 16-bit PCM at 44.1 kHz (or 48 kHz) directly into `audio_i2s_dma`'s LPDDR playout ring.
- **Resource & Performance Targets**:
  - **Real-Time CPU Budget**: `< 75%` CPU utilization @ 25 MHz across 16–32 active channels, with configurable channel-cap and interpolation policies to guarantee `0` DMA underruns.
  - **Memory Footprint**: `< 96 KB` module code/data in the `0x4010_0000` `*.pmod` arena (`maxmod.pmod` measured at `54,712 B`); converted `.MAS` + sample data bounded to `<= 8 MB` within `codec_scratch` (`0x4048_0000 – 0x40C7_FFFF`).

---

## 4. Verification Gates (Verified M11)

| Gate | Target | Measured Results |
| :--- | :--- | :--- |
| License Hygiene | `make check-licenses` | PASS (`102` first-party source files verified `GPL-3.0-or-later`; vendored `blocksds/maxmod` + `mmutil` `ISC` isolated under `fw/third_party/maxmod/`) |
| Host Unit Tests | `make test-m11-unit` (`test-host-san`) | PASS under ASan+UBSan+LSan: Dynamic Codec ABI (`exts`/`fourccs` lookup & unload) + `.MOD` (`rms 9676.6/10628.7`), `.XM` (`8267.5/7177.8`), `.S3M` (`13328.8/4442.9`), `.IT` 16-bit (`6981.3/6981.2`), `.IT` IT214 (`5832.4/5832.4`), and `.MAS` (`6274.7/6274.7`) |
| Full-SoC Simulation | `make test-m11-verilator` | PASS: `maxmod.pmod` `54,712 B`, `/api/modules` `codecs`/`exts` PASS, `.MOD` `1200` frames `peak=(25082,28429)` `rms=(15430.4,16987.7)` `cpu_mod=28.2%`, `.XM` `1000` frames `peak=(21749,10454)` `rms=(8592.3,7451.8)` `cpu_xm=23.5%`, `unload=1`, `0` DMA underruns |
| Live Hardware Test | Panologic G1 + 7 `.pmod`s | PASS: Netbooted `net_app.bin` (`125,472 B`), loaded all 7 `.pmod` modules including `maxmod.pmod`, streamed `.MOD` (`frames=15872` `peak=(12750,12750)`), `.XM` (`frames=16384` `peak=(13442,10454)`), `.S3M` (`frames=17920` `peak=(19508,6503)`), `.IT` (`frames=17920` `peak=(12950,12950)`), verified pause/resume & Web UI `/files` + `#codecstat`, all with `underruns=0` |
