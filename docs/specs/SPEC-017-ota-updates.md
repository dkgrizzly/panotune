# SPEC-017: Opt-In OTA Updates via GitHub Releases (M19)

- **Status**: Planned (Milestone 19)
- **License**: `GPL-3.0-or-later`
- **Target Source**: Static release `manifest.json` + SHA-256 verified blobs hosted on GitHub Releases (`https://github.com/dkgrizzly/panotune/releases/latest/download/manifest.json`).

---

## 1. Purpose & Requirements (`REQ-OTA-001`, `REQ-OTA-002`)

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-OTA-001` | Firmware MUST support opt-in OTA checking, staging, SHA-256 verification, and flashing of `gateware.bin`, `net_app.ptfw`, and `*.pmod` modules from GitHub Releases `manifest.json` over HTTPS (`M18`). Downloads stage in `/updates` on primary storage (USB or 4 MB LittleFS) or LPDDR. | M19 |
| `REQ-OTA-002` | General Configuration (`/configuration`) MUST add an **Updates** card with a persisted opt-in policy dropdown (`"Disabled"` default, `"Check for Updates Automatically"`, `"Download Updates Automatically"`, `"Apply Updates Automatically"`), integrated with the `M17` scheduler. Automated apply MUST wait until audio playback is Idle, verify full SHA-256 digests before committing, soft-reboot after firmware updates, and surface a Web UI power-cycle notice whenever gateware changes. | M19 |

---

## 2. Opt-In Modes & Safety Rules

- **Persisted Policy Dropdown** (`Disabled` default in `PTCF` tail):
  1. **Disabled**: Zero outbound update traffic; manual check/download/apply buttons remain available if triggered by the user.
  2. **Check for Updates Automatically**: Fetches `manifest.json` on schedule (`M17` cron), compares SemVer (`VERSION` / `REG_GW_VERSION` / `PT_FW_VERSION`) and `.pmod` hashes, and badges available updates in `/configuration`.
  3. **Download Updates Automatically**: Checks and stages verified blobs into `/updates` (or LPDDR staging) without modifying SPI flash or active `/pmods`.
  4. **Apply Updates Automatically**: Waits strictly for `Idle` playback state, verifies SHA-256 of every staged artifact, updates changed `*.pmod` modules, `net_app.ptfw`, and `gateware.bin`, soft-reboots when firmware updated, and displays a persistent banner if `gateware.bin` was updated (since Spartan-3E FPGA SRAM reloads `gateware.bin` on full power cycle).
