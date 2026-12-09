# SPEC-011: Local Playlists & Multi-Select USB Media Builder (M14)

- **Status**: Complete (Hardware Verified, Milestone 14)
- **License**: `GPL-3.0-or-later`
- **Target**: Hazard3 RV32IMC @ 25 MHz + FatFs (`/playlists/`) + `fw/kernel/playlist.c` + `stream_engine` + Web UI (`/files`, `/playlists`)

---

## 1. Purpose & Requirements (`REQ-PL-001`)

Milestone 14 implements persistent local playlist creation, editing, and playback backed by USB FAT32 storage, allowing mixed queues of local USB audio files and HTTP stream URLs with multi-select batch adding from the Web UI USB Files browser.

| ID | Requirement | Target Milestone | Status |
| :--- | :--- | :--- | :--- |
| `REQ-PL-001` | Firmware and Web UI MUST support creating, editing, saving, deleting, and playing persistent local playlists on FAT32 USB storage containing local file paths and/or HTTP stream URLs, with multi-select checkboxes next to recognized audio file types in `/files`. | M14 | Complete (Hardware Verified) |

---

## 2. Storage Format & Playback Semantics (`fw/kernel/playlist.h`, `fw/kernel/playlist.c`)

- **FAT32 Playlist Directory**: `/playlists/` (auto-created via `fat32_mkdir()` on first playlist write).
- **Playlist Format**: Extended M3U (`#EXTM3U` UTF-8 `.m3u` files, up to `PLAYLIST_MAX_ENTRIES = 64` entries per playlist, `PLAYLIST_MAX_LIST = 32` listed playlists, `PLAYLIST_IO_BUF_SIZE = 20480 B`):
  - Optional `#EXTINF:-1,<display-title>` metadata comment line.
  - Track URI line: either an absolute FAT32 path (e.g., `/media/01-intro.flac`, strictly validated to reject `..` path traversal, backslashes, or control characters) or an `http://` Icecast stream URL.
  - Playlist filenames are sanitized (`pl_sanitize_name()`), automatically normalizing `.m3u` / `.m3u8` extensions and sorting case-insensitively alphabetically in `pl_list()`.
- **Auto-Advance Sequencer (`pl_mgr_t`)**:
  - When a local file entry reaches natural EOS (`!g_usb_playing && stream_get_state() == STREAM_IDLE` after DMA drain), `net_app` calls `pl_on_track_eos()` to advance cleanly to the next playlist entry (`stream_engine` also clears empty/corrupt/unrecognized files on EOS so playback cannot stall in `STREAM_BUFFERING`).
  - Supports transport actions `Next`, `Prev` (including USB HID `HID_EV_NEXT` / `HID_EV_PREV` media keys), `Repeat` (`off` / `all` / `one`), and `Shuffle` (Fisher-Yates xorshift32 order permutation without cycle repeats until all tracks play), plus direct jump by item index.
  - Missing or unopenable tracks skip cleanly forward; `http://` URL entries delegate to `icecast.pmod` when loaded and surface `"icecast_not_loaded"` cleanly if unloaded.

---

## 3. Web UI & REST API (`fw/net_app/net_app.c`, `webui/index.html`)

- **USB Files (`/files`) Enhancements**:
  - Displays a selection checkbox next to each recognized audio file matching the active `/api/modules` `"exts"` list (`wav`, `pcm`, plus loaded `flac`, `mp3`, `opus`, `vorbis`, `maxmod` extensions).
  - Bulk selection toolbar (`Select All`, `Clear`, selected count badge, existing-playlist selector + new-playlist name input, and **Add to Playlist** button calling `POST /api/playlists/save` with `mode: "append"`).
- **Playlists Page (`/playlists`) & Now Playing Integration**:
  - 3-column desktop / mobile single-column responsive layout pairing **Now Playing** (displaying active playlist name/index plus `Prev` & `Next` controls) with **Playlists** (create, play, edit, delete with confirmation modal) and **Playlist Editor** (inline rename, Play/Prev/Next, Repeat/Shuffle controls, add USB `/...` path or `http://...` URL, move up/down, remove entry, active track highlight).
- **Implemented REST Endpoints & Status Telemetry**:
  - `GET /api/playlists` — returns `{ok, usb_mounted, active:{playing,name,index,pos,count,repeat,shuffle,error}, playlists:[{name,size}]}`.
  - `GET /api/playlists/get?name=...` — returns `{ok, name, count, entries:[{title,uri}]}`.
  - `POST /api/playlists/save` — create/overwrite (`mode:"overwrite"`), append (`mode:"append"`), or rename (`rename_from`).
  - `POST /api/playlists/delete` — removes `/playlists/<name>.m3u`.
  - `POST /api/playlists/play` — starts playback (`{name, index}`), invokes transport (`action:"next"|"prev"|"stop"`), and updates `repeat` / `shuffle`.
  - `GET /api/status` & `/api/events` SSE include `pl_active`, `pl_name`, `pl_idx`, `pl_cnt`, `pl_rep`, and `pl_shuf`.

---

## 4. Verification Results

- **Host Sanitizer Unit Tests (`make test-m14-unit` / `make test-host-san`)**: ASan + UBSan + LSan verified `pl_sanitize_name`, traversal/scheme rejection, Extended M3U BOM/CRLF round-trip, JSON object & string arrays, FAT32 `/playlists/` RAM-disk `save`/`list`/`load`/`rename`/`delete`, and sequencer repeat/shuffle/EOS/missing-track/`icecast` logic (`PASS test_m14_unit`).
- **Full-SoC Verilator Simulation (`make test-m14-verilator`)**: `PASS VERILATOR M14 TEST (/playlists CRUD, EOS multi-track advance, 2272 PCM samples, 0 underruns)` using a FAT32 image with no pre-existing `/playlists` folder and dual 48 kHz WAV tracks.
- **Live Hardware Verification (Panologic G1)**: Verified on live Panologic G1 hardware with a real FAT32 USB drive: gzipped SPA routes `/`, `/files`, `/playlists`, `POST /api/playlists/save` (create + append + rename), sequential multi-track EOS advance (`saw_0=True saw_1=True saw_idle=True max_underruns=0`), shuffle/next/prev/stop, and `POST /api/playlists/delete`.
