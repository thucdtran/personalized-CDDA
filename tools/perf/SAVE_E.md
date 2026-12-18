# Batch E: saving and loading

Perf batch E looks at what saving and loading cost, with the user's mods
(magiclysm, xedra_evolved, mindovermatter, no_npc_food, personal_portal_storms,
package_bionic_professions, bombastic_perks, perk_melee_system, MMA,
Tamable_Wildlife, translate_dialogue; stk_eoc and Arcana are only on the Mac).
Ideas from Cataclysm-BN 0.14 (885cdffb known-missing map areas, e540cb6f parallel
overmap saves, f53334d6 no map load at the world origin, 492bec17 parse save
files from memory). BN's parallel overmap compression and skipping unchanged
files were already in this fork (`src/save_accel.*`, [README.md](README.md) §6).

Branch: `claude/perf-save-e`. Code: `src/save_e.{h,cpp}` (switches, counters),
`src/mapbuffer.{h,cpp}` (known-missing cache), `src/savegame.cpp` (overmap load
fast path), `src/map.cpp` (map load fast path), `src/game_io.cpp` and
`src/loading_ui.cpp` (load timings). Tests: `tests/save_e_test.cpp`, tag `[save_e]`.

| commit kind | what | switch | default |
|---|---|---|---|
| **across turns (cache, experimental)** | known-missing submaps | `CATA_SAVE_E_MISSING=1` turns it on | **off** |
| call-local fast path | overmap load: map data summaries per run | `CATA_NO_OVERMAP_LOAD_FASTPATH=1` turns it off | on |
| call-local fast path | map load: per-tile steps from the submap | `CATA_NO_LOAD_ACTUALIZE_FASTPATH=1` turns it off | on |
| logging only | loading screen time in the save load timings | none | - |

All are in the perf switch registry (debug menu → Performance switches). To turn
the experimental cache on by default, change `save_e::default_on` in
`src/save_e.h` to `true` (one line: the registry default, the environment seeding
and the tests' flip value all follow it).

## 1. Known-missing submaps (cache across turns, experimental)

### What was slow

`mapbuffer::lookup_submap`, `submap_exists` and `submap_exists_approx` go to disk
for every submap not in memory. Mapgen and `map::loadn` ask about every submap
of every level before generating an OMT (84 questions per new OMT, on 21
levels), the save load asks about every level of the bubble (most levels are
uniform sky or rock and never saved), and `overmap::is_omt_generated` asks per
OMT (special placement with `must_be_unexplored`). With compression on, each
question stats the region's zzip, maps it (open, mmap, read and checksum the
footer), and looks the entry up; with plain files, each question stats a file.
The answer is nearly always "not there", and the next question about the same
quad or region asks again.

### What it remembers

`mapbuffer::disk_index` (`src/mapbuffer.h`):

- `missing`: quads (OMT positions) the disk said are not there.
- `regions`: per region (segment), the set of quads it holds: the zzip's entry
  names (compressed) or the directory's file names (plain), parsed back to
  positions; or "no zzip / no directory". Filled from a zzip the lookup had
  opened anyway, or by listing the directory once after a miss.
- the context it was filled under: the active world (pointer and name), the
  dimension, the compression setting.

Only a definite "no such file / no such entry" is remembered. A failed read, a
zzip that does not open, a listing cut short, a path that exists but is not a
directory: nothing is remembered and the disk is asked as before.

### What invalidates it

| event | what is dropped |
|---|---|
| `save_quad` / `commit_quad` about to write or delete a quad (every map save path: accelerated and reference) | that quad and its whole region, before the write, so a write that throws leaves nothing stale |
| `mapbuffer::clear()` (world load, new game, dimension travel, main menu) | everything |
| the world, its name, the dimension or the compression setting differ from the context (checked on every use) | everything |
| the switch changes (`save_e::set_missing_cache`) | everything |

Nothing else writes map quad files while a game runs: quads are written only by
`mapbuffer`, and the debug "minimized archive" only reads them. A save that
creates an empty zzip for a region (opening it to check for an entry) does not
change any answer: an empty zzip holds no quads, as no zzip does.

### Why it is exact

A lookup the cache answers would have read the same disk the cache read, with
nothing written to that quad or region since (every writer drops it first), in
the same world, dimension and format. The answer the disk gives in that case is
"not there": `unserialize_submaps` returns `nullptr` before doing anything else
(no `generate_uniform_omt`, no skip-unchanged hash recorded),
`submap_exists_approx` returns false. So the same pointer or bool comes back, no
other state is touched, and no random number is drawn on either path. One side
effect the cache can skip: `zzip::load` rewrites a damaged footer. The first
question in a region still loads the zzip, so a damaged footer is repaired then,
as before; later loads would find it repaired.

Verify (`CATA_VERIFY_CACHES=1`): every "not there" the cache gives is checked
against the disk the way `submap_exists_approx` asks it; a difference is
reported as `known-missing submaps / quad`, the quad and region are dropped, and
the disk's answer is used.

### Tests (`./tests/cata_test "[save_e]~[perf]"`)

- `save_e_missing_cache_equivalence_compressed` / `_uncompressed`: a scenario
  run in two child processes (fresh game each, `--rng-seed 1`), cache off and on:
  walk 12 OMTs into new ground one step at a time and in jumps, save, three turns
  of field processing, come back (quads read back), load a far tinymap, save,
  drop everything and read the world back (cold cache), walk on, save. The trace
  (every probe of `submap_exists_approx` / `is_omt_generated` / `submap_exists`
  over blocks of quads at three levels, a hash of every bubble submap's saved
  text after each move, random draws after each step) and every map and overmap
  file's content must be identical. The disk is asked 51,629 times with it off
  and 1,106 times with it on (compressed), 33,588 and 588 (plain files).
- `save_e_missing_cache_verify_scenario`: the same scenario with Verify on finds
  no mismatch, checks something, and plays the same game as without Verify.
- `save_e_missing_cache_invalidation_*`: a quad never generated is missing and
  asked twice (second from the cache), a neighbour in the same region is
  answered by the region, then the quad is generated, changed and saved: it is
  read back from disk; `clear()` and the switch drop everything.

### Numbers

4-vCPU cloud VM (Linux, files in the page cache), `RELEASE=1` build with frame
pointers, user's mods, interleaved A/B (`perf_save_e_missing`, 7 rounds):

| scene | off p50 / p95 / max (ms) | on p50 / p95 / max (ms) |
|---|---|---|
| mapgen questions, 625 new OMTs × 21 levels × 4 submaps (52,500 `submap_exists`), compressed | 167.5 / 172.0 / 172.0 | 27.7 / 29.1 / 29.1 |
| the same, plain files | 156.1 / 181.7 / 181.7 | 29.2 / 39.1 / 39.1 |
| `is_omt_generated` over 60×60 OMTs, compressed (earlier build, 5 rounds) | 86.0 / 95.7 / 95.7 | 34.6 / 51.0 / 51.0 |

So one question costs about 3.2 µs from the disk and 0.5 µs from the cache
here. In whole scenes the gain is within the spread on this machine: walking
into new ground is dominated by mapgen itself (~150 ms per OMT here), and a cold
save load asks about 2,850 quads (about 9 ms of disk questions). Linux stats and
maps page-cached files cheaply; on macOS (APFS, slower syscalls) and on Windows
(antivirus scanning each open) each question costs more, which is where BN saw
64 s → 5.8 s entering an unexplored nuclear plant (its lookups were SQLite
queries). Measure on the Mac before deciding (steps below).

## 2. Save load

### Where the time went

The user's log (TILES, small save): whole save load 877 ms, named steps ~354 ms
(Character save 220-345, Finalizing 130). Two findings:

1. **About 500 ms is outside every step.** In `game::load` everything except the
   loading screen is inside a step: `loading_ui::show()` before each of the seven
   steps (redraws every UI and presents a frame) and `loading_ui::done()` after.
   In a TILES build the first `show()` also chooses the image (scans every mod's
   folder for its `loading_images`), decodes the PNG and uploads it as a texture.
   The curses build here draws nothing measurable, so this needs the Mac. The log
   now has that time as its own line, `(loading screen, between the steps)`, and
   a line per loading screen opened:
   `Load phase timings: loading screen for "...": choose N ms, image N ms (WxH), texture N ms`.
   Logging only. If it is the frames, the fix changes what the screen shows
   (fewer redraws), which is a visible change: not done without asking.
2. **Character save and Finalizing**: profiled (`perf_save_e_load`, cold: nothing
   of the world in memory, as from the main menu). Character save is mostly
   `load_map`; Finalizing is mostly `validate_npc_followers` →
   `get_npcs_near_player` → `get_overmaps_near` → `get_existing`, which reads the
   overmaps around the player from disk. Both were dominated by:
   - `overmap::unserialize` calling `set_passable( string_id )` for each of the
     680,400 tiles of each overmap read: tile → absolute coordinates → back to
     overmap coordinates, a placeholder lookup by string id, a shared_ptr store.
     About half the load.
   - `map::actualize` and the phase change pass in `map::loadn`, reading every
     tile of every level of the bubble through bubble coordinates (11×11
     submaps × 21 levels × 144 tiles) to find the few tiles that need work.

### Fixes (call-local, default on)

- **Overmap load** (`CATA_NO_OVERMAP_LOAD_FASTPATH`): the RLE loop stores the
  summary directly into `layer[z].map_cache[i][j]`, looked up once per run of the
  same terrain. Exact: `set_passable( string_id )` returns early only for a tile
  of another overmap (never here) and otherwise stores exactly that pointer.
  Test `save_e_overmap_load_fastpath_equivalence`: the same overmaps read from
  the same files on and off hold the same terrain and the same summaries
  (pointer for placeholders, bits for real summaries), compressed and plain.
- **Map load** (`CATA_NO_LOAD_ACTUALIZE_FASTPATH`): `actualize` reads furniture
  and terrain from the submap it works on, and calls each per-tile step (funnels,
  plants, fruit restock, sap, radiation scorch, cosmetic field decay) only when
  the test that step starts with can pass, read from the submap right before the
  call (so a change made by an earlier step on the same tile counts). The phase
  pass skips a tile with no recorded original terrain whose terrain has no phase
  method, which is where `temp_based_phase_change_at` returns. A skipped call
  would have returned at once: same changes, same order, no random draw skipped.
  Test `save_e_actualize_fastpath_equivalence`: plants, harvested trees, tapped
  maples, radiation, blood, funnels with buckets and shallow water are saved,
  left 140 days, loaded back and run five turns, in child processes with the
  fast path on and off: same submaps, random draws and save files (compressed
  and plain).

### Numbers

`perf_save_e_load`: `game::load` of a small save (a character near the world
origin, four overmaps around it), cold, 10 interleaved rounds, user's mods,
4-vCPU VM:

| configuration | p50 | p95 | p99 | max (ms) |
|---|---|---|---|---|
| all off (reference) | 2300.5 | 2576.2 | 2576.2 | 2576.2 |
| + overmap load fast path | 1472.2 | 1679.1 | 1679.1 | 1679.1 |
| + map load fast path | 1065.1 | 1220.3 | 1220.3 | 1220.3 |
| + known-missing cache | 1027.0 | 1080.6 | 1080.6 | 1080.6 |

−54% for the two fast paths. The known-missing cache's 38 ms is inside the
spread here. BN's f53334d6 (a reload of the map at the world origin while
reading the save) does not apply: this fork has no resizable bubble and loads
the map once, at the saved position.

What is left: reading the overmaps themselves (JSON parse, RLE runs, monster
groups) and the neighbouring overmaps `validate_npc_followers` loads (they stay
loaded, and later code relies on that, so they are not skipped).

## 3. Save cost after long exploration

(see the section filled in below)

## Measuring on the Mac

macOS arm64, clang, 10 cores, TILES build. Build as usual with tests, e.g.:

```bash
make -j10 RELEASE=1 TILES=1 SOUND=1 LOCALIZE=0 BACKTRACE=1 TESTS=1 RUNTESTS=0 \
  CXXFLAGS="-fno-omit-frame-pointer"
MODS=magiclysm,xedra_evolved,mindovermatter,no_npc_food,personal_portal_storms,package_bionic_professions,bombastic_perks,perk_melee_system,MMA,stk_eoc,Tamable_Wildlife,translate_dialogue
```

1. **Equivalence first** (each takes a few minutes; the child-process tests
   need `/proc/self/exe` and are skipped with a warning on macOS, the in-process
   ones still run):

   ```bash
   ./tests/cata_test "[save_e]~[perf]"
   ```

2. **Known-missing cache** (interleaved, 7 rounds; prints p50/p95/max per scene
   and how often the disk was asked):

   ```bash
   CATA_PERF_SAVE_E_REPS=7 ./tests/cata_test --mods=dda,$MODS --rng-seed 7 perf_save_e_missing
   ```

   One scene: `CATA_PERF_SAVE_E_SCENE="mapgen questions"`.

3. **Save load** (cold, 10 rounds, four configurations interleaved):

   ```bash
   CATA_PERF_SAVE_E_LOADS=10 ./tests/cata_test --mods=dda,$MODS --rng-seed 7 perf_save_e_load
   ```

4. **The real load and the loading screen**: start the game, load the user's
   save from the main menu, quit, and read `config/debug.log`:

   ```bash
   grep -A12 "Load phase timings: Save" config/debug.log | tail -14
   grep "loading screen for" config/debug.log | tail -3
   ```

   Do it with each switch set in the environment to compare
   (`CATA_NO_OVERMAP_LOAD_FASTPATH=1`, `CATA_NO_LOAD_ACTUALIZE_FASTPATH=1`,
   `CATA_SAVE_E_MISSING=1`), alternating, three times each. If
   `(loading screen, between the steps)` is the ~500 ms, the split between
   `choose`, `image`, `texture` and the per-step frames says what to look at.

5. **Play with Verify on** before turning the cache on by default:
   `CATA_SAVE_E_MISSING=1 CATA_VERIFY_CACHES=1`, then walk into new ground,
   enter a large unexplored building, save, travel, load. Any difference shows in
   `debug.log` as `known-missing submaps / quad`.
