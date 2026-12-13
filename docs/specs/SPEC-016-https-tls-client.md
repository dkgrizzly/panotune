# SPEC-016: Hardware-Accelerated HTTPS / TLS 1.2 & 1.3 Client (`tls.pmod`, M18)

- **Status**: Planned (Milestone 18)
- **License**: `GPL-3.0-or-later` (`mbedTLS`: `Apache-2.0` isolated in `fw/third_party/mbedtls/`; `secworks` crypto HDL under `rtl/third_party/secworks/`)
- **Target Goal**: Real-time `128 kbps` MP3 streaming over `https://` (`icecast.pmod` / playlists / Web UI URLs) and authenticated GitHub Releases HTTPS downloads (`M19`).

---

## 1. Purpose & Requirements (`REQ-TLS-001`, `REQ-TLS-002`)

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-TLS-001` | Gateware MUST integrate clean `secworks` hardware AES-128-GCM and/or ChaCha20-Poly1305 acceleration within the `XC3S1600E` `36 RAMB16` and LUT4 budgets (reclaiming 1–2 `RAMB16` from `eth_mac` TX ring or non-critical buffers while keeping I$/D$, audio DMA FIFO, and codec scratchpad intact) and close static timing at 25 MHz. | M18 |
| `REQ-TLS-002` | **Loadable `tls.pmod` (`mbedTLS` Apache-2.0)** MUST provide TLS 1.2 / 1.3 client transport (`net_tls_*` export hooks) with hardware symmetric offload, X.509 hostname & UTC certificate verification (`M17` NTP clock) against trusted root CA bundles loaded from `/ssl` (USB primary or 4 MB internal LittleFS), sustaining `>= 128 kbps` MP3 playback over HTTPS at `< 75%` CPU and HTTPS GitHub blob downloads. | M18 |

---

## 2. Resource & Architecture Plan

- **Module Packaging (`tls.pmod`)**:
  - Packaging `mbedTLS` (TLS 1.2 + TLS 1.3, ECDHE-ECDSA/RSA, AES-128-GCM, ChaCha20-Poly1305) as a loadable `*.pmod` keeps base `net_app.ptfw` comfortably under the `192 KB` SPI slot even alongside `LittleFS` (`M16`) and NTP/cron (`M17`).
- **BRAM Claw-Back & FPGA Budget**:
  - Evaluate trimming `eth_mac` TX ring (`2 -> 1` TX BRAM slot, freeing `1 RAMB16`) or shared staging while preserving `16 KB` I$, `8 KB` D$, `4 KB` Audio CDC FIFO, `16 KB` Scratchpad, and `2 RAMB16` VGA controller.
- **Root CA Trust Store (`/ssl`)**:
  - Reads `.pem` / `.crt` root CA bundles from `/ssl` on USB FAT32 (or internal SPI LittleFS when USB is absent, populated via `/factory` `Copy from USB`).
