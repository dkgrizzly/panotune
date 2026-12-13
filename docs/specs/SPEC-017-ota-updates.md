# SPEC-017: Opt-In OTA Updates via GitHub Releases (M19)

- **Status**: Implemented & Verified (Host Sanitizer, Verilator SoC & Live G1 Hardware `v0.8.0` -> `v0.8.2` OTA Verified)
- **License**: `GPL-3.0-or-later`
- **Target Source**: Static release `manifest.json` + SHA-256 verified blobs hosted on GitHub Releases (`https://github.com/dkgrizzly/panotune/releases/latest/download/manifest.json`), with optional custom override in `/factory`.

---

## 1. Purpose & Requirements (`REQ-OTA-001`, `REQ-OTA-002`)

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-OTA-001` | Firmware MUST support opt-in OTA checking, staging, SHA-256 verification, and flashing of `gateware.bin`, `net_app.ptfw`, and `*.pmod` modules from GitHub Releases `manifest.json` over HTTPS (`M18`). Downloads stage in `/updates` on primary storage (USB or 4 MB LittleFS) or LPDDR (`0x4140_0000`). | M19 |
| `REQ-OTA-002` | General Configuration (`/configuration`) MUST add an **Updates** card with a persisted opt-in policy dropdown (`"Disabled"` default, `"Check for Updates Automatically"`, `"Download Updates Automatically"`, `"Apply Updates Automatically"`), integrated with the `M17` scheduler. Automated apply MUST wait until audio playback is Idle or Standby for >= 30 s, verify full SHA-256 digests before committing, soft-reboot after firmware updates, and surface a Web UI power-cycle notice whenever gateware changes. | M19 |

---

## 2. Opt-In Modes & Safety Rules

- **Persisted Policy Dropdown** (`PTCF` `PTX8` `480 B` tail, `Disabled` default):
  1. **Disabled**: Zero outbound update traffic; manual check/download/apply buttons remain available if triggered by the user.
  2. **Check for Updates Automatically**: Fetches `manifest.json` 60 s after network+TLS ready and on daily M17 cron schedule (default `04:00` UTC), compares SemVer (`VERSION`) + SPI flash `gateware.bin` SHA-256 + `.pmod` SHA-256 hashes, and badges available updates in `/configuration`.
  3. **Download Updates Automatically**: Checks and stages verified blobs into `/updates` (USB FAT32 or 3 MB SPIFS if space permits) without modifying SPI flash or active `/pmods`.
  4. **Apply Updates Automatically**: Waits strictly for `idle` or `standby` playback state for 30 consecutive seconds, verifies SHA-256 of every staged/fetched artifact, updates changed/new `*.pmod` modules (preserving `/pmods` vs `/pmods-disabled`, installing brand-new `.pmod`s in `/pmods-disabled`, syncing SPIFS mirror if mounted, and updating `tls.pmod` last), flashes `net_app.ptfw` and/or `gateware.bin`, soft-reboots when firmware updated alone, and displays a persistent `#gw-reboot-banner` power-cycle banner until `REG_GW_GIT_REV` changes after power cycle.

## 3. REST API & Flash Configuration (`PTX8`)

- `GET /api/ota`: Returns persisted policy, schedule (`hour`, `minute`), `manifest_url`, current `fw_version` & `gw_rev`, remote `manifest` diff, staging progress, and `gw_reboot_pending`.
- `POST /api/ota`: Persists `mode` (`disabled`/`check`/`download`/`apply`), `hour` (`0..23`), `minute` (`0..59`), and optional `manifest_url` override (blank resets default) into `PTCF` `PTX8`.
- `POST /api/ota/check`: Fetches and parses `manifest.json` over HTTPS and evaluates needed updates.
- `POST /api/ota/download`: Streams needed artifacts over HTTPS, verifies full SHA-256 digests, and stages them under `/updates`.
- `POST /api/ota/apply`: Verifies SHA-256 digests, applies `.pmod` updates in-place + SPIFS mirror, flashes `net_app.ptfw` / `gateware.bin`, and soft-reboots if firmware updated without gateware.
