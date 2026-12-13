# SPEC-015: NTP Clock Sync, Cron-Like Task Scheduler & VGA Banner Clock (M17)

- **Status**: Implemented & Verified (Milestone 17)
- **License**: `GPL-3.0-or-later`
- **Target Scope**: Non-blocking DNS + SNTPv4 wall-clock synchronization, generic 8-slot cron-like task scheduler, append-only 300-byte `PTCF` (`PTX7`) multi-page SPI storage, `/configuration` Clock & NTP card, and optional VGA banner clock (`24h`/`12h`).

---

## 1. Purpose & Requirements (`REQ-CLK-001` – `REQ-CLK-004`)

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-CLK-001` | Firmware MUST implement a non-blocking SNTPv4 (`RFC 4330`, UDP port `123`) client maintaining monotonic wall-clock UTC seconds derived from `REG_TIME_US` / `net_now_ms()` once synchronized, with configurable NTP server hostname/IP (default `pool.ntp.org`), daily sync schedule (disabled by default), and manual `Sync Now` trigger. | M17 |
| `REQ-CLK-002` | Firmware MUST provide a lightweight cron-like task scheduler (minute/hour/day-of-month/month/day-of-week matching + once-per-minute guard) backed by an append-only `PTCF` (`PTX7`, 300 B) extension tail for NTP config & scheduled tasks, reused by future periodic jobs (such as M19 OTA update checks), with a `Clock & NTP` configuration card under `/configuration`. | M17 |
| `REQ-CLK-003` | When enabled and NTP wall-clock is synchronized, the VGA title banner MUST optionally display the current time once both the 15-second Network (`IP:`/`MAC:`) and `USB:` status indicators have auto-hidden (hiding automatically whenever IP/MAC or unmounted USB indicators are visible). The `Clock & NTP` card in General Configuration (`/configuration`) MUST include persisted checkboxes for **Display clock on VGA** and **24-hour / 12-hour time** formatting (`HH:MM` vs `H:MM AM/PM`). | M17 |
| `REQ-CLK-004` | SPI flash `ptcf_save()` MUST program across 256-byte NOR page boundaries without wraparound while keeping bytes `0..219` (`V1`–`PTX6`) bitwise unchanged, and `ptcf_load()` MUST upgrade legacy `V1`–`V6` configs cleanly with safe `PTX7` defaults. | M17 |

---

## 2. Implementation Notes

- **Non-Blocking DNS & SNTPv4 (`fw/net/net_stack.{h,c}`, `fw/net/clock_cron.{h,c}`)**:
  - `net_dns_start` / `net_dns_poll` / `net_dns_cancel` drive UDP/53 resolution asynchronously inside the main loop without blocking real-time audio DMA or HTTP requests.
  - Ephemeral local UDP port `54123` connects to port `123`, verifies Originate Timestamp, Stratum (`!= 0`), LI (`!= 3`), and Mode (`4`), and unbinds cleanly on completion or timeout.
  - Freestanding `divmod_u64_u32()` uses constant 1-bit shifts (`<<= 1` / `>> 63`) to eliminate `libgcc` (`__udivdi3` / `__lshrdi3` / `__ashldi3`) dependencies under `-nostdlib`.
- **Persistence (`fw/boot/panotune_regs.h`, `fw/drivers/spi_flash.c`)**:
  - Appends `PTX7` (`0x37585450`) at byte offset `220..299` (`sizeof(panotune_cfg_t) == 300u`, `_Static_assert` checked), preserving all `V1`–`PTX6` offsets.
  - `ptcf_save()` chunks programming across 256-byte page boundaries (`256 B + 44 B`).
- **Web UI (`/configuration`) & VGA Banner (`fw/drivers/vga_console.c`, `webui/index.html`)**:
  - Adds **Clock & NTP** (`#c-clk`) below VGA Display on `/configuration` and REST endpoints `GET /api/clock`, `POST /api/clock`, and `POST /api/clock/sync`.
  - When `vga_clock_en && clock_is_synced() && !show_net_info && !show_usb_info`, Row 4 renders `HH:MM` (`24h`) or `H:MM AM/PM` (`12h`) right-aligned ending at column `77`.
