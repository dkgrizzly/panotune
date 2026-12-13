# SPEC-014: 4 MB (32 Mbit) SPI Flash Internal Filesystem & `/factory` Provisioning (M16)

- **Status**: Complete (Milestone 16 — Hardware Verified)
- **License**: `GPL-3.0-or-later` (LittleFS library: `BSD-3-Clause` isolated in `fw/third_party/littlefs/`)
- **Target Hardware**: Panologic G1 Zero Client equipped with a `4 MB` (`32 Mbit`, JEDEC capacity byte `0x16`) SPI NOR Flash (e.g. `25Q32` / `W25Q32` / `MX25L32`), with safe fallback on `1 MB` (`M25P80`) boards.

---

## 1. Purpose & Requirements (`REQ-SPIFS-001`, `REQ-SPIFS-002`)

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-SPIFS-001` | Firmware MUST detect SPI NOR capacity via JEDEC RDID (`0x9F`). When `>= 4 MB` (`0x16`), mount a `3 MB` LittleFS filesystem (`0x100000..0x3FFFFF`, auto-formatting on blank/unformatted flash); when `1 MB`, cleanly skip internal FS and preserve existing USB-only behavior. | M16 |
| `REQ-SPIFS-002` | Thin VFS dispatcher MUST treat USB FAT32 as the primary filesystem whenever a USB drive is mounted and automatically fall back to internal LittleFS when no USB drive is present (or on USB unplug), transparently serving `/media`, `/playlists`, `/pmods`, `/pmods-disabled`, and `/ssl`. `/factory` UI MUST display SPI flash details (`RDID`, capacity, RDSR), gateware/firmware versions (`REG_GW_VERSION`, `REG_GW_GIT_REV`, `PT_FW_VERSION`), a mirror-sync `Copy from USB` action for `/pmods`, `/pmods-disabled`, and `/ssl`, and a confirmation-gated `Format Internal Flash FS` control. | M16 |

---

## 2. Flash Partitioning & VFS Behavior

### 4 MB SPI NOR Map
| Offset Range | Size | Contents |
| :--- | ---: | :--- |
| `0x000000 – 0x0BFFFF` | 768 KB | FPGA Gateware Bitstream |
| `0x0C0000 – 0x0EFFFF` | 192 KB | LZ4-Compressed Core Firmware (`net_app.ptfw`) |
| `0x0F0000 – 0x0FFFFF` | 64 KB | Persistent Configuration Sector (`PTCF` / `PTX*`) |
| `0x100000 – 0x3FFFFF` | 3 MB | Internal LittleFS Volume (4 KB/64 KB erase blocks, wear-leveled, power-loss safe) |

- **Storage Priority & Fallback**:
  - `vfs_active_root()` resolves to USB FAT32 when mounted (`usb_msc_ready`), and switches seamlessly to LittleFS (`spi_lfs`) whenever USB storage is absent or removed.
  - Boot-time `.pmod` auto-loader (`pmod_usb_mgr`) loads enabled modules from `/pmods` on the active root (USB if attached at boot, else internal LittleFS).
- **`/factory` Card & Endpoints**:
  - Displays detected JEDEC RDID, capacity (`1 MB` vs `4 MB`), status register, Gateware version (`REG_GW_VERSION` + `REG_GW_GIT_REV`), and Firmware version (`PT_FW_VERSION` + `PT_FW_GIT_REV`).
  - `Copy from USB` mirrors `/pmods`, `/pmods-disabled`, and `/ssl` from USB FAT32 to internal LittleFS (overwriting matching files and removing stale files inside those three directories).
  - `Format` requires explicit user confirmation before re-initializing the `0x100000..0x3FFFFF` LittleFS region.
  - **Direct SPI Flash File Browser (`/factory`, `#c-fac-files`)**: `GET /api/flash/fs/files`, `POST /api/flash/fs/mkdir`, `POST /api/flash/fs/delete`, and WebSocket `/ws/upload` (`kind:"spifs"`) browse, create folders, upload multi-file queues, and delete files/folders directly on internal 3 MB LittleFS (`vfs_spi_list_dir`/`vfs_spi_create`/`vfs_spi_mkdir`/`vfs_spi_delete_recursive`) even when a USB drive is mounted as active primary storage.
