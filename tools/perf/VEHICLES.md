# Per-turn cost of vehicles

Scope: what vehicles cost every turn, parked or moving. Out of scope: map
shifting and submap loading (travel stutter), fields, and lightmap.cpp
(including the field-of-view cast).

## Scenes

`tests/perf_vehicles_test.cpp`, hidden. Each scene is a cleared map with a
pavement road, two rows of walled houses and parked vehicles of mixed types
(car, SUV, pickup, motorcycle, bicycle, cube van), lightly damaged as mapgen
leaves them. The avatar stands still at the map centre, so the map never
shifts.

| scene | contents |
|---|---|
| `none` | town, no vehicles |
| `parked` | 50 parked vehicles (`CATA_PERF_VEH_PARKED`, up to ~170) |
| `drive_empty` | one car cruising east on an empty dirt road |
| `drive` | `parked` plus a car cruising along the road; the road is too narrow for the vans, so it rams parked ones |
| `big` | RV, school bus, semi truck, parked |
| `big_drive` | RV and school bus parked, a semi truck cruising |

A cruising vehicle has no driver (`IN_CONTROL_OVERRIDE`, as
`vehicle_efficiency_test` does). Near the east edge it is put back west
between turns, outside the timed region.

```bash
./tests/cata_test "perf_vehicle_scenes"
```

```bash
CATA_PERF_VEH_SCENES=parked CATA_PERF_VEH_PARKED=150 CATA_PERF_VEH_TURNS=200 ./tests/cata_test "perf_vehicle_scenes"
```

```bash
./tests/cata_test "perf_vehicle_fastpaths_ab"
```

The first runs every scene. The second runs one scene at a given size. The
third runs each scene with the fast paths off, then on, in one process.
Columns are ms per turn of `game::do_turn()`: the median and mean, then the
mean of each phase. The `vehmove` sub-phases (`veh_gain_moves`, `vehproceed`,
`veh_idle`, `veh_off_map_grid`, `veh_appliance_grid`, `veh_cache_vzones`) are
new `cata_timer`s in `map::vehmove()`.

## Results

Kill switches off ("old") vs on ("new"), one process each, 200 turns. Each
figure is the median of three alternating runs. Times are ms per turn on a
shared 4-core Linux VM. Run-to-run noise is about ±10%: the empty `none` scene
moved by 12%.

| scene | vehicles / parts | turn median old → new | vehmove | build_map_cache | process_items |
|---|---|---|---|---|---|
| none | 0 / 0 | 0.091 → 0.080 | 0.003 → 0.003 | 0.001 → 0.001 | 0.000 → 0.000 |
| parked | 52 / 4,088 | **1.134 → 0.812** | 0.385 → 0.289 | 0.211 → 0.130 | 0.240 → 0.157 |
| parked, 150 | 157 / 12,248 | **3.33 → 2.88** | 1.163 → 1.092 | 1.101 → 0.944 | 0.784 → 0.629 |
| drive_empty | 1 / 91 | 0.128 → 0.116 | 0.106 → 0.098 | 0.136 → 0.117 | 0.005 → 0.004 |
| drive | 53 / 4,179 | 1.470 → 1.434 | 0.706 → 0.745 | 0.402 → 0.370 | 0.239 → 0.208 |
| big | 3 / 533 | 0.214 → 0.192 | 0.038 → 0.034 | 0.030 → 0.020 | 0.017 → 0.013 |
| big_drive | 3 / 533 | 0.215 → 0.197 | 0.090 → 0.086 | 0.126 → 0.118 | 0.013 → 0.010 |

So a parked vehicle costs about 20 µs per turn before and about 15 µs after.
That's roughly 0.3 ms saved per 50 parked vehicles. The phases the changes
touch drop by 25–40% (vehicle item processing, the vehicle part of
`build_map_cache`) and by 5–25% (`vehmove`). Moving vehicles gain little:
their cost is collisions and what a move invalidates (below).

## Where the time goes

Parked, 150 vehicles, new paths, `perf` samples under `game::do_turn`:

| | share of the turn |
|---|---|
| `map::vehmove` | 32% |
| … `vehicle::idle` (fuel, power, `has_parts` scan, turrets) | 7.8% |
| … `resolve_off_map_grid_generation` (power networks; battery level of every vehicle) | 5.1% |
| … `vehicle::slow_leak` (damaged tanks really leak: items added) | 4.8% |
| … `vehproceed` (every parked car gets `act_on_map()` → `stop()`) | 3.8% |
| … `gain_moves` (incl. `check_falling_or_floating`) | 3.8% |
| … `recalculate_enchantment_cache` | 2.4% |
| `map::process_items_in_vehicles` | 14.6% |
| `map::do_vehicle_caching` (every part, every turn, in `build_scene_caches`) | 8.7% |
| `map::build_seen_cache` (FOV recast: an idling car's exhaust smoke) | 13.2% |
| `scent_map::update_fast` (`scent_blockers` → `get_vehicles()`) | 10.5% |

The FOV recast in the parked scenes comes from the few vehicles that spawn
with their engine running: their exhaust smoke changes transparency. That's a
genuine change, handled in fields/lightmap code.

Moving (`drive`, old paths): 36% of the turn is the FOV recast
(`build_seen_cache`, lightmap.cpp) a vehicle move causes. Collisions
(`vehicle_vehicle_collision`, `damage_all`) take about 6%, `move_vehicle`
about 4%, and the vehicle cache rebuild about 5%.

## Changes

Each fast path has an environment kill switch. Tests flip the same switches
in-process with `vehicle_perf::set_all()` (`src/vehicle_perf.h`).

1. **`has_part()` / `has_parts()` test bitflags** (`CATA_NO_VEH_FLAG_BITS`).
   These scan every part of a vehicle. `idle()` calls
   `has_parts( { "STEREO", "CHIMES", "CRASH_TERRAIN_AROUND" } )` for every
   vehicle every turn, `act_on_map()` does the same with four more flags, and
   item processing checks `has_part( "E_HEATER" )`. Each check looked a string
   up in the part type's `std::set<std::string>`. The eight flags now have
   `vpart_bitflags`. Any flag name that has a bitflag is tested as a bit, with
   the same scan and the same early exit. Exact because `vpart_info::finalize()`
   derives every bitflag from the string flags.
   `vpart_bitflags_mirror_string_flags` checks that for every loaded part type
   and every flag name with a bitflag.
2. **`idle()` skips the "player at the controls" scan for vehicles without
   turrets** (`CATA_NO_VEH_LAZY_CONTROLS`). `get_parts_at( player, "CONTROLS" )`
   scanned every part of every vehicle every turn. Only the turret loop reads
   the result, and the lookup has no side effects.
3. **Vehicle item processing skips the recharger lookup when a vehicle has no
   recharger** (`CATA_NO_VEH_RECHARGE_SKIP`). `process_vehicle_items()` called
   `part_with_feature( part, VPFLAG_RECHARGE )` for every cargo part: a
   `std::map` lookup of the mount, then a scan of its parts. One scan of the
   vehicle's parts, removed and fake ones included, now tells whether that
   lookup can find anything.
4. **`do_vehicle_caching()` computes each part's position once**
   (`CATA_NO_VEH_CACHING_POS_ONCE`). It used to compute `bub_part_pos()` up to
   three times per part per turn. It now uses the vehicle's position plus the
   part's offset, which is how `bub_part_pos()` is defined.
5. **Determinism fix, not a speed-up: run-independent vehicle order**
   (`CATA_NO_VEH_STABLE_ORDER`).
   - `map::move_vehicle()` grouped the vehicles one move collides with in a
     `std::map<vehicle *, …>`, so their damage rolls ran in heap-address order.
     They now run in the order the collision scan met them.
   - `rebuild_vehicle_level_caches()` re-adds vehicles to the part cache from
     `std::set<vehicle *>`. Where vehicles overlap (they do after a split at
     spawn or a crash), the last one added owns the tile in `veh_at()`. It now
     adds them in the same position order `vehmove()` uses.

   This changes which (equally valid) outcome a given seed produces, and only
   where vehicles collide with several vehicles at once or overlap. I found
   both by reading the code where a divergence trace pointed, the same class
   of bug as the vehicle order in `vehmove()` (DETERMINISM.md). I haven't
   shown either one causing a difference between two processes, because
   address order usually comes out the same in two processes. Both are on in
   both arms of the equivalence checks.

## Round 2 (after the batch A merge)

6. **Part accessors inline in `vehicle.h`** (compile-level, so there's no
   runtime switch). Inlined: `vehicle_part::info()`, `vehicle::part()`,
   `part_count()`, `part_count_real_cached()`, `pos_abs()`, and the plain and
   with-fakes part range filters (`matches()`). The bodies are the same code;
   only the out-of-line calls go. The feature range filters stay in
   `vehicle.cpp`, because `vehicle.h` doesn't include `veh_type.h`. Before this,
   the iteration helpers were the largest self costs:
   `vehicle_part_with_fakes_range::matches` 7.0% and `vehicle_part::info` 5.3%
   of the turn at 150 parked vehicles.
7. **`scent_blockers()` without `get_vehicles()`** (`CATA_NO_VEH_SCENT_WALK`).
   It visits the same submaps in the same order with the same `sm_pos.z()`
   fix-up, but builds no list and takes each part's position from its
   vehicle's. The scent algorithm is unchanged.

Measured. Two binaries: main at `fa5dcc1f` vs this branch. The parked scenes
behave the same in both. For `drive` they don't, because the harness fix below
changes how its crash plays out, so `drive` is compared only within one
binary.

| | main | this branch, scent walk off | this branch |
|---|---|---|---|
| parked 50, turn median (median of 8 runs) | 0.984 | 0.883 | 0.899 |
| parked 150, turn median (median of 8 runs) | 2.919 | 2.486 | 2.599 |
| parked 150, CPU samples in `do_turn` over 800 turns (`perf`, 4 kHz) | 11,804 | | 10,594 (−10%) |
| `scent.update`, parked 50 / 150 (ms, 4 runs each) | | 0.11 / 0.28 | 0.10 / 0.26 |

The sample count is the steadier figure. The turn medians move by ±10% between
runs on this VM. The scent walk saves about 5% of the scent update: walking the
submaps was cheap, and the per-part loop and the scent algorithm itself are the
cost.

#### Variance (p50/p95/p99/max)

Interleaved runs: main at `fa5dcc1f` built with this branch's test file, then
this branch, alternating, 4 processes each. 300 turns per scene. Values are ms
per turn: the median over the 4 runs, with the min–max across runs in
brackets.

| scene | | main | this branch |
|---|---|---|---|
| parked 50 | p50 | 0.961 [0.784–1.032] | 0.869 [0.767–0.894] |
| | p99 | 1.578 [1.004–2.508] | 1.244 [0.956–1.294] |
| | max | 2.005 [1.014–3.569] | 1.396 [0.968–3.907] |
| parked 150 | p50 | 2.604 [2.363–3.019] | 2.555 [2.181–3.066] |
| | p95 | 5.597 [5.154–6.613] | 5.378 [4.949–8.563] |
| | p99 | 6.034 [5.360–8.461] | 6.828 [5.167–9.318] |
| | max | 6.236 [5.408–8.741] | 8.172 [5.212–9.826] |
| drive (crash) | p50 | 1.488 [1.127–1.570] | 1.245 [1.125–1.302] |
| | p95 | 2.063 [1.436–3.068] | 1.599 [1.380–1.873] |
| | p99 | 5.076 [4.461–5.996] | 4.736 [4.419–4.922] |
| big_drive | p50 | 0.205 [0.166–0.251] | 0.161 [0.145–0.179] |
| | p99 | 4.486 [3.401–4.989] | 4.061 [3.302–4.859] |

By the standard that a gain must exceed the run-to-run spread, none of these
wall-clock differences counts: in every scene the ranges overlap. The
fixed-frequency CPU sample count (−10% at 150 vehicles) is the steadier
evidence. The parked 150 p99/max read higher on this branch (+13%/+31% on the
medians), but within a spread of 5.2–9.3 ms in both builds, so they show no
regression either way. Both builds have the same periodic spikes: at 150
vehicles, p95 is about twice p50. The scent walk's 0.01–0.02 ms is below the
spread and doesn't count on its own.

### Harness fix: leftover sounds

The car scenes didn't reproduce in-process, and one in a few cross-process
checks failed. Both had one cause: sounds queued before the scene was built.
They come from the previous scene, or from data verification at startup, which
runs only when the verification stamp doesn't match (the first run after a
build). Turn 1 then processed those sound markers, which drew extra random
numbers. `game::setup()` clears sounds when a real game starts, so the game
itself is unaffected. The scenes now reset sounds and scent as the game does.
With that, all four scenes (`parked`, `drive_empty`, the crash pile-up in
`drive`, `big_drive`) match fast paths off vs on in-process, over 100 turns.
A process that ran verification (`CATA_NO_VERIFY_STAMP=1`) and one that
didn't give identical digests.

### Looked at, left alone

- **`recalculate_enchantment_cache`** (3% at 150 vehicles): a loop over every
  part's (nearly always empty) enchantment list. Skipping it needs a
  per-vehicle index of enchanted parts kept up to date by `refresh()`. Between
  a part change and the next `refresh()`, the index would be stale, so it isn't
  provably exact.
- **`check_falling_or_floating`** (in `gain_moves`, 4%): it checks terrain
  support under each wheel every turn. Caching it needs invalidation on any
  terrain or furniture change under or below the wheels.
- **`slow_leak`**: the cost is real leaks (items added).
- **The rest of `idle()`**: fuel, power and alternators are real work.
- **`vehicle::lights()`**: already tests the cheapest condition first.

## Equivalence

- **`vehicle_fastpaths_match_reference`** (`[vehicle][perf_equivalence]`, runs
  in the normal suite). For `parked`, `drive_empty`, `drive` and `big_drive`,
  25 turns (also run at 100), it compares fast paths off vs on, plus a second
  run of each. Each
  turn's digest covers:
  - every vehicle in position order: position, facing, turn direction,
    velocity, cruise velocity, `of_turn` and its carry, engine, skidding;
  - every part: type, mount, damage, charge, enabled, broken, and cargo items
    with charges;
  - terrain, furniture and item counts under each vehicle and along the road,
    and scent along the road;
  - the next RNG value.
- **`tools/perf/vehicle-equivalence.sh [turns] [seed]`** runs
  `perf_vehicle_digests` in three processes with one `--rng-seed`: switches
  off, on, and on again. It requires the two "on" runs to match (same-seed
  check) and "off" to match "on". It covers all five vehicle scenes, the
  crash pile-up in `drive` included. Result: identical over 300 scene-turns
  (60 turns × 5 scenes) with seeds 7 and 11.
- **`vpart_bitflags_mirror_string_flags`**: see change 1.
- All 138 `[vehicle]` test cases pass (542,696 assertions).

### Harness notes

- Car scenes not reproducing in-process: leftover sounds, fixed in round 2
  (above).
- `set_time_to_day()` keeps the day it finds, so each rebuilt scene started
  later in the year (weather, solar charging). The scenes use a fixed date.
- `place_player()` anywhere but the map centre recentres the map, so each
  scene started at a different place. The avatar stands at (60,60).

## Not done, and why

- **`act_on_map()` → `stop()` for every parked vehicle every turn** (3.8%).
  `gain_moves()` gives a stationary vehicle `of_turn = .001`, so
  `vehproceed()` picks each parked car once per turn. `stop()` then walks all
  its points and marks them dirty in the map-memory cache. Skipping that
  changes when map memory refreshes those tiles, so it isn't provably exact.
- **Power networks** (`resolve_off_map_grid_generation`, 5%). The battery
  level of every vehicle is recorded every turn, and the networks are saved
  with the game, so computing them lazily would change saved state.
- **FOV recast after a vehicle moves**: lightmap.cpp, out of scope here.
  `on_vehicle_moved()` marks whole levels dirty, but the cast itself, not the
  invalidation granularity, is the cost.
- **`scent_blockers()` calls `get_vehicles()`**: done in round 2 (change 7).
