# PanoTune Specification Compliance Matrix

This file tracks every requirement in `docs/specs/SPEC-*.md` against automated and hardware verification gates.

| Req ID | Description | Milestone | Verification Method | Status |
| :--- | :--- | :--- | :--- | :--- |
| `REQ-LIC-001` | Strict GPLv3 licensing; zero GPLv2-only code | M0 | `make check-licenses` | PASS (M4: 57 first-party source files verified GPL-3.0-or-later) |
| `REQ-SYS-001` | Unmodified Panologic G1 `XC3S1600E-5FGG320C` target & JTAG/SRAM smoke test | M0 | `make smoke-sim && make smoke-bit && make smoke-prog` | PASS (M0: DirtyJTAG SRAM load 100%, 0 DRC/timing errors) |
| `REQ-MEM-001` | Fits XC3S1600E budgets & passes static timing | M0–M8 | `yosys` stat + ISE `trce` (`0 timing errors`) | PASS (M4a: 5,256 slices [35%], 8,816 LUT4 [29%], 203 IOB FFs, 3 ODDR2, 22 RAMB16 [61%], 6 BUFGMUX [25%], 2 DCMs [25%], 4 MULT18X18SIO [11%], `9.682 ns` @ 100 MHz, `8.921 ns` @ 50 MHz, `4.248 ns` @ 24 MHz, `38.636 ns` @ 25 MHz, 0 timing errors) |
| `REQ-SYS-002` | Hazard3 RV32IMC SoC @ 25 MHz (sync 1:2 to 50 MHz PHY) with I$/D$ & IRQ | M1 | `make test-m1-unit && make test-m1-boot && make soc-bit && make soc-prog` | PASS (M4a/M5a HARDWARE VERIFIED: Verilator SoC + LPDDR + Ethernet + USB bridge PASS, ISE 0 timing errors, DirtyJTAG SRAM load 100% `STAT=0x19ec`) |
| `REQ-SYS-003` | Diskless SPI flash CRC32 + LZ4 boot into LPDDR | M1–M2 | Verilator `M25P80` boot test | PASS (M2: Verilator `M25P80` CRC32 + LZ4 boot into real `MT46H8M32LFB5-6` LPDDR PASS + CRC error fault PASS) |
| `REQ-MEM-003` | `M25P80` flash budget (`<=768KB` bit, `<=192KB` fw, `64KB` cfg) | M1, M8 | `tools/pack_fw.py` budget assertion | PASS (M4: `boot.bin` 6,716/8,192 B [82.0%], `panotune_top.bit` 746,292 B <= 786,432 B, `pack_fw.py` enforces 196,608 B limit) |
| `REQ-MEM-002` | Clean-room Verilog Mobile LPDDR controller | M2 | Icarus JEDEC timing-checked stress + Verilator + Panologic G1 hw self-test | PASS (M2 HARDWARE VERIFIED on real Panologic G1: auto-calibrated 32 MB bank/row, DM[3:0] byte/halfword + D-cache coherency, and 20 ms refresh retention self-test PASS — blinking Green LED + Blue button response) |
| `REQ-AUD-001` | `IDT ICS307M` exact 11.2896 / 12.288 MHz MCLK | M3 | RTL unit test + firmware config check | PENDING |
| `REQ-AUD-002` | 16/24-bit I2S TX + DMA + micro-slip sync + VU | M3 | Verilator I2S `.wav` capture | PENDING |
| `REQ-AUD-003` | `WM8750BL` I2C volume, EQ, headphone/speaker routing | M3 | Behavioral WM8750 I2C transaction verify | PENDING |
| `REQ-AUD-004` | Built-in WAV, MP3, FLAC codecs `< 75%` CPU @ 25 MHz | M3 | Automated SNR/bit-exact + cycle benchmark | PENDING |
| `REQ-USB-001` | Clean-room `ISP1760` + `USB2513` + FatFs + HID media keys | M4 | `make test-m4-bridge && make test-m4-usb` + live G1 Ethernet netboot | PASS (M4 HARDWARE + SIM VERIFIED: Verilator FAT32 LFN + BOT MSC + HID media keys PASS; live Panologic G1 via Ethernet netboot verified `usb_dcm_locked=1`, `ISP1761` `CHIP_ID=0x00011761`, `PORTSC1=0x00001005`, root hub `0471:3526`, external `USB2513` `0424:2513` in HW-default `CFG_SEL=00`, live Full-Speed HID `1EA7:0066` `USB HID READY`, live High-Speed USB 2.0 MSC `13FE:4200` `MSC READY` `7,831,552` blocks, `FAT32 MOUNT OK` with live LFN root listing via UDP/5054 console) |
| `REQ-USB-002` | Standalone Pano button & RGB LED local controls | M4 | `make test-m4-usb` button/LED state machine test + UDP `ui status` | PASS (M4: Verilator debounced `R7` button click/pause/LED state transition + live G1 `ui status` PASS) |
| `REQ-MOD-001` | Runtime ELF `*.pmod` loader (USB + Web UI upload) | M4–M5 | `make test-m4-usb` dynamic `.pmod` load/override test | PASS for M4 USB loader (`make test-m4-usb`: RV32IMC `ET_REL` `sample_codec.pmod` CRC32 verified, relocated @ `0x40100000`, `SAMPLE_PMOD INIT OK`, unload verified; M5b HTTP Web UI upload pending) |
| `REQ-NET-001` | Clean-room 10/100 MII MAC + MDIO + lwIP + DHCP/mDNS | M5a–M5b | `make test-m5a-mac && make test-m5a-netboot` + live Panologic G1 Ethernet verify | M5a HARDWARE VERIFIED (10/100 MII MAC + MDIO + 6 `RAMB16_S9_S36` rings + BRAM DHCP/APIPA/ARP/ICMP/UDP-5054..5055 netboot verified on Panologic G1 via DHCP, KSZ8721BL MDIO `0x0022`/`0x1619`, 0% ping loss, remote 32 MB LPDDR self-test PASS; M5b lwIP/mDNS/PTCF UI writer pending) |
| `REQ-NET-002` | Gzipped Web UI + JSON REST/SSE API | M5 | Automated HTTP API test suite | PENDING |
| `REQ-NET-003` | Built-in HTTP/Icecast & SlimProto streaming | M5 | Verilator mock Icecast & LMS `.wav` capture | PENDING |
| `REQ-NET-004` | Loadable `snapcast.pmod`, `mpd.pmod`, `rtp_udp.pmod` | M6 | USB & HTTP module load + host client tests | PENDING |
| `REQ-VGA-001` | Optional VGA tile/text UI & headless sleep | M7 | Icarus VGA timing + Verilator PPM frame dump | PENDING |
| `REQ-SYS-004` | Full-system Ethernet + standalone USB modes | M8 | `make test-all` regression suite | PENDING |
