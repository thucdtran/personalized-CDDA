# Per-turn map caches: findings (personal fork)

Scope: `map::build_map_cache` with its sunlight, lightmap, outside, floor and
vehicle caches. The seen/vision casts are a separate item.

## Change: incremental sunlight pass

`build_sunlight_cache` already redid only the levels a change could reach.
Within such a level, the slow path (a level under roofs or floors) recomputed
every tile from the level above. Now it redoes only the tiles whose inputs
changed since that level's last pass. A tile's sunlight reads the level above's
transparency, floor and sunlight at the tile and its four neighbours, plus its
own outside flag.

- What it remembers per level (side table keyed by `level_cache`): copies of the
  inputs it last read, the level above's `sun_revision`, a per-tile "lit above
  the indoor level" flag and count (that count gives the level's `fully_inside`
  flag), and its own `sun_revision`. Any other writer of `sun_lm` (a fill, the
  reference path, `level_cache::clear`) moves the revision, which voids the
  state, and the next pass redoes every tile.
- The revision behaviour is unchanged: a level whose sunlight comes out the
  same keeps its revision, so its lightmap isn't rebuilt.
- Kill switch: `sunlight_incremental` (`src/sunlight_cache.h`). The reference
  path (`light_cast_reference_mode`) ignores it.

Equivalence: `sunlight_incremental_matches_full_pass` (`[light][perf_equivalence]`).
It runs the same town (roofs, windows, courtyards on four levels) from the same
seed twice, once redoing every tile and once incrementally, for 10 turns of
smoke, fire and terrain changes at noon, dusk into night, and dawn. After every
turn it compares each level's `sun_lm` (bit for bit), `sun_fill`, `sun_uniform`
and natural light, and whether its revision moved. Then it compares against a
from-scratch reference build. Injected bugs (a neighbour not marked dirty) make
it fail. The existing `light_cache_optimised_matches_reference` and
`sunlight_pass_skips_levels_a_change_cannot_reach` also pass.

Numbers (`perf_sunlight_incremental_ab`: 8×8 three-storey buildings, smoke
changing on levels 0–2 every turn, 40 turns, median ms of
`build_map_cache( 0 )` as game::draw calls it):

| smoke changes/turn | full, noon | incremental, noon | full, midnight | incremental, midnight |
|---|---|---|---|---|
| 10  | 1.26 | 0.77 | 0.99 | 0.58 |
| 40  | 1.20 | 0.66 | 1.08 | 0.62 |
| 160 | 1.05 | 0.69 | 1.06 | 0.62 |
| 640 | 1.23 | 0.86 | 1.28 | 0.78 |

Fitted exponent against smoke changes per turn: k ≈ 0.0 for both (the cost is
per level, not per change, until changes cover much of the level). For the
sunlight pass alone (perf samples, same runs), the time drops from about
0.77 ms to 0.18 ms per pass.

## Lightmap casting: measured, not changed

`perf_draw_caches_burning_block`, side 60 (3,600 fires after field
processing): a level-0 lightmap rebuild is about 21 ms, and 95% of that is
the per-source shadowcast (`castLight` from `apply_light_source`). Counted
in one rebuild: 3,601 buffered sources, about 20–40k cast calls, 0.2–0.3M
wedge rows and 1.7M cell writes, so about 100 writes per tile in the fire
area. Most of those writes are dominated by brighter neighbours, but:

- A light-only copy of the cast, with the edge slopes from a table and the
  light computed once per distance per row, was bit-identical (random
  grids, both distance metrics, arcs, colour) but no faster at `-O2` (0.95–1.02×).
  Fire and smoke change transparency from cell to cell, so wedges split into
  1–2-cell-wide recursive spans. Per-row overhead and memory access dominate,
  not the arithmetic. It was dropped.
- Skipping dominated writes exactly needs an upper bound on what the rest of a
  cast can write that beats what the cells already hold. The only bound that
  holds in floating point is `light_calc( L, T_min, d )`, with `T_min` the
  level's smallest non-opaque transparency. Intense fire makes tiles nearly
  transparent (translucency 0.1), so in a burning area this is about `L / d`.
  That is far above the real attenuation, and the cast still has to walk out
  to the dark cells beyond the fire, where its writes do count. No useful
  pruning comes out of it.
- Rebuilding only around changed sources fails the same way. A cast reads
  transparency out to `L / 3.5` tiles (46 for an intensity-3 fire), and smoke
  changes everywhere each turn in a burning town.

The outside and floor caches are rebuilt in full only when terrain changes on
their level, about 17k flag checks per level. Vehicles write into those caches
on every build and never clear their old marks, so an incremental rebuild
would differ from a full one wherever a vehicle has moved. Not changed.
