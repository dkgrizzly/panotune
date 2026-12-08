# SPEC-010: Maxmod Tracker Music Player Module (M11)

- **Status**: Planned (Milestone 11)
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
  - Because Maxmod's runtime sequencer plays compiled `.MAS` song and sample-bank structures rather than raw disk files directly, `maxmod.pmod` embeds a bare-metal, zero-POSIX in-memory converter (adapted from `mmutil`'s ISC-licensed C parsers) backed by LPDDR scratch buffers in the `0x4040_0000` stream arena.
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
  - **Memory Footprint**: `< 96 KB` module code/data in the `0x4010_0000` `*.pmod` arena; converted `.MAS` + sample data bounded to `<= 8 MB` within the `0x4040_0000` LPDDR stream/playout buffer.

---

## 4. Verification Gates

| Gate | Target | Acceptance Criteria |
| :--- | :--- | :--- |
| License Hygiene | `make check-licenses` | All first-party `maxmod.pmod` wrapper/glue and test files carry `GPL-3.0-or-later`; vendored `blocksds/maxmod` remains isolated under `fw/third_party/maxmod/` with its upstream `ISC` license notice intact |
| Host Unit Tests | `make test-m11-unit` | In-memory conversion and fixed-point mix verification across `.MOD`, `.XM`, `.S3M`, and `.IT` test fixtures confirming non-silent stereo PCM RMS/peak, pattern progression, and clean teardown |
| Full-SoC Simulation | `make test-m11-verilator` | Boot + load `maxmod.pmod` + play tracker fixtures from FAT32/memory -> I2S `.wav` capture RMS/SNR PASS, `< 75%` CPU @ 25 MHz, and `0` DMA underruns |
| Live Hardware Test | Panologic G1 + USB FAT32 | Select and play `.MOD`, `.XM`, `.S3M`, and `.IT` files from `/files` Web UI and USB drive cleanly (`0` underruns, Web UI SSE title updates, pause/resume/stop working) |
