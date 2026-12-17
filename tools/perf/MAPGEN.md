# Generation spikes when travelling (personal fork)

Follows [TRAVEL.md](TRAVEL.md): the fresh-ground steps of `perf_travel_walk`,
where each new column of overmap tiles is generated, and the spike when a
whole new overmap has to be generated.

## Measured

- **`perf_travel_walk`, fresh-ground leg** (`--rng-seed 42` and `7`):
  `map::generate` was about 1.1 s over 50 steps. Town blocks are the 80–140 ms
  steps. Profiled inside `map::generate`:
  - **15% was a `memset`.** Mapgen builds each tile on a scratch `smallmap`. Every
    terrain or furniture write marked the lightmap dirty on the written level
    and every level below it. Rotating the result added each submap to the
    level's vehicle list. Both asked for that level's `level_cache`, so the
    scratch map allocated, and cleared with a multi-megabyte `memset`, a cache
    for nearly every one of its 21 levels. Those caches are never used.
  - The rest is mapgen proper: `mapgen_function_json::generate`,
    `jmapgen_objects::apply`, item group spawning (`put_into_container` is
    already bulk-filled from earlier work), nested chunks.
- **A new overmap** (`perf_overmap_generate`: the next overmaps east, with
  neighbours loaded as in play): 250–1000 ms each. 85% of it is
  `overmap::place_specials` → `can_place_special`. For a special with monster
  spawns, every candidate placement checks every overmap tile within its spawn
  radius for a SAFE_AT_WORLDGEN special. That is two hash lookups per tile
  (`overmapbuffer::get_existing`, then `overmap_special_at`). Ocean and lake
  noise (`guess_has_lake`, `place_lakes`) is a few percent.

## Change: no scratch-map caches (kill switch `CATA_MAPGEN_EAGER_CACHES=1`)

`src/map_visibility.cpp`, `src/map_vehicle.cpp`, `src/mapgen_perf.h`. A level
whose cache doesn't exist yet is left without one by the three calls that only
touch it:

- `set_lightmap_cache_dirty` and `set_lightmap_cache_dirty_below` skip it. A
  cache starts out dirty (`level_cache::clear` sets `lightmap_dirty`), so the
  level reads dirty whenever it gets one.
- `get_vehicle_zones` returns no zones without allocating. A new cache has no
  zone vehicles, so the old path returned the same.
- `update_vehicle_list` with a submap that holds no vehicles returns without
  allocating. Its loop would add nothing.

A cache that does exist is treated as before, and the reality bubble has
caches on every level once its caches are built. The only other effect of the
skipped allocations is fewer draws from the process-wide cache generation
counter, whose values are only ever compared for equality.

Tests (`tests/perf_mapgen_test.cpp`):

- `mapgen_matches_reference` (`[mapgen][perf_equivalence]`) generates 14 OMTs
  around a town, mixed buildings and lots, from the same RNG seed with and
  without the change. The stored submaps of every level (terrain, furniture,
  traps, fields, items less their uids, spawns, vehicles) must match byte for
  byte, and the RNG must be left in the same place. An OMT's first generation
  can leave state that its next one reads, so comparisons start from the
  second, and the old path run twice must agree first.
- `lazy_level_caches_read_as_eager` (`[map][perf_equivalence]`) covers a
  scratch map dirtied before it had caches, plus levels with a clean cache
  dirtied singly and from above. Every level must read dirty with empty
  vehicle lists either way. Two injected bugs (skipping levels that have a
  cache) fail it.

## Numbers

`perf_travel_walk`, fresh-ground leg (50 steps), ms per step. Interleaved
A/B across processes: for each of 3 reps, seed 42 before, seed 42 after,
seed 7 before, seed 7 after. "Before" is `CATA_MAPGEN_EAGER_CACHES=1`. Values
are listed rep 1 / rep 2 / rep 3.

| seed | stat | before | after |
|---|---|---|---|
| 42 | p50 | 30.1 / 23.4 / 23.8 | 19.2 / 19.7 / 18.6 |
| 42 | p95 | 222 / 64.1 / 63.5 | 51.3 / 53.1 / 49.5 |
| 42 | p99 = max | 469 / 407 / 401 | 390 / 402 / 377 |
| 7 | p50 | 46.4 / 47.4 / 44.6 | 43.8 / 39.5 / 38.6 |
| 7 | p95 | 165 / 193 / 174 | 163 / 144 / 143 |
| 7 | p99 = max | 1273 / 1209 / 1130 | 1222 / 1071 / 1070 |

How to read it:

- **p50 and p95 count as gains.** They drop by more than the run-to-run spread
  (leaving out rep 1, which ran first and was slow both ways): p50 23.4–23.8 →
  18.6–19.7 for seed 42 and 44.6–47.4 → 38.6–39.5 for seed 7.
- **Max is not a demonstrated gain.** It moves less than its spread for
  seed 42 (401–469 → 377–402) and only about as much as the spread for seed 7.
  The worst steps are mapgen of large blocks and, for seed 7, a new overmap
  (about 1.1–1.3 s), which this change doesn't touch.
- **Seed 7 differs from earlier runs** (where its max was about 116 ms), even
  with `--rng-seed` fixed. This run met a new overmap within the walk, and the
  earlier one didn't.

## Tried and dropped

- **Ocean and lake noise on worker threads.** `guess_has_lake` and the lake
  test in `place_lakes` are pure functions of seed and position, so worker
  threads gave identical overmaps and RNG streams. A new overmap was no faster
  (median 534 → 581 ms, seed 42; 403 → 445 ms, seed 7, both within noise),
  because the noise isn't where the time goes. Removed.

## Change: skip the safe-special lookups that can't succeed (kill switch `CATA_OVERMAP_SAFE_SCAN_FULL=1`)

`src/overmap.cpp` (`can_place_special`), `src/mapgen_perf.h`.

- **What it does.** For a special that spawns monsters, every candidate placement
  checks each tile within the spawn radius for a SAFE_AT_WORLDGEN special, with
  `overmapbuffer::overmap_special_at`. Each overmap already keeps
  `safe_at_worldgen`. Both writers of `overmap_special_placements`
  (`place_special` and loading a save) add every tile of a SAFE_AT_WORLDGEN
  special to it, and nothing ever removes from it. So a tile not in it can't
  hold one. The scan now checks that set first and skips the lookup otherwise.
- **What stays the same.** The loop, its order and its `get_existing` calls
  (which may load an overmap from disk) are unchanged. The answers are the
  same, so placements and RNG draws are too.
- **Test: `overmap_safe_scan_matches_full`** (`[overmap][perf_equivalence]`).
  - It covers every special with monster spawns, on an overmap with an
    `evac_center` force-placed. Positions are a coarse grid over the overmap
    plus a dense one around the evac centre, every direction, explored or not:
    `can_place_special` must answer the same both ways.
  - It also checks that the safe special alone refused some placements
    (`refused_by_safe > 0`), so the skipped path is exercised.
  - An injected bug (skip every tile) fails it.
- **Whole-overmap check.** `perf_overmap_generate` prints a digest of the
  serialised overmaps it generated. With `--rng-seed 7`, old and new give the
  same digest. With `--rng-seed 42`, 4 old-path runs and all 6 new-path runs
  give the same digest. One earlier old-path run gave a different one; that is
  run-to-run variation in the harness, not this change.

Numbers: interleaved A/B, 3 reps. `perf_overmap_generate` generates the
next 4 overmaps east; `perf_travel_walk` is the fresh-ground leg. Values are
listed rep 1 / rep 2 / rep 3.

| seed | measure | before | after |
|---|---|---|---|
| 42 | new overmap, median ms | 382 / 376 / 380 | 281 / 286 / 282 |
| 42 | new overmap, worst ms | 1457 / 1317 / 1333 | 961 / 846 / 927 |
| 7 | new overmap, median ms | 565 / 533 / 510 | 337 / 340 / 373 |
| 7 | new overmap, worst ms | 599 / 579 / 562 | 376 / 372 / 374 |
| 42 | walk p50 / max | 19.9-20.0 / 111 | 18.2-20.7 / 103-110 |
| 7 | walk p50 / max | 40.7-44.7 / 1166-1285 | 36.8-45.9 / 1084-1311 |

- **New overmaps count as a gain:** median 25–35% faster, worst 30–37%,
  well beyond the spread.
- **The walk does not, at either seed.** Its p50 and max move within the
  spread. Its worst step (seed 7, about 1.1–1.3 s) generates a new overmap
  where special placement isn't what dominates, so it's for a later pass.

## Left for later

- **The walk's worst step at seed 7** (a new overmap, about 1.2 s) needs its
  own profile: special placement is no longer the main cost there.
- **Mapgen proper** (jmapgen objects, item groups, nested chunks). Every change
  there must keep the RNG draws identical; nothing cheap and exact stood out
  in the profile.
