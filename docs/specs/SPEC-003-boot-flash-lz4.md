# SPEC-003: SPI Flash Boot Image (`PTFW`) & LZ4 Bootloader

- **Status**: Active (Milestone 1)
- **Flash Device**: Micron `M25P80` (1 MB, SPI Mode 0, max 50 MHz)
- **Bootloader Location**: `8 KB` internal BRAM (`0x0000_0000 – 0x0000_1FFF`)

---

## 1. SPI Flash Boot Partition
- **Bitstream**: `0x000000 – 0x0BFFFF` (`768 KB`, sectors 0–11)
- **Firmware Slot**: `0x0C0000 – 0x0EFFFF` (`192 KB`, sectors 12–14)
- **Config Sector**: `0x0F0000 – 0x0FFFFF` (`64 KB`, sector 15)

---

## 2. `PTFW` Firmware Header (32 Bytes, Little-Endian)

Stored at SPI flash offset `0x0C0000`, followed immediately at `0x0C0020` by `comp_size` bytes of payload:

| Offset | Size | Field | Description |
| :--- | :--- | :--- | :--- |
| `0x00` | 4 | `magic` | `0x57465450` (`"PTFW"` little-endian) |
| `0x04` | 2 | `version` | Header format version (`1`) |
| `0x06` | 2 | `flags` | Bit 0: `1` = raw LZ4 block (`flags & 1`), `0` = uncompressed |
| `0x08` | 4 | `comp_size` | Payload byte length in SPI flash (`<= 196608 - 32`) |
| `0x0C` | 4 | `uncomp_size` | Uncompressed firmware size in bytes (`1 .. 1048576`) |
| `0x10` | 4 | `load_addr` | Destination RAM address (`0x4000_0000 .. 0x400F_FFFF`, 4-byte aligned) |
| `0x14` | 4 | `entry_addr` | Entry PC (`load_addr <= entry_addr < load_addr + uncomp_size`, 2-byte aligned) |
| `0x18` | 4 | `payload_crc32` | IEEE 802.3 CRC32 (`0xEDB88320`) over the **uncompressed** image |
| `0x1C` | 4 | `header_crc32` | IEEE 802.3 CRC32 over header bytes `0x00..0x1B` |

---

## 3. Bootloader Flow & Fault Indication

1. Configure UART (`115200-8N1`), release peripheral resets safely, light Blue LED during boot probe.
2. Read `M25P80` JEDEC ID (`0x9F`) and 32-byte `PTFW` header from `0x0C0000` (using `0x03` READ).
3. Validate:
   - `magic == 0x57465450` and `version == 1` -> on mismatch, print `"NO PTFW\n"` over UART and enter safe Green/Blue fallback heartbeat (blinking green LED + blue on button press, allowing M1 hardware SRAM validation without modifying SPI flash).
   - `header_crc32`, `comp_size`, `uncomp_size`, `load_addr`, `entry_addr` bounds -> on failure, print `"HDR ERR\n"`, light Red LED, halt.
4. Stream `comp_size` payload bytes from SPI flash:
   - If `flags & 1`: stream-decompress raw LZ4 block directly into `load_addr` (`0x4000_0000+`), returning exact `uncomp_size` bytes.
   - Else: copy `uncomp_size` bytes directly into `load_addr`.
5. Compute IEEE 802.3 CRC32 over `[load_addr, load_addr + uncomp_size)` and compare with `payload_crc32`.
   - On mismatch: print `"CRC ERR\n"`, light **Red LED** (`GPIO_OUT = 0x1`), halt.
6. Flush I-cache and D-cache (`CACHE_CTRL = 0x3`), execute `fence.i`, print `"BOOT OK\n"`, and jump to `entry_addr`.

---

## 4. Verification Requirements
- `tools/pack_fw.py` MUST fail if `32 + comp_size > 196608` (`192 KB` limit, `REQ-MEM-003`).
- Bootloader binary MUST fit within `8192 bytes` (`boot_sram`).
- Verilator full-SoC boot test MUST verify both successful LZ4 boot+CRC+execution and `CRC ERR` red-LED fault detection.
