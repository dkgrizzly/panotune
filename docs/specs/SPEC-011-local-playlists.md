# SPEC-011: Local Playlists & Multi-Select USB Media Builder (M14)

- **Status**: Planned (Milestone 14)
- **License**: `GPL-3.0-or-later`
- **Target**: Hazard3 RV32IMC @ 25 MHz + FatFs (`/playlists/`) + `stream_engine` + Web UI (`/files`, `/playlists`)

---

## 1. Purpose & Requirements (`REQ-PL-001`)

Milestone 14 adds persistent local playlist creation, editing, and playback backed by USB FAT32 storage, allowing mixed queues of local USB audio files and network stream URLs with multi-select batch adding from the Web UI USB Media Files browser.

| ID | Requirement | Target Milestone |
| :--- | :--- | :--- |
| `REQ-PL-001` | Firmware and Web UI MUST support creating, editing, saving, deleting, and playing persistent local playlists on FAT32 USB storage containing local file paths and/or HTTP stream URLs, with multi-select checkboxes next to recognized audio file types in `/files`. | M14 |

---

## 2. Storage Format & Playback Semantics

- **FAT32 Playlist Directory**: `/playlists/` (auto-created on first playlist write).
- **Playlist Format**: Extended M3U (`#EXTM3U` UTF-8 line-oriented `.m3u` files) storing one entry per line:
  - Optional `#EXTINF:<sec>,<display-title>` metadata comment line.
  - Track URI line: either an absolute FAT32 path (e.g., `/music/01-intro.flac`) or an HTTP/Icecast stream URL (e.g., `http://192.0.2.10:8000/radio`).
- **Auto-Advance Sequencer**:
  - When a local file entry reaches EOS (`STREAM_IDLE` after full DMA drain), `net_app` advances cleanly to the next playlist entry.
  - Supports transport actions `Next`, `Prev`, `Repeat` (`off` / `all` / `one`), and `Shuffle`, plus direct jump by item index.
  - Stream URL entries delegate cleanly to `icecast.pmod` when loaded.

---

## 3. Web UI & REST API

- **USB Media Files (`/files`) Enhancements**:
  - Displays a selection checkbox next to each recognized audio file matching the active `/api/modules` `"exts"` list (`wav`, `pcm`, plus loaded `flac`, `mp3`, `opus`, `ogg`, `mod`/`xm`/`s3m`/`it` extensions).
  - Bulk selection toolbar (`Select All`, `Clear`, count badge) with **Add to Playlist** action allowing the user to pick an existing playlist or create a new named playlist in place.
- **Playlist Manager (`/playlists` or integrated Web UI panel)**:
  - Create empty/named playlists, edit entries (add local path or custom `http://...` URL, reorder up/down, remove items), rename, delete, and start playback.
- **Planned REST Endpoints**:
  - `GET /api/playlists` — list available `.m3u` playlists (and active playlist/index state).
  - `GET /api/playlists/get?name=...` — return ordered list of entries `{index, title, uri, kind}`.
  - `POST /api/playlists/save` — create or overwrite playlist (`{name, entries:[...]}`) or append (`mode:"append"`).
  - `POST /api/playlists/delete` — remove playlist file from `/playlists/`.
  - `POST /api/playlists/play` — start playback (`{name, index, shuffle, repeat}`) or skip (`next`/`prev`).

---

## 4. Verification Gates (Planned M14)

- Host sanitizer tests (`make test-host-san`) covering M3U parser/serializer edge cases, mixed USB paths + URLs, path traversal rejection, and multi-track EOS advance.
- Full-SoC Verilator test verifying FAT32 `/playlists/` creation, entry append/reorder/delete, and multi-track sequential audio output with `0` underruns.
- Hardware verification on Panologic G1 with multi-select `/files` batch addition and playback across mixed FLAC/MP3/URL entries.
