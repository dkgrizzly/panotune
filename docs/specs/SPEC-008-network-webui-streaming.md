# SPEC-008: PanoTune Networking Stack, Gzipped Web UI, REST/SSE API & Streaming (M5b)

- **Status**: Active (Milestone 5b)
- **License**: `GPL-3.0-or-later` (100% clean-room C, HTML/CSS/JS, and Python)
- **Target**: Hazard3 RV32IMC @ 25 MHz + 10/100 MII Ethernet MAC (`0x1000_5000`) + 32 MB LPDDR + `M25P80`

---

## 1. Architecture Overview

Milestone 5b adds a clean-room bare-metal TCP/IP stack (`fw/net/net_stack.c`), a single-page gzip-compressed Web UI (`webui/index.html`) served over a REST/SSE HTTP server (`fw/net/http_server.c`), a sector-locked `M25P80` `PTCF` factory configuration writer (`fw/drivers/spi_flash.c`), Web UI `.pmod` ELF upload (`fw/kernel/pmod_loader.c`), and two loadable protocol modules — **HTTP/Icecast** (`fw/modules/icecast_pmod.c` -> `icecast.pmod`) and **SlimProto/Squeezelite** (`fw/modules/slimproto_pmod.c` -> `slimproto.pmod`) — both feeding a shared LPDDR-backed codec/DMA pipeline (`fw/net/stream_engine.c`, with shared HTTP chunked decoding via `fw/net/http_chunk.h`). Host unit tests (`make test-host-san`) validate codecs, TCP window updates, HTTP chunking, FAT32, and all `.pmod` plugins under AddressSanitizer, LeakSanitizer, and UndefinedBehaviorSanitizer.

---

## 2. Clean-Room Bare-Metal TCP/IP Stack (`net_stack`)

- **L2/L3**: Ethernet II, 16-entry ARP cache with automatic request/reply & gateway routing, IPv4 (checksummed TX/RX), ICMP Echo Reply.
- **UDP**:
  - **DHCP** client (`DISCOVER`/`OFFER`/`REQUEST`/`ACK`) with **APIPA (`169.254.x.x`)** fallback and zero-delay reuse of `boot_info_t` static/DHCP leases when netbooted.
  - **DNS** A-record resolver (dotted-quad fast path + UDP/53 query to gateway/DNS).
  - **mDNS Responder (`224.0.0.251:5353`)**: responds to A/ANY queries for `panotune.local` (`TTL=120`, example: `192.0.2.199`), RFC 1035 compressed-pointer (`0xC0 xx`) multi-question queries, `_services._dns-sd._udp.local.` DNS-SD enumeration, active module service PTR/SRV/TXT/A records (e.g., `_sendspin._tcp.local.`), and 30 s periodic unsolicited service re-announcements.
  - **Custom UDP bindings**: retains PanoTune UDP/5054 console alongside TCP services.
- **RFC 793 TCP (`NET_MAX_TCP_SOCKS = 10`)**:
  - Each socket has LPDDR-backed RX (`32 KB`) and TX (`16 KB`) rings at `0x4030_0000..0x4037_7FFF` (`480 KB` total).
  - Supports passive listen, active connect, 12-byte pseudo-header checksum, MSS `1460`, anti-burst advertised RX window capped at `TCP_MAX_ADV_WND = 2 * TCP_MSS` (`2,920 B`) matching the 4-slot hardware Ethernet MAC RX ring, proactive Window Update ACKs in `net_tcp_recv()` whenever freed RX space opens by `>= TCP_MSS`, reentrancy-safe `net_poll_rx()` cooperative draining, `250 ms` backoff retransmission, and FIN/RST/TIME_WAIT lifecycle.

---

## 3. LPDDR Memory Partitioning (`net_app`)

| Address Range (Cached) | Uncached Alias | Size | Usage |
| :--- | :--- | ---: | :--- |
| `0x4000_0000 – 0x400F_FFFF` | — | 1 MB | `net_app` `.text`/`.rodata`/`.data`/`.bss` & main downward stack (`__stack_top = 0x4010_0000`, `>650 KB` free above `__bss_end`) |
| `0x4010_0000 – 0x402F_FFFF` | — | 2 MB | Runtime `*.pmod` arena (`pmod_loader.c`) |
| `0x4030_0000 – 0x4037_7FFF` | — | 480 KB | TCP RX/TX socket rings (10 × 48 KB) |
| `0x4038_0000 – 0x403B_FFFF` | — | 256 KB | HTTP POST `.pmod` upload staging buffer |
| `0x4040_0000 – 0x4043_FFFF` | — | 256 KB | Power-of-2 compressed streaming audio ring (`stream_engine`) |
| `0x4044_0000 – 0x4044_7FFF` | — | 32 KB | Streaming ring wrap-tail mirror zone (`stream_engine` linear decoder view across ring wrap) |
| `0x4048_0000 – 0x40C7_FFFF` | — | 8 MB | Dynamic codec scratchpad & decoded sample/state arena (`codec_scratch`) |
| `0x40C8_0000 – 0x40E7_FFFF` | — | 2 MB | Dedicated artwork partition (`ART_OUT_ADDR` 128 KB full-color master RGB565 + `ART_STAGE_ADDR` 256 KB compressed image staging + `ART_WORK_ADDR` 1.625 MB decoder arena) |
| `0x40F8_0000 – 0x40F8_7FFF` | `0x60F8_0000` | 32 KB | Optional VGA `80×30` 4096-color double-buffered text framebuffer (`vga_console`) |
| `0x40FA_0000 – 0x40FB_FFFF` | `0x60FA_0000` | 128 KB | Optional VGA `256×256` / `128×128` 2×2 RGB565 album art sprite buffer (`vga_console`) |
| `0x4100_0000 – 0x4100_FFFF` | `0x6100_0000` | 64 KB | Audio I2S DMA circular PCM buffer (`AUD_DMA`) |
| `0x41FF_C000 – 0x41FF_FFFF` | `0x61FF_C000` | 16 KB | Boot/netboot scratch & `boot_info_t` |

Zero-wait scratchpad (`0x3000_0000`, 16 KB) is owned exclusively by the active codec plugin: `mp3.pmod` places its hot scratch tables (`0x3000_0000..0x3000_39CC`, `14,796 B` including `gr[2][2]`) plus a temporary `0x3000_4000` inner-loop stack trampoline inside `mp3_decode_frame()` (`72.7%` Verilator / `72.0%` live G1), `opus.pmod` uses the full 16 KB BRAM for its fixed-point `libopus` `PSEUDOSTACK` (`codec_scratch`-free low-latency `ALLOC_STACK`) paired with a `0x3000_4000` decode stack trampoline (`71.1%` Verilator / `72.6%` live G1), and `vorbis.pmod` places Tremor `work[0..1]` and `mdctright[0..1]` (`0x3000_0000..0x3000_2FFF`, `12 KB`) alongside the `0x3000_4000` decode stack trampoline (`62.9%` Verilator / `63.1%` live G1), keeping main firmware stack in cached LPDDR.

---

## 4. `PTCF` SPI Flash Writer (`0x0F0000`, `REQ-NET-002`)

- `spi_flash.c` restricts erase/program operations strictly to `PTCF_FLASH_OFFSET` (`0x0F0000`, final 64 KB sector of `M25P80`) so FPGA bitstream (`0x000000..0x0BFFFF`) and firmware (`0x0C0000..0x0EFFFF`) sectors are write-protected by design.
- Validates non-zero unicast MAC (`!(mac[0] & 1)`), populates `magic = 0x46435450`, `version = 1`, computes IEEE CRC-32, issues `WREN (0x06)` -> `SE (0xD8)` -> poll `RDSR (0x05)` WIP -> `WREN` -> `PP (0x02)` -> poll WIP -> read-back verify. Supports `?dry_run=1` for read-only verification on live hardware.

---

## 5. Gzipped Web UI & REST / SSE API (`TCP/80`)

| Method & Path | Response / Effect |
| :--- | :--- |
| `GET /` | Gzip-compressed Web UI Player page (`Content-Encoding: gzip`, `text/html; charset=utf-8`): yellow `#ffd24c` SVG eighth-note header logo & inline SVG favicon; 3-column desktop grid (`max-width: 960px`, collapsing directly `< 900px` to 1 column in order `Album Art → Now Playing → Audio & EQ → Icecast`) with live **Album Art** `<canvas>` in Col 1 (synced via `art_rev` + `GET /api/vga/art`, `"Album Art"` fallback or scrolling album heading), scrolling **Now Playing** above dedicated **Icecast** card in Col 2 (Icecast hidden unless `icecast` is loaded), and **Audio & EQ** in Col 3 |
| `GET /configuration` | Gzip-compressed Web UI **General Configuration** page (linked in header `<nav>`): **Device Name** card (`"device name"` rich speaker-protocol discovery name + `"hostname"` `<hostname>.local` mDNS hostname, auto-defaulting blank to `"PanoTune"` / lowercased alphanumeric stripped hostname) stacked above dynamic 1-col Speaker Protocol card (`Sendspin`/`SlimProto`/`Snapcast`/`RTP / UDP`/`MPD`, hidden if none loaded) and **VGA Display** card (Mode dropdown `Auto`/`Force On`/`Sleep`, VU Mode/Style/Theme, and UI Theme `PanoTune Default`/`Cable Music`/`Green Phosphor`/`Gas Plasma`) in Col 1, alongside 2-col **Runtime Modules** in Cols 2–3 (`.pmod` hidden, grouped & sorted alphabetically by `Speaker` / `Stream` / `Codec` / `Artwork` [`.bdg-art` purple badge] / `Other` with right-aligned badges, Android/iOS Enable/Disable toggles, uniform-width `Load`/`Unload` buttons); `< 900px` 1-col order `Device Name → Speaker Protocol → VGA Display → Runtime Modules` |
| `GET /files` | Gzip-compressed Web UI USB Files page (linked in UI header): 1-col **Now Playing** on left (top-aligned at row 1) alongside 2-col **USB Library** defaulting to auto-created `/media` on right (always showing extensions, soft `Up` to `/`, queued multi-file `/ws/upload`, track playback; `< 900px` 1-col order `Now Playing → USB Library`) |
| `GET /diag` | Gzip-compressed Web UI Diagnostics page (unlisted URL): Live stereo VU meters (`peak_l`, `peak_r`), decoded `Frames`, `Underruns`, and `RX Drops` |
| `GET /lightshow` | Gzip-compressed Web UI Lightshow page (linked in header `<nav>`): Map 6 system states (`idle`, `buffering`, `playing`, `paused`, `error`, `net_down`) across 10 RGB presets (`off`, `solid`, `breathe_slow`, `breathe_fast`, `plasma_slow`, `plasma_fast`, `candle`, `blink_slow`, `blink_fast`, `vu_pulse`), including fixed-point constant-luminosity Slow/Fast Plasma blend, warm-lick Flickering Candle, per-state speed override (`1..255`), live editing, 6s preview, and `PTCF`+`PTX2` SPI save |
| `GET /factory` | Gzip-compressed Web UI Factory Config page (unlisted URL): SPI Flash `PTCF` MAC/static-IP editor & Reboot |
| `GET /api/status` | JSON telemetry: IP, MAC, state, protocol, codec, rate, title, `artist`, `album`, url (`Source:`), vol, mute, bass, treble, `route` (default `"auto"`), `route_active` (`"hp"`\|`"spk"`\|`"both"`), `hp_detected` (`true` when `RINPUT3` ADC sense exceeds threshold), `mono` (`true` when `force_mono` or internal speaker is active), `force_mono`, 100 ms sampled & cleared VU peaks (`peak_l`, `peak_r`, `peak_bass_*`, `peak_treb_*`), underruns, `rx_drops`, bytes, frames, `art_rev` (VGA/Web UI artwork revision counter), `device_name`, `hostname` |
| `GET /api/device` | JSON `PTCF` `PTX3` device identity (`name`, `hostname`, `effective_name`, `effective_hostname`) |
| `POST /api/device` | JSON `{"name":"...","hostname":"..."}` — updates live mDNS identity (`net_mdns_set_identity()`) & speaker protocol `device_get_name`/`device_get_hostname` immediately and persists `180 B` `PTCF`+`PTX2`+`PTX3` to SPI flash |
| `GET /api/events` | Server-Sent Events (`text/event-stream`), pushing status JSON on connect & every ~200 ms (capped at 2 concurrent SSE streams; oldest closes on overflow) |
| `POST /api/transport` | JSON `{"action":"play"|"pause"|"stop"}` |
| `POST /api/audio` | JSON fields `volume` (`0..100`), `mute` (`0\|1`), `bass` (`-6..+6`), `treble` (`-6..+6`), `route` (`auto`\|`both`\|`hp`\|`spk`; defaults to `auto` using `RINPUT3` ADC headphone sense with `ROUT2INV=1` BTL internal speaker; selecting internal speaker manually or via `auto` activates speaker mono downmix + `PMOD_CODEC_F_MONO_OPT` fast-paths for `MP3 46.8%`, `Vorbis 47.0%`, `Opus 73.0%` live G1), `force_mono` (`0\|1`) |
| `GET /api/lightshow` | Returns hardware PWM capability (`hw_pwm`) and per-state LED preset/RGB/scale/speed/brightness configuration |
| `POST /api/lightshow` | Updates live state mapping (`preset`, `color`, `scale`, `speed`, `bright`), triggers 6s preset preview (`preview`), resets defaults (`reset`), or saves backwards-compatible `PTCF`+`PTX2` (`92 B`) config to SPI flash (`save`) |
| `GET /api/usb/files` | JSON directory listing (`?path=/...&rescan=1`) with `mounted`, `devs`, `blocks`, `vendor`, `entries`, and `files` |
| `POST /api/usb/play` | Start playback of selected FAT32 path or `builtin` clip |
| `POST /api/usb/delete` | Recursively delete the specified FAT32 file or folder (`{"path":"/..."};` blocks root `/`) |
| `POST /api/stream/http` | JSON `{"url":"http://..."}` — start HTTP/Icecast/M3U/PLS stream (requires `icecast.pmod`; returns `400 proto_not_loaded` if unloaded) |
| `POST /api/stream/slim` | JSON `{"host":"192.0.2.1","port":3483}` — connect to Lyrion Music Server (SlimProto; requires `slimproto.pmod`; returns `400 proto_not_loaded` if unloaded) |
| `POST /api/stream/sendspin` | JSON `{"host":"","port":8927,"psk":"<64hex>","server_pk":"<64hex>"}` — configure Sendspin Noise `KKpsk2` pairing / listen (`host=""`) or outbound WebSocket connect (`sendspin.pmod`; `#p-sendspin` on `/network`) |
| `GET /api/modules` | JSON loaded `*.pmod` slots, active protocol hooks, dynamic `"codecs"` (`name`, `exts`, `fourccs`), aggregate `"exts"` (drives dynamic Web UI `/files` filtering & `mpd.pmod` `decoders`), override counts, `usb_mounted`, and unified `"items"` (`name`, `loaded`, `enabled`, `on_usb`, `speaker_proto`, `kind` [`speaker`/`stream`/`codec`/`artwork`/`other`, assigning `artwork` to any module registering `pmod_image_ops_t`], `size`) |
| `POST /api/modules/upload?name=...` | Raw binary `.pmod` ELF image up to 256 KB; verifies header/CRC, relocates into `0x4010_0000` arena, calls `pmod_init`, enforces single speaker protocol, and persists to USB `/pmods/` |
| `POST /api/modules/enable` | JSON `{"name":"...","enable":0\|1\|true\|false}` — moves `<name>.pmod` between `/pmods/` and `/pmods-disabled/`, loading/unloading it and disabling any competing active speaker protocol |
| `POST /api/modules/load` | JSON `{"name":"..."}` — temporarily loads `<name>.pmod` from `/pmods` or `/pmods-disabled` (unloading any competing active speaker protocol without moving it out of `/pmods`) |
| `GET /ws/upload` | RFC 6455 WebSocket paced stop-and-wait file upload (`kind`: `"usb"` FAT32 or `"pmod"`) with server `ack` progress & audio-priority scheduling |
| `POST /api/modules/unload` | JSON `{"name":"..."}` — temporarily unloads module from RAM without moving files between `/pmods` and `/pmods-disabled` |
| `GET /api/vga` | JSON VGA status: `enabled`, `ddc`, `mode` (`auto`/`on`/`off`/`bars`), `overrun`, `sprite`, `spr_2x`, `frames`, `art_rev`, `pal256`, `ui_theme` (`default`/`cable_music`/`green_phosphor`/`gas_plasma`), `vu_mode`, `vu_style`, `vu_theme`, `vu_hue` |
| `POST /api/vga` | JSON `mode`, `spr_2x`, `vu_mode`, `vu_style`, `vu_theme`, `vu_hue`, `ui_theme` (`default`/`cable_music`/`green_phosphor`/`gas_plasma`), `save` — monochrome themes (`green_phosphor`, `gas_plasma`) tint the VGA sprite buffer via a 256-entry RGB565 LUT (and hue-rotate when `"VGA Theme follows LED Color"` is enabled) while keeping Web UI `GET /api/vga/art` full-color |
| `GET /api/vga/art` | Raw `application/octet-stream` full-color master RGB565 pixel buffer readback (`32,768 B` for `128×128` 2×2 scaled or `131,072 B` for native `256×256` from `VGA_ART_MASTER_ADDR`), streamed non-blocking across 4 KB `HCONN_SEND_RAW` HTTP chunks without starving audio DMA (`Cache-Control: no-store`) |
| `POST /api/vga/art` | Raw RGB565 album art sprite upload (`32,768 B` for `128×128` 2×2 scaled, `131,072 B` for native `256×256`, or `0 B` empty body to restore procedural PanoTune artwork with tapered eighth-note tail); increments `art_rev` |
| `GET /api/config` | Current `PTCF` MAC/flags/static IP/mask/gw, valid CRC status, and SPI flash `res`/`rdid`/`rdsr` |
| `POST /api/config/factory` | JSON `{"mac":"00:1C:02:BE:EF:99","flags":0,"ip":"...","mask":"...","gw":"..."}` (supports `?dry_run=1`, preserves `PTX2` extended LED config across `PTCF` V1+V2 saves and legacy V1-only flash sectors on load) |
| `GET /api/flash/info` | SPI flash telemetry (`proto="panotune-flash-v1"`, `rdid`, `rdsr`, `mac`, and slot bounds for `gateware` `0x000000`, `app` `0x0C0000`, `config` `0x0F0000`) |
| `GET /api/flash/read?off=<n>&len=<m>` | Non-destructive raw `application/octet-stream` read of `len` bytes (`1..4096`) at SPI flash byte offset `off` (returns HTTP `404` on flashless units with `rdid=0`/`0xFFFFFF`), used by `tools/panoflash.py backup` and `flash --backup` (which also support factory Panologic TNP/EP0 `:8321` SPI readback prior to replacing factory firmware) |
| `POST /api/flash/begin` | JSON `{"slot":"gateware"|"app","size":N,"crc32":"XXXXXXXX"}` — stops active audio streams, validates slot bounds, and opens staged SPI upgrade in `CODEC_SCRATCH_ADDR` (`chunk_max=65536`), setting `g_fl_active` (30s inactivity timeout) to quiesce audio decode, protocol polling, USB streaming, uploads, and artwork decoding while preserving HTTP/network control |
| `POST /api/flash/chunk?off=<n>` | Raw `application/octet-stream` chunk (`<= 65536 B`) written to staged image while `g_fl_active` and stream state is `idle` (refreshes the 30s inactivity watchdog) |
| `POST /api/flash/commit` | JSON `{"slot":"gateware"|"app","size":N,"crc32":"XXXXXXXX"}` — verifies full staged CRC32 and writes + readback-verifies SPI flash (`spi_flash_write_image()`, hard-locked against `0x0F0000` `PTCF`) via `tools/panoflash.py` |
| `POST /api/system/reboot` | Schedule clean SoC soft reset (`REG_SOFT_RESET`) after HTTP response completes |

Socket lifecycle protections: `net_stack.c` bounds `TCP_FIN_WAIT_2` sockets with a 2 s `tw_deadline_ms` expiry and reclaims them alongside `TCP_TIME_WAIT`, retries DHCP in the background while operating on deterministic APIPA (`169.254.x.y`), derives monotonic 32-bit `net_now_ms()` milliseconds from the hardware-latched 64-bit `REG_TIME_US_LO`/`REG_TIME_US_HI` timer (preventing 71.58-minute rollover stalls in TCP timers, VU polling, and 10 Hz VGA refreshes), while `http_server.c` times out idle `HCONN_RECV_HDR` connections after 5 s and caps concurrent SSE connections at 2.

---

## 6. Streaming Protocols (`REQ-NET-003`) & Codec Engine (`stream_engine`)

  - `/api/status` reports active codecs (`wav/pcm` built-in plus loaded `*.pmod` codec names such as `maxmod`, `FLAC`, `MP3`, `Opus`, `Vorbis`), and `/api/modules` exposes dynamic `"codecs"` (`name`, `exts`, `fourccs`) and `"exts"` for Web UI `/files` filtering and protocol capability negotiation (`slimproto.pmod`, `sendspin.pmod`, `mpd.pmod` query `codec_has()` / `codec_list_exts()`).
- **Shared `stream_engine` Pipeline (`fw/net/stream_engine.c`)**:
  - Uses a 256 KB power-of-2 ring (`g_in_head`, `g_in_len` at `0x4040_0000`, zero `memmove` compaction) with a 32 KB wrap-tail mirror at `0x4044_0000..0x4044_7FFF` so dynamic codecs receive contiguous input across wraps; `stream_pump()` runs at strict highest priority until the 64 KB DMA ring is full or input is exhausted (yielding to `net_poll_rx()` between blocks); writes dynamic codec blocks directly into uncached `0x6100_0000` LPDDR DMA memory when contiguous space permits; and all hot copy/checksum/unmask paths (`net_stack`, `stream_engine`, `sendspin.pmod`, `slimproto.pmod`, `http_server` WS RX) use O(1) power-of-2 rings and 32-bit aligned write-through `sw` stores.
  - Album artwork decoding (`jpeg.pmod`, `png.pmod`) uses cooperative incremental `pmod_image_ops_t` (`decode_begin`/`decode_step` — 1 MCU row or 4 PNG scanlines per step), deduplicated via CRC32 (`art_crc32()`) so unchanged artwork consumes ~0 CPU, and scheduled in `art_service_pump()` at lowest background priority with a `>= 2×` post-step cooldown (`15–100 ms`) during active playback.
  - Routes lossless FLAC through loadable **`flac.pmod`** (`fw/modules/flac_pmod.c`, `13,004 B`, `exts="flac,flc,fla"`, `fourccs="fLaC,flac,flc"`, `codec_scratch`-backed `flac_dec_t` + streaming `PICTURE`/ID3v2 metadata skip), MPEG Layer III through loadable **`mp3.pmod`** (`fw/modules/mp3_pmod.c`, `31,680 B`, `exts="mp3,mp2,mpeg"`, `fourccs="mp3,mpeg,mp3 "`, direct `0x3000_0000` scratchpad binding + streaming ID3v2 skip + fast Q23/Q31 symmetric IMDCT-12), Ogg Opus through loadable **`opus.pmod`** (`fw/modules/opus_pmod.c` + BSD-3-Clause `libopus v1.4` fixed-point CELT/SILK decoder in `fw/third_party/opus/`, `129,072 B`, `exts="opus"`, `fourccs="OpusHead,opus,Opus"`, `codec_scratch` arenas + `0x3000_0000` BRAM pseudostack/stack trampoline, streaming skip of arbitrarily large `OpusTags` packets e.g. 300 KB embedded cover art, `71.1%` Verilator / `72.6%` live G1 CPU with zero base-firmware recompile), and Ogg Vorbis through loadable **`vorbis.pmod`** (`fw/modules/vorbis_pmod.c` + BSD-3-Clause Xiph Tremor `lowmem` fixed-point decoder in `fw/third_party/tremor/`, `89,912 B`, `exts="ogg,oga"`, `fourccs="vorbis,ogg,oga"`, 1 MB `codec_scratch` coalescing heap + `0x3000_0000` BRAM `work`/`mdctright` & `0x3000_4000` stack trampoline + RV32IM `mulh` math, streaming skip of oversized `METADATA_BLOCK_PICTURE` comment packets e.g. 300 KB cover art, `62.9%` Verilator / `63.1%` live G1 CPU with zero base-firmware recompile), yielding cooperatively via `net_poll_rx()` inside `codec_flac.c` (512-sample residual/LPC chunks and 4 KB CRC-16 chunks) and `write_dma_frames()` so `eth_mac` RX keeps draining continuously during high-bitrate decoding.
  - Supports streaming discard (`g_skip_bytes`) for oversized ID3v2 tags or FLAC `PICTURE` metadata blocks exceeding the 256 KB buffer, incremental FLAC metadata parsing + RFC 9639 `sr_code` tracking (`codec_flac.c`), clean MP3 trailing ID3v1 EOS drain (`codec_mp3.c`), and circular DMA queue accounting (`dma_sync_queued`) to track EOS cleanly without underruns.
- **HTTP / Icecast (`fw/modules/icecast_pmod.c` -> `icecast.pmod`)**:
  - Registers protocol `"icecast"`. Sends HTTP/1.0 `GET` with `Icy-MetaData: 1`, handles `HTTP/1.x 200`, `ICY 200 OK`, `Transfer-Encoding: chunked` (`fw/net/http_chunk.h`), up to 3 `301`/`302` `Location:` redirects, parses `.m3u` (`#EXTM3U`) and `.pls` (`[playlist]` / `File1=`) playlists, and de-interleaves `icy-metaint` metadata blocks to extract live `StreamTitle='...';`.
- **SlimProto / Squeezelite (`fw/modules/slimproto_pmod.c` -> `slimproto.pmod`)**:
  - Registers protocol `"slimproto"`. Connects to LMS control port (`3483`), transmits `HELO` (Device ID `12`, MAC, `Model=panotune,ModelName=PanoTune,MaxSampleRate=96000,pcm`, dynamically appending `,flc` and `,mp3` via `codec_has()`).
  - Handles `strm` commands (`s` start, `q` stop, `p` pause, `u` unpause, `t` status, `f` flush), `audg` digital gain -> `WM8750BL` volume/mute mapping, `vers`, and `setd`; streams audio over secondary TCP HTTP connection (`stream_ip:stream_port`, supporting chunked HTTP via `http_chunk.h`) and emits `STMc`, `STMs`, `STMt`, `STMh`, `STMf`, `STMp`, `STMr`, `STMd`, `STMu`.
