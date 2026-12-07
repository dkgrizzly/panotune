# SPEC-004: PanoTune Mobile LPDDR Controller & PHY (`MT46H8M32LFB5-6`)

- **Status**: Active (Milestone 2)
- **License**: `GPL-3.0-or-later` (100% clean-room Verilog)
- **Device**: Micron `MT46H8M32LFB5-6` Mobile LPDDR (256 Mb = 32 MB, 4 banks × 4,096 rows × 512 cols × 32-bit, `LVCMOS18`, `CS#` tied LOW on Panologic G1 PCB)

---

## 1. Clocking & Synchronous Bridge
- **Controller & PHY Clocks**: `clk_50` (`50.0 MHz`, `100 MT/s` DDR = `400 MB/s` peak bandwidth) and unified PHY clock `clk_100` (`100.0 MHz`, `DCM_SP.CLK2X`). `u_dcm_sys` uses **3** global `BUFG`s (`clk_100`, `clk_50`, `clk_25`), staying within Spartan-3E's 4 Bottom-quadrant `BUFGMUX` sites.
- **SoC Bus Domain**: `clk_25` (`25.0 MHz`, `clk_50 / 2` via `DCM_SP` `CLKDV=2.0`), synchronous 1:2 to `clk_50` so the `mem_*` bridge uses deterministic toggle-handshake registers with zero asynchronous CDC FIFOs.
- **Controller Modules**:
  - `rtl/mem/lpddr_phy_s3e.v`: Unified single-clock (`clk_100`) Spartan-3E SDR IOB PHY (`(* IOB = "TRUE" *)` flip-flops + `IOBUF`), eliminating Spartan-3E's `Place:17` shared-`OTCLK` pair conflict on Panologic G1 pins `J14/J15` (`lpddr_dm[2]`/`lpddr_dqs[2]`) and `H14/H15` (`lpddr_ras_n`/`lpddr_dm[3]`) so the full 32-bit (32 MB) interface routes cleanly.
  - `rtl/mem/lpddr_ctrl.v`: JEDEC initialization, auto-refresh timer (`<= 7.8 us`), row activate/read/write/precharge FSM, and `clk_25 <-> clk_50` bridge.

---

## 2. Address Mapping & Mode Registers
- **Address Mapping** (`mem_addr[24:2]` covering 32 MB):
  - `Bank[1:0]` = `mem_addr[24:23]` (4 banks)
  - `Row[11:0]` = `mem_addr[22:11]` (4,096 rows)
  - `Col[8:0]`  = `mem_addr[10:2]`  (512 32-bit words/row; burst reads always aligned `mem_addr[3:2] == 2'b00`)
- **Mode Register (`LMR`, `BA=2'b00`, `A=12'h032`)**:
  - Burst Length = `4` (`A[2:0] = 3'b010`)
  - Burst Type = Sequential (`A[3] = 1'b0`)
  - CAS Latency = `3` (`A[6:4] = 3'b011`)
- **Extended Mode Register (`EMRS`, `BA=2'b10`, `A=12'h000`)**:
  - Full-array self-refresh (`PASR = 3'b000`), full drive strength (`DS = 3'b000`).

---

## 3. JEDEC Initialization & AC Timing Parameters (@ 50 MHz, `tCK = 20 ns`)

### Initialization Sequence
1. Hold `CKE = 1` and drive `NOP` for `>= 200 us` (`10,200` `clk_50` cycles = `204 us`; `32` cycles when `SIM_FAST_INIT=1`).
2. Issue `PRECHARGE ALL` (`A[10] = 1`), wait `tRP`.
3. Issue `AUTO REFRESH` #1, wait `tRFC`.
4. Issue `AUTO REFRESH` #2, wait `tRFC`.
5. Issue `LMR` (`0x032`), wait `tMRD`.
6. Issue `EMRS` (`0x000`), wait `tMRD`.
7. Assert `mem_init_done = 1` (registered into `clk_25` domain).

### Timing Constants (`clk_50` = 20 ns)
| Parameter | JEDEC Min / Max | Selected Cycles @ 50 MHz | Achieved Time |
| :--- | :--- | ---: | ---: |
| `tRP` | `>= 18 ns` | 2 cycles | `40 ns` |
| `tRCD` | `>= 18 ns` | 2 cycles | `40 ns` |
| `tRFC` | `>= 72 ns` | 5 cycles | `100 ns` |
| `tRAS` | `>= 42 ns` | >= 4 cycles | `>= 80 ns` |
| `tWR` | `>= 15 ns` | 2 idle + precharge | `>= 40 ns` |
| `tMRD` | `>= 2 tCK` | 2 cycles | `40 ns` |
| `tREFI` | `<= 7.8 us` | 360 cycles | `7.20 us` |

---

## 4. Spartan-3E IOB PHY Phase Alignment (Single-Clock `clk_100` SDR IOB)
- **Why Unified `clk_100` SDR IOBs**: On Spartan-3E (`XC3S1600E-FG320`), adjacent IOB pairs share `OTCLK1`/`OTCLK2`. Because `lpddr_dqs[2]` (`J15`) pairs with `lpddr_dm[2]` (`J14`), and `lpddr_ras_n` (`H14`) pairs with `lpddr_dm[3]` (`H15`), driving DQS/Cmd on `clk_50` while driving DM on `clk_50_90` triggers ISE `ERROR:Place:17`. Clocking every LPDDR IOB register from one global `clk_100` net (with per-IOB local inversion on `negedge clk_100`) keeps every IOB pair on a single clock net while reproducing exact 50 MHz DDR timing.
- **Explicit Per-Pin IOB Primitives & EDIF Vector Ordering**: Non-simulation builds instantiate `(* IOB = "TRUE", keep = "true" *)` Xilinx primitives (`FDRE`/`FDSE` for `lpddr_dqs[3:0]`, `FDSE_1` for `lpddr_dm[3:0]`, and `FDRE_1`/`FDSE_1` for `lpddr_dq[31:0]` output/tristate/input) to prevent Yosys `opt_merge` from coalescing IOB flip-flops (`132` IOB FFs total; ~`3.5–3.7 ns` symmetric Clock-to-Pad across `CK`, `DQS`, `DQ`, and `DM`). Synthesis uses `yosys write_edif -pvector ang` plus `tools/fix_xilinx_edif.py` so ISE 14.7 `edif2ngd` preserves descending `<MSB:0>` vector ordering across all primitive library cells (`RAMB16_*`, `MULT18X18`, etc.).
- **`lpddr_ck_p` / `lpddr_ck_n`**: `(* IOB = "TRUE" *)` registers clocked on `posedge clk_100` toggling every `10 ns` via `phase_t0`.
- **Command & Address (`cke`, `ras_n`, `cas_n`, `we_n`, `ba`, `a`)**: `(* IOB = "TRUE" *)` flip-flops updated on `posedge clk_100` during `phase_t10` (`10 ns` setup/hold around rising `lpddr_ck_p`).
- **Write `DQS[3:0]`**: `(* IOB = "TRUE" *)` `FDRE` (`u_dqs_o_ff`) and `FDSE` (`u_dqs_t_ff`) clocked on `posedge clk_100` and fed from `posedge clk_100` pre-stage registers (`dqs_o_pre`, `dqs_t_pre` — avoiding any 5 ns half-cycle path), driven LOW for 1 `clk_50` preamble before the first rising edge (`tDQSS = 1.00 tCK`) and held LOW for 1 `clk_50` postamble (`tWPST = 1.00 tCK`).
- **Write `DQ[31:0]` & `DM[3:0]`**: Fabric pre-staging (`dq_mux_r`, `dm_mux_r`, per-byte `oe_mux_b`) on `posedge clk_100` feeds pure-FF `(* IOB = "TRUE" *)` `FDRE_1`/`FDSE_1` IOB registers clocked on `negedge clk_100` (`5.0 ns` setup/hold around every `DQS` edge).
- **Read `DQ[31:0]` & Boot-Time Tap Calibration**: `(* IOB = "TRUE" *)` `FDRE_1` input registers (`u_dq_i_ff`) sample `lpddr_dq[31:0]` on `negedge clk_100` with `IFD_DELAY_VALUE = 6` (`constraints/m2_lpddr_g1.ucf`), feeding an 8-stage `posedge clk_100` shift register (`s0..s7`) whose tap is selected by `rd_tap[2:0]` (`REG_LPDDR_CAL` at `0x1000_0028`, `10 ns`/tap, default `4`) and auto-calibrated by `lpddr_calibrate()` in `fw/boot/boot_main.c`.
