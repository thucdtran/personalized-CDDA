# Performance tooling (personal fork)

Background and upstream history: [UPSTREAM_PERF_TIMELINE.md](UPSTREAM_PERF_TIMELINE.md). Upstream hotspots not yet covered, ranked: [UPSTREAM_HOTSPOTS.md](UPSTREAM_HOTSPOTS.md).
Slow world loading, and what `--noverify` skips: [STARTUP.md](STARTUP.md).
Repeated per-item lookups (item weight, effect flags), what changed and options: [LOOKUPS.md](LOOKUPS.md).
Cached pocket weights (exact, with invalidation), why and numbers: [ITEM_WEIGHT_CACHE.md](ITEM_WEIGHT_CACHE.md).
Item names, recipe names and name filters (AIM, crafting search): [NAMES.md](NAMES.md).
macOS release builds use -O3, not upstream's -Os (10-23% faster turns on Apple silicon): [MAC_OPTLEVEL.md](MAC_OPTLEVEL.md).
Fields in a burning city (gas, hot air, decay, the field loop): breakdown and ranked options: [FIELDS_STRATEGY.md](FIELDS_STRATEGY.md).
Parallel or GPU work that cannot change the game (ranked candidates; the reachability-mask prototype, measured and dropped): [PARALLEL_NEUTRAL.md](PARALLEL_NEUTRAL.md).
Monster reachability zones: which consumers depend on the flood's order, the exact faster tile test, the behaviour change that would unlock more: [REACHABILITY_ORDER.md](REACHABILITY_ORDER.md).
Flat (struct-of-arrays) fields and fire fuel summaries, measured prototype, and the turn budget towards 20 ms: [FLAT_DATA.md](FLAT_DATA.md). What was built from it, kill switches and measurements: [FLAT_FIELDS_RESULTS.md](FLAT_FIELDS_RESULTS.md) (kill switches `CATA_NO_FIRE_FUEL_SUMMARY=1`, `CATA_NO_FLAT_FIELDS=1`; checks `CATA_FIRE_FUEL_VERIFY=1`, `CATA_FLAT_FIELDS_VERIFY=1`).
E-devices holding many files (photos, e-books): causes, exact fixes, kill switches `CATA_NO_EFILE_FASTPATH=1`, `CATA_NO_AGGREGATE_FASTPATH=1`, measurements: [EFILES.md](EFILES.md).
Long crafts and waiting with UPS items on, heavy crafts with lifting help (upstream #47264, #63586): causes, the food nutrient memo (`CATA_NO_NUTRIENT_MEMO=1`), A/B: [ACTIVITIES_UPS.md](ACTIVITIES_UPS.md).
Moving around the map view zoomed out: walk bench per zoom (simulation vs drawing), SDL's per-call object check (kill switch `CATA_NO_SDL_FAST_PARAM_CHECKS=1`): [MAP_ZOOM.md](MAP_ZOOM.md).
The overmap zoomed out (ASCII overmap tileset, #88328): memory, frame time, the tileset-only tile graphic cache (kill switch `CATA_NO_OM_TILE_CACHE=1`, verify `CATA_OM_TILE_CACHE_VERIFY=1`) and options that would change the view: [OVERMAP_UI.md](OVERMAP_UI.md).
Every kill switch, knob and perf check, its default and whether it can change in a running game (Debug menu → Info → Performance switches): [SWITCHES.md](SWITCHES.md).
Effect-on-condition cost with EOC-heavy mods (Magiclysm, Mind Over Matter, Xedra Evolved): bench scenes `bench_eoc`, per-EOC timing `CATA_EOC_PROFILE=1`, four exact fast paths (−34% on a modded 8-hour wait): [EOC.md](EOC.md) (kill switches `CATA_NO_EOC_NEAR_OM=1`, `CATA_NO_EOC_CONST_IDS=1`, `CATA_NO_EOC_EVENT_CTX=1`, `CATA_NO_EOC_MATH_ARGS=1`; A/B `tools/perf/eoc-ab.sh`).
Achievement tracker on save load (upstream #46782): bench `achievements_load` in `bench_load`, one exact call-local fast path (watchers on a 10k-event save 112 → 23 ms): [ACHIEVEMENTS_LOAD.md](ACHIEVEMENTS_LOAD.md) (kill switch `CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1`).
Light and sight on several cores, SIMD, GPU: what is exact, two parallel prototypes (`CATA_LIGHT_THREADS`), measurements: [LIGHTING_PARALLEL.md](LIGHTING_PARALLEL.md).
NPC AI churn (followers fighting, catching up on load, sleeping): bench scenes, profiles, the NPC route avoid memo and the zone-job light-test hoist, behaviour-changing options: [NPC_AI.md](NPC_AI.md) (kill switches `CATA_NO_NPC_ROUTE_MEMO=1`, `CATA_NO_DARK_PRUNE_HOIST=1`).
Map caches kept across turns (batch E, experimental, off by default): the avatar's sight cast redone only where its inputs changed while standing (`CATA_SEEN_CAST_MEMO=1`), a faster level reach scan (`CATA_LEVEL_REACH_SCAN=1`), where `build_map_cache` spends its time in a real town, measurements and Mac steps: [MAPCACHE_E.md](MAPCACHE_E.md).
Short version: since the 2026 "de-charge" changes, stockpiles hold tens of
thousands of discrete items, and every code path that walks items nearby or
carried got 100–10,000× more input. These tools find which paths, measure how
they scale, and reproduce your slow moments.

| tool | what it answers | platform |
|---|---|---|
| In-game **profile window** | Which phase of the turn loop is slow while I do X? | all |
| In-game **stall logger** | What made *that* turn take 3 seconds? | all |
| **`--record` / `replay.sh`** | Hand over a session and reproduce it exactly, as often as needed | all (replay script: Linux/macOS) |
| **`attach-profile.sh`** | Which *functions* are slow? Flame graph of the running game | Linux |
| **`stack-sample.sh`** | Where is it stuck right now? (gdb, no perf needed) | Linux/macOS |
| **`[perf]` tests** | Scripted scenarios plus **complexity probes** (time ∝ N^k) | all |
| **`[determinism]` test, `rng-trace-diff.sh`** | Does the same seed give the same world, turn for turn? Where does it first differ? ([DETERMINISM.md](DETERMINISM.md)) | all (script: Linux) |

## 0. Build for profiling

Optimized, with symbols and frame pointers so profiles show real function names
(curses build shown; add `TILES=1` for tiles):

```bash
CXXFLAGS="-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer" make -j$(nproc) RELEASE=1 BACKTRACE=1 LOCALIZE=0 CCACHE=1 TESTS=1 RUNTESTS=0
```

`BACKTRACE=1` in a release build keeps `-g1`: line tables and function names,
with no optimization cost. Official release binaries lack the hooks below.

## 1. In-game hooks (`src/perf_hooks.*`)

**Profile window.** Debug menu → Info → *Profiling hooks* → *Start profile
window*. Do the slow thing (e.g. smash a corpse pile), then stop the window the
same way. The report is written to `<config dir>/perf/profile-<time>.txt`:

```
turns: 1800  compute total: 41234.5 ms  mean: 22.908 ms  p50: ...  max: ...
Game Turn                                  41234.5 ms 100.0%  calls 1800  avg 22908 us
  monmove                                  ...
  process_fields                           ...
  build_map_cache                          ...
```

From a terminal (Linux/macOS) `kill -USR1 $(pgrep -n cataclysm)` toggles the
window. The toggle takes effect at your next key press, before that action runs.

**Stall logger.** Debug menu → *Profiling hooks* → set a threshold (e.g. 250 ms),
or start the game with `CATA_PERF_STALL_MS=250`. Every turn slower than that
gets its own breakdown in `<config dir>/perf/stall-<time>.txt`. If you're also
recording, a marker line goes into the recording too.

Time excludes waiting for your input. Granularity is the existing `cata_timer`
phases in `src/do_turn.cpp`; add a `cata_timer t( "name" );` anywhere to split a
phase further.

## 2. Record a session, hand it over, replay it (`src/input_recorder.*`)

1. Start the game with `--record` (or env `CATA_RECORD=1`) and load your save.
   Just before loading, the game copies the world folder and your
   options/keybindings into `<config dir>/perf/recordings/<time>/userdir/`,
   fixes the RNG seed, and starts logging every key press, tagged with the game
   turn and your position, to `input.log` (flushed continuously, so a crash or
   kill keeps it).
2. Play. Turning on the stall logger as well is useful: stalls are marked in the
   log.
3. When something is slow, quit (saving or not doesn't matter). Zip the
   recording folder and pass it over.

Replay:

```bash
tools/perf/replay.sh -P <bundle>
```

```bash
tools/perf/replay.sh -x -s 200 -r <bundle>
```

```bash
tools/perf/replay.sh -f 1234 <bundle>
```

The first plays the session back, profiles all of it, then gives you control.
The second exits at the end, logs stalls, and records a perf profile. The third
starts the profile window at event 1234 (find event numbers on the `M … stall`
lines of `input.log`).

Each key is delivered only when the game reaches the turn it was pressed on, so
wall-clock-gated polling (activity interrupt checks, animations) doesn't
desync the stream. The replay reports how many events ran at a different
position or turn ("desyncs"). It isn't guaranteed bit-exact (some code still uses
wall-clock time), but it reliably puts the game back into the situation that
was slow, which is what profiling needs. See [DETERMINISM.md](DETERMINISM.md)
for what was fixed and how to check reproducibility.

Bundles contain your world save; they can be large.

## 3. Attach perf to the running game (Linux)

```bash
tools/perf/attach-profile.sh
```

```bash
tools/perf/attach-profile.sh -d 20 -o pulp-profile
```

The first records until Ctrl-C; the second records for 20 seconds. Output:
`top-self.txt` (where CPU time is spent), `top-inclusive.txt` (which callers
own it), `callers.txt`, `folded.txt`, and `flamegraph.svg` when
[FlameGraph](https://github.com/brendangregg/FlameGraph) is available
(`FLAMEGRAPH_DIR=...`; `shorten-frames.pl` drops C++ argument and template
lists first, and FlameGraph's `difffolded.pl` compares two runs). `folded.txt` also loads directly into
<https://www.speedscope.app>.

If attaching is refused: `sudo sysctl kernel.perf_event_paranoid=1`.

**Windows:** use Superluminal, Visual Studio's CPU Usage profiler (*Debug →
Attach to Process*), or `wpr -start CPU` / `wpr -stop out.etl` with Windows
Performance Analyzer. You need a build with PDB symbols. The in-game hooks and
the recorder work on Windows unchanged; only the shell scripts don't.

## 4. Where is it stuck right now? (gdb)

```bash
tools/perf/stack-sample.sh -n 20 -i 1
```

Run it during a long freeze. It prints the most common main-thread stacks.

## 5. Scripted scenarios and complexity probes (`tests/perf_scenarios_test.cpp`)

These are hidden tests (`[.]`), so normal test runs skip them:

```bash
./tests/cata_test "perf_item_scaling"
```

```bash
./tests/cata_test "perf_pulp_pile_scaling"
```

```bash
CATA_PERF_VERBOSE=1 ./tests/cata_test "[perf]"
```

```bash
perf record -g --call-graph fp ./tests/cata_test "perf_pulp_pile_scaling"
```

The first runs the complexity probes: each operation is timed at several item
counts N and the exponent k is fitted (time ∝ N^k: k≈0 constant or log, k≈1
linear, k≈2 quadratic). The second runs real game turns while pulping piles of
1–50 corpses. The third adds the per-phase timer breakdown, and the fourth
profiles a scenario at function level.

Probes: dropping N items on a tile, `find_item_by_uid` (hinted and stale),
crafting-inventory rebuild and query, carrying and visiting N items, and the
cost of one world turn with N inert items nearby or carried (should be k≈0).
Use them before and after a change to show it actually changed the scaling.

### Per-turn item processing probes (`tests/perf_item_processing_test.cpp`)

```bash
./tests/cata_test "[perf][processing]"
```

Times `map::process_items()` / `Character::process_items()` per turn, averaged
over a full 10-minute processing cycle, for perishables lying loose, in bags,
in van cargo, in fridge appliances, carried, and for killed-zombie corpses and
fires; plus the raw cost of one heat-radiation scan (`perf_heat_radiation_cost`).
The probes set `g->new_game = false`: during new-game setup `get_temperature()`
ignores heat sources, so a probe without it misses most of the real cost.

The item-processing fast paths (`src/item_processing_fastpath.h`) can be
switched off for A/B timing with `CATA_NO_ITEM_FASTPATH=1`; with it set the
original code runs. `tests/item_processing_equivalence_test.cpp` (normal tags
`[item_processing]`) runs both and compares the results exactly.

## 6. Save / autosave cost (`src/save_accel.*`)

A save used to spend about 60% of its time in zstd (level 7) compressing
overmaps and submap quads, one after another, and rewrote every loaded overmap
even when nothing in it had changed. Now:

- **Parallel compression.** Each overmap and quad is serialised on the main
  thread as before; compressing the text (a pure function of text, dictionary
  and level) runs on worker threads while the main thread serialises the next
  one. All file operations then happen on the main thread in the original
  order. Nothing reads game state off the main thread.
- **Skip unchanged.** If an overmap's view or terrain text, or a quad's text,
  hashes (XXH64) the same as what this session last wrote to or read from that
  file, and the stored size still matches, the file is not rewritten. Submaps in
  the reality bubble are rewritten anyway: their `turn_last_touched` changes
  each turn.
- **Cheaper JSON output.** `JsonOut::write( string_view )` writes unescaped
  runs in one call; the item output archive takes member names as
  `string_view`.

Kill switches: `CATA_SAVE_NO_PARALLEL=1` and `CATA_SAVE_NO_SKIP=1`. With both set,
the original code paths run (`mapbuffer::save_reference`, `overmap::save`).
`CATA_SAVE_THREADS=N` sets how many threads compress, the main thread included
(default: hardware threads, at most 16).

The skip cache costs one hash map entry per quad file this session wrote or
read and still has in memory (about 150-200 bytes: the path string plus the
node), and two 16-byte values per loaded overmap. It is dropped with
`MAPBUFFER.clear()` (world load/unload) and per quad when the quad leaves
memory at a save; overmap entries live and die with their overmap.

Equivalence (regular tests, `./tests/cata_test "save_accel_*"`):

| test | checks |
|---|---|
| `save_accel_detached_compression_is_byte_identical` | zzip built from off-thread frames == zzip built by `add_file` (maps dictionary and none, empty to 300 kB, rewrites): same layout, same bytes everywhere a reader looks; byte-identical after compaction |
| `save_accel_game_save_matches_reference` | whole `g->save()`: reference vs parallel with 1, 2 and 4 threads → every quad/overmap file identical (zzips: every readable byte); with skipping → every stored file has identical content; also after changing one tile |
| `save_accel_cache_dropped_for_evicted_quads` | loading far-away submaps and saving leaves no cache entries behind |
| `save_accel_game_save_matches_reference_uncompressed` | the same with world compression off (plain files, byte-identical) |
| `save_accel_json_string_escaping_matches_reference` | new `JsonOut::write` vs the old per-character code on all bytes and 2000 random strings |
| `save_accel_item_json_matches_previous_build` | item JSON for a fixed set of items == text captured from the build before the archive change |

The one byte-level difference: when zstd compresses in place inside the zzip
it can leave scratch bytes in the unused slack between the last entry and the
footer. No reader looks there (the footer is found from the frame at the start
of the file; entries by the offsets in the footer), and compaction drops it.
With skipping on, a skipped file is not appended to again, so the zzip holds
one copy of the entry instead of two; the content is the same.

Measure: `./tests/cata_test "perf_save_cycle"` (turns pass between saves, so
every bubble submap really changed; prints reference vs accelerated and the
files written/skipped) and `perf_save_cost` (back-to-back saves, nothing
changed in between). `CATA_PERF_SAVE_TOTALS=N` picks one item count.

### NPCs crafting next to a stockpile (`tests/perf_npc_craft_cache_test.cpp`)

```bash
./tests/cata_test "perf_npc_craft_cache_scaling"
```

```bash
CATA_NO_NPC_CRAFT_CACHE=1 ./tests/cata_test "perf_npc_craft_cache_scaling"
```

K follower NPCs (1, 2, 4, 8) craft a 10-day recipe that needs HAMMER and CUT from tools at
the far end of an N-item pile (1k, 5k, 20k non-food items on 5×5 tiles). Three scenes: fed NPCs,
hungry NPCs, and the avatar crafting with K idle NPC helpers. Each row gives ms per game turn
(every NPC's `process_npc_turn`) and the wall time of the `make_craft` calls that started the
crafts. `CATA_PERF_NPC_CRAFT_ONLY=N,K` and `CATA_PERF_NPC_CRAFT_SCENARIO=0|1|2` pick one case;
`CATA_PERF_NPC_CRAFT_TRACE=1` prints each NPC's activity per turn.

What it shows:
- Steady crafting is cheap: 8 fed NPCs at 20k items cost about 1.1 ms per turn. It is O(N)
  only through one-off work: each NPC's first multi-activity dispatch builds a crafting
  inventory at the craft spot.
- **Starting a craft** costs about 25-30 ms per NPC at 20k items (k ≈ 0.95): `craft_command::execute`
  builds three crafting inventories (its own, the character's cached one, and one in
  `create_in_progress_craft`) and walks every item for components and for each quality, four times
  over (`can_make` and three `can_start_craft`). A `query_cache_scope` around those checks was
  tried and measured; it gave no gain (building the type and quality indexes costs as much as the
  early-stopping walks), so it is not in the code.
- **Hungry, thirsty or cold NPCs** scan every item within 6 tiles on many turns
  (`npc::find_nearby_food`, `find_nearby_warm_clothing`, `find_nearby_water_sources`), whatever
  activity they are on. With lots of food in the pile the cost is `Character::will_eat`, run on
  every food item in reach on every scan.

Change (`src/npc_craft_cache.h`, kill switch `npc_craft_cache::enabled`, env
`CATA_NO_NPC_CRAFT_CACHE=1`): the scans test the pure item filter (`fitting.accept`, or
`get_warmth() > 0`) before building an `item_location` (a heap allocation each), skip the
line-of-sight test on tiles with no accepted item and no vehicle (nothing there could be
added), and the water scan tests terrain before sight. Same results, same order, no RNG involved
(`map::sees` only fills its own memo cache).

Food-heavy piles, same switch:
- `item::has_vitamin` recomputes the food's default nutrients (`default_character_compute_effective_nutrients`,
  through a static dummy NPC) on every call, and `will_eat` called it once per TOXIN vitamin and
  once more for human flesh. `will_eat` now computes them once and answers each question from
  them the way `has_vitamin` does.
- `will_eat` looked every vitamin up by id (`v.first->type()`) on every call, while iterating the
  map that holds the vitamin itself; it reads `v.second.type()` (the same object).
- `find_nearby_food` rated each accepted food twice (`score_item`, then again for the result);
  it rates once and tests the filter once per item.
- `can_eat` and `will_eat` ask `Character::has_flag` (diet, parasite and humanitarian flags) for
  every food, and `has_flag` walks traits, bionics, effects, body parts and martial arts buffs.
  Nothing in the scan changes the NPC (every call in it is const), so `find_nearby_food` opens a
  `npc_craft_cache::flag_memo_scope` that remembers that NPC's answers until the scan ends. Other
  characters, and everything outside the scope, are unaffected.

Not done, from the list of candidates:
- `will_eat` builds message strings (and `tname()` for parasite food) that `find_nearby_food` never
  reads. Profiled, they are a few percent: under `LOCALIZE=0` the `_()` calls are cheap and the
  `tname()` only runs for parasite food. Not worth a second code path.
- Grouping identical items (the same can of beans many times) and evaluating once per group: not
  provable. `will_eat` and `rate_food` read rot, temperature (frozen), own flags, components,
  poison, ownership and the parent pocket, and `stacks_with` does not compare all of them exactly.
- Reusing one `find_nearby_food` result within a turn: in the extreme-need branch `address_needs`
  calls it twice with the same filter, but in between it may try `consume_food_from_camp`,
  `consume_food` and `consume_food_at` on adjacent food; proving that a failed attempt changes
  nothing the scan reads is an audit of its own.

Equivalence (regular tests, `./tests/cata_test "[npc_craft_cache]"`; it also runs the hidden probe):

| test | checks |
|---|---|
| `npc_nearby_scans_match_original` | every scan (food any / food only / drink only, clothing, water) with the switch off and on, on a scene with food and clothing scattered in a pile, a wall hiding a pool and bread, water tiles and a shopping cart with food and a coat: identical lists (item, tile, address, score), same next random number |
| `npc_craft_near_stockpile_matches_original` | 150 turns of 2-3 NPCs crafting next to a 600-item pile (fed; hungry with food, they walk to it and eat; hungry with 400 apples, bread and canned beans in the pile; hungry without food; components in the pile; avatar crafting with hungry helpers), switch off and on from the same seed: identical activities, positions, moves, inventories, pile, messages every 25 turns, and the same next random number |
| `will_eat_matches_original_for_every_comestible` | `will_eat` on every comestible type in the game, switch off and on and inside a flag memo scope, for a plain NPC and NPCs that are paraimmune + saprovore, carnivore, and vegan + cannibal + nauseous: same success, same code, same message (over 300 types, over 20 refused each time) |
| `character_flag_memo_is_scoped` | the memo answers only for its character, only while the scope is alive, and not at all with the switch off |

Before/after, ms per game turn (mean of two alternating runs, 90 turns each):

| scene | K | N=1k | N=5k | N=20k | k(N) |
|---|---|---|---|---|---|
| hungry NPCs, original | 1 | 0.244 | 0.344 | 0.548 | 0.27 |
| hungry NPCs, now | 1 | 0.053 | 0.088 | 0.267 | 0.54 |
| hungry NPCs, original | 8 | 2.29 | 3.49 | 5.33 | 0.28 |
| hungry NPCs, now | 8 | 0.397 | 0.753 | 2.36 | 0.59 |
| fed NPCs, original / now | 8 | 0.37 / 0.34 | 0.58 / 0.53 | 1.13 / 1.11 | 0.37 / 0.40 |
| avatar + idle helpers, original / now | 8 | 0.23 / 0.25 | 0.23 / 0.26 | 0.24 / 0.23 | 0.0 |
| start 8 crafts (`make_craft`), original / now | 8 | 13 / 13 ms | 58 / 55 ms | 187 / 184 ms | 0.9 |

k(K) ≈ 1 everywhere: each NPC does its own work, nothing is shared. k(N) for hungry NPCs went
up because the fixed part (line of sight on 169 tiles, twice) went away; what is left is the
filter pass over the items. On `tests/perf_npc_crafting_test.cpp` (branch `claude/perf-benchmark`),
whose pile is one sixth canned food, 8 hungry NPCs (`CATA_PERF_NPC_HUNGRY=1`, 120 turns, mean of
8 alternating runs over two builds, 4 each with the switch off and on):

| 8 hungry NPCs, food-heavy pile | N=1k | N=5k | N=20k | k(N) |
|---|---|---|---|---|
| original | 2.94 ms | 7.76 ms | 26.4 ms | 0.73 |
| now | 1.87 ms | 4.59 ms | 14.6 ms | 0.68 |

Single turns still reach 55 ms at 20k (72 ms before). What is left there (perf, 20k): the NPC's own
effective nutrients for the stomach-volume check (`compute_effective_food_volume_ratio`) 17%,
the one remaining default-nutrients computation per food 14%, the rest of `will_eat` 16%, the
scan loop itself (filter, locations, sort) 22%, `may_take` 6%, `rate_food` 5%, `can_eat` 4%
(was 11%), line of sight 4%.

Remaining hotspots, with options (none done; each changes no behaviour if done right, but needs
its own equivalence tests):
- `Character::will_eat` on every food item in reach, every scan: two nutrient computations per
  food (default and the NPC's own). An exact memo needs a key covering everything those read from
  the item (type, flags, components, materials), per character state. Calling `will_eat` lazily in
  score order does not work as is: `std::sort` is not stable, so the set must be filtered first to
  keep the order of equal scores.
- Craft start: the three crafting inventories in one `make_craft`, and the dispatch's own.
  Sharing them across NPCs or turns needs a map-wide item generation counter. Items change in
  place through references (charges, contents, rot) without any map call, so a counter that
  catches every change is an audit of its own.
- Fetch planning: see below.

**Fetch planning** (`fetch_required_activity_actor::requirements_map`, an NPC planning to fetch
a missing tool from a loot zone; `perf_npc_craft_probes` and `perf_npc_craft_fetch` in
`tests/perf_npc_crafting_test.cpp` on branch `claude/perf-benchmark`).

The benchmark had it 5.3 → 7.2 ms per plan at 20k items between the fork base (`6d6f18f3`) and
the perf branch. Rebuilt the base with the benchmark's test adaptations and measured both on one
machine, alternating, nothing else running: no regression.

| build | plan, 5k items | plan, 20k items | 8 NPCs fetching, 20k, ms per turn (mean / max) |
|---|---|---|---|
| fork base `6d6f18f3` | 1.74 ms | 6.51 ms | 6.01 / 77 |
| this branch, switch off | 1.75 ms | 6.35 ms | 6.20 / 80 |
| this branch, switch on | 1.06 ms | 3.92 ms | 4.17 / 53 |

(4 runs for the plan, 3 for the per-turn scene. Nothing on this path changed between the base
and this branch before this change: `requirements_map`, `fetchable_items_at` and
`fill_requirement_inventory` are as upstream. The run-to-run spread of the plan is ±10% here, so
5.3 → 7.2 looks like noise between runs.)

Change, same switch: the plan tallies, per loot tile, how much of each wanted type the tile
holds, in a `std::map` summed over the tile's items, so only which items are counted matters, not
their order. It now walks the same items `fetchable_items_at` returns (top-level items not holding
a reserved provider, then the non-liquid items in their CONTAINER pockets) directly, without an
`item_location` (a heap allocation) for each, and skips `item::has_quality` where it is provably
false: every pocket empty (`empty_with_no_mods`; every item has MOD, CORPSE and MIGRATION pockets,
so "no pockets" is never true) and the type lists the quality neither plain nor charged.

Equivalence (`[npc_craft_cache]`): `fetch_plan_matches_original` compares the plan and
`last_plan` for seven requirement sets (the cudgel's tools, CUT + HAMMER, three CUT, a saw nobody
has, components, a charged tool, a mix) over a loot zone with tools inside backpacks and bottles
of water, and a hammer next to the work spot; `npc_fetch_and_craft_matches_original` runs two NPCs
fetching a knife and crafting for 100 game turns, switch off and on, with the
`determinism_test` harness (warm-up run, sounds, scent and weather reset, reseeded after the
scene is built): same NPC states every 20 turns, pile, messages and next random number. Without
that harness two runs with the switch off already differ (state carried between scenes).

What is left of a plan at 20k: `are_requirements_nearby` (a crafting inventory over the work spot
and the whole loot zone, then `can_make_with_inventory`, about 40%), the per-item tally (about
30%, most of it `has_quality` walks of items that hold something), and the work-spot inventory.
Filtering items that cannot meet any line out of those inventories would need a proof that
`can_make_with_inventory` cannot use them (charges, UPS power, pseudo tools); not done.
`requirements_map` runs twice per dispatch (`multi_activity_locations`, then `fetch_activity`);
reusing the first plan needs a proof that nothing between the two changes what it reads.

### Zone sorting in a large base (`tests/perf_zones_test.cpp`)

```bash
./tests/cata_test "perf_zone_sort_scaling"
```

```bash
CATA_PERF_ZONE_LEGACY=1 ./tests/cata_test "perf_zone_sort_scaling"
```

```bash
CATA_PERF_ZONE_DEBUG=1 CATA_PERF_ZONE_ONLY=20000,20,1 ./tests/cata_test "perf_zone_sort_scaling"
```

Builds a synthetic base (`tests/zone_base_fixture.*`): a 7×7 unsorted pile next
to the avatar (who wears a backpack) and Z destination zones of 3×3 tiles
(category zones plus `LOOT_CUSTOM` filters), then times the sort-loot activity.
"scan" is the first dispatch (finding work); "per-turn" is the activity's time
per player turn over `CATA_PERF_ZONE_TURNS` turns (default 40; walking is not
timed). The unsortable variant leaves out the zones the pile could go to, so
the scan has to look at every item.

The first runs N = 1k–20k items at Z = 20 and Z = 10–50 at N = 5k. The second
runs the same with the pre-change code paths (`src/zone_perf.h` kill switch) for
before/after numbers. The third runs one configuration, printing each turn
(N, Z, sortable 1/0), and is the one to profile.
`zone_sort_equivalence_test.cpp` (not hidden) runs both code paths and compares
every dispatch, the final item layout, messages and the next random roll.

Item-list menus (`tests/perf_aim_test.cpp`): `./tests/cata_test "perf_aim_scaling"`
times the advanced inventory manager (open a pane, re-sort, filter, move one
item and refresh) on one tile, all nine tiles, a container and vehicle cargo,
plus the container examine menu, the pickup menu and the `V` list, at 1k, 4k
and 16k items that are identical, of 10 kinds, labelled (no two stack) or two
interleaved variants. `CATA_PERF_AIM_NS=500,2000` changes the item counts,
`CATA_PERF_AIM_SECTION=1|2|3` runs one group, and `CATA_PERF_AIM_REFERENCE=1`
times the original code paths (the kill switches in `src/display_stack_key.h`
and `item_tab_data::use_name_index` off) for before/after numbers from one
binary. In the game, `CATA_NO_DISPLAY_STACK_KEY=1` turns the stacking key off.

## 7. PGO + LTO build (`pgo-build.sh`)

One command builds the game with profile-guided optimization (PGO) and
link-time optimization (LTO). It makes an instrumented build, trains it,
merges the profile, then does the optimized rebuild:

```bash
tools/perf/pgo-build.sh                 # macOS: tiles, Apple clang. Linux: curses, gcc
tools/perf/pgo-build.sh --verify        # + check the simulation output is unchanged
tools/perf/pgo-build.sh --train play    # train by playing instead of the perf tests
tools/perf/pgo-build.sh --lto-only      # LTO without a profile
tools/perf/pgo-build.sh --compiler clang++-18 --curses   # Linux with clang
```

The result is `./cataclysm-tiles-pgo` (or `./cataclysm-pgo`; `-lto` with
`--lto-only`). Run it from the repo root like a normal build: it uses the same
`data/`, `gfx/` and shaders, and keeps saves in `./save`. It never touches your
normal build. Objects go to `pgo-<compiler>-gen-obj/` (instrumented),
`pgo-<compiler>-obj/` and `lto-<compiler>-obj/`, with matching `tests/…`
dirs, and ccache is off. Profiles go to `.pgo/` and are deleted at the end
unless you pass `--keep-profile`. None of these outputs are committed
(`.gitignore`).

**How each compiler is handled:**

- **clang** (Apple clang, or clang-18 on Linux):
  - Instrumented build with `-fprofile-instr-generate`; training writes `LLVM_PROFILE_FILE=.pgo/clang/raw/%p-%m.profraw`.
  - `llvm-profdata merge` combines the raw files. On macOS the script uses `xcrun llvm-profdata`; on Linux, the one next to the compiler.
  - The optimized build uses `-fprofile-instr-use`, `-flto=thin` and `-mllvm -pgso=false`, plus the `-Wno-profile-instr-*` flags that `-Werror` needs.
  - On Linux it also uses `ld.lld` and `llvm-ar`.
  - The Makefile's `LTO=1` isn't used for clang: it means full LTO, which links very slowly, and the gold linker on Linux.
- **gcc:**
  - Instrumented build with `-fprofile-generate -fprofile-update=prefer-atomic`.
  - Optimized build with `-fprofile-use -fprofile-partial-training -Wno-missing-profile` plus `LTO=1`.
  - gcc names its `.gcda` profile files after the object path, so the script renames them from the gen dir to the optimized dir.

**Training** (`--train tests`, the default): the instrumented `cata_test` runs
these scenes:

- the `[determinism]` burning block, through the real `game::do_turn`
- `perf_fields_city` (burning city)
- `perf_parallel_city_turn` and `perf_parallel_fight_turn`
- `perf_crafting_menu_ops`
- AIM and pickup up to 16k items
- NPC craft-cache scans
- zone sort
- item processing (base and carried)
- FOV with fields
- monster scaling
- `perf_curses_hit_frame`

`cata_test` links the game's own object files (`cataclysm.a`), so the profile
covers game code. On macOS those objects are built with `TILES`. The tests
never draw a frame, so clang would treat all drawing code as cold and could
make it slower. To avoid that, the optimized build compiles the drawing and
UI-backend files without the profile; the list is in
`tools/perf/pgo-noprofile.mk` (sdltiles, cata_tiles, shaders, SDL wrappers,
fonts, tilesets, imgui). On top of that, `-pgso=false` stops clang from
size-optimizing any other code the training didn't reach. `--train play`
does train drawing: the instrumented game starts, you play for a few minutes
and quit normally, and the full profile is then used everywhere.

**Floating point:** no fast-math or other flag that changes floating-point
results is used. `--verify` builds the optimized `cata_test` and runs the
`[determinism]` scene with a fixed seed in both the reference build (the
instrumented one, which has normal codegen) and the optimized build. It
requires the per-turn digest files (`CATA_DET_OUT`) to be byte-identical,
then runs `[perf_equivalence]`.

### NPC crafting next to a stockpile (`tests/perf_npc_crafting_test.cpp`)

```bash
./tests/cata_test "[npc_craft]"
```

```bash
CATA_PERF_NPC_NS=20000 CATA_PERF_NPC_KS=8 CATA_PERF_NPC_HUNGRY=1 ./tests/cata_test "perf_npc_craft_turns"
```

K follower NPCs (default 0, 1, 2, 4, 8) each craft through the zone multi-activity next to an
N-item stockpile (default 1k, 5k, 20k). Each line gives ms per game turn.

| test | what it times |
|---|---|
| `perf_npc_craft_turns` | tools in the pile |
| `perf_npc_craft_fetch` | knives in a loot zone 12 tiles away: plan, walk, fetch, craft |
| `perf_craft_with_helpers` | the avatar crafting with K helpers |
| `perf_npc_craft_probes` | single calls: `multi_activity_can_do`, NPC crafting inventory, `requirements_map` |
| `perf_craft_start_and_batch` (`[crafting]`) | the avatar's `make_craft` and the batch-time figures |

Settings:
- `CATA_PERF_NPC_HUNGRY=1` leaves the NPCs' stomachs empty. A hungry NPC re-scans every item
  within 6 tiles for food, which costs far more than the crafting.
- `CATA_PERF_NPC_TURNS` sets how many turns are timed.
- `CATA_PERF_NPC_DEBUG=1` prints what each NPC is doing.

Before/after numbers against the fork base and the remaining breakdown:
[BENCHMARK_RESULTS.md](BENCHMARK_RESULTS.md). The scripts that produced them are in
[benchmark/](benchmark/), and `bucket_profile.py` groups a folded profile into buckets.

## 8. Guard against slowdowns: `bench.sh`

One command builds two commits and compares them on fixed scenes:

```bash
tools/perf/bench.sh --base 825a9cf7 --head f9ebf895 --reps 3 --set turns,menus,load \
    --md bench.md --json bench.json
```

- `--base` and `--head` take commits. Each is built in its own cached git worktree under
  `~/.cache/cata-bench` (or `--cache DIR`), with the same flags: `RELEASE=1 TILES=0 BACKTRACE=1
  LOCALIZE=0 CCACHE=1 TESTS=1 RUNTESTS=0` plus frame pointers. `--head` can also be a directory
  holding a checkout, which is built in place. Without `--head`, this checkout is the head.
- Worktrees are reused across runs. When a worktree's commit changes, its objects are wiped,
  because the `.d` files list only the precompiled header.
- The scenes come from this checkout. `tests/perf_bench_test.cpp` and
  `tests/perf_bench_compat.h` are copied into both trees, so an old commit runs the same scenes
  as the new one. To keep the bench file compiling on old commits, use only long-standing game
  APIs in it, and add a shim to the compat header when one is missing.
- Other `*_test.cpp` files are left out of the cached worktrees to shorten builds.
- Runs interleave base, head, base, head (3 reps by default), then a markdown table is printed:
  scene, base, head, change, spread. The spread is the larger half-range of the two sides. A row is marked
  REGRESSION when head is slower by more than twice the spread and by more than 3%. `--json`
  writes one dataset per scene (id, label, unit, base, head, plus the runs).
- Per-turn scenes also report their turn-time tail: p50, p95, p99, max, and the number of turns
  slower than twice the median. These appear in a second table. A scene is marked TAIL
  REGRESSION when head's p99 or max is worse than base's by more than twice that metric's spread
  and by more than 5%.
- `--set` picks scene groups, and `--only id1,id2` picks single scenes.
  - **turns:** burning city; city with 200 monsters; fight; quiet town; 8 hours of waiting
    (wall time and ms per turn); pulping 200 corpses (wall time and turns); hungry NPCs at a
    20k stockpile.
  - **menus:** crafting menu open, tab and filter keypress; AIM tile, 's' sort and 9 tiles at
    16k; examine; pickup menu at 16k identical and distinct.
  - **load:** game data load (the whole `cata_test` start-up), and reloading the bubble from a
    saved world.
- `--build-only` just builds.

Run a scene by hand: `CATA_BENCH_ONLY=pulp_200_wall ./tests/cata_test bench_turns`. Each
result is one `BENCH|id|value|unit|label` line.

**Linux:** needs git, make, g++ or clang++, python3, and optionally ccache. A first run builds
two trees: about 40 minutes each on 4 cores, much less with a warm ccache.

**macOS:** the TILES=0 (curses) build works with Apple clang. Install the Xcode command line
tools, plus `brew install ccache` (optional), then run the same command. The script uses only
bash 3.2 features and no GNU-only options. It leaves out `-mno-omit-leaf-frame-pointer` on
macOS. Close other apps while it runs.
