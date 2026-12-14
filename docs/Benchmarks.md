# Codec Benchmarks

PanoTune measures all codec CPU benchmarks on the Panologic G1 hardware (`XC3S1600E`) running at 25 MHz. Each codec must stay below the 75% real-time CPU budget with zero DMA underruns.

| Codec | Module | Size | Stereo CPU % | Mono CPU % |
| :--- | :--- | :--- | :--- | :--- |
| **WAV / PCM** (16/24-bit) | Built-in | — | `3.7%` | `—` |
| **FLAC** | `flac.pmod` | `17.1 KB` | `64.8%` | `—` |
| **MP3** | `mp3.pmod` | `42.0 KB` | `72.0%` | `46.8%` |
| **Opus** | `opus.pmod` | `125.6 KB` | `72.6%` | `73.0%` |
| **Ogg Vorbis** | `vorbis.pmod` | `89.7 KB` | `63.1%` | `47.0%` |
| **Tracker** (`MOD` / `XM` / `S3M` / `IT`) | `maxmod.pmod` | `53.4 KB` | `28.2%` (`MOD`) / `23.5%` (`XM`) | `—` |

**Notes**:
- `mp3.pmod` and `vorbis.pmod` decode mono directly when the internal speaker is active or **Force Mono** is enabled.
- Built-in WAV/PCM, `flac.pmod`, `opus.pmod`, and `maxmod.pmod` use the gateware equal-power `0.7071 * (L + R)` hardware mono downmix when mono output is active.
