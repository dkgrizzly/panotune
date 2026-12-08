# Vendored BlocksDS Maxmod & Bare-Metal `mmutil` Converter

- **Upstream Repositories**:
  - Runtime player core (`include/`, `core/`, `headless/`): <https://github.com/blocksds/maxmod> (commit `78a62d9543b844d431e75812d3d65289fce0fec3`)
  - Format converter (`mmutil/`): <https://github.com/blocksds/mmutil> (commit `4c7852696efff9fba01f9b7d641eff74894c7c81`)
- **License**: **ISC License** (see [COPYING](COPYING), GPLv3-compatible).
- **Minimal PanoTune Bare-Metal Adaptations**:
  - Guarded `<assert.h>` / `<string.h>` includes behind `PANOTUNE_PMOD` in `include/mm_types.h`, `core/mas.c`, and `core/effect.c` so `maxmod.pmod` compiles freestanding for RV32IMC (`-nostdlib`) as well as under host sanitizers.
  - Adapted `mmutil` C++ format parsers (`mod`, `xm`, `s3m`, `it`, `samples`, `mas_write`) to bare-metal C99 in `mmutil/` backed by in-memory LPDDR I/O (`files.h`), a scratchpad bump allocator (`PANOTUNE_PMOD`), integer frequency/note lookup tables (zero `libm` / `float` / `double`), per-pattern dynamic row allocation (instead of fixed `1024`-row arrays), and unsigned shift guards in IT214/IT215 sample decompression.
