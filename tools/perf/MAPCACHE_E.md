# Batch E: map caches kept across turns (personal fork)

Scope: `map::build_map_cache`, the per-turn map cache rebuild (2.0 ms/turn in a
real 808-turn play profile with 15 mods, the largest per-turn item). Batch D
(MAP_CACHES.md, FOV.md, FLAT_FIELDS_RESULTS.md, LIGHTING_PARALLEL.md) made each
rebuild cheaper. Batch E looks for work repeated turn after turn on unchanged
inputs.

Both caches here are **experimental and off by default**. Turning every batch E
cache on by default is one line: `mapcache_e_default_on = true` in
`src/mapcache_e.h`. Each has a switch on the in-game page (Debug menu → Info →
Performance switches) and a Verify mode (Verify caches).

| switch | what it keeps | default |
|---|---|---|
| `CATA_SEEN_CAST_MEMO=1` | the avatar's 3D sight cast, per segment, while the avatar stays on one tile | off |
| `CATA_LEVEL_REACH_SCAN=1` | (no state) a faster exact test for "does the view reach this level" | off |

## 1. Where the time goes

`do_turn` calls `build_map_cache( z, true )` (no lightmap) once per turn:
`build_scene_caches` (outside, floor, vehicle, transparency caches), the vision
overlay, the avatar's and cameras' sight casts (only when something marked them),
the light-source list, `refresh_vision_levels`.

Profiles (`perf record -g`, frame pointers, the user's mods present in the
repository: magiclysm, xedra_evolved, mindovermatter, no_npc_food,
personal_portal_storms, package_bionic_professions, bombastic_perks,
perk_melee_system, MMA, Tamable_Wildlife, translate_dialogue; `stk_eoc` is not in
the repository), share of `build_map_cache` in `game::do_turn`, and its parts:

| scene | build_map_cache / do_turn | biggest parts of build_map_cache |
|---|---|---|
| quiet town (bench) | 2.4% | transparency 63%, vision overlay 9%, light-source list 12% |
| fight (bench) | 0.5% | sight cast 44%, copies 25% |
| burning town (bench) | 7.8% | transparency 45%, `refresh_vision_levels` 20%, outside 11%, floor 6%, sight cast 6% |
| burning town + 200 monsters | 3.9% | transparency 34%, `refresh_vision_levels` 30%, memset 12%, outside 8% |
| 1 h wait (bench) | 1.2% | transparency 21%, monster luminance 21%, cameras 10% |
| **real town, standing** (new scene) | **25%** | **sight cast 80%**, `refresh_vision_levels` 7%, transparency 3%, vehicles 2% |
| **real town, walking** (new scene) | **42%** | **sight cast 87%**, `refresh_vision_levels` 7%, memset 3%, transparency 1% |

The bench scenes are built on a cleared map at one level, so they hardly ever
recast the view. The new scenes (`tests/mapcache_e_bench_test.cpp`,
`mapcache_e_bench`) put the avatar in a generated town (buildings over several
levels, parked cars, monsters) and either stand or walk: there `build_map_cache`
is 2-4 ms on the turns it recasts, as in the user's profile, and nearly all of it
is the avatar's 3D sight cast (`build_seen_cache` → `cast_zlight`; about 75% of
the cast is the upward segments through the open sky).

### Why each part is or isn't an across-turn candidate

- **Sight cast, avatar standing** (80% standing): **yes, done** (section 2). The
  view is recast whenever a tile it reached changes (a door, smoke over a
  chimney, a monster opening something, a floor cache rebuilt). The cast is a
  pure function of the origin and two arrays per level, and it splits into 24
  independent segments merged by max, so a change in one place only needs the
  segments whose region holds it.
- **Sight cast, avatar walking** (87% walking): no. The origin changes every
  step, so every cell can change. What stays the same is the geometry of the
  sky above the highest built level; an exact shortcut for uniform open-air
  levels inside the cast would be a within-cast change (batch D style), not an
  across-turn cache. Recommended as the next item if walking is to get cheaper.
- **`refresh_vision_levels`** (7%, 20-30% in burning towns): it asks, after
  each cast, whether the view reaches each level below the avatar, and scans a
  whole level cell by cell when it does not. It is already remembered per cast;
  the scan itself is the cost: **done as a stateless exact speedup**
  (section 3).
- **Transparency** (1-3% in the real town; 34-63% in the bench towns): already
  incremental across turns per submap (batch D: dirty bits, input copies). In a
  burning town smoke changes most submaps every turn; a per-tile dirty map would
  cut the rebuild to the changed tiles. Not done: the writers mark it through
  `set_transparency_cache_dirty( p )` but several mark whole levels or
  submaps directly, and there is an open Verify finding against this very cache
  (a gas field changing without a dirty mark, SWITCHES.md "Open findings"):
  finer tracking on top of an input that is sometimes missed would be risky.
  Fix that finding first.
- **Outside and floor caches** (11% + 6% burning town, under 1% elsewhere):
  rebuilt for the whole level whenever terrain on it changes. A per-submap
  rebuild is possible, but vehicles write into both caches and never clear their
  marks (MAP_CACHES.md), so an exact incremental rebuild must also redo every
  tile a vehicle ever marked. Small win outside burning towns; not done.
- **Vehicle caching** (2% standing): every vehicle part writes the same values
  each build; skipping unchanged vehicles needs a per-vehicle key that costs
  about what the writes do. Not done.
- **Light-source list** (12% quiet town, ~1% real town): compares every light
  source with last turn's, which is already the across-turn check.
- **Sunlight, lightmap**: not built by `do_turn` (`skip_lightmap`); sunlight is
  already incremental (MAP_CACHES.md); the lightmap rebuilds only levels whose
  sources or scene changed.

## 2. Sight cast memo (`CATA_SEEN_CAST_MEMO`)

`map::cast_avatar_sight` (src/lightmap.cpp), state `seen_cast_memo`
(src/seen_cast_memo.h), segments in src/shadowcasting.cpp
(`cast_zlight_segments_logged`, `zlight_segment_reads`).

**What it remembers** (only for the avatar's cast; cameras and mirrors are cast
as before):

- the key: origin, map position (`abs_sub`), offset distance, up/down;
- for each of the 24 segments of `cast_zlight`, the log of every cell it wrote
  (value) and every cell it read without writing (a floor hides it; logged with
  a negative value, which a max-replay ignores);
- per level, a box around every cell any log holds (what the cast read);
- copies of the inputs the logs were made from: per level the avatar's
  transparency (`vision_transparency_cache`) and `floor_cache`;
- "cold" grids: the max-merge of the segments no recast has redone yet.

**How a recast uses it** (only when `build_map_cache` decides to recast, exactly
as before; the memo never adds or skips a recast):

1. Same key and a valid log: compare the inputs with the copies inside the
   boxes (transparency at a cell; a floor at a cell gates the cell under it and
   its own cell). Each changed cell selects the segments whose region holds it.
2. Copy the cold grids into the seen caches, cast the selected segments again
   (logging), replay the logs of the other recently-redone ("hot") segments. The
   result is the max over all segments' writes from the solid fill, as the full
   cast's.
3. If more than a third of the segments must be redone, cast plainly instead and
   pause logging for 2, 4, ... 64 casts (a burning town, a fight).
4. A different key: if the avatar is still on the tile of the previous cast,
   cast with logging (the next recast here can be incremental); otherwise cast
   plainly (walking pays nothing).

**Why it is exact.**

- `cast_zlight` runs 24 segments that share nothing that affects output: each
  starts from its own span list, and the shared `calc_cache` returns exactly
  `calc( numerator, cumulative, dist )`. Every output write is
  `out = max( out, value )` from the solid fill, so the result is the max over
  all writes, in any order (the fill is +0.0 and every value is positive or a
  negative read marker, so no ±0 ordering question arises).
- A segment's writes depend only on the origin, offset, and the transparency and
  floor of the cells it visits: its traversal branches only on those.
  `zlight_segment_reads` is a superset of a segment's region, derived from the
  loop bounds (lateral: 1 ≤ dy, 0 ≤ dx ≤ dy, 0 ≤ dz ≤ dy; straight: 1 ≤ dz,
  0 ≤ dx, dy ≤ dz; `first_not_before` ≥ 0 and `clip_to_bounds` only narrow).
- A segment not redone has every cell it read unchanged since its log: all its
  cells lie in the boxes (boxes only grow until the next full logged cast), every
  recast compares all cells in the boxes, and any changed cell redoes the
  segments reading it. Cells that enter a box take the current inputs into the
  copies at that moment (what the redone segment read), so a later change back
  to an old value is still seen.
- Nothing has to report changes: the memo compares the inputs themselves, so it
  holds whatever wrote them (terrain, furniture, fields, vehicles, the outside
  cache, weather, the crouching overlay, map shifts, z-level changes, loading,
  debug edits, `level_cache::clear`). The writers of the two inputs, for the
  record: `build_transparency_cache` and `build_vision_transparency_cache`
  (transparency, from terrain, furniture, fields, vehicle opacity, the outside
  cache, the weather's sight penalty, the observer's cover overlay),
  `build_floor_cache` and `do_vehicle_caching` (floors, boardable parts, roofs
  over vehicles), map shifts (caches moved with the map), `level_cache::clear`.
- Switching it off leaves the memo as it is; switching it back on is safe for
  the same reason.

**Verify.** With Verify caches on, every incremental cast is followed by the
plain `cast_zlight` into scratch grids and every cell of every level is compared
bit for bit (`seen cast memo / cast`). No random numbers are touched.

**Invalidation points.** The key (origin, `abs_sub`, offset, direction) — a map
shift or z-level change changes it; a full logged cast resets the logs, boxes,
hot set and copies; the back-off drops the log (`valid = false`).

**Memory.** About 6 MB while on (input copies 1.8 MB, cold grids 1.4 MB, logs
about 300k entries × 8 bytes); nothing while off. The first logged cast in a
session pays the page faults for it (a one-off spike of a few ms).

## 3. Level reach scan (`CATA_LEVEL_REACH_SCAN`)

`map::level_reached_by_cast` (src/map_visibility.cpp). The answer is whether any
cell of the level's seen or camera cache is above zero. The fast scan ORs the
bit patterns of blocks of 256 cells (vectorises) and tests cells one by one only
in a block with a bit set; a float above zero always has a bit set, so the
answer is the same. It keeps no state (the answer was already remembered per
cast generation). Verify: the cell-by-cell scan on every scan
(`level reach scan / reached`).

## 4. Tests

- `[mapcache_e]` (`tests/mapcache_e_test.cpp`): a town of houses over several
  levels (roofs, windows, a staircase, a basement), animals and a car; 160 turns
  of mostly standing while smoke and fire come and go near and far, a door opens
  and closes, walls and floors are removed and put back, the car drives, the
  avatar crouches, steps, takes the stairs up and down (z-level changes), walks
  far enough to shift the map and back, hours pass (day and night), and the map
  is saved and loaded again.
  - `mapcache_e_on_off_agree`: lockstep. After every turn with the batch E caches
    on, the view is recast with them off; every level's seen, camera and
    visibility caches must be identical. The memo must have done more than 10
    incremental casts.
  - `mapcache_e_verify_finds_nothing`: the same run with Verify caches on: no
    mismatch, and fewer segments redone than 24 per incremental cast.
  - Injected bugs (a quarter of the segments never redone) fail both: lockstep
    names the turns and levels, Verify counts 63 mismatches.
- `[random_actions]`: the registry role `experimental` counts as a fast path
  whose "on" is 1, so the fast / slow / verify runs include both switches.
- `[perf_switches]`: both entries are well formed, seeded from their variables,
  and flipped mid-run without changing the digest.
- Hidden: `mapcache_e_two_runs_agree` (`[.][mapcache_e_runs]`, the whole world
  digest of two runs, off then on) and `mapcache_e_off_off_agree`
  (`[.][mapcache_e_selftest]`). See Findings: back-to-back runs in one process
  are not reproducible with every cache off either, so the two-run comparison
  is not in the suite; the lockstep test compares within one run instead.

The equivalence tag set (`[mapcache_e],[eoc_fastpath],[perf_equivalence],
[flat_fields],[determinism],[load_equivalence],[scent],[npc_craft_cache],[lookup],
[fire],[names],[zones],[light],[vision],[weight],[perf_switches],[nutrient_memo],
[load_cache],[stats],[cache_verify],[random_actions]`) on the final build: all
300 test cases passed (497,105 assertions); the random-actions test warned about
the known open transparency finding (SWITCHES.md), nothing else. Earlier runs
of the same set hit two failures that the base commit 93347141, built the same
way, hits as well: `eoc_fastpaths_whole_run_matches_original` (its own "same
scene twice" check fails about 2 runs in 10 on base and branch alike) and a
segfault in `perf_draw_caches_burning_block` inside the whole set (it passes
alone; the segfault ends the run).

## 5. Numbers

All on a 4-vCPU cloud VM (Linux, gcc 13, `-O2`, frame pointers), with the
user's mods as above. "off" is both batch E switches off, "on" both on.

**Real town, in-process A/B** (`CATA_MCE_AB=1`: the switches alternate every 20
turns inside one run, so both modes see the same world; 400 turns per run, 5
runs; the median over runs of each run's statistic; ms per turn):

| scene | part | mean | p50 | p95 | p99 | max |
|---|---|---|---|---|---|---|
| standing, a puff of smoke every 3rd turn (`stand_smoke`) | build_map_cache | 1.556 → **0.596** (−62%) | 0.107 → 0.110 | 4.55 → **1.93** (−58%) | 5.24 → **2.19** (−58%) | 5.88 → **2.78** (−53%) |
| | do_turn | 3.18 → **2.25** (−29%) | 1.97 → 1.92 | 6.39 → **3.81** (−41%) | 7.69 → **4.50** (−42%) | 8.21 → 5.28 (−36%) |
| walking, mostly blocked in this town (`walk`) | build_map_cache | 0.955 → **0.538** (−44%) | 0.092 → 0.104 | 4.22 → **2.20** (−48%) | 5.13 → **2.98** (−42%) | 5.96 → 4.01 (−33%) |
| | do_turn | 2.98 → **2.52** (−16%) | 1.70 → 1.83 | 9.69 → **5.81** (−40%) | 12.5 → **9.0** (−28%) | 15.8 → 10.4 (−34%) |
| standing, quiet (`stand`) | build_map_cache | 0.281 → 0.242 (−14%) | 0.075 → 0.073 | see below | 5.17 → **3.33** (−36%) | 5.9 → 9.5 (+62%) |

Run-to-run range of the means: stand_smoke off 1.40-2.33 / on 0.54-1.20, walk off
0.77-1.67 / on 0.44-0.84: the gains are well outside the spread.

- In the quiet scene the view is recast on only a few turns, so its p95 is set
  by which 20-turn blocks those turns fall in: starting the alternation with
  the caches on (`CATA_MCE_AB_PHASE=1`) flips it (off 3.39 / on 0.16, against
  off 0.17 / on 1.05 the other way round), while the mean (−20 to −40%) and
  p99 keep their sign.
- The max of the quiet scene is the first logged cast of the session: the memo's
  6 MB are allocated and the logs grow (8.2-9.4 ms against a 4.3-6 ms plain
  cast). It happens once per session; later logged casts (stand_smoke, walk)
  stay under the plain cast's max.
- Walking with the avatar really moving every turn: every cast is plain (a new
  tile each turn), so the memo costs nothing and saves nothing; the level reach
  scan takes part of the 7% that `refresh_vision_levels` costs there.

**Bench scenes** (`bench_turns`, interleaved across processes off/on/off/on, 3
runs; 6 for quiet town; median ms per turn, change, and the off runs' spread):

| scene | mean | p95 | p99 | max |
|---|---|---|---|---|
| quiet town (6 runs) | 2.84 → 2.95 (+4.1%, ±9%) | +0.7% | −1.5% | +3.0% |
| fight | 7.03 → 7.11 (+1.1%, ±2%) | +10.7% (±6%) | +1.0% | −29% |
| burning town | 12.87 → 12.73 (−1.1%, ±11%) | −8.3% | −7.0% | −4.4% |
| burning town + 200 monsters | 22.72 → 21.17 (−6.8%, ±6%) | −13.6% | −6.7% | −4.3% |
| 2 h wait (per turn) | 0.914 → 0.958 (+4.9%, ±5%) | +0.4% | −4.9% | −15% |

None of these is outside its spread except the fight's p95; callgrind (below)
shows the fight's `build_map_cache` doing fewer instructions with the memo, and
`build_map_cache` is under 1% of a fight turn, so that is noise. A first
3-run pass showed quiet town +25%; 6 more runs gave +4.1% inside the spread.

**Instruction counts** (callgrind, system malloc build, `build_map_cache`
inclusive over 43 turns, memo off → on; before the level reach scan):

| scene | off | on | change |
|---|---|---|---|
| quiet town | 112,787,917 | 112,798,369 | +0.01% |
| fight | 32,777,763 | 25,080,432 | −23.5% |
| burning town | 479,564,363 | 484,954,387 | +1.1% |

The burning town's +1.1% is the memo comparing inputs and backing off where
smoke changes the view every turn; before the reach boxes and the back-off it
was +5-6% of the whole turn.


## 6. Findings for the main session

- **Crash: wound progression** (upstream bug, not batch E).
  `bodypart::add_or_worsen_wound` (src/bodypart.cpp) loops over a wound type's
  progressions; when two progress in one hit, the second iteration reads
  `get_wound( wd.type )` after the first removed it (null dereference). Seen in
  the real-town scene with monsters attacking; the bench avoids it with the
  DEBUG_NODMG trait.
- **Back-to-back runs diverge with every cache off.** The same scene run twice
  in one process (`CATA_MCE_SELFTEST_TURNS=160 ./tests/cata_test
  mapcache_e_off_off_agree`) differs in fields (then transparency, monsters,
  random numbers) in about half the runs, from turn 3 to 110; it also happens
  with ASLR off (1 in 8), and stops when the run writes dumps (timing). The
  random-number trace (`CATA_MCE_RNG_TRACE=pfx`, then
  `tools/perf/rng-trace-diff.sh` comparing the first two columns) points at
  `map::process_fields_in_submap` drawing for a different set of fields. Worth
  a look together with the open transparency finding in SWITCHES.md.
- **Generated worlds differ between test processes** even with `--rng-seed`:
  the town `closest_city` finds and whether `place_player_overmap` moves the
  avatar vary, which is why the real-town A/B is interleaved inside one process.

## 7. Measuring on the Mac

On the user's Mac (arm64, clang, 10 cores, TILES with the GPU renderer):

1. Build: `make -j10 RELEASE=1 TILES=1 SOUND=1 LOCALIZE=0 BACKTRACE=1 TESTS=1`
   (as for other perf work; `tools/perf/MAC_OPTLEVEL.md`).
2. Equivalence: `./tests/cata_test "[mapcache_e],[perf_switches],[random_actions]"`.
3. In-process A/B on the real town (switches alternate every 20 turns):
   ```
   MODS=--mods=magiclysm,xedra_evolved,mindovermatter,no_npc_food,personal_portal_storms,package_bionic_professions,bombastic_perks,perk_melee_system,MMA,Tamable_Wildlife,translate_dialogue
   for r in 1 2 3 4 5; do
     CATA_MCE_AB=1 CATA_MCE_TURNS=400 CATA_MCE_SCENE=stand,stand_smoke,walk \
       ./tests/cata_test --rng-seed 7 $MODS "mapcache_e_bench" | grep '^MCE'
   done
   ```
   Compare the `<scene> off` and `<scene> on` rows (build_map_cache and do_turn:
   mean, p50, p95, p99, max).
4. Bench scenes, interleaved across processes:
   `for r in 1 2 3; do for v in 0 1; do CATA_SEEN_CAST_MEMO=$v CATA_LEVEL_REACH_SCAN=$v CATA_BENCH_ONLY=quiet_town_turn,fight_turn,burning_city_turn,wait_8h_wall ./tests/cata_test $MODS bench_turns | grep BENCH; done; done`.
5. In the game: Debug menu → Info → Performance switches: turn on "Verify
   caches (all)" and the two batch E entries, play (stand near a fire or a
   chimney, open and close doors, walk, take stairs, drive), then check
   `debug.log` for `seen cast memo` or `level reach scan` mismatches. The
   profiling hooks' profile window shows `build_map_cache` per turn with the
   switches on and off.
6. If nothing shows up after some play, flip `mapcache_e_default_on` to `true`.
