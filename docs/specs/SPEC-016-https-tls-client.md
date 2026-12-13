# SPEC-016: Hardware-Accelerated HTTPS / TLS 1.2 & 1.3 Client (`tls.pmod`, M18)

- **Status**: Implemented & Verified (Milestone 18)
- **License**: `GPL-3.0-or-later` (first-party RTL/firmware); third-party `secworks/aes` & `secworks/chacha` (`BSD-2-Clause` in `rtl/third_party/secworks/`), `mbedTLS v3.6.3` (`Apache-2.0` isolated in `fw/third_party/mbedtls/`)
- **Target Goal**: Real-time `128 kbps` MP3 streaming over `https://` (`icecast.pmod` / playlists / Web UI URLs) and authenticated GitHub HTTPS downloads (`M19`).

---

## 1. Purpose & Requirements (`REQ-TLS-001`, `REQ-TLS-002`)

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-TLS-001` | Gateware integrates `secworks/aes` encipher-only hardware core (`aes_enc_core.v`) + clean-room GF(2^128) `ghash_core.v` (`crypto_accel.v` @ `0x1000_8000`) within the `XC3S1600E` `36 RAMB16` and LUT4 budgets (reclaiming 1 `RAMB16` from `eth_mac` TX ring `2 -> 1` slot while keeping 16 KB I$, 8 KB D$, 4 KB Audio CDC FIFO, 16 KB Scratchpad, and 2 RAMB16 VGA controller intact) and closes static timing at 25 MHz. | M18 |
| `REQ-TLS-002` | **Loadable `tls.pmod` (`mbedTLS v3.6.3` Apache-2.0)** provides TLS 1.2 / 1.3 client transport (`pmod_tls_ops_t` + `https_client.c`) with hardware AES-CTR + GHASH offload, X.509 hostname SNI & UTC certificate verification (`M17` NTP clock) against trusted root CA bundles loaded from `/ssl` (USB primary or 4 MB internal LittleFS), sustaining `>= 128 kbps` MP3 playback over HTTPS and HTTPS GitHub blob downloads. | M18 |

---

## 2. Implemented Architecture & Verified Metrics

- **FPGA Gateware (`XC3S1600E-5FGG320C`)**:
  - `eth_mac.v` TX ring reduced from `2 -> 1 RAMB16` (`make test-m5a-mac` PASS).
  - `rtl/crypto/{aes_enc_core.v, ghash_core.v, crypto_accel.v}` mapped at `0x1000_8000` (`CRYPTO_CAP_AES | CRYPTO_CAP_GHASH = 0x3`, `REG_SYS_STATUS` bit `SYS_STAT_CRYPTO_PRESENT`); optional `ENABLE_AES_DEC=0, ENABLE_CHACHA=0` saves LUT budget while keeping SW ChaCha20-Poly1305 fallback in `tls_hw_alt.c`.
  - ISE 14.7 Place & Route: `10,252` FFs (`34%`), `22,790` total LUT4s (`77%`), `14,750/14,752` occupied slices (`99%`), `35/36 RAMB16` (`97%`), `7/36 MULT18X18SIO` (`19%`), **0 timing errors (`Score: 0`, `29.095 MHz` Fmax @ 25 MHz target)**.
- **Loadable Module & Core Image Sizes**:
  - `build/tls.pmod`: `324,000 B` (`< 512 KB`, 0 disallowed undefined symbols — only `memcpy`/`memset`/`memmove`/`memcmp`).
  - `build/net_app.ptfw`: `185,327 B` (`<= 196,608 B` SPI slot limit), adding `https_client.c`, `/api/tls*`, `https://` support in `playlist.c`, `icecast.pmod`, and `webui/index.html`, plus `2 MB` `TLS_SCRATCH` (`0x4110_0000`) + `512 KB` `SSL_CA_STAGE` (`0x4130_0000`).
- **Verification Results**:
  - `make check-licenses`: `155` first-party source files verified `GPL-3.0-or-later`.
  - `make test-m18-rtl` (Icarus Verilog): HW AES-128/256 ECB/CTR & GF(2^128) GHASH KATs against NIST/GCM vectors PASS.
  - `make test-host-san` (`test_m18_unit` under ASan+LSan+UBSan): TLS 1.2 AES-GCM, TLS 1.3 AES-GCM & ChaCha20-Poly1305, untrusted CA reject, wrong SNI reject, expired cert UTC gating, and HTTPS `.pls`/`.m3u`/playlist URI parsing PASS.
  - `make test-m18-verilator`: Full USB/Ethernet SoC booted `tls.pmod` + `icecast.pmod` + `mp3.pmod`, `POST /api/tls/fetch` CRC32 match over TLS 1.3 `TLS_AES_128_GCM_SHA256`, `https://radio.panotune.test/stream.mp3` `128 kbps` MP3 playback (`dns=1 tls=1 fetch=1 stream=1 tls_conns=2 frames=5563 rms=(8381.5,8613.2) MP3 CPU=72.5% underruns=0`) PASS.
  - Live 4 MB G1 hardware (`Macronix MX25L32`): `hw_caps=3` (`hw_aes=true, hw_ghash=true`), `39` root CAs loaded from `/ssl/ca-bundle.pem`, NTP UTC synced, TLS 1.3 fetches to `https://ice1.somafm.com/` (`TLS1-3-AES-256-GCM-SHA384`), `https://raw.githubusercontent.com/torvalds/linux/master/README` (`6,034 B`, `8.7 s`), and `https://github.com/robots.txt` (`30,190 B`, `14.0 s`) PASS, and sustained `128 kbps` HTTPS MP3 playback (`https://ice1.somafm.com/groovesalad-128-mp3`, `2,476,800` frames / `1,156,075 B`, `underruns=0`, `cpu_audio=69%`, `cpu_pct=77%`) PASS.
  - **M19 OTA Design Note**: `api.github.com` enforces a strict 10.0 s TLS handshake idle timeout while verifying its 3-cert P-256 + P-384 chain at 25 MHz (~12 s); M19 OTA should serve release manifests via `github.com`/`raw.githubusercontent.com` (verified 8.7–14.0 s) or pin Sectigo intermediate E36 directly to avoid depth-2 P-384 software scalar verification.
