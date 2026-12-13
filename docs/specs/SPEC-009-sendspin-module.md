# SPEC-009: Sendspin Synchronized Multi-Room Player Module (M9)

- **Status**: Active (Milestone 9 Hardware & Simulation Verified — `sendspin.pmod` 49,672 B)
- **License**: `GPL-3.0-or-later` (strict clean-room C implementation; zero upstream code copied)
- **Target**: Hazard3 RV32IMC @ 25 MHz + 10/100 MII Ethernet MAC (`0x1000_5000`) + 32 MB LPDDR + I2S DMA Micro-Slip Engine
- **Protocol References**:
  - Normative specification: <https://github.com/Sendspin/spec>
  - Reference C++ implementation (behavioral reference only): <https://github.com/Sendspin/sendspin-cpp>
  - Reference CLI player (interoperability target): <https://github.com/Sendspin/sendspin-cpp-cli>
  - Automated conformance suite: <https://github.com/Sendspin/conformance>

---

## 1. Purpose & Module Packaging (`sendspin.pmod`)

Milestone 9 delivers a clean-room Sendspin client implemented as a dynamically loadable RV32IMC ELF module (`sendspin.pmod`, loaded into the `0x4010_0000` 2 MB module arena via FAT32 `/panotune/modules/sendspin.pmod` or Web UI `POST /api/modules/upload`), keeping the core SPI flash firmware under the 192 KB (`0x0C0000..0x0EFFFF`) partition budget.

Once loaded, `sendspin.pmod` registers as a PanoTune protocol handler via `pmod_loader` exports (`net_tcp_*`, `net_udp_*`, `stream_*`, `audio_dma_*`, `wm8750_*`, `spi_flash_*`, monotonic timer `REG_TIME_US_LO`).

---

## 2. Protocol & Transport Architecture (`REQ-NET-005`)

### 2.1 Zero-Configuration Discovery (mDNS) & Connection Modes
- **Client Advertising (Preferred Server-Initiated Mode)**: Advertises `_sendspin._tcp.local` (RFC 1035 compressed-pointer DNS-SD `_services._dns-sd._udp.local` PTR enumeration, `_sendspin._tcp.local` PTR, SRV pointing to `panotune.local:<port>`, TXT version/capabilities/device ID, and A record, plus periodic 30 s unsolicited re-announcements) via the bare-metal mDNS responder (`224.0.0.251:5353`), listening on a configurable TCP port (default `8927`) for inbound WebSocket connections from Sendspin servers (e.g., Music Assistant).
- **Client-Initiated Mode & Manual Connect**: Optionally connects outbound to a server host/port configured via the Web UI (`POST /api/stream/sendspin`), waiting asynchronously in `SS_PHASE_WAIT_CONN` for TCP `ESTABLISHED` before transmitting the HTTP/1.1 WebSocket Upgrade (with explicit `Host: <host>:<port>`), and reconnecting cleanly via `sendspin_open_outbound()`.

### 2.2 WebSocket Transport & Noise `KKpsk2` / Plaintext `ws://` Support
- **Framing**: Persistent RFC 6455 WebSocket upgrade (`/sendspin`) multiplexing UTF-8 JSON text control/timing messages and binary audio/artwork frames over a single TCP socket (`net_stack`), draining up to 4 queued frames per `pump_ws_rx()` poll.
- **Plaintext `ws://` & Encrypted `Noise_KKpsk2_25519_ChaChaPoly_SHA256`**:
  - When paired (`psk` + `server_pk` configured via `/api/stream/sendspin`), executes the Noise `KKpsk2` handshake immediately after HTTP Upgrade using clean-room RV32IMC C primitives (`X25519`, `ChaCha20-Poly1305` AEAD, `SHA-256` / `HKDF`).
  - When unconfigured (e.g., plaintext `ws://` Music Assistant servers), clears residual pairing keys in `parse_start_arg()` and immediately transmits `client/hello` on HTTP Upgrade (`pump_http_req()` and `pump_http_rsp()`).
  - **Pairing & Key Storage**: Stores the PanoTune unit's X25519 static keypair and paired Sendspin server public key + PSK in the `0x0F0000` 64 KB persistent config flash sector (separate record offset within sector 15, preserving the `PTCF` record at `0x0F0000` byte 0).
  - **25 MHz RV32IMC CPU Budget**:
    - X25519 handshake (`4` scalar multiplications on boot/connect): ~25–45 ms one-time handshake latency.
    - Steady-state ChaCha20-Poly1305 decrypt + Poly1305 verify (`48 kHz / 16-bit / stereo` = `192 KB/s` + small JSON/time frames): targeted `< 20%` CPU @ 25 MHz, leaving >75% headroom for real-time FLAC decoding (~63.7% @ 25 MHz).

### 2.3 Roles, Session Lifecycle & Audio Codecs
- **`player@v1` (Required)**:
  - Negotiates via `client/hello` / `server/hello`, immediately sending `client/state` and opening an 8-probe initial `client/time` convergence burst (`~25 ms` after each `server/time` reply with `200 ms` retry timeout, transitioning cleanly to `500 ms` steady-state) upon `server/hello` (interoperating cleanly with Music Assistant which omits `server/activate`), also handling `server/activate`, `stream/start`, `stream/clear`, `stream/end`, and volume/`mute`|`muted` commands mapped directly to `WM8750BL` reverse-log perceptual attenuation (`wm8750_set_volume`, `wm8750_set_mute`).
  - Uses `STREAM_STANDBY` (`"standby"`) on `stream/start`/`stream/end`/`stream/clear` and >500 ms dry speaker idle periods (distinct from active `STREAM_BUFFERING`), mapping to `LED_STATE_IDLE` and blank VGA `"Idle"` display while keeping WebSocket uploads unblocked.
  - Declares support for uncompressed **PCM** (`16/24-bit`, `44.1 / 48 / 88.2 / 96 kHz` stereo) and lossless **FLAC** (routed through PanoTune's dynamic `flac.pmod`).
- **`metadata@v1` (Optional)**: Parses track title/artist/album updates into `stream_set_title()` for live Web UI SSE telemetry and M7 VGA display.
- **`controller@v1` (Optional)**: Forwards local Pano push button (`R7`) and USB HID keyboard media keys (`HID_EV_PLAY_PAUSE`, `HID_EV_NEXT`, `HID_EV_PREV`, `HID_EV_VOL_*`) back to the Sendspin server.

---

## 3. Sub-Millisecond Clock Sync & Hardware Micro-Slip Playout

1. **Fast Burst + Continuous Offset/Drift Measurement**: Performs an initial 8-probe `client/time` burst (`~25 ms` post-reply pacing, `200 ms` retry timeout) followed by `500 ms` steady-state probes against the FPGA's free-running 1 us hardware timer (`REG_TIME_US_LO` / `REG_TIME_US_HI`).
2. **2D Kalman Time Filter**: Feeds RTT-filtered samples into a fixed-point/scaled 2D Kalman filter tracking both local-to-server clock offset (`us`) and crystal frequency skew (`ppm`).
3. **Coarse Startup Alignment (`SS_SYNC_WAIT_FIRST -> SS_SYNC_HOLD -> SS_SYNC_LOCKED`)**:
   - Holds `stream_pump()` decode/DMA start (`stream_set_start_hold(1)`) on `stream/start` until at least 3 Kalman updates (or `250 ms` fallback) AND initial lead fits inside a `<= 140 ms` pre-DMA window (with a `64 KB` free-ring safety release).
   - Applies exact residual `stream_sync_adjust(+pad / -drop)` (pre-DMA zero-frame silence padding on early chunks; leading decoded frame drop across both PCM and FLAC on late chunks) before releasing DMA start.
4. **Full Pipeline Latency Accounting, Mid-Stream Resync & Adaptive Micro-Slip (`REQ-AUD-002`)**:
   - Samples `stream_get_pipeline_frames()` BEFORE pushing each audio chunk (`LPDDR DMA / 4` + live CDC BRAM FIFO `REG_AUD_STATUS & 0x7FFu` via `audio_dma_fifo_level()` + PCM exact / FLAC EWMA input ring frames minus pending drops).
   - Triggers a bounded (`±8192` frames) mid-stream coarse `stream_sync_adjust()` on sustained `> 25 ms` phase error (`2` consecutive cadence checks).
   - Issues atomic single-frame hardware micro-slips (`REG_AUD_SLIP_CTRL`: `+1` duplicate or `-1` drop frame at sample boundary) at adaptive cadence (`10 ms` for `1–25 ms` errors, `50 ms` for `0.1–1 ms` errors) to hold multi-room playback phase error within **< 100 us** without audible pitch steps.

---

## 4. Verification & Conformance Gates

| Gate | Target | Acceptance Criteria | Status |
| :--- | :--- | :--- | :--- |
| License Audit | `make check-licenses` | Every new source/test/doc file carries `GPL-3.0-or-later`; zero upstream MIT/Apache code copied into first-party sources | PASS (100 first-party files verified) |
| Host Unit Tests | `make test-m9-unit` | SHA-256 NIST vector, RFC 8439 ChaCha20-Poly1305 AEAD vector + tamper reject, RFC 7748 X25519 + `Noise_KKpsk2` handshake/transport/bad-PSK reject, 2D Kalman `+40 ppm` drift convergence, fast 8-probe `client/time` burst & retry, `+600 ms` hold + silence pad, `-120 ms` late drop, full pipeline latency + `>25 ms` mid-stream resync, `10 ms`/`50 ms` adaptive micro-slip, `STREAM_STANDBY` lifecycle, WM8750BL reverse-log LUT (`k_vol_lut[101]`), Noise `KKpsk2` & plaintext Music Assistant sessions under ASan+LSan+UBSan | PASS |
| Full-SoC Simulation | `make test-m9-verilator` | Boot + HTTP upload `sendspin.pmod` + mDNS `_sendspin._tcp` PTR/SRV/TXT/A + WS `/sendspin` + Noise `KKpsk2` handshake + `client/hello` + `server/command` volume (`wm_delta=7`) + encrypted Type `0x04` PCM audio (`frames=419`, `rms=17743.4`) + clean unload TCP 8927 RST (`unloaded=1`) | PASS |
| Hardware Interop | Live Panologic G1 (`192.0.2.199`) | Live WebSocket `/ws/upload` + compressed-pointer `_services._dns-sd._udp.local.` & `_sendspin._tcp.local.` DNS-SD + independent Python RFC 7748/8439 Noise `KKpsk2` handshake (`4.155 s`) + 20 ms paced encrypted 48 kHz PCM (`frames=61440`, `peak_l=16000`, `underruns=0`) + live plaintext `ws://` Music Assistant `server/hello` (`SENDSPIN HELLO OK`) | PASS |
