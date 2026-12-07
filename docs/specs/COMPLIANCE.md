# PanoTune Specification Compliance Matrix

This file tracks every requirement in `docs/specs/SPEC-*.md` against automated and hardware verification gates.

| Req ID | Description | Milestone | Verification Method | Status |
| :--- | :--- | :--- | :--- | :--- |
| `REQ-LIC-001` | Strict GPLv3 licensing; zero GPLv2-only code | M0 | `make check-licenses` | PASS (M2: 31 first-party source files verified) |
| `REQ-SYS-001` | Unmodified Panologic G1 `XC3S1600E-5FGG320C` target & JTAG/SRAM smoke test | M0 | `make smoke-sim && make smoke-bit && make smoke-prog` | PASS (M0: DirtyJTAG SRAM load 100%, 0 DRC/timing errors) |
| `REQ-MEM-001` | Fits XC3S1600E budgets & passes static timing | M0–M8 | `yosys` stat + ISE `trce` (`0 timing errors`) | PASS (M2: 4,508 slices [30%], 7,282 LUT4 [24%], 132 IOB FFs, 16 RAMB16 [44%], 4 MULT18X18SIO [11%], 1 DCM, 3 BUFGMUX, `9.724 ns` @ 100 MHz, `11.274 ns` @ 50 MHz, `35.363 ns` / `28.278 MHz` @ 25 MHz, 0 timing errors) |
| `REQ-SYS-002` | Hazard3 RV32IMC SoC @ 25 MHz (sync 1:2 to 50 MHz PHY) with I$/D$ & IRQ | M1 | `make test-m1-unit && make test-m1-boot && make soc-bit && make soc-prog` | PASS (M2 HARDWARE VERIFIED: Verilator SoC + LPDDR PASS, ISE 0 timing errors, DirtyJTAG SRAM load 100% `STAT=0x19ec`) |
| `REQ-SYS-003` | Diskless SPI flash CRC32 + LZ4 boot into LPDDR | M1–M2 | Verilator `M25P80` boot test | PASS (M2: Verilator `M25P80` CRC32 + LZ4 boot into real `MT46H8M32LFB5-6` LPDDR PASS + CRC error fault PASS) |
| `REQ-MEM-003` | `M25P80` flash budget (`<=768KB` bit, `<=192KB` fw, `64KB` cfg) | M1, M8 | `tools/pack_fw.py` budget assertion | PASS (M2: `boot.bin` 1,996/8,192 B [24.4%], `panotune_top.bit` 746,292 B <= 786,432 B, `pack_fw.py` enforces 196,608 B limit) |
| `REQ-MEM-002` | Clean-room Verilog Mobile LPDDR controller | M2 | Icarus JEDEC timing-checked stress + Verilator + Panologic G1 hw self-test | PASS (M2 HARDWARE VERIFIED on real Panologic G1: auto-calibrated 32 MB bank/row, DM[3:0] byte/halfword + D-cache coherency, and 20 ms refresh retention self-test PASS — blinking Green LED + Blue button response) |
| `REQ-AUD-001` | `IDT ICS307M` exact 11.2896 / 12.288 MHz MCLK | M3 | RTL unit test + firmware config check | PENDING |
| `REQ-AUD-002` | 16/24-bit I2S TX + DMA + micro-slip sync + VU | M3 | Verilator I2S `.wav` capture | PENDING |
| `REQ-AUD-003` | `WM8750BL` I2C volume, EQ, headphone/speaker routing | M3 | Behavioral WM8750 I2C transaction verify | PENDING |
| `REQ-AUD-004` | Built-in WAV, MP3, FLAC codecs `< 75%` CPU @ 25 MHz | M3 | Automated SNR/bit-exact + cycle benchmark | PENDING |
| `REQ-USB-001` | Clean-room `ISP1760` + `USB2513` + FatFs + HID media keys | M4 | Verilator FAT32 image playback test | PENDING |
| `REQ-USB-002` | Standalone Pano button & RGB LED local controls | M4 | Verilator button/LED state machine test | PENDING |
| `REQ-MOD-001` | Runtime ELF `*.pmod` loader (USB + Web UI upload) | M4–M5 | Dynamic `.pmod` load/override test | PENDING |
| `REQ-NET-001` | Clean-room 10/100 MII MAC + lwIP + DHCP/mDNS | M5 | Icarus MAC TB + Verilator virtual Ethernet | PENDING |
| `REQ-NET-002` | Gzipped Web UI + JSON REST/SSE API | M5 | Automated HTTP API test suite | PENDING |
| `REQ-NET-003` | Built-in HTTP/Icecast & SlimProto streaming | M5 | Verilator mock Icecast & LMS `.wav` capture | PENDING |
| `REQ-NET-004` | Loadable `snapcast.pmod`, `mpd.pmod`, `rtp_udp.pmod` | M6 | USB & HTTP module load + host client tests | PENDING |
| `REQ-VGA-001` | Optional VGA tile/text UI & headless sleep | M7 | Icarus VGA timing + Verilator PPM frame dump | PENDING |
| `REQ-SYS-004` | Full-system Ethernet + standalone USB modes | M8 | `make test-all` regression suite | PENDING |
