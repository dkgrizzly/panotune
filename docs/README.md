# PanoTune Documentation Index

## User Guides & Reference

- [Benchmarks.md](Benchmarks.md) — Measured G1 (25 MHz) codec CPU utilization and module binary sizes
- [Themes.md](Themes.md) — Visual gallery of UI themes, VU Meter styles, and VU Meter color themes
- [CONTRIBUTING.md](../CONTRIBUTING.md) — Developer environment setup, PR test checklist, and issue reporting guidelines

## Technical Specifications

- [specs/COMPLIANCE.md](specs/COMPLIANCE.md) — Automated and hardware compliance matrix
- [specs/SPEC-000-architecture.md](specs/SPEC-000-architecture.md) — System architecture, requirements, resource budget, and roadmap
- [specs/SPEC-001-pinout-clocks.md](specs/SPEC-001-pinout-clocks.md) — Pinout and clocking architecture
- [specs/SPEC-002-soc-bus-memory.md](specs/SPEC-002-soc-bus-memory.md) — AHB-Lite bus, caches, and memory map
- [specs/SPEC-003-boot-flash-lz4.md](specs/SPEC-003-boot-flash-lz4.md) — SPI flash partitioning and LZ4 bootloader
- [specs/SPEC-004-lpddr-controller.md](specs/SPEC-004-lpddr-controller.md) — Clean-room Mobile LPDDR controller
- [specs/SPEC-005-ethernet-mac.md](specs/SPEC-005-ethernet-mac.md) — 10/100 MII Ethernet MAC, `PTCF` config, and netboot protocol
- [specs/SPEC-006-usb-host-storage.md](specs/SPEC-006-usb-host-storage.md) — `ISP1760` + `USB2513` USB host & FAT32 subsystem
- [specs/SPEC-007-audio-subsystem.md](specs/SPEC-007-audio-subsystem.md) — `IDT ICS307M`, `WM8750BL`, and I2S DMA subsystem
- [specs/SPEC-008-network-webui-streaming.md](specs/SPEC-008-network-webui-streaming.md) — Bare-metal TCP/IP, Web UI REST/SSE API, and streaming engines
- [specs/SPEC-009-sendspin-module.md](specs/SPEC-009-sendspin-module.md) — Loadable Sendspin synchronized multi-room player module (`sendspin.pmod`)
- [specs/SPEC-010-maxmod-tracker-module.md](specs/SPEC-010-maxmod-tracker-module.md) — Loadable Maxmod tracker music player module (`maxmod.pmod`: `.MOD`, `.XM`, `.S3M`, `.IT`)
- [specs/SPEC-011-local-playlists.md](specs/SPEC-011-local-playlists.md) — Local playlists & multi-select USB Media Files playlist builder (M14)
- [specs/SPEC-012-usb-pmods-management.md](specs/SPEC-012-usb-pmods-management.md) — USB `/pmods` storage, enable/disable toggles & single active speaker protocol enforcement (M15)
- [specs/SPEC-013-panologic-g2-port.md](specs/SPEC-013-panologic-g2-port.md) — Panologic G2 hardware port with full & ongoing feature parity (M20)
- [specs/SPEC-014-spi-flash-internal-fs.md](specs/SPEC-014-spi-flash-internal-fs.md) — 4 MB (`32 Mbit`) SPI flash internal LittleFS & `/factory` provisioning (M16)
- [specs/SPEC-015-ntp-cron-scheduler.md](specs/SPEC-015-ntp-cron-scheduler.md) — SNTPv4 NTP clock sync, cron-like task scheduler & VGA banner clock (M17)
- [specs/SPEC-016-https-tls-client.md](specs/SPEC-016-https-tls-client.md) — Hardware-accelerated HTTPS/TLS client (`tls.pmod` + `mbedTLS` + `secworks`, M18)
- [specs/SPEC-017-ota-updates.md](specs/SPEC-017-ota-updates.md) — Opt-in GitHub Releases OTA updates (M19)
