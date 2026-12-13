# SPEC-015: NTP Clock Sync & Cron-Like Task Scheduler (M17)

- **Status**: Planned (Milestone 17)
- **License**: `GPL-3.0-or-later`
- **Target Scope**: SNTPv4 wall-clock synchronization, generic cron-like task scheduler, persistent `PTCF` storage, and `/configuration` Clock & NTP Web UI card.

---

## 1. Purpose & Requirements (`REQ-CLK-001`, `REQ-CLK-002`)

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-CLK-001` | Firmware MUST implement an SNTPv4 (`RFC 4330`, UDP port `123`) client maintaining monotonic wall-clock UTC seconds derived from `REG_TIME_US` once synchronized, with configurable NTP server hostname/IP (default `pool.ntp.org`), daily sync schedule (disabled by default), and manual `Sync Now` trigger. | M17 |
| `REQ-CLK-002` | Firmware MUST provide a lightweight cron-like task scheduler (minute/hour/day-of-month/month/day-of-week matching + monotonic interval hooks) backed by an append-only `PTCF` extension tail for NTP config & scheduled tasks, reused by future periodic jobs (such as M19 OTA update checks), with a `Clock & NTP` configuration card under `/configuration`. | M17 |
| `REQ-CLK-003` | When enabled and NTP wall-clock is synchronized, the VGA title banner MUST optionally display the current time once both the 15-second Network (`IP:`/`MAC:`) and `USB:` status indicators have auto-hidden (hiding automatically whenever IP/MAC or unmounted USB indicators are visible). The `Clock & NTP` card in General Configuration (`/configuration`) MUST include persisted checkboxes for **Display clock on VGA** and **24-hour / 12-hour time** formatting (`HH:MM` vs `HH:MM AM/PM`). | M17 |

---

## 2. Design Notes

- **Wall-Clock Keeping**:
  - Anchors `wall_utc_s = ntp_epoch_s + ((now_us - sync_us) / 1_000_000)` using 64-bit `TIME_US` so X.509 certificate validity (`M18`) and cron triggers have accurate UTC time without requiring an external RTC battery.
- **Persistence**:
  - Follows the strict append-only `panotune_cfg_t` (`PTCF`) ABI rule so existing MAC, network, Lightshow, Device Identity, and VGA fields remain at fixed byte offsets across upgrades.
- **Web UI (`/configuration`) & VGA Banner**:
  - Adds a **Clock & NTP** card displaying sync state / current timestamp, auto-sync toggle (`disabled` default), daily schedule UTC hour/minute, server field (`pool.ntp.org`), **Sync Now** button, plus persisted **Display clock on VGA** and **24-hour / 12-hour time** checkboxes (and timezone offset when configured).
  - In `vga_console.c`, when `Display clock on VGA` is enabled and the clock is synced, the clock appears in the row-4 title banner only when both the Ethernet IP/MAC 15-second display window and the USB 15-second mount banner window are inactive (never overlapping visible IP/MAC or unmounted `USB:` text).
