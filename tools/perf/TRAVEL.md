# Travel stutter: map shifts (personal fork)

Walking or driving one submap (12 tiles) makes `game::update_map` shift the
reality bubble. It scrolls the 11×11×21 grid of submaps, loads (or generates)
the new edge column, actualizes it, re-walks every item in the bubble, then
rebuilds the map caches. This note covers where that time goes and what was
changed.

## Timing scene

`tests/perf_travel_test.cpp` (hidden, `[.][perf][travel]`):

```bash
./tests/cata_test --rng-seed 42 "perf_travel_walk"
CATA_PERF_TRAVEL_AB=all ./tests/cata_test --rng-seed 42 "perf_travel_walk"
./tests/cata_test "perf_travel_items_scaling"
```

- `perf_travel_walk` finds the nearest town and walks 50 submaps east through
  it on fresh ground (mapgen). It then saves, which drops what's outside the
  bubble, walks back (loading from disk) and walks out again over ground still
  in memory. It reports the median, mean and worst ms per step.
  `--rng-seed` pins the world, so the same town comes back run to run.
  - `CATA_PERF_TRAVEL_AB=reconcile|transparency|uniform|all` adds an in-process
    A/B: 300 more steps over ground in memory, alternating old and new per step.
  - `CATA_PERF_TRAVEL_SHUTTLE=N` adds N passes back and forth, for profiling.
  - `CATA_PERF_TRAVEL_STEPS_DUMP=1` prints every step.
- `perf_travel_items_scaling` puts N items in the bubble (rocks, filled
  backpacks) and times steps back and forth, alternating old and new reconcile
  walks. It fits the exponent k of time against N.

Driving at speed shifts once per submap crossed, the same `update_map` path.
Its cost per shift is the walking cost plus the vehicle's own move, which
these changes don't touch, so it isn't timed separately.

## Where a step's time went (before)

perf, 150 steps through one town, ~30 ms per step on average:

| phase | share of `update_map` |
|---|---|
| cache rebuild after the shift (`build_map_cache`) | 44% |
| — of which transparency, all 21 levels | 17% |
| — outside + floor caches | 9% |
| — the avatar's view (`build_seen_cache`, vision session's area) | 6% |
| `map::generate` (fresh ground only) | 27% |
| `actualize` of the loaded column | 10% |
| `reconcile_loaded_items` (every item in the bubble, every shift) | 7–42%, grows with items |
| loading quads from disk (zzip read + JSON → items) | 8% on the walk back; zzip open + decompress ~1% |
| `temp_based_phase_change_at` + `add_tree_tops` (every tile of every level loaded) | 9% |

Worst steps on fresh ground (80–900 ms) come from mapgen of town blocks and
from generating a neighbouring overmap (`overmap::place_highways` →
`guess_has_lake`, ocean noise).

## Changes (each with a kill switch, each exact)

1. **Reconcile walk** (`src/map_items.cpp`, `src/reconcile_walk.h`; kill switch
   `CATA_RECONCILE_FULL_WALK=1`).
   - After every shift, `reconcile_loaded_items` built an `item_location` and
     made a `std::function` call for every item in the bubble, on all 21
     levels. Only crafts and items holding a wakeup entry can do anything
     there. For any other item, `rebuild_for_item` erases keys that don't
     exist, then cleans a heap top that every queue operation already leaves
     live.
   - The fast walk visits items with the plain pointer visitor, in the same
     order and through the same CONTAINER-only pockets. It builds a location
     (with its whole parent chain) only for an item that has work.
   - It skips empty tiles before building their `map_cursor`, and drops to the
     old walk if a test registered a wakeup producer.
   - Test: `reconcile_fast_walk_matches_full_walk`
     (`[item_wakeup][craft][perf_equivalence]`). Crafts on tiles and inside
     nested bags, and plain items holding stale wakeup entries, are reconciled
     both ways, additive and full rebuild. The serialised queue, its dump and
     stats, the craft index records and the crafts' stamped env checks must
     match. An injected bug (stale entries ignored) fails it.
2. **Shift keeps the transparency caches** (`src/map.cpp`, `src/game.cpp`,
   `src/map_shift_caches.h`; kill switch `CATA_SHIFT_TRANSPARENCY_REBUILD=1`).
   - What `map::shift` now moves with the map: the transparency, sight and
     their bitset caches, the outside and vehicle inputs they were built from,
     and their dirty bits.
   - Only the submaps it loads are marked dirty. `loadn` keeps every other
     effect of the level-wide dirtying (lightmap, geometry revision, scene
     pending). `update_map` invalidates everything as before except those
     dirty bits.
   - The existing input comparison then rebuilds any submap whose outside or
     vehicle input changed, since the outside cache is still rebuilt in full.
   - Everything that keys on transparency is told it changed (sight revision
     bumped, vision copies all dirty, reachability invalidated), as the full
     rebuild nearly always did. These may now recompute where the old code
     happened not to, with the same result.
   - `lightmap.cpp`, where the transparency build lives, is unchanged.
   - Test: `shift_keeps_transparency_matches_rebuild` (`[map][vision][perf_equivalence]`).
     Each step of a town walk (diagonals, a 2-submap jump, fresh ground, then
     back over ground loaded from disk) is checked against a full rebuild in
     the same state. On all 21 levels, these must match bit for bit:
     transparency, sight, both bitsets, vision copy, outside, floor, sunlight,
     light and the avatar's view. Injected bugs (wrong bit direction; new
     submaps not marked) fail it.
3. **Uniform submaps in the outside and floor builds** (`src/map_architectural.cpp`;
   kill switch `CATA_SCENE_UNIFORM_OFF=1`).
   - A uniform submap has one terrain and no furniture. If that terrain marks
     nothing (not INDOORS, or has a floor), one check replaces 144 per-tile
     checks; otherwise the tiles are checked as before. Most sky and rock
     submaps are uniform.
   - Test: `scene_uniform_shortcut_matches_per_tile` (`[map][perf_equivalence]`).
     Both caches and `no_floor_gaps` are built both ways on every level of a
     town. An injected bug fails it.
4. **Two per-tile loops in `loadn`**, with no switch: same calls, reordered.
   - `temp_based_phase_change_at` converted the tile to absolute coordinates
     before its early return. It now does so after.
   - `add_tree_tops` built `std::string( "EMPTY_SPACE" )` and converted int to
     string ids per tile. It now uses one static name and the terrain by int id.

## Numbers

`perf_travel_walk`, ms per step, same world (`--rng-seed`). "Before" has the
three switches off; the change in item 4 has no switch and is on in both.

| leg | seed 42 before | seed 42 after | seed 7 before | seed 7 after |
|---|---|---|---|---|
| fresh ground, median | 32.9 | 20.6 | 39.3 | 28.8 |
| fresh ground, worst | 399 | 424 | 434 | 418 |
| loaded from disk, median | 36.6 | 19.7 | 37.0 | 24.9 |
| loaded from disk, worst | 196 | 173 | 419 | 400 |
| in memory, median | 26.5 | 14.3 | 28.0 | 17.9 |
| in memory, worst | 37.7 | 19.3 | 49.4 | 29.4 |

In-process A/B (`CATA_PERF_TRAVEL_AB=all`, seed 42, 150 alternating steps
each): median 29.8 → 17.8 ms, worst 43.4 → 24.5 ms.

Items in the bubble (`perf_travel_items_scaling`, median ms per shift):

| items | full walk | fast walk |
|---|---|---|
| 2,000 | 23.2 | 20.5 |
| 8,000 | 25.2 | 22.1 |
| 32,000 | 33.7 | 28.8 |
| 128,000 | 58.3 | 45.6 |

Fitted k (time ∝ items^k): 0.22 old, 0.19 new. At 128k items the walk still
costs about 0.2 µs per item, for the pointer visit and pocket filter. Worst
steps on fresh ground are unchanged: they are mapgen and overmap generation
(see below).

## Looked at, not changed

- **Prefetching quads on a worker thread.** zzip open and zstd decompress are
  about 1% of a step on ground loaded from disk. The rest is JSON → items,
  which is game state and has to stay on the main thread. A prefetcher would
  save under 1 ms per step. The startup session's save-file prefetch could
  share an I/O helper if one is added later; none was added here.
- **Mapgen** (town blocks 80–300 ms): item group spawning (`put_into_container`,
  `_can_contain`) and `jmapgen_objects::apply`. Every change there has to keep
  the RNG draws identical. Left for a dedicated pass.
- **New overmap** (one spike per overmap region): `guess_has_lake` evaluates
  ocean noise over 180×180 tiles. It is already memoised per overmap. It is a
  pure function of seed and position, so it could be split across threads and
  give the same count. Not done.
- **Outside and floor caches moved with the shift** instead of rebuilt.
  Vehicles mark both caches on every build and never clear old marks; a full
  rebuild clears them. Moving the caches would keep stale marks from vehicles
  that have since moved, unless a pure copy without vehicle marks were kept.
  Not done.
- `build_seen_cache` after the shift belongs to the vision work.
