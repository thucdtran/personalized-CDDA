# Frame time experiments

Measured with the [benchmark](PERF_BENCH.md): 100 turns in a city street with 120
monsters, 600 items and 40 fires, 1920x1080, UltimateCataclysm, `-O3
-march=native`, SDL 3.4.10. All times are ms per turn, p50/p95/p99.

The machine had no graphics card: Vulkan ran in software (lavapipe). `present`
therefore says nothing about real hardware, and CPU times are the result.
Direct3D and Metal were not measured.

## Total

| Scene | Section | Before | After | p50 |
|---|---|---|---|---|
| day | simulation | 30.57/67.84/266.80 | 16.60/31.03/236.57 | -46% |
| day | `cata_tiles::draw` | 8.39/9.19/25.29 | 7.25/7.57/19.75 | -14% |
| day | present | 61.79/71.36/167.91 | 58.79/65.11/159.50 | -5% (drift) |
| day | simulation + all UI | 50.81/92.05/291.28 | 34.78/49.04/255.04 | -32% |
| night | simulation | 30.43/127.14/639.97 | 16.30/110.60/613.67 | -46% |
| night | `cata_tiles::draw` | 3.49/6.08/20.20 | 3.17/5.44/16.71 | -9% |
| night | present | 29.09/48.14/172.74 | 28.32/47.81/165.46 | -3% (drift) |
| night | simulation + all UI | 41.21/158.35/651.19 | 27.88/147.00/622.34 | -32% |

Every turn simulated the same world and drew the same pixels in both scenes and
with a second seed.

The p99 turns are projectile animations. `simulation` includes their redraws,
and each step also pauses for `ANIMATION_DELAY` (10 ms).

## Kept

Each step is measured against the one before it.

**1. Lookups, vision and map memory** (`creature_tracker`, `shadowcasting.cpp`,
`lightmap.cpp`, `map_cache.cpp`, `map.h`, `cata_tiles.cpp`, `map_memory.cpp`,
`sdl_quad_batch.cpp`). Hypothesis: most time goes into asking about empty or
unchanged tiles.

| Section | Before | After | p50 |
|---|---|---|---|
| simulation | 30.58/68.61/295.17 | 20.89/45.63/245.44 | -32% |
| `cata_tiles::draw` | 8.52/9.58/23.77 | 7.24/11.10/21.22 | -15% |
| present | 65.98/77.50/161.81 | 64.99/77.23/166.55 | -2% (drift) |

**2. Reachable zones filled by rows** (`flood_fill.h`, `creature_tracker.cpp`).
Hypothesis: the fill crosses mostly open sky, so whole rows can be handled as bits.
70 turns, 4 runs.

| Section | Before | After | p50 |
|---|---|---|---|
| simulation | 21.14/57.26/246.74 | 19.75/50.97/251.78 | -7% |
| `cata_tiles::draw` | 7.11/7.60/20.14 | 7.15/7.46/19.81 | +1% |
| present | 55.74/61.26/168.16 | 57.46/62.93/159.85 | +3% (drift) |

Monsters choose targets by the order in which the fill finds them.
`tests/flood_fill_test.cpp` compares that order with the original algorithm.

**3. Vision cast by rows, creature lookup without hashing** (`shadowcasting.cpp`,
`creature_tracker.h`). Hypothesis: the tiles a span covers in a row can be computed
once instead of tested one by one.

| Section | Before | After | p50 |
|---|---|---|---|
| simulation | 19.19/35.69/245.31 | 16.27/32.01/242.03 | -15% |
| `cata_tiles::draw` | 7.23/7.91/19.81 | 7.23/7.63/20.15 | 0% |
| present | 59.78/69.74/166.23 | 59.23/67.12/156.05 | -1% (drift) |

144 random three-dimensional maps gave the same bits as the original. That check
found a bug in an early version which the benchmark scene did not show.

## Not pursued

| Idea | Why |
|---|---|
| Atlas packing, fewer flushes | A frame has 2 flushes and 2 target switches; about 2,380 commands become 316 draws. All of it costs about 1.1 ms of CPU. |
| Sorting globally by layer and atlas | Changes which sprite covers which. |
| Offscreen cache of the static world | Visibility and light change on every turn of this scene, so it would only help frames where nothing happens. Not prototyped. |
| Cache of resolved sprites | Tile lookups are 4-5% of `cata_tiles::draw`, under 0.4 ms. Not prototyped. |
| Reusing the vision result | Only 8 of 190 rebuilds had unchanged input. |
| Lighting overlay from a small texture | Already there: `LIGHTING_MODE` `smooth`. |
| Own OpenGL/Vulkan batcher | Could save at most the 1.1 ms above on the CPU. Not built. |

## Link time optimization

`LTO=1` on top of the above: simulation 17.05/32.26/238.15 to 15.27/31.63/215.80,
`cata_tiles::draw` 7.28/7.75/19.66 to 6.66/7.07/18.44, simulation + UI -9% at p50,
same worlds and frames. With GCC the link stops at a `maybe-uninitialized` warning
in the bundled ImGui unless `-Werror` is dropped for it. Not enabled.
