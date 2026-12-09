# SPEC-012: USB `.pmod` Boot Storage & Exclusive Speaker Protocol Management (M15)

- **Status**: Complete (Milestone 15, Hardware Verified)
- **License**: `GPL-3.0-or-later`
- **Target**: Hazard3 RV32IMC @ 25 MHz + clean-room FAT32 (`/pmods`, `/pmods-disabled`, auto-created `/media`) + `pmod_usb_mgr` + `pmod_loader` + Web UI (`/configuration`)

---

## 1. Purpose & Requirements (`REQ-MOD-002`, `REQ-MOD-003`)

Milestone 15 moves persistent `*.pmod` module storage onto the USB drive under `/pmods` and `/pmods-disabled`, enforces mutual exclusion across competing streaming speaker protocols, and separates persistent enable/disable state from temporary runtime load/unload control in the Web UI.

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-MOD-002` | Boot/USB module auto-loader MUST store enabled `*.pmod` modules in `/pmods` and disabled modules in `/pmods-disabled`, with Web UI Android/iOS-style Enable/Disable toggles moving files across folders and a separate single stateful `Load`/`Unload` button performing temporary runtime changes only. | M15 |
| `REQ-MOD-003` | Firmware MUST enforce a single active streaming speaker protocol across `{slimproto, snapcast, sendspin, mpd, rtp_udp}` (while keeping `icecast` HTTP/Icecast and local file/playlist playback always available), distinguishing persistent disable vs. temporary unload rules cleanly. | M15 |

---

## 2. USB Folder Layout & Boot Discovery

- **`/pmods/`**: Contains all **enabled** `.pmod` modules. At USB mount / boot bring-up, `net_app` scans `/pmods/` and loads all enabled codec, utility, and allowed speaker-protocol `.pmod` files automatically (enforcing at most one active speaker streaming protocol if multiple exist in `/pmods/`).
- **`/pmods-disabled/`**: Contains all **disabled** `.pmod` modules. Files in this folder are indexed for Web UI visibility and manual loading, and are **not** loaded automatically at boot or USB hotplug.
- **HTTP & WebSocket Uploads**: `.pmod` uploads via `/ws/upload` or `POST /api/modules/upload` save into `/pmods/` (or `/pmods-disabled/` if a conflicting speaker protocol is currently enabled and not being replaced, per conflict policy) and trigger registration checks.

---

## 3. Exclusive Streaming Speaker Protocol Policy (`REQ-MOD-003`)

- **Mutually-Exclusive Speaker Protocol Set**:
  - `slimproto.pmod` (`slimproto`)
  - `snapcast.pmod` (`snapcast`)
  - `sendspin.pmod` (`sendspin`)
  - `mpd.pmod` (`mpd`)
  - `rtp_udp.pmod` (`rtp_udp`)
- **Always-Available Sources (Exempt)**:
  - **`icecast.pmod`** (`icecast` / HTTP streams) and **local USB / playlist playback** are never mutually excluded and may remain enabled and loaded alongside any speaker protocol.
  - **Codec plugins** (`flac.pmod`, `mp3.pmod`, `opus.pmod`, `vorbis.pmod`, `maxmod.pmod`) remain loaded alongside protocols cleanly.
- **State Transition Rules**:
  1. **Enabling a speaker protocol** (moving from `/pmods-disabled` -> `/pmods` and loading it):
     - Automatically **unloads AND disables** any other protocol currently in the speaker set (moving that previous protocol's `.pmod` file to `/pmods-disabled`).
  2. **Temporarily Loading a disabled speaker protocol** (clicking `Load` on a module whose file lives in `/pmods-disabled`):
     - Automatically **unloads** the other active speaker protocol from memory so only one speaker protocol runs, **without moving** that other protocol out of `/pmods` (so the enabled protocol still auto-loads on the next reboot!).
  3. **Temporary Unload / Load via Button**:
     - Never moves `.pmod` files between `/pmods` and `/pmods-disabled`.

---

## 4. Web UI Controls (`/configuration`) & REST API

- **Per-Module Row UI**:
  - **Display & Grouping**: Strip `.pmod` extension in the Runtime Modules card, group cleanly by type (`Speaker`, `Stream`, `Codec`), sort alphabetically within each group regardless of enabled/loaded state, right-align type badges (`Speaker`/`Stream`/`Codec` + `RAM`) next to controls, and keep uniform-width `Load`/`Unload` buttons.
  - **Enable/Disable Switch**: iOS/Android-style sliding toggle (`enabled`: `true` when residing in `/pmods/`, `false` in `/pmods-disabled/`). Toggling off unloads the module (if loaded) and moves `<name>.pmod` to `/pmods-disabled/`; toggling on moves it to `/pmods/` and loads it.
  - **Single Stateful Load/Unload Button**: Separate from the toggle switch; displays `"Unload"` when loaded in the runtime arena or `"Load"` when unloaded, performing temporary runtime load/unload without changing folder placement.
- **Implemented REST Endpoints**:
  - `GET /api/modules` — returns both runtime loaded state and USB folder state alongside `usb_mounted`: `items: [{name, loaded, enabled, on_usb, speaker_proto, kind, size}, ...]` (up to `PMOD_USB_MAX_LIST = 24`).
  - `POST /api/modules/enable` — JSON `{"name":"...","enable":0|1|true|false}` (moves file via `fat32_move` + loads/unloads + disables any conflicting speaker protocol when enabling a speaker protocol).
  - `POST /api/modules/load` — JSON `{"name":"..."}` (loads from `/pmods` or `/pmods-disabled` temporarily without moving folders; temporarily unloads conflicting speaker protocol without disabling it).
  - `POST /api/modules/unload` — JSON `{"name":"..."}` (unloads from runtime arena without moving folders; `pmod_loader.c` reuses slots with first-fit arena reclamation).

---

## 5. Verification Gates (Verified M15)

- **Host sanitizer tests (`make test-m15-unit` in `test-host-san`)**: `PASS test_m15_unit` under ASan/UBSan + LeakSanitizer verifying `fat32_mkdir`, `fat32_move` (with LFN filenames), upload persistence, single speaker-protocol enforcement across `{slimproto, snapcast, sendspin, mpd, rtp_udp}` while preserving `icecast` and codecs, temporary `Load` vs. persistent `Enable` semantics, reboot autoload, and 20-cycle first-fit arena reuse.
- **Full-SoC Verilator test (`make test-m15-verilator`, `sim/verilator/tb_soc_m15.cpp`)**: `PASS VERILATOR M15 TEST` exercising boot-time `/pmods` auto-loading (`icecast.pmod`, `snapcast.pmod`, `flac.pmod`), temporary `POST /api/modules/load` on disabled `rtp_udp.pmod`, persistent `POST /api/modules/enable`, and `POST /api/modules/unload` over emulated Ethernet + USB2513 + ISP1761 BOT (`READ(10)`/`WRITE(10)`).
- **Live G1 hardware verification (4 GB + 500 GB SanDisk USB flash drives)**: Uploaded all 11 `.pmod` modules cleanly (with ISP1760 High-Speed `PING` preservation, BOT Reset Recovery, CSW tag validation, and 8-sector batched FAT32 writes), verified `7` enabled+loaded / `4` disabled, temporary `snapcast.pmod` load leaving `sendspin.pmod` enabled, SPI-flash reboot auto-load restoring all `7` enabled modules while keeping `snapcast.pmod` disabled, persistent enable toggling, and consistent repeated `/api/usb/files` reads.
