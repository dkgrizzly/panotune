# SPEC-009: Sendspin Synchronized Multi-Room Player Module (M9)

- **Status**: Active (Milestone 9 Hardware & Simulation Verified — `sendspin.pmod` 56,476 B)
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
  - Negotiates via `client/hello` (`"buffer_capacity":196608`, `supported_formats` PCM & FLAC) / `server/hello`, completes its initial valid 8-probe `client/time` burst (`kalman.count >= 1`) before sending `client/state` (`"available":true`, `output_delay_ms`, `required_lead_time_ms: 80`, `min_buffer_ms: 50`, `supported_commands: ["volume","mute","set_output_delay"]`), and handles `server/activate`, `stream/start`, `stream/clear`, `stream/end`, `volume`, `mute`|`muted` (`WM8750BL`/`BG` reverse-log perceptual attenuation), and `set_output_delay` (`0..5000 ms`).
  - Uses `STREAM_STANDBY` (`"standby"`) on `stream/start`/`stream/end`/`stream/clear` and >500 ms dry speaker idle periods (distinct from active `STREAM_BUFFERING`), mapping to `LED_STATE_IDLE` and blank VGA `"Idle"` display while keeping non-audio WebSocket JSON/control frames unblocked regardless of audio ring fullness.
  - Declares support for uncompressed **PCM** (`16/24-bit`, `44.1 / 48 / 88.2 / 96 kHz` stereo) and lossless **FLAC** (routed through PanoTune's dynamic `flac.pmod`).
- **`metadata@v1` (Optional)**: Parses track title/artist/album updates into `stream_set_title()` for live Web UI SSE telemetry and M7 VGA display.
- **`controller@v1` (Optional)**: Forwards local Pano push button (`R7`) and USB HID keyboard media keys (`HID_EV_PLAY_PAUSE`, `HID_EV_NEXT`, `HID_EV_PREV`, `HID_EV_VOL_*`) back to the Sendspin server.

---

## 3. Sub-Millisecond Clock Sync & Hardware Micro-Slip Playout

1. **Valid-Burst Clock Sync (Sendspin Spec §9)**: Executes back-to-back 8-probe `client/time` bursts (`200 ms` per-probe timeout drops partial bursts; `1000 ms` initial burst cadence -> `5000 ms` steady-state), selecting only the lowest-`max_error` sample per valid 8-probe burst against the hardware 1 us timer (`REG_TIME_US_LO`/`HI`).
2. **High-Precision 2D Kalman Time Filter (`ppb` + `use_drift` Gate)**: Feeds valid burst samples into a freestanding 128-bit integer `ss_muldiv_s64()` 2D Kalman filter (`offset_us`, `drift_ppb`, `process_std_dev = 0`, `drift_process_std_dev = 1e-11`, `min_samples = 100` adaptive forgetting, and `drift^2 > 4 * P_dd` significance gate).
3. **Pre-Locked Startup & Exact Hold Release (`SS_SYNC_WAIT_FIRST -> SS_SYNC_HOLD -> SS_SYNC_LOCKED`)**:
   - Calls `stream_prepare_audio()` (pre-locking G1 external `ICS307M` / G2 `BUFGMUX` and `WM8750` rate via 100 kHz I2C) during `stream/start` before holding, eliminating G1-vs-G2 PLL startup asymmetry.
   - Drops completely past startup PCM chunks (`target_loc + dur <= now`), holds inside `<= 140 ms` pre-DMA window (`16 KB` ring-full guard), applies exact un-clamped `stream_sync_adjust(+pad / -drop)` (overflow padding queued into `g_sync_pad_frames`), pre-fills DMA to `>= 8192 B` before starting I2S DMA so the 1024-frame CDC FIFO never underruns at t=0, and preserves `g_dma_queued` across wraparound.
4. **Post-Decode Sync Anchor, Hardware Pipeline Latency & Poll-Driven Micro-Slip (Spec §14, `REQ-AUD-002`)**:
   - Tags each pushed chunk's byte position (`stream_tag_timestamp()`, 128-entry ring) and latches exact post-decode playout time (`stream_get_sync_anchor()`: live `LPDDR DMA / 4` + CDC BRAM FIFO `REG_AUD_STATUS & 0x7FFu` + `STREAM_HW_PIPE_FRAMES = 20` DAC/I2S pipeline frames) across both PCM and FLAC without compressed input-ring estimation error.
   - Issues one-shot `stream_sync_adjust()` resyncs (`±48000` frames) for sustained `> 40 ms` errors and proportional poll-driven `REG_AUD_SLIP_CTRL` (`±1` frame) micro-slips (`6 / 15 / 50 / 150 ms` cadence strictly inside the `±0.5%` 150 ms speed limit, `±100 us` dead band) to lock multi-room playback phase error within `< ±200 us` (verified live: G2 `-85..-98 us`, G1 `+120..+152 us`, `GET /api/diag/sync`).

---

## 4. Verification & Conformance Gates

| Gate | Target | Acceptance Criteria | Status |
| :--- | :--- | :--- | :--- |
| License Audit | `make check-licenses` | Every new source/test/doc file carries `GPL-3.0-or-later`; zero upstream MIT/Apache code copied into first-party sources | PASS (100 first-party files verified) |
| Host Unit Tests | `make test-m9-unit` | SHA-256 NIST vector, RFC 8439 ChaCha20-Poly1305 AEAD vector + tamper reject, RFC 7748 X25519 + `Noise_KKpsk2` handshake/transport/bad-PSK reject, Spec §9 `+40 ppm`/`+64 ppm` 2D Kalman convergence, valid 8-probe `client/time` burst & 200 ms timeout drop, `buffer_capacity: 196608`, non-blocking JSON control under full input ring, past-chunk drop, `+600 ms` hold + pad, `-120 ms` late drop, poll-driven proportional micro-slip (`6/15/50/150 ms`), `>40 ms` one-shot resync, `set_output_delay`, `STREAM_STANDBY`, `k_vol_lut[101]`, Noise `KKpsk2` & plaintext Music Assistant sessions under ASan+LSan+UBSan | PASS |
| Full-SoC Simulation | `make test-m9-verilator` | Boot + HTTP upload `sendspin.pmod` + mDNS `_sendspin._tcp` PTR/SRV/TXT/A + WS `/sendspin` + Noise `KKpsk2` handshake + `client/hello` + `server/command` volume (`wm_delta=7`) + encrypted Type `0x04` PCM audio (`frames=419`, `rms=17743.4`) + clean unload TCP 8927 RST (`unloaded=1`) | PASS |
| Hardware Interop | Live Panologic G1 + G2 (`192.0.2.199` / `192.0.2.94`) | Live WebSocket `/ws/upload` + compressed-pointer DNS-SD + independent Python Noise `KKpsk2` + live Music Assistant multi-room PCM group across G1 + G2 (`SENDSPIN HELLO OK`, `underruns=0`, `resyncs=0`, G2 `phase_err_us=-85..-98 us` & G1 `phase_err_us=+120..+152 us` over 25 s via `/api/diag/sync`) + live JPEG/PNG artwork decodes PASS | PASS |
