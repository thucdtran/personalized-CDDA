# Performance switches

Every kill switch, tuning knob and perf debug check in this fork, in one place.
They are all registered in `src/perf_switches.cpp` and shown in the game under
**Debug menu → Info → Performance switches** (next to "Profiling hooks").

- **Startup values are unchanged.** Each switch is still the plain `bool` or
  `int` the code reads, set at startup from its environment variable by the same
  code as before; every script and test that sets a variable works as it did.
  The registry only knows how to read and write each one, and what has to be
  flushed when it changes. Hot paths read their variable directly (no lookups).
- **Menu changes last for this session only.** Nothing is written to the save or
  the options file. "Reset all to startup values" undoes them.
- The menu shows each switch's value, where it came from (`default`, `env`,
  `menu`, or `code` when a test changed it), when a change takes effect, and a
  description. Entries that cannot change in a running game are greyed out.

## When a change takes effect

| in the menu | meaning |
|---|---|
| **now** | At once. Nothing caches what the switch selects, or both paths give the same answer from the same caches. |
| **now, cache flushed** | At once; the registry flushes or rebuilds what depends on the switch (listed below) as part of the change. |
| **next load** | Read when game data or a world loads. Changeable; applies after going back to the main menu and loading. |
| **restart only** | Read once at startup by code that asks the environment itself (tooling, renderer setup). Shown, not changeable: set the variable and restart. |
| **game option** | A regular option (Settings → Debug). Shown for completeness; change it there (it is saved with your options). |

Every switch the menu can change in a running game (**now** and **now, cache
flushed**) is checked by `perf_switches_flip_mid_run` (tests/perf_switches_test.cpp):
a scene with fires on item piles, smoke, animals and parked cars runs 12 turns;
the switch is flipped through the registry after turn 4 and flipped back after
turn 8. Every turn's digest (fields, items and their weights, monsters, avatar,
next random number) must match the unflipped run. Switches marked "changes
results" are left out: they change the simulation on purpose.

## Random-actions equivalence test

`tests/random_actions_equivalence_test.cpp`: a populated map (a house with a
table, a locker and stockpiled food, wood, cloth and ammo; a fire; a follower
NPC; animals; a car) and a seeded run of random actions: pick up, drop, wield,
eat, craft and disassemble (recipes made from components only), seal and open
containers, bash and burn terrain, smash furniture, drive and damage the car,
wait 10-60 turns (rot, thaw, fire, monsters and the NPC acting), walk, and save
and reload the map. After every action the game runs a turn and the world is
digested: next random number, avatar and NPC (position, HP, moves, stamina,
kcal, effects, activity, inventory), map items (type, charges, damage, burn,
rot, temperature, weight, contents, sealed pockets), fields, terrain and
furniture, monsters, vehicles (position, speed, facing, every part's damage).

Each seed runs three times: every fast path on, every fast path off (each
registry entry with role `fast_path` set to its original code), and every fast
path on with Verify caches. All three must give the same digest after every
step, and Verify caches must find nothing new (open findings warn). On a
difference it names the first step, the parts that differ, the last actions,
and which fast path turned off alone reproduces the "off" run there.

```
./tests/cata_test "[random_actions]"                  120 steps, seed 1 (in the suite, ~1 min)
./tests/cata_test "[random_actions_long]"             3000 steps, seeds 1, 2, 3
CATA_RANDOM_ACTIONS_STEPS=n CATA_RANDOM_ACTIONS_SEEDS=4,5 ./tests/cata_test "[random_actions]"
./tests/cata_test --mods=magiclysm,mindovermatter,xedra_evolved "[random_actions]"
```

## Cost

None measurable. `tools/perf/bench.sh --base d0e0caf6 --head 6be636d2 --reps 3`
(both sides built as cached worktrees, interleaved, 4-vCPU cloud VM) flagged no
regression on any scene mean. Scenes whose code paths the change doesn't touch
moved by as much as the ones it does (AIM +11%, crafting filter -43%), all
inside the run-to-run spread. The 8-hour wait's p99 was flagged once (+14%,
±6%); 6 more reps of that scene gave +3% mean, p50 0.897 / 0.904 ms, p99
inside the spread. Callgrind on a 1-hour wait (snmalloc off on both sides)
counted 35,164,927,883 instructions in `game::do_turn` on base and
35,165,092,789 on head: +0.0005%.

(A first run with head built in place, every test file linked in, against a
slim base worktree, showed head 10-70% slower everywhere, AIM included. That
was the build, not the change: compare like with like, `--head <commit>`.)

**Verify caches, off** (A/B of `7ba9c0d0` against main `e4093d26`, bench
worktrees, 4-vCPU cloud VM). The checks first went inline into hot functions:
an A/B of `574e1f10` showed turn scenes 2-20% slower (quiet town +20%, fight
+6%) at the same instruction count (callgrind, `do_turn` over the quiet town and
fight scenes: 7,271,279,698 against 7,271,596,637, +0.004%), so code size and
layout, not work. Each check now runs out of line (`cache_verify::check()`, a
cold, never-inlined template behind `cache_verify::on()`), and the crafting
menu's check keeps its state outside `availability`. After that:

| scene (3 reps, interleaved) | base | head | change | spread |
|---|---:|---:|---:|---:|
| burning town (ms/turn) | 15.0 | 14.7 | -2.1% | ±5% |
| burning town + 200 monsters | 27.0 | 26.4 | -2.1% | ±5% |
| fight | 7.75 | 7.34 | -5.3% | ±3% |
| quiet town | 2.61 | 2.38 | -9.0% | ±12% |
| 8 hours of waiting (mean per turn) | 0.969 | 0.910 | -6.1% | ±6% |
| pulp 200 corpses (s; 802 turns both) | 0.095 | 0.087 | -8.2% | ±14% |
| 8 hungry NPCs at 20k | 15.7 | 14.5 | -7.6% | ±19% |

| tails (ms/turn) | p50 base / head | p95 | p99 | max |
|---|---:|---:|---:|---:|
| burning town | 15.0 / 14.7 | 18.2 / 16.6 | 18.4 / 17.0 | 19.7 / 17.0 |
| burning town + monsters | 27.0 / 26.4 | 31.8 / 28.0 | 35.2 / 28.3 | 36.9 / 29.0 |
| quiet town | 2.61 / 2.38 | 3.78 / 3.62 | 4.03 / 4.00 | 4.70 / 4.29 |
| 8 hours of waiting | 0.914 / 0.867 | 1.45 / 1.27 | 1.88 / 1.67 | 10.0 / 11.9 |
| pulp 200 corpses | 0.096 / 0.088 | 0.169 / 0.157 | 0.394 / 0.260 | 4.24 / 4.69 |
| 8 hungry NPCs at 20k | 14.8 / 14.8 | 32.2 / 28.5 | 33.8 / 30.8 | 82.1 / 82.3 |

That run flagged two scenes (start copying e-books +38% ±17%, the UPS craft with
a jack and NPCs +11% ±4%) and showed the crafting menu open +14% (±8%), all of
which had moved the other way or not at all in the previous run. Five more
interleaved reps of those three: start copying -0.8%, UPS craft +1.4% per turn
(±6%), crafting menu open +0.2%: no difference.

## Caches and their verify modes

**Verify caches** (`CATA_VERIFY_CACHES=1`, or the first entry of the menu page)
makes every cache and memo below also work its answer out the slow way, next to
the cached one. A difference goes to `debug.log` through `cache_verify::mismatch()`
(`src/cache_verify.h`): the cache, the kind of difference, the inputs and both
answers, and a backtrace, for the first one of each (cache, kind); later ones are
only counted (`cache_verify::summary()`). Off, each cache pays one predictable
branch on a global bool. Checks that build temporary items or ask code that may
draw random numbers keep both random engines as they were
(`cache_verify::rng_kept`) and run only on the main thread, so verifying does not
change the simulation (`verify_caches_finds_nothing_and_changes_nothing`). The
six older per-cache verify switches keep their variables and their `debugmsg`;
the master switch turns them on too, reporting through `debug.log` instead.

"Writers" are the code that can change an input; "invalidated by" is what makes
the cache let go of an answer. Upstream caches (the map's level caches and dirty
bits, the active item cache, the overmap data cache) are not listed: only those
of the perf work in this fork.

| cache | where | inputs | writers of the inputs | invalidated by | verify (with `CATA_VERIFY_CACHES`) |
|---|---|---|---|---|---|
| Item weight (`item_weight_modifier`, `contains_weight`) | `item_pocket.cpp`, `item_weight_epoch.h` | pocket contents, every contained item's charges, type, vars, flags, corpse, contents | every write to `item::charges`, pocket containers, item vars/flags/corpse, reload code | the global weight epoch (bumped by each of those writers) | own switch `CATA_ITEM_WEIGHT_CACHE_VERIFY`: recompute uncached on every hit |
| Pocket sums | `item_pocket.cpp`, `pocket_sum_cache.h` | contents' volume, weight, weight multiplier, charge count | `item_pocket` mutators; code inside a scope wrapped in `suspend` | every scope start/end, each content change (in-place update for worn/wielded top-level inserts) | own switch `CATA_POCKET_SUM_CACHE_VERIFY`: recompute on every use |
| Flat fields: gas passability fact | `submap.h`, `map_field.cpp` | the tile's terrain and furniture (movecost, PERMEABLE) | every terrain/furniture writer (they renew the submap's terrain stamp) | the terrain stamp | own switch `CATA_FLAT_FIELDS_VERIFY`: `gas_passable_uncached()` per use |
| Fire fuel summary | `map_field.cpp`, `fire_fuel.h` | items on the tile and their fire-relevant data | non-const colony access (item stamp), type/corpse/craft/phase changes (`item_fire_key_epoch`) | item stamp, fire key epoch | own switch `CATA_FIRE_FUEL_VERIFY`: rebuild the summary and compare |
| Fire inert types | `item_degrade.cpp` | item type data, burn results | game data load | `clear_burn_simulation_cache()` (data unload), burn cache switch | recompute the inertness test on every hit |
| Burn simulation (+ front) | `item_degrade.cpp` | item type, fire intensity, contained | game data load | `clear_burn_simulation_cache()`, `set_burn_simulation_cache_enabled()` | `simulate_burn_uncached()` with a fresh `fire_data` on every hit |
| Item hot flag bits | `item.cpp`, `flag_hot_bits.cpp` | type flags, own flags, inherited flags | `set_flag`/`unset_flag(s)`, deserialize, `update_inherited_flags`, type load | kept in step by those writers | every `combined_hot_flags()` recomputes all three parts from the flag sets |
| Belt linkage prototype | `item.cpp` | linkage type data | item factory load | factory version | build a fresh linkage item and weigh it |
| Effect type index | `effect.cpp` | the effect type map | effect type load/reset | cleared on every change to the map | look the id up in the map |
| Name caches: recipe result name, type tname | `recipe.cpp`, `item.cpp` | recipe result/variant/name, type, language | data load, language change | language version, recipe fields in the key, `Item_factory::clear`, `recipe_dictionary::reset` | build the name the original way (random engines kept) |
| Reachability open sky | `creature_tracker.cpp` | terrain of every sky level, transparency/floor caches | terrain writers (invalidate the reachability zones) | reachability epoch, map, map position | `open_sky_bottom()` again on every hit (only with the sky shortcut option) |
| Reachability tile tables | `creature_tracker.cpp` | terrain/furniture type data | data load | type count changes | compare every entry with the type data on each flood |
| Monster field type facts | `monmove.cpp` | field type data | data load | field type factory version | recompute the table on every use |
| NPC flag memo | `character.cpp`, `npc_craft_cache.h` | traits, mutations, bionics, effects, body parts, martial arts buffs | none inside a scope (scopes wrap pure scans) | scope end | `compute()` again on every hit |
| NPC nutrient memo | `consumption.cpp` | character, item type, own and inherited flags | none inside a scope | scope end | `compute_default_effective_nutrients()` on every hit |
| Zone query memo: type lookup, zones of a type, has-near, covering zones, zone filter | `clzones.cpp` | zone list, zone tile caches, vehicle zones, item (filter: keyed on the item's address) | zone edits, `cache_data`, `cache_vzones`, item changes | `filter_memo_scope` end (and every zone cache rebuild) | each kind is recomputed on its hit (zones of a type only when no vehicle zone refresh is pending) |
| Zone job requirement scan | `activity_item_handling.cpp` | items on each work-site tile, the worker's load | item moves, pickup, crafting | scope end, `requirement_scan_scope::invalidate()` after anything that changes items | the tile sorted out again: same items in the same order |
| E-file memo: device file types, storage candidates | `activity_actor.cpp`, `efile_fastpath.h` | files on a device; nearby e-storage devices and their free memory | file moves/copies, item moves | memo generation (each outermost `memo_scope`) | rebuilt and compared on every hit |
| Sound fire memo | `monster.cpp`, `sounds.cpp` | fire fields and FIRE_CONTAINER terrain around the source | field and terrain writers (none run while one sound is heard) | each sound | look for the fire again on every hit |
| Heat radiation scan (terrain memo, run-wise walk) | `game.cpp` | terrain, fire fields, line of sight around the item | none during one call | each call | `get_heat_radiation_reference()` and compare the total |
| Crafting estimates (time, success chance) | `crafting_gui_helpers.cpp` | crafter, recipe, batch size, nearby tools | none while the menu is open | menu session | ask the character again (random engines kept) |
| Crafting incremental filter | `crafting_gui_helpers.cpp` | available recipes, name filter, language | none while the menu is open | recipe set fingerprint | filter everything again when an answer was narrowed from an earlier one |
| Crafting sort context | `crafting_gui_helpers.cpp` | books nearby | none while the menu is open | menu session | `book_bonuses_nearby()` again: same factors for every proficiency |
| Crafting lazy availability | `crafting_gui_helpers.cpp` | crafter, inventory, recipe, batch | none while the menu is open | the availability object | worked out at construction too (random engines kept) and compared when the lazy answer is made |
| Recipe set id set, component index | `recipe_dictionary.cpp` | the recipes in the set | `include()`, `remove()`, `clear()` | `include()` keeps the id set and clears component answers; `remove()` drops the id set | `contains()` against a scan; `of_component()` against index + unindexed scan |
| EOC near overmap terrain (memo, snapshot) | `condition.cpp` | overmap terrain around the place | overmap terrain writers (they bump `overmap_terrain_epoch`) | the epoch | own switch `CATA_EOC_NEAR_OM_VERIFY`: the original scan |
| Incremental sunlight | `lightmap.cpp` | the level above's transparency, floor, sunlight; own outside cache | every cache writer moves `sun_revision` | sun revision | a full pass into scratch, compared with what the incremental pass left |
| Transparency caches kept across shifts, per-submap dirty bits | `map.cpp`, `lightmap.cpp` | terrain, furniture, fields, vehicles, outside cache, weather | every writer marks its submap dirty | dirty bits, input copies compared per build | every submap rebuilt again: must change nothing |
| Known-missing submaps (experimental, off by default; [SAVE_E.md](SAVE_E.md)) | `mapbuffer.cpp` | which quads are not on disk; which quads each region's zzip or directory holds | `mapbuffer::save_quad` / `commit_quad` (the only writers of quad files) | the quad and its region before every write or delete; everything on `MAPBUFFER.clear()`, a change of world, dimension or compression, and the switch | a cached "not there" is checked against the disk; a difference is reported, the entry dropped and the disk's answer used |
| Sight cast memo (batch E, experimental, off by default) | `lightmap.cpp`, `seen_cast_memo.h` | per level the avatar cast's transparency (`vision_transparency_cache`) and `floor_cache`; origin, map position, offset, up/down | the transparency, vision overlay, floor and vehicle caching builds, map shifts, `level_cache::clear` (none need to report: the memo compares the inputs inside the cast's reach with its copies) | a different origin, map position, offset or direction; a cast from a new tile; the back-off | the plain cast into scratch grids after every incremental cast, every level bit for bit |
| Level reach scan (batch E, experimental, off by default) | `map_visibility.cpp` | seen and camera caches of a level | every cast | per cast (memo of the existing per-generation answer) | the cell-by-cell scan on every scan |
| Save skip-unchanged hashes (map quads, overmap view/terrain) | `mapbuffer.cpp`, `overmap.cpp` | what was last written to / read from each file | every save, load; the reference save paths forget them | per file | read the stored file back when a write is skipped; a difference is reported and the file is written anyway |
| Overmap tile graphic (TILES) | `cata_tiles.cpp` | tileset, id, category, rotation, season | tileset load or change | emptied on tileset change | own switch `CATA_OM_TILE_CACHE_VERIFY`: resolve every hit the slow way |
| Reachability rows (batch E, experimental) | `creature_tracker.cpp`, `flood_fill_rows.h` | per level and row: the flood's tile test (see-through without fields, passable; the two vertical tests) | terrain/furniture writers (submap terrain stamp), transparency cache build, vehicles, fields when a field type can be impassable | per flood: transparency copy diff, submap pointer and stamp, rows holding vehicles or (when they matter) fields now or last time, map and position ([MONMOVE_E.md](MONMOVE_E.md)) | every kept row against a fresh fill, and the original span fill's order of occupied tiles against the row flood's |
| Failed-route memo (batch E, experimental) | `route_fail_memo.cpp`, `pathfinding.cpp` | per monster: its last complete failed search (target, box, expanded tiles), monster movement state | terrain/furniture (`geometry_revision`), fields (`field_revision`, when they can stop monsters), pathfinding and outside cache writes, vehicles near the box, the map position | checked before every use | the skipped search runs anyway; a route found is reported |
| Character flag sources (batch E, experimental) | `bodypart.cpp`, `martialarts.cpp`, `character.cpp` | which flags a body part type or a martial arts buff lists | body part / buff data load | each factory's version | `has_flag` computed with the full walks too |
| Kept game data (experimental, `CATA_KEEP_DATA`) | `keep_data.cpp` | all finalized game data, held from one game to the next | play: runtime item types and monster groups for unknown ids, requirements saved by activities and save backlogs, mapgen weighted-list order, trap item types, scenario start dates (all put back by `reset_for_new_game()`); anything that inserts into a generic factory (version check: then not kept) | a different predicted load cache key; `unload_data()` | `CATA_KEEP_DATA_VERIFY`: digest kept vs a fresh load, line by line |

Not verified at run time, and why:

- **Compiled item filters** (`zone_manager::cached_item_filter`, name filters):
  keyed on everything they read (the filter text and the language); a compiled
  filter is a pure function of those.
- **Load cache** (verification stamp, mapgen blueprint cache): used while game
  data loads, before a world exists; `tests/load_equivalence_test.cpp` loads with
  and without them and compares.
- **Fast paths that keep no state** (display stack key, listing leaf skip,
  stacking, vehicle and monster fast paths, scent, reconcile walk, batched
  add_items, uniform submaps, flat transparency read, light threads, EOC paths
  other than near_om, ...): there is no remembered answer to go stale. Each has
  an equivalence test, and the random-actions test runs everything with all of
  them on and all off.

### Open findings

What Verify caches has found and is not fixed yet. Tests count these
separately (`cache_verify::open_findings()`) and WARN, so the suite stays usable;
any other mismatch fails.

**Transparency cache: a gas field changes without its submap being marked dirty.**
In the verify scene of `tests/perf_switches_test.cpp` (a fire on item piles, with
smoke and hot air rising to z=1), the check that rebuilds every submap after each
incremental build finds one tile whose kept transparency is out of date:

- turn 12, tile (78,57,1), open air, no field now: kept 0.3948 (a smoke field),
  rebuilt 0.0395 (open air); another run: (80,63,1) kept 0 (dense smoke), rebuilt
  0.0395. In the random-actions test: (72,56,0), fire, smoke 2 and hot air
  present, kept 0.0383 (no smoke), rebuilt 0.3833.
- Weather, the outside cache and vehicles were unchanged (the report prints the
  inputs the build compares); the field itself changed without a dirty mark.
- About one run in four, depending on memory layout (never with ASLR off,
  `setarch -R`), which also made single-switch bisection unreliable.
- **Not caused by a fast path:** with one extra `on_field_modified()` in
  `map::gas_spread_to` (gas spreading into a tile that already has that gas
  raises its intensity without notifying the map: a candidate cause), the scene
  shows a stale tile in every run, and still does with every switch in the
  registry turned off.
- Effect in play: until something else on that submap changes, light and sight
  through the tile use the old field (slightly too clear or too thick smoke).
- Not fixed here: the fix changes what monsters and the player see, so it is a
  gameplay change and needs the root cause first. Candidate next step: log every
  write to a field entry's intensity or alive flag outside `on_field_modified()`
  (field entry setters, `gas_spread_to`, the flat gas kernel) with the tile, and
  compare against the dirty marks of the same pass.

**Random actions, long runs: a difference that depends on what the process
ran before.** `CATA_RANDOM_ACTIONS_SEEDS=1,2,3 CATA_RANDOM_ACTIONS_STEPS=400`:
seeds 1 and 3 agree in all three modes for 400 steps; seed 2 (after seed 1's
three 400-step runs in the same process) shows the all-on run's avatar differing
at step 122 (eating `test_100_kcal`, right after a save and reload). It is not a
fast path:

- run again in the same process, the all-on run differs again, but turning off
  any single switch, however unrelated (`CATA_NO_BUTCHER_STACK_INDEX`), gives
  the all-off result, so it is the run's position in the process, not a switch;
- `random_actions_order_probe` (`[.][random_actions_probe]`) runs seed 2 to that
  step in every order of on, off and verified, with and without 400 steps of
  seed 1 (in on, off and verified) first: every run gives the same avatar.

It is probably the transparency finding above: whether a gas tile's cache goes
stale depends on memory layout, Verify caches repairs it (so the verified run
can differ too), and the avatar's state at that step includes a light-dependent
effect (`glare`). Not proven. Two harness leaks found on the way are fixed in
the test: NPCs are now cleared before the map (a dying NPC dropped what the
last run left it onto the fresh map), and the avatar's consumption history is
reset (`clear_avatar()` keeps it).

### A new cache

1. List its inputs and every writer of those inputs in the table above, and what
   invalidates it.
2. Give it a verify mode: on a hit, `if( cache_verify::all )` work the answer out
   the slow way and call `cache_verify::mismatch()` on a difference (with
   `cache_verify::checked()` for the count). Keep the random engines
   (`cache_verify::rng_kept`) if the slow way can draw.
3. Add an equivalence test: the cache on and off from the same seed give the same
   results, and add its switch to the registry so the mid-run flip test and the
   random-actions test cover it.

## Inventory

"Startup" means the variable is read during static initialisation (before
`main`) into a global, or on first use into a function-local static; "per use"
means the code reads that variable every time it runs. Defaults are the values
with the variable unset. Code-only knobs have no variable; tests set them.

### Checks

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_VERIFY_CACHES=1` | off | Every cache also works its answer out the slow way; differences to `debug.log` (see Caches above) | `cache_verify.cpp` `cache_verify::all`, startup; per cache hit | now |

The older per-cache verify switches are listed next to it in the menu and with
their caches below.

### Fields, fire, light, scent, sound

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_FLAT_FIELDS=1` | flat on | Submap fields in flat arrays (`field_block`) instead of a map per tile ([FLAT_FIELDS_RESULTS.md](FLAT_FIELDS_RESULTS.md)) | `field.cpp` `flat_fields`, startup; per use by new submaps and field processing | **flushed**: every submap in `MAPBUFFER` is converted (`submap::set_flat_fields`), entries kept |
| `CATA_NO_FLAT_TRANSPARENCY=1` | on | Transparency build reads fields from the flat arrays | `lightmap.cpp` `flat_transparency_enabled`, startup; per submap per build | now (same cache either way). Was a function-local `static const`; now a global |
| `CATA_FLAT_FIELDS_VERIFY=1` | off | Check: every terrain fact the field code uses vs a fresh computation | `map_field.cpp` `flat_fields_check::verify`, startup; per use | now |
| `CATA_NO_FIRE_FUEL_SUMMARY=1` | on | Fires walk only the burnable items on their tile | `item_degrade.cpp` `fire_fuel_summary::enabled`, startup; per fire tile | **flushed**: `++item_fire_key_epoch`, every summary rebuilds before use |
| `CATA_FIRE_FUEL_VERIFY=1` | off | Check: rebuild each reused fire summary and compare | `fire_fuel_summary::verify`, startup; per use | now |
| `CATA_NO_HOT_UNBREAKABLE=1` | on | Fire burn reads UNBREAKABLE from hot flag bits | `item_degrade.cpp` `fire_fast_paths::hot_unbreakable`, startup; per item burned | now |
| *(code)* `fire_fast_paths` | on | Fire processing fast paths | `fire_fast_paths::enabled`; per use | now |
| *(code)* `burn_simulation_cache` | on | Per-type burn results cached | `burn_simulation_cache_enabled`; per use | **flushed**: `set_burn_simulation_cache_enabled` clears the cache and bumps the fire key epoch |
| *(code)* `field_fast_paths` | on | `add_field`, `spread_gas`, field decay fast paths | `field.cpp`; per use | now |
| `CATA_RAIN_DECAY_SKIP=0` | on | Rain decay subtracts entry counts instead of walking entry copies | `map_contextual.cpp` `rain_decay_skip_enabled`, startup; per rainy turn | now |
| `CATA_SCENT_REFERENCE=1` | off | On: the original scent diffusion code | `scent_map::use_reference_update`, startup; per turn | now (same scent) |
| `CATA_SOUND_FIRE_MEMO=0` | on | Sound processing memoises "is this source a fire" per source | `sounds::fire_memo_enabled`, startup; per sound | now |
| `CATA_SCENE_UNIFORM_OFF=1` | on | Outside/floor cache builds skip uniform submaps that mark nothing | `map_architectural.cpp` `scene_uniform_shortcut`, startup; per build | now |
| `CATA_SHIFT_TRANSPARENCY_REBUILD=1` | keep | Map shifts move transparency caches with the map | `map.cpp` `shift_keeps_transparency`, startup; per shift | now (each shift leaves the caches consistent either way) |
| `CATA_LIGHT_THREADS=N` | 0 | Buffered light sources cast by N workers (0: serial loop) ([LIGHTING_PARALLEL.md](LIGHTING_PARALLEL.md)) | `light_parallel_threads()`, first use; per light build | now (bit-identical for every N; range 0-64) |
| *(code)* `light_min_sources` | 64 | Levels with fewer light sources take the serial loop | `light_parallel::min_sources()`; per build | now |
| *(code)* `sunlight_incremental` | on | A level under roofs redoes only the tiles whose sunlight inputs changed ([MAP_CACHES.md](MAP_CACHES.md)) | `lightmap.cpp`; per pass | now (state is keyed on sun revisions) |
| `CATA_SEEN_CAST_MEMO=1` | **off** (experimental, batch E) | While the avatar stays on one tile, a recast of its view redoes only the segments of the 3D cast that read a changed input and replays the rest ([MAPCACHE_E.md](MAPCACHE_E.md)) | `lightmap.cpp` `seen_cast_memo_enabled`, startup (`mapcache_e_switch`); per avatar cast | now (the memo compares its inputs, so it is valid whatever happened while off) |
| `CATA_LEVEL_REACH_SCAN=1` | **off** (experimental, batch E) | "Does the view reach this level" ORs blocks of cells instead of testing each ([MAPCACHE_E.md](MAPCACHE_E.md)) | `map_visibility.cpp` `level_reach_scan_fast`, startup; per level per cast | now |
| `CATA_PERF_FOV_TRACE=1` | off | Debug: print what marks the field of view for a recast ([FOV.md](FOV.md)) | `lightmap.cpp` `perf_fov_trace`, startup; per build. Was three function-local `static const`s | now |
| `CATA_PERF_FOV_TILE=x,y,z` | unset | Debug: the FOV trace also prints this tile | `lightmap.cpp`, function-local static on first trace | **restart only** (a coordinate, shown as on/off) |

### Generation

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_MAPGEN_EAGER_CACHES=1` | lazy | Mapgen's scratch maps allocate level caches only when needed ([MAPGEN.md](MAPGEN.md)) | `map_visibility.cpp` `mapgen_lazy_caches`, startup; per use | now (a missing cache is created dirty and empty either way) |
| `CATA_OVERMAP_SAFE_SCAN_FULL=1` | fast | Special placement skips tiles that can't hold a SAFE_AT_WORLDGEN special | `overmap.cpp` `overmap_safe_scan_fast`, startup; per placement | now |

### Monsters

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_FAST_MONSTER_TURNS=1` | off | On: original code paths in per-turn monster processing ([MONSTER_TURNS.md](MONSTER_TURNS.md)) | `monmove.cpp` `monster_perf::reference_paths`, startup; per use | now |
| `CATA_NO_FAST_MONSTER=tile_flags` | on | `will_move_to` reads the tile once for all flag tests | `monmove.cpp`, function-local static on first use (list: `name[,name]` or `all`) | now |
| `CATA_NO_FAST_MONSTER=field_facts` | on | `will_move_to` reads only fields that can block or be impassable | same; the per-field-type table is rebuilt from the field type factory's version | now |
| `CATA_NO_FAST_REACHABILITY=1` | on | Reachability flood reads terrain straight from submaps ([REACHABILITY_ORDER.md](REACHABILITY_ORDER.md)) | `creature_tracker.cpp` `reachability_fast_predicate`, startup; per flood | now (same zones; cached zones stay valid) |
| option `REACHABILITY_SKY_SHORTCUT` | off | Open-air sky levels flooded in one step; same candidates, other order | `options.cpp` → `reachability_sky_shortcut` on options change | **game option**; changes results |
| `CATA_REACHABILITY_ROWS=1` | **off** (experimental, batch E) | The flood keeps its tile test as rows across floods and walks a word at a time; same visits in the same order ([MONMOVE_E.md](MONMOVE_E.md)) | `creature_tracker.cpp` `reachability_rows`, startup (default `reachability_rows_default`); per flood | now, cache flushed |
| `CATA_ROUTE_FAIL_MEMO=1` | **off** (experimental, batch E) | A monster's failed route search is not repeated from inside the area it explored while nothing it read changed | `route_fail_memo.cpp`, startup (default `route_fail_memo::default_enabled`); per search | now, cache flushed |
| `CATA_CHAR_FLAG_SOURCES=1` | **off** (experimental, batch E) | `Character::has_flag` skips the body part and buff walks for flags none of them lists | `bodypart.cpp` `char_flag_sources::enabled`, startup; per use | now |
| `CATA_WOUND_PAIN_HOIST=1` | **off** (experimental, batch E) | `Character::get_pain` tests pain immunity once, not per wound | `wound.cpp` `wound_pain_hoist::enabled`, startup; per use | now |

### Items

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_ITEM_FASTPATH=1` | on | Per-turn item processing fast paths ([ITEM_PROCESSING_RESULTS.md](ITEM_PROCESSING_RESULTS.md)) | `map_items.cpp` `item_processing_fastpath::enabled`, startup; per use | now |
| `CATA_NO_HEAT_TER_MEMO=1` | on | Heat scan reuses the last terrain's heat | `item_processing_fastpath::heat_ter_memo`, startup; per scan | now (memo lives for one scan) |
| `CATA_NO_LAZY_WATERTIGHT=1` | on | Watertight container check only when it can matter | `item_processing_fastpath::lazy_watertight`, startup; per item | now |
| `CATA_NO_NESTED_LOAD_FASTPATH=1` | on | Loading items moves saved contents into their pockets (no deep copy per nesting level), asks `item::length()` once in `is_compatible`, and skips the all-item-types scan of an ammo pocket's capacity when the rounds' own type settles it ([NESTED_CONTAINERS.md](NESTED_CONTAINERS.md)) | `nested_load_fastpath::enabled` (`item_pocket.cpp`), startup; per item loaded | now (same items either way) |
| `CATA_NO_ADD_ITEMS_BATCH=1` | on | `map::add_items` in one pass | `map::add_items_batch_enabled`, startup; per call | now |
| `CATA_RECONCILE_FULL_WALK=1` | fast | Wakeup reconcile walk visits only items with work | `map_items.cpp` `reconcile_fast_walk`, startup; per walk | now |
| `CATA_ITEM_WEIGHT_CACHE=0` | on | `item::weight()` cached by epoch ([ITEM_WEIGHT_CACHE.md](ITEM_WEIGHT_CACHE.md)) | `item_pocket.cpp`, function-local static on first use; per call | **flushed**: `set_cache_enabled` bumps the weight epoch, every cached weight is stale |
| `CATA_ITEM_WEIGHT_CACHE_VERIFY=1` | off | Check: every cached weight vs a fresh one | `item_pocket.cpp`, function-local static; per call | now |
| `CATA_NO_POCKET_SUM_CACHE=1` | on | Pocket volume/weight sums cached inside pickup / try_add scopes | `item_pocket.cpp` `pocket_sum_cache::enabled`, startup; per scope | **flushed**: `pocket_sum_cache::invalidate_all()` |
| `CATA_POCKET_SUM_CACHE_VERIFY=1` | off | Check: cached pocket sums vs fresh | `pocket_sum_cache::verify`, startup; per use | now |
| `CATA_NO_STACKING_FASTPATH=1` | on | `aggregated_contents()` shares one `stacks_with()` call | `item_container.cpp` `stacking_fastpath::enabled`, startup; per call | now |
| `CATA_NO_AGGREGATE_FASTPATH=1` | on | `aggregated_contents()` counts groups first, compares items for one group ([EFILES.md](EFILES.md)) | `item_container.cpp` `stacking_fastpath::deferred`, startup; per call | now (keeps no state) |
| `CATA_NO_EFILE_FASTPATH=1` | on | E-devices with many files: per-device lists built once per scope ([EFILES.md](EFILES.md)) | `efile_fastpath::enabled()`, function-local static on first use, override for tests and the menu | now (no state outlives one call) |
| `CATA_NO_DISPLAY_STACK_KEY=1` | on | Item lists compare a stacking hash first | `item.cpp` `display_stacking::use_keys`, startup; per list build | now (menus opened afterwards) |
| `CATA_NO_LISTING_LEAF_SKIP=1` | on | Inventory menus skip the contents walk of empty items | `inventory_ui.cpp` `inventory_listing::skip_childless`, startup; per entry | now |
| `CATA_NO_NAME_FASTPATH=1` | on | ASCII `lcmatch`, compiled filters, remembered names ([NAMES.md](NAMES.md)) | `cata_utility.cpp` `name_fastpath::enabled`, startup; per use | **flushed**: remembered recipe and type names are dropped |
| `CATA_NO_SAVED_RECIPES_FASTPATH=1` | on | `get_saved_recipes()` returns at once without the variable | `item.cpp` `saved_recipes_fastpath`, startup; per call. Was a function-local `static const` | now |
| `CATA_NO_BUTCHER_STACK_INDEX=1` | on | Butcher menu groups names through a hash map | `game.cpp` `butcher_stack_index_enabled()`, first use | now |
| option `FOOD_NO_MATERIAL_DEFAULT_HEAT` | off | Foods without materials use default heat values | `options.cpp` → `food_no_material_default_heat` | **game option**; changes behaviour |

### NPCs, zones, crafting

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_NPC_CRAFT_CACHE=1` | on | NPC stockpile scans: filter before LOS, rate once, memoise flags | `npcmove.cpp` `npc_craft_cache::enabled`, startup; per scan (memo scopes live for one scan) | now |
| `CATA_NO_NPC_ROUTE_MEMO=1` | on | NPC routes remember each tile's avoid answer for one search ([NPC_AI.md](NPC_AI.md)) | `pathfinding.cpp` `npc_ai_perf::memo_avoid`, startup; read per route call (the memo lives for that call / one `route_trip` loop) | now |
| `CATA_NO_DARK_PRUNE_HOIST=1` | on | Zone jobs: blindness/effects/own light worked out once per location pruning ([NPC_AI.md](NPC_AI.md)) | `activity_item_handling.cpp` `npc_ai_perf::dark_prune_hoist`, startup; read per pruning call (nothing kept after it) | now |
| `CATA_NO_NUTRIENT_MEMO=1` | on | NPC food scans remember default nutrients per (character, type, flags) ([ACTIVITIES_UPS.md](ACTIVITIES_UPS.md)) | `consumption.cpp` `npc_craft_cache::nutrient_memo_enabled`, startup; per scope | now (a scope lives one scan) |
| `CATA_ZONE_LEGACY=1` | off | On: original loot-sorting and zone-query paths ([ZONE_ACTIVITIES.md](ZONE_ACTIVITIES.md)) | `clzones.cpp` `zone_perf::legacy`, startup (`read_env`); per use | now (memo scopes live for one scan) |
| `CATA_ZONE_LEGACY_REQ_INVENTORY=1` | off | On: zone job materials check sees every stockpile item | `zone_perf::old_path(...)`, startup; per use | now |
| `CATA_ZONE_LEGACY_CONSTRUCT_INVENTORY=1` | off | On: construction sites checked against every item | same | now |
| `CATA_ZONE_LEGACY_DEST_CAPACITY=1` | off | On: destination volume summed per item | same | now |
| `CATA_ZONE_LEGACY_SCAN_ZONE_MEMO=1` | off | On: zone questions asked again every time | same | now |
| `CATA_ZONE_LEGACY_BATCH_ZONE_PREFILTER=1` | off | On: every item's destination worked out | same | now |
| `CATA_ZONE_LEGACY_BATCH_ORDER=1` | off | On: fit tested before zone | same | now |
| `CATA_NO_LAZY_AVAILABILITY=1` | on | Crafting menu: secondary availability only when shown | `crafting_gui_helpers.cpp`, function-local static on first use | now (objects live while the menu is open) |
| `CATA_NO_CRAFT_ESTIMATE_CACHE=1` | on | Crafting menu: time/success estimates remembered per session | same | now (per menu session) |
| `CATA_NO_INCREMENTAL_RECIPE_FILTER=1` | on | Crafting menu: a longer filter narrows the last result | same | now (per menu session) |
| `CATA_NO_SORT_CONTEXT_CACHE=1` | on | Crafting menu: sort context built once per crafter | `crafting_gui_helpers.cpp` `sort_context_cache_enabled`, startup. Was a function-local `static const` | now (per menu session) |
| `CATA_NO_KEEP_RECIPE_IDS=1` | on | Recipe sets keep their id set up to date on add | `recipe_dictionary.cpp`, function-local static; per add | now (the id set is either absent or complete in both modes) |
| `CATA_NO_LAZY_RECIPE_INDEX=1` | on | Recipe sets index on first question | same; per add/question | now (`component_index()` indexes anything pending in both modes) |

### Effects on condition

All read once at first use (`eoc_fastpath.cpp`, `effect_on_condition.cpp`) into
function-local statics, then per call ([EOC.md](EOC.md)). Every fast path takes
either path per call; the near-overmap memo and snapshot are keyed on the
overmap terrain epoch, so nothing needs a flush.

| switch | default | what it does | in-game change |
|---|---|---|---|
| `CATA_NO_EOC_NEAR_OM=1` | on | `u/npc_near_om_location` answers remembered while overmap terrain is unchanged | now |
| `CATA_NO_EOC_CONST_IDS=1` | on | Constant trait names resolved to ids at load | now |
| `CATA_NO_EOC_EVENT_CTX=1` | on | Event context built once per event | now |
| `CATA_NO_EOC_MATH_ARGS=1` | on | Math function arguments by reference | now |
| `CATA_EOC_NEAR_OM_VERIFY=1` | off | Check: memo/snapshot answers recomputed the original way | now |
| `CATA_EOC_PROFILE=1` | off | Debug: time every EOC activation by id. Was a function-local `static const` | now |

### Vehicles

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_VEH_FLAG_BITS=1` | on | `has_part()` tests bitflags | `vehicle_perf.cpp`, startup; per call ([VEHICLES.md](VEHICLES.md)) | now |
| `CATA_NO_VEH_LAZY_CONTROLS=1` | on | `idle()` looks for the driver only with turrets | same | now |
| `CATA_NO_VEH_RECHARGE_SKIP=1` | on | No recharger lookup without rechargers | same | now |
| `CATA_NO_VEH_CACHING_POS_ONCE=1` | on | Part positions computed once in vehicle caching | same | now |
| `CATA_NO_VEH_SCENT_WALK=1` | on | Scent blockers walked without a vehicle list | same | now |
| `CATA_NO_VEH_STABLE_ORDER=1` | on | Determinism fix: run-independent vehicle order | same | now; **changes results** (off is heap-address order) |

### Saving and loading

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_SAVE_NO_SKIP=1` | on | Saving skips files whose content is unchanged | `save_accel.cpp`, function-local static; per save | now: hashes are recorded on every write, and the reference path forgets them, so no stale hash can skip a changed file |
| `CATA_SAVE_NO_PARALLEL=1` | on | Map files compressed on several threads | same | now |
| `CATA_SAVE_THREADS=N` | 0 (hardware, ≤16) | Compression threads, main included | same | now (range 0-64) |
| `CATA_SAVE_E_MISSING=1` | **off** (experimental, `save_e::default_on`) | Known-missing submaps: lookups of quads not in memory remember "not on disk" and each region's list of quads ([SAVE_E.md](SAVE_E.md)) | `save_e.cpp`, startup; per lookup | flushed: changing it drops the cache |
| `CATA_NO_OVERMAP_LOAD_FASTPATH=1` | on | Reading an overmap stores each tile's map data summary directly, once per run of the same terrain ([SAVE_E.md](SAVE_E.md)) | `save_e.cpp` `save_e::overmap_load_fastpath`, startup; per overmap read | now |
| `CATA_NO_OVERMAP_SAVE_FASTPATH=1` | on | Writing an overmap reads each tile's map data summary in place ([SAVE_E.md](SAVE_E.md)) | `save_e.cpp` `save_e::overmap_save_fastpath`, startup; per overmap written | now |
| `CATA_NO_OVERMAP_SAVE_SPLIT=1` | on | Writing an overmap: terrain layers and map data on a worker thread, the rest on the main thread, joined in order ([SAVE_E.md](SAVE_E.md)) | `save_e.cpp` `save_e::overmap_save_split`, startup; per overmap written | now |
| `CATA_NO_LOAD_ACTUALIZE_FASTPATH=1` | on | Loading submaps into the map (save load, shifts): per-tile steps read from the submap, skipped when they would return at once ([SAVE_E.md](SAVE_E.md)) | `save_e.cpp` `save_e::actualize_fastpath`, startup; per submap loaded | now |
| `CATA_NO_BG_LOAD=1` | on | Main menu loads the last world's data in the background | `background_load.cpp` `background_load::enabled`, startup; when the main menu starts a load | **next load**. Was `const` |
| `CATA_NO_BG_LOAD_BROWSE=1` | on | While the background load runs, the Load tab opens and browses worlds and characters without waiting; the menu waits only when a save is picked, or for new games, settings, the world tab, help and the tutorial ([STARTUP.md](STARTUP.md)) | `background_load.cpp` `browse_while_loading`, startup; per main menu action | now |
| `CATA_NO_BG_LOAD_PROGRESS=1` | on | When the menu has to wait for the background load, the loading screen shows the worker's current step (its image and tip too). Off: a static "Please wait" pop-up | `background_load.cpp` `progress_screen`, startup; per wait | now |
| `CATA_NO_BG_LOAD_EARLY_ERRORS=1` | on | The background load's held error messages are reported as soon as it finishes, at the main menu (same messages, same order). Off: after a save is picked | `background_load.cpp` `early_messages`, startup; main menu loop | now |
| `CATA_NO_BG_LOAD_TILESET=1` | on | The background load also parses the tileset(s) and decodes and bakes the atlas images (up to 384 MB of baked surfaces), leaving only the texture upload on the main thread after a save is picked ([STARTUP.md](STARTUP.md)). Tiles builds only | `background_load.cpp` `prepare_tileset`, startup; when the main menu starts a load | **next load** |
| `CATA_NO_BG_LOAD_AGAIN=1` | on | Back at the main menu from a game, the background load starts again, so a second load in the same run is as quick as the first. Off: only the first main menu of a run starts one ([STARTUP.md](STARTUP.md)) | `background_load.cpp` `again_after_game`, startup; when the main menu opens | **next load** |
| `CATA_NO_BG_LOAD_COSMETIC_SOUNDS=1` | on | While a background load's result waits at the main menu, menu sound effects choose their variant with the cosmetic random engine. Off: the world engine, and a draw from it on the main thread discards the background load (with sound on, a cursor move at the menu made the next load a foreground one) | `background_load.cpp` `cosmetic_menu_sounds`, startup; `sdlsound.cpp` per sound (sound builds) | now |
| `CATA_NO_BG_LOAD_NEW_WORLD=1` | on | Background data loads for worlds without saves too: the main menu's load also runs for a last-played world with no characters, and the world creation screen loads the world being made from a copy of it while the player sets it up, restarting when its mods or options change and stopping (at the next file or loading step) before renaming, the mod manager, advanced options, reset, randomize or quitting. `game::setup()` uses the result when the created world's load cache key matches; same data, same messages ([STARTUP.md](STARTUP.md)). Off: only the last-played world, and only if it has saves | `background_load.cpp` `background_load::new_world`, startup; when the main menu or world creation screen starts a load | **next load** |
| `CATA_KEEP_DATA=1` | **off** (experimental, batch E) | Keep the finalized game data in memory across games: back at the main menu it is not unloaded (the menu skips its core reload and its background load for a world whose predicted load cache key matches), and `game::setup()` uses it when the new game's predicted key (`load_cache::predict_key_for_active_world()`: binary, data files, mods, world and game options) equals the held one and no generic factory's version moved since finalization; per-game state in the data is reset ([KEEP_DATA.md](KEEP_DATA.md)) | `keep_data.cpp` `keep_data::enabled`, startup; at each `game::setup()` and main menu | **next load** |
| `CATA_KEEP_DATA_VERIFY=1` | off | Where the kept data would be used, digest it, load fresh as without the switch, digest again and report each differing line through `cache_verify::mismatch( "keep data", ... )`; also reports factories changed during play. Also on with `CATA_VERIFY_CACHES` | same, `keep_data::verify_own` | **next load** |
| `CATA_NO_VERIFY_STAMP=1` | on | Skip JSON verification for data verified before ([STARTUP.md](STARTUP.md)) | `load_cache.cpp`, startup; when data loading begins | **next load**. Was `const` |
| `CATA_NO_BLUEPRINT_CACHE=1` | on | Reuse parsed mapgen blueprints | same | **next load**. Was `const` |
| `CATA_NO_STAMP_ERROR_REPLAY=1` | on | Write the verification stamp (and blueprint census) after loads that reported errors; a load using the stamp reports verification's errors again ([STARTUP.md](STARTUP.md)). Off: the old rule, no stamp after any error, and stamps written after loads with errors are not used | `load_cache.cpp` `stamp_error_replay_enabled`, startup; when verification would run | **next load** |
| `CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1` | on | Building the achievement watchers on load or game start: event sets read in place, each event transformation computed once per call instead of once per statistic using it ([ACHIEVEMENTS_LOAD.md](ACHIEVEMENTS_LOAD.md)) | `event_statistics.cpp` `achievements_load::fastpath`, startup; per `init_watchers` call and per statistic value | now: the remembered transformations live only inside one `init_watchers` call |
| `CATA_NO_LOAD_ERRORS_ONCE=1` | on | Pop-ups for game data errors (loading and verification, foreground or background load) show only on the first load with a given load cache key (mods, data files, binary, options); later loads log them to debug.log only. Errors during play always pop up. Tests are unaffected (test mode shows no pop-ups; capture and `debug_has_error_been_observed()` as before) ([STARTUP.md](STARTUP.md)) | `load_cache.cpp` `load_error_popups_once`, startup; at the end of each data load; marker `errors_shown.json` in the key directory | **next load** |

### Profiling and tooling

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_PERF_STALL_MS=N` | 0 (off) | Log turns slower than N ms ([README.md](README.md)) | `perf_hooks.cpp` `stall_ms`, startup (now also in static init, so tests see it) | now (also under Profiling hooks) |
| `CATA_RECORD=1` | off | Record input (`--record`) | `main()` at startup | **restart only** |
| `CATA_REPLAY_PROFILE_FROM=N` / `CATA_REPLAY_PROFILE=1` / `CATA_REPLAY_EXIT=1` | unset | Replay profiling and exit ([README.md](README.md), `replay.sh`) | `input_recorder.cpp` when a replay starts | **restart only** |
| `CATA_LOAD_RNG_TRACE=1` | off | Trace random draws while loading (`rng-trace-diff.sh`) | `main()` and background load | **restart only** |
| `CATA_LOAD_DIGEST=path` | unset | Write a digest after a background load (`bg-load-equivalence.sh`) | background load | **restart only** (shown as on/off) |
| `CATA_DISABLE_TINT_OVERLAY=1` | off | Tiles: draw without the coloured-light tint | `cata_tiles.cpp` `tint_overlay_off`, startup; per draw (TILES builds only) | now. Was a function-local `static const` |
| `CATA_NO_SDL_FAST_PARAM_CHECKS=1` | quick checks | Tiles: SDL's full parameter checks (`SDL_INVALID_PARAM_CHECKS` 2): every texture drawn is looked up in SDL's object table ([MAP_ZOOM.md](MAP_ZOOM.md)) | `sdltiles.cpp` `sdl_fast_param_checks_flag()`, first renderer creation; applied to SDL's hint at each renderer creation and by the menu (TILES only) | now (SDL reads the hint on every call) |
| `CATA_NO_OM_TILE_CACHE=1` | cache on | Tiles: overmap tile graphics resolved the slow way ([OVERMAP_UI.md](OVERMAP_UI.md)) | `cata_tiles.cpp` `om_resolve_switches()`, first `draw_om`; per frame (TILES only) | now (entries depend on the tileset only). Was a `static const` |
| `CATA_OM_TILE_CACHE_VERIFY=1` | off | Tiles: every overmap tile cache hit resolved the slow way too | same | now |
| `CATA_DISABLE_SPRITE_SHADERS=1` | off | Tiles: no shader variant path | renderer probe at startup (TILES only) | **restart only** |
| `CATA_FORCE_ATLAS_VARIANTS=1` | off | Tiles: bake variants into the atlas | tileset load (TILES only) | **restart only** |
| `CATA_PREFILTER_LOOKUP=manual` | unset | Tiles: skip the hardware lookup probe | renderer probe (TILES only) | **restart only** |
| Profiling window | — | Debug menu → Info → Profiling hooks; `kill -USR1` | — | (its own page) |

**Totals:** 111 entries in a console build (118 with TILES): 92 change in a
running game (83 "now" + 9 "cache flushed"; 96 with TILES), 10 apply at the next
load, 7 are restart only (10 with TILES), 2 are game options. 5 of the
changeable ones are code-only knobs. 91 are checked by the mid-run flip test
(95 with TILES: all runtime ones except `CATA_NO_VEH_STABLE_ORDER`, which changes
results). Of these, 9 are batch E ([E_COMBINED.md](E_COMBINED.md)): 7 runtime
caches/fast paths (4 now, 3 flushed) and `CATA_KEEP_DATA` /
`CATA_KEEP_DATA_VERIFY` at the next load, all off by default.

### Not registered

- `SDL_GPU_DRIVER`, `SDL_VIDEODRIVER`: SDL's own, read by SDL at startup.
- `HOME`, `XDG_*`, `LOCALAPPDATA`, `USER`, `PATH`: paths, not switches.
- Test-only variables, read by test cases, not by the game: `CATA_BENCH_ONLY`,
  `CATA_PERF_*` (scene and size selectors in `tests/perf_*`), `CATA_DET_*`
  (determinism test), `CATA_FIELD_DIGEST_PRINT`, `CATA_PERF_SWITCHES_OUT`.
- Test-only flags with no variable that would be unsafe or meaningless in a
  game: `overmap_safe_scan_skip_all_for_test`.

## Adding a switch

Put the variable where the code reads it, as before, seeded from its variable:

```cpp
bool my_fast_path = std::getenv( "CATA_NO_MY_FAST_PATH" ) == nullptr;
```

then add one line to the table in `build()` in `src/perf_switches.cpp` (declare
the variable in a header, or with `extern` at the top of that file):

```cpp
PERF_BOOL( "CATA_NO_MY_FAST_PATH", "My fast path", "What it does.", my_fast_path, 1, now ),
```

- `PERF_BOOL( env, label, description, variable, default, when )`: a bool
  variable. `default` is its value with the variable unset.
- `PERF_BOOL_FN( env, label, description, getter-expression, setter, default, when )`:
  through a getter and a setter (a function that also flushes a cache: use
  `flushed`).
- `PERF_INT( env, label, description, getter, setter, default, min, max, when )`.
- `PERF_STARTUP( env, label, description )`: read-only, read from the
  environment (restart only).
- `PERF_OPTION( option_id, label, description, cached_global )`: a game option.
- Wrap in `flip( ..., "0" )` when the variable turns something off with a value
  other than "1" (the seeding test sets it), `changes_results( ... )` when
  flipping changes the simulation on purpose, `no_env( ... )` for a code-only knob.
- An experimental fast path that stays off by default until it has been played
  with (batch E, [MAPCACHE_E.md](MAPCACHE_E.md)): seed it with
  `mapcache_e_switch( "CATA_NAME" )` (`src/mapcache_e.h`; `=1` on, `=0` off,
  unset the branch default `mapcache_e_default_on`), give the entry the default
  `mapcache_e_default_on ? 1 : 0` and wrap it in `as( role::experimental, ... )`.
  The random-actions test counts it as a fast path whose "on" is 1; turning every
  batch E cache on by default is the one line `mapcache_e_default_on = true`.
  (Both markers exist on the combined batch E branch, [E_COMBINED.md](E_COMBINED.md);
  the random-actions test treats either as "on is 1".)
- Or `experimental( ... )` for a new cache that stays off by default until it has
  been played with Verify caches on (batch E): the menu marks it
  "(experimental)", and code that turns every fast path on (the random-actions
  test) turns it on whatever its default. Keep the default in one constant next
  to the code (`default_enabled`), used both to seed the variable and as the
  entry's default, so turning it on is one line.
- `when`: `now`, `flushed`, `next_load` (see the table above). If a flip in a
  running game could leave a cache inconsistent and there is no flush, use
  `next_load` or `PERF_STARTUP` instead of `now`.

The tests pick the new entry up by themselves: `perf_switches_registry`
(well formed, reads back), `perf_switches_seeded_from_env` (a child process with
`flip_env` set reports it flipped, origin `env`), and, for `now`/`flushed`
entries without `changes_results`, `perf_switches_flip_mid_run`. Then add a row
to the inventory above.
