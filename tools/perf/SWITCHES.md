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
| NPC vision memo: vision range, sight ranges, relation mutations | `character.cpp`, `monster.cpp`, `npc_vision_memo.h` | per, vision modes, worn GNV items, NIGHT_VISION flag, NIGHT_VIS enchantment, night_vis limb score, sight_max, ambient light at the NPC and at the target (key), functioning mutations | nothing inside `npc::assess_danger` but the fire effect it may add | scope end (one `assess_danger` call); `scope::invalidate()` after the fire effect | the range, the sight range and the mutation list worked out again on every hit |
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
| Save skip-unchanged hashes (map quads, overmap view/terrain) | `mapbuffer.cpp`, `overmap.cpp` | what was last written to / read from each file | every save, load; the reference save paths forget them | per file | read the stored file back when a write is skipped; a difference is reported and the file is written anyway |
| Overmap tile graphic (TILES) | `cata_tiles.cpp` | tileset, id, category, rotation, season | tileset load or change | emptied on tileset change | own switch `CATA_OM_TILE_CACHE_VERIFY`: resolve every hit the slow way |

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

**Random actions, seed 1 on macOS arm64: all off and Verify caches differ
from all on at step 92 (a 41-turn wait with fire), "(none alone)". Fixed in
the test harness; not a fast path.** The probe showed every mode agreeing
within one process; across processes the result followed whether the load
verified the data (stamp miss) or not. Root cause, found by diffing
`CATA_PROBE_TRACE` draw traces of two processes: `weather_generator::
current_winddir` is a static, drawn from the world engine on the first weather
update of the process and kept (changing only by `one_in( W * 2160 )`) across
games. In tests that first update comes during loading, from whatever state
the engine has then (verification draws on it, so the stamp changed it; on
Linux it even varied per process), and later runs inherit the last run's
direction. Wind direction steers fire spread, gas drift and the wind blocker
rolls, so the same seed burned differently. Game behaviour (upstream) is kept;
`run()` now resets the direction so each run draws it from its own seed, as a
game's first update does. Two more leaks fixed there: the avatar's activity
history (`clear_avatar()` keeps it; it set the first run's digestion apart,
the old "first run differs at eat" finding) and the clock when
`clear_avatar()` feeds the avatar (it ate at the previous run's end turn).
`random_actions_runs_do_not_depend_on_leftover_state` disturbs all three
between two runs of a seed and requires identical digests; it fails without
each fix.

The transparency open finding above is a separate thing: gas spreading from
one submap into an existing entry of the same gas in a submap processed
earlier in the pass (`gas_spread_to()`, `f != nullptr`) raises its intensity
without `on_field_modified()`; traced once at (71,70,0) after processing
(6,5,0). It happens identically in all modes of a process (it needs no
switch); Verify caches repairs it. Not fixed (the fix changes what is seen).

Probe tools: `CATA_PROBE_PLAN` (replay check_seed's runs), `CATA_PROBE_AT`,
`CATA_PROBE_FLIP` (pair bisection), `CATA_PROBE_LIST`, `CATA_PROBE_STATE`
(avatar, items, monsters, fields), `CATA_PROBE_STEPS` (every step's digest)
and `CATA_PROBE_TRACE=file` (every world engine draw with offsets; symbolise
with `addr2line -f -C -i -e tests/cata_test`). Compare processes one after
another, not two at once in one checkout.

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
| `CATA_PERF_FOV_TRACE=1` | off | Debug: print what marks the field of view for a recast ([FOV.md](FOV.md)) | `lightmap.cpp` `perf_fov_trace`, startup; per build. Was three function-local `static const`s | now |
| `CATA_PERF_FOV_TILE=x,y,z` | unset | Debug: the FOV trace also prints this tile | `lightmap.cpp`, function-local static on first trace | **restart only** (a coordinate, shown as on/off) |
| `CATA_NO_MONSTER_FIELD_IDS=1` | on | `map::monster_in_field` compared the field's type with each of the 17 types a monster reacts to (acid, sap, fire, smoke, gases, electricity, ...) as `cur_field_type == fd_x`, converting the string id `fd_x` to an int id (two factory lookups, one for the `fd_null` fallback) at every comparison, for every field under every monster, every turn: 1.75% of a modded 8-hour waiting turn. The int ids are now converted once per load of the field types (the same conversion), with the factory's version, as `cached_field_type_facts` does. Same comparisons. Test: `monster_field_ids_same_effects` | `map_field.cpp` `field_perf::monster_field_ids`, startup; per field under a monster | now |

### Generation

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_MAPGEN_EAGER_CACHES=1` | lazy | Mapgen's scratch maps allocate level caches only when needed ([MAPGEN.md](MAPGEN.md)) | `map_visibility.cpp` `mapgen_lazy_caches`, startup; per use | now (a missing cache is created dirty and empty either way) |
| `CATA_OVERMAP_SAFE_SCAN_FULL=1` | fast | Special placement skips tiles that can't hold a SAFE_AT_WORLDGEN special | `overmap.cpp` `overmap_safe_scan_fast`, startup; per placement | now |

### Random numbers

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_FAST_RNG=1` | on | The world, item-seed and other `cata_default_random_engine`s are now `cata_minstd_rand0`: the same generator as `std::minstd_rand0` (same seeding, same outputs), stepping with the Mersenne-prime identity instead of a 64-bit `%`. `rng(lo, hi)` (so `one_in`, `dice`, ...) maps the engine's output to the range inline, with the algorithm of this platform's `std::uniform_int_distribution` (libstdc++'s downscaling, in 32-bit arithmetic; libc++'s independent-bits path, up to 30 bits; anything else goes to std). A startup self-check compares both against `std::minstd_rand0` and `std::uniform_int_distribution` and turns the switch off on any difference. Same numbers in the same order. Microbenchmark, `one_in(20)`: libstdc++ 5.2 → 3.6 ns, libc++ 16.9 → 8.6 ns; `rng_float` 7.8 → 5.2 ns (libstdc++). Test: `fast_rng_same_numbers` | `rng.cpp` `rng_perf::fast`, startup (self-check); per draw | now |

### Monsters

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_FAST_MONSTER_TURNS=1` | off | On: original code paths in per-turn monster processing ([MONSTER_TURNS.md](MONSTER_TURNS.md)) | `monmove.cpp` `monster_perf::reference_paths`, startup; per use | now |
| `CATA_NO_FAST_MONSTER=tile_flags` | on | `will_move_to` reads the tile once for all flag tests | `monmove.cpp`, function-local static on first use (list: `name[,name]` or `all`) | now |
| `CATA_NO_FAST_MONSTER=field_facts` | on | `will_move_to` reads only fields that can block or be impassable | same; the per-field-type table is rebuilt from the field type factory's version | now |
| `CATA_NO_FAST_MONSTER=same_level_first` | on | A monster's "is any neighbouring square free?" test (`monster::move`) tries its own level before the levels above and below. Same answer: the test only asks whether one exists, and only reads ([PARALLEL_MONSTERS.md](PARALLEL_MONSTERS.md) §5). Tests: `monster_same_level_first_free_neighbour_matches`, `monster_serial_paths_same_game` | same | now |
| `CATA_NO_FAST_MONSTER=danger_roll_run` | on | The zombie danger call (`PARROT_AT_DANGER`) rolls its `one_in( 20 )` per creature through `one_in_run`, which fetches the engine once per scan. Same rolls in the same order; while draws are recorded or traced, or with `CATA_NO_FAST_RNG`, it rolls through `one_in()` (same section). Tests: `one_in_run_matches_one_in`, `monster_serial_paths_same_game` | same | now |
| `CATA_NO_FAST_REACHABILITY=1` | on | Reachability flood reads terrain straight from submaps ([REACHABILITY_ORDER.md](REACHABILITY_ORDER.md)) | `creature_tracker.cpp` `reachability_fast_predicate`, startup; per flood | now (same zones; cached zones stay valid) |
| option `REACHABILITY_SKY_SHORTCUT` | off | Open-air sky levels flooded in one step; same candidates, other order | `options.cpp` → `reachability_sky_shortcut` on options change | **game option**; changes results |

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
| `CATA_NO_NPC_VISION_MEMO=1` | on | NPC danger checks work out the NPC's vision range, sight ranges and monster-relevant mutations once per check, not once per creature looked at | `character.cpp` `npc_vision_memo::enabled`, startup; read when `npc::assess_danger` opens its scope (the memo lives for that call) | now |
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

### Waiting screen

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_WAIT_REDRAW_CAP=1` | on | While sleeping, waiting or doing a long activity, the waiting screen's popup-only frames (one per game minute) are shown at most every `CATA_WAIT_REDRAW_MS` of wall time. Whole-screen redraws keep their game-time schedule (every 5 game minutes, 30 asleep; every turn while autodriving, 5 turns in first aid), because drawing the map also fills in map memory. The turn, its random numbers and map memory are unchanged; only frames are dropped. In a tiles build each frame's present waits for the display (vsync, 8–17 ms). Each wait logs a `Waiting screen:` line in `debug.log` (frames, whole-screen redraws, dropped, presents and the ms spent presenting). Test: `wait_redraw_cap_keeps_the_game_and_the_whole_screen_redraws` (same turns and next random number as the cap off, against a cap-off control run; same whole-screen redraw count) and `wait_redraw_cap_drops_popup_frames_that_come_too_soon` ([WAIT_REDRAW.md](WAIT_REDRAW.md)) | `do_turn.cpp` `game::handle_progress_ui` → `wait_ui::allow_frame` | now |
| `CATA_WAIT_REDRAW_MS=N` | 250 (4 frames a second) | The shortest wall-clock gap between waiting-screen frames; 0 = no cap | same | now (range 0-2000) |
| `CATA_DEBUG_EMULATE_VSYNC_HZ=N` | off | Measurement only, tiles builds: every present waits for the next tick of an N Hz clock, as a present with vsync on a real display does. For machines without a display (the container, the offscreen or dummy video driver), where presents never wait | `sdltiles.cpp` `refresh_display` | restart only (not in the menu) |

### Saving and loading

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_SAVE_NO_SKIP=1` | on | Saving skips files whose content is unchanged | `save_accel.cpp`, function-local static; per save | now: hashes are recorded on every write, and the reference path forgets them, so no stale hash can skip a changed file |
| `CATA_SAVE_NO_PARALLEL=1` | on | Map files compressed on several threads | same | now |
| `CATA_SAVE_THREADS=N` | 0 (hardware, ≤16) | Compression threads, main included | same | now (range 0-64) |
| `CATA_NO_BG_LOAD=1` | on | Main menu loads the last world's data in the background | `background_load.cpp` `background_load::enabled`, startup; when the main menu starts a load | **next load**. Was `const` |
| `CATA_NO_BG_LOAD_BROWSE=1` | on | While the background load runs, the Load tab opens and browses worlds and characters without waiting; the menu waits only when a save is picked, or for new games, settings, the world tab, help and the tutorial ([STARTUP.md](STARTUP.md)) | `background_load.cpp` `browse_while_loading`, startup; per main menu action | now |
| `CATA_NO_BG_LOAD_PROGRESS=1` | on | When the menu has to wait for the background load, the loading screen shows the worker's current step (its image and tip too). Off: a static "Please wait" pop-up | `background_load.cpp` `progress_screen`, startup; per wait | now |
| `CATA_NO_BG_LOAD_EARLY_ERRORS=1` | on | The background load's held error messages are reported as soon as it finishes, at the main menu (same messages, same order). Off: after a save is picked | `background_load.cpp` `early_messages`, startup; main menu loop | now |
| `CATA_NO_BG_LOAD_TILESET=1` | on | The background load also parses the tileset(s) and decodes and bakes the atlas images (up to 384 MB of baked surfaces), leaving only the texture upload on the main thread after a save is picked ([STARTUP.md](STARTUP.md)). Tiles builds only | `background_load.cpp` `prepare_tileset`, startup; when the main menu starts a load | **next load** |
| `CATA_NO_BG_LOAD_AGAIN=1` | on | Back at the main menu from a game, the background load starts again, so a second load in the same run is as quick as the first. Off: only the first main menu of a run starts one ([STARTUP.md](STARTUP.md)) | `background_load.cpp` `again_after_game`, startup; when the main menu opens | **next load** |
| `CATA_NO_BG_LOAD_COSMETIC_SOUNDS=1` | on | While a background load's result waits at the main menu, menu sound effects choose their variant with the cosmetic random engine. Off: the world engine, and a draw from it on the main thread discards the background load (with sound on, a cursor move at the menu made the next load a foreground one) | `background_load.cpp` `cosmetic_menu_sounds`, startup; `sdlsound.cpp` per sound (sound builds) | now |
| `CATA_NO_BG_LOAD_NEW_WORLD=1` | on | Background data loads for worlds without saves too: the main menu's load also runs for a last-played world with no characters, and the world creation screen loads the world being made from a copy of it while the player sets it up, restarting when its mods or options change and stopping (at the next file or loading step) before renaming, the mod manager, advanced options, reset, randomize or quitting. `game::setup()` uses the result when the created world's load cache key matches; same data, same messages ([STARTUP.md](STARTUP.md)). Off: only the last-played world, and only if it has saves | `background_load.cpp` `background_load::new_world`, startup; when the main menu or world creation screen starts a load | **next load** |
| `CATA_NO_VERIFY_STAMP=1` | on | Skip JSON verification for data verified before ([STARTUP.md](STARTUP.md)) | `load_cache.cpp`, startup; when data loading begins | **next load**. Was `const` |
| `CATA_NO_BLUEPRINT_CACHE=1` | on | Reuse the faction camp blueprint terrain/furniture census from the load cache (`blueprint_census_v2.json`). Keyed by blueprint and parameters, not the turn: a census that drew no random numbers cannot depend on it (`blueprint_census_independent_of_turn`). With the turn in the key (v1), every load after a game missed and the file grew by a full set per game | same | **next load**. Was `const` |
| `CATA_NO_MAPGEN_PHASE_BUCKETS=1` | on | Mapgen setup orders each map's pieces and set-map points by phase with a counting sort (`cata::stable_bucket_sort`: one `phase()` call per piece, one move) instead of `std::stable_sort`; same order (`stable_bucket_sort_matches_stable_sort`). About a third of "Mapgen weights" at load | `mapgen.cpp` `mapgen_perf::phase_buckets`; `jmapgen_objects::finalize`, `setup_common` | **next load** |
| `CATA_NO_WOUND_FIX_ONE_PASS=1` | on | `wound_fix::finalize` ran `requirement_data::finalize()` (a pass over all ~11,000 requirement sets, not including the fix's own requirements) once per wound fix: 123 passes. A pass is not idempotent (it merges duplicate alternatives, then appends tool subtypes, so a second pass over a tool and its subtypes appends them again; repeated passes settle within a few). Each fix now runs a pass only until one reports no change (`requirement_data::finalize_reporting_change`); this finalize does not change the table, so the skipped passes would have changed nothing. By this step the table has settled, so one pass runs. The "Wound Fixes" load step, ~0.3 s → ~3 ms. Test: `fix_requirement_passes_same_data` | `wound.cpp` `wound_perf::one_pass`; every load | **next load** |
| `CATA_NO_LAZY_PARENT_TERRAIN=1` | on | Verifying's "Mapgen definitions" (~1.4 s whenever the load cache's key changes) spent about half its time in `check_common` building each json mapgen's terrain tile by tile (`collect_terrain_data`: a `std::map` of `std::set`s, the terrain of every palette piece worked out again at each of its tiles). Only `check_nested_overlaps` reads it, where a nested map's terrain lands on a furniture tile, which most mapgens never reach. Now it is built then. Building it reports nothing, so the messages are the same. Test: `mapgen_overlap_checks_same_decisions` (every comparison the overlap check makes, both ways) and `mapgen_checks_same_messages` | `mapgen.cpp` `mapgen_perf::lazy_parent_terrain`; verification | **next verification** |
| `CATA_NO_SIBLING_OVERLAP_MEMO=1` | on | The sibling half of `check_nested_overlaps` gathered every nested variant's terrain and furniture tiles again for each parent placing it, then compared each pair by checking every terrain tile against every furniture tile. Now each variant's tiles are gathered once per verification (cleared with the other nested caches) and a sibling's furniture positions go into a hash set, so a terrain tile is one lookup. The first overlapping tile of each pair, in the old order, is the same, so the same messages. Test: `mapgen_overlap_checks_same_decisions` | `mapgen.cpp` `mapgen_perf::sibling_overlap_memo`; verification | **next verification** |
| `CATA_NO_CENSUS_UNIFORM_MAP=1` | on | The blueprint census ("Crafting recipes", about 1.3 s whenever the load cache's key changes: a rebuild, or a data, mod or option change) runs each faction camp blueprint on a `small_fake_map`: 2×2 submaps × 21 levels. Each of the 84 submaps was filled tile by tile first, which allocates its per-tile storage (fields included); nearly all of the census time went there, though a blueprint writes to one level. Now the submaps start uniform (the same terrain, no furniture, no traps: what the fill made) and get storage only where the blueprint writes; the count then skips levels whose submaps are all still uniform in the base terrain (about 12,000 tile reads per blueprint, each with a furniture id lookup, of which those levels add nothing). Only the census does this; the camp code's own scratch maps are unchanged. Test: `census_uniform_map_same_counts` | `mapgen.cpp` `mapgen_perf::census_uniform_map`, `map.cpp` `small_fake_map`; loads with no cached census | **next load** |
| `CATA_NO_MAPGEN_MERGE_ONCE=1` | on | "Mapgen weights" ends by merging each map's pieces' parameters into the map's (`finalize_parameters`), once per placed piece: a nested piece from a palette is merged at every tile of its symbol, and each merge built a "%s within %s" context string for every nested map it can pick, which is only used in a message. Merging only adds parameters, so with the count unchanged since a piece's last merge, and that merge silent, merging again does nothing; those repeats are skipped. A nested map with no parameter below nest scope (nearly all) no longer builds the string. Same parameters, same messages. Measured (4-core Linux container, 8 mods, 4 interleaved runs each): Mapgen weights 744 → 554 ms. Test: `mapgen_merge_once_same_parameters` | `mapgen.cpp` `mapgen_perf::merge_parameters_once`; every load | **next load** |
| `CATA_NO_MAPGEN_SETUP_TRIMS=1` | on | Two trims to "Mapgen weights" setup. `jmapgen_objects::finalize` sorted the pieces by phase (the bucket sort of `CATA_NO_MAPGEN_PHASE_BUCKETS`), asking each piece its `phase()` (a virtual call) and building a key array per map; now the phase is recorded as each piece is added (for row pieces, once per symbol in the row symbol cache) and the sort uses those. And each row went through `utf8_display_split_into`; a row of printable ASCII (nearly all of them) now reads byte `i` as symbol `i`, which is what the splitter gives it. Same pieces in the same order, same messages. Measured (4-core Linux container, 8 mods, 4 interleaved runs each): Mapgen weights 814 → 738 ms. Test: `mapgen_setup_trims_same_setup` | `mapgen.cpp` `mapgen_perf::setup_trims`; every load | **next load** |
| `CATA_NO_MAPGEN_ROW_SYMBOL_CACHE=1` | on | "Mapgen weights" sets up about 10,000 json mapgens. For every tile of a map's rows (576 for a 24×24 map) `setup_common` built a `map_key` (a string, and a `utf8_width` check) and looked it up in the palette's terrain keys and placings, though a map uses a few dozen distinct symbols. Now each symbol is worked out the first time it appears (single-byte symbols in a 128-entry table) and reused. The pieces go in the same order; the "must be 1 column" message is still given at every tile of such a symbol, the first time by `map_key`'s constructor. Test: `mapgen_row_symbol_cache_same_setup` | `mapgen.cpp` `mapgen_perf::row_symbol_cache`; every load | **next load** |
| `CATA_NO_ITEM_ACTIONS_ONCE=1` | on | `items::load` called `Item_factory::init` for every item definition read (13,000+ with the usual mods): each call rebuilt the whole item action table (about 200 named actions and a few dozen action objects, the old ones destroyed) and reset the empty item group. The table is the same every time, so it is now built once per data load (`init` after `clear`). About 35% of reading item definitions; reading ~290 ms faster on a 4-core Linux box together with the two switches below. Test: `item_actions_once_same_items` | `item_factory.cpp` `load_perf::item_actions_once`; every load | **next load** |
| `CATA_NO_MODIFIER_MEMBERS_ONCE=1` | on | Before reading each field, `mandatory`, `optional` and the readers call `warn_disabled_feature` for "extend", "delete", "relative" and "proportional": four key lookups per field, though almost no object has any of them. Whether an object has any of the four is now looked up once per object (`JsonObject::has_modifier_member`); with none, there is nothing to reject. Same errors (every caller passes one of the four). Helps every loader and mapgen setup. Test: `modifier_members_once_same_errors` | `generic_factory.cpp` `load_perf::modifier_members_once`, `flexbuffer_json.h`; every load | **next load** |
| `CATA_NO_JSON_KEY_DISPATCH=1` | on | Reading a condition (`conditional_t`) or a dialogue/effect-on-condition effect (`talk_effect_t::parse_sub_effect`) asked each parser in its table, in order, whether its key was present (several hundred lookups per condition, ~147 per effect), nearly all misses. A parser's check can only pass when its key is a member, so `key_dispatch_index` lists from the object's own keys (`JsonObject::key_name`, which doesn't mark members visited) just the parsers they name, in table order, alpha key before beta: the first that passes is the one the scan found. Reading ~1.51 → ~1.43 s (`talk_topic` ~159 → ~125 ms, `effect_on_condition` ~133 → ~89 ms; 4-core Linux, usual mods, 3 interleaved runs). Test: `json_key_dispatch_same_parsers` (the parser and key chosen for every condition and effect in a full reload, and the messages, both ways) | `condition.cpp`, `npctalk.cpp`, `key_dispatch.h` `load_perf::json_key_dispatch`; every load | **next load** |
| `CATA_NO_FACTORY_MOVE_INSERT=1` | on | `generic_factory::load` built each definition in a local object, copied it into the factory's list and destroyed the local one; for item types the copy and destroy were ~100 ms of a warm load. The definition is now moved into the list (`insert_moved`). Test: `factory_move_insert_same_data` | `generic_factory.h` `load_perf::factory_move_insert`; every load | **next load** |
| `CATA_NO_RESERVE_LOAD_LISTS=1` | on | A dialogue topic's responses and a vehicle prototype's parts get room for all their entries before they are filled, instead of growing (and copying) one entry at a time. Small: "Vehicle prototypes" ~15 ms, dialogue a few ms. Test: `reserve_load_lists_same_data` | `dialogue.cpp`, `veh_type.cpp` `load_perf::reserve_load_lists`; every load | **next load** |
| `CATA_NO_NESTED_RECIPE_SET=1` | on | Finalizing recipes checks that every recipe in the `CSC_*_NESTED` subcategory is in some nested group. For each such recipe (2,000 with the usual mods) it walked every recipe (6,600) and searched each nested group. Now one set of every nested group's members is built first and each recipe is looked up in it; the same recipes are reported, in the same order. "Crafting recipes" 489 → 137 ms on a warm load (4-core Linux). Test: `nested_recipe_set_same_result` | `recipe_dictionary.cpp` `load_perf::nested_recipe_set`; every load | **next load** |
| `CATA_NO_PARALLEL_VERIFY=1` | on | Verifying game data (cold loads only) runs the "Mapgen definitions" checks on a helper thread while the "Items" checks run; the Items step joins it. The mapgen checks make no items, draw no random numbers and take no item uids (checked in a profile). What both threads share is locked while `background_load::extra_workers` is non-zero: string_id interning and the options (the background load's existing locks, through `worker_alive()`) and the runtime item types (`Item_factory` `runtimes_mutex`). On the helper, debugmsgs are only recorded and log lines collected (`debug_error_record::record_only_scope`); the "Mapgen definitions" step writes the log lines and replays the messages, so they come out in the same order and the verification stamp records them as before; an exception on the helper is rethrown there. Cold verifying ~2.10 → ~1.40 s (4-core Linux, usual mods, 3 interleaved runs: the mapgen checks, ~0.85 s, are hidden; the Items step is ~0.15 s slower from the contention). Run under ThreadSanitizer (`SANITIZE=thread`, dda only): `parallel_verify_same_result` passes with no race reported. Test: `parallel_verify_same_result` (same messages in order, item uids and next random numbers) | `init.cpp` `load_perf::parallel_verify`; verified loads | **next load** |
| `CATA_NO_ITEM_CHECK_SEEDED=1` | on | Verifying item groups (the "Items" verify step) spawns every group and entry with its maximized counts and drops the items; distribution groups still pick an entry at random. Each spawn check now seeds the world and item-seed engines from its own context (FNV-1a of the name, so the same on every platform) before it spawns, so what one check rolls, and any message that depends on a random pick, no longer depends on the checks made before it. The engines are put back after verifying as before, so the game's random numbers are unchanged. Changes which items the checks roll, by design: with the usual mods (and with dda alone) the messages are the same as unseeded. Needed by the next switch. Test: `item_check_one_copy_same_messages` | `item_group.cpp` `load_perf::item_check_seeded`; verified loads | **next load** |
| `CATA_NO_ITEM_CHECK_ONE_COPY=1` | on | Since charges became discrete items, a plain entry such as `{ "item": "salt", "count": [ 125, 6480 ] }` made all 6,480 items (each with an item uid) just to throw them away; such entries were ~40% of the "Items" verify step (1.6 million item uids in all). An entry with no container, no artifact, no ammo, contents or container spawns and fixed charges now makes one copy; if that raised no message the others are not made and the item uids they would take are skipped, so the item uid count is the same. Charges ranges are excluded because the charges are items of their own, and a random count takes a varying number of uids. Only with the seeded checks, so the draws not made change no other check. "Items" verify step ~1.95 → ~1.5 s cold (4-core Linux, usual mods, noisy). Test: `item_check_one_copy_same_messages` (same messages and item uids) | `item_group.cpp` `load_perf::item_check_one_copy`; verified loads | **next load** |
| `CATA_NO_ITEM_SPAWN_TYPE_CACHE=1` | on | Making an item from an item group entry turned the entry's id text into an `itype_id` (string interning: ~11% of making the item) and looked the type up (~5%) for every item, and built a "modifier for ..." message context string for every item. An entry now works out its item type once (and again if its `id` changes, as blacklists and replacements can do) and makes its context once. Applies to spawning in play as well as to verifying; with the next switch, the cold "Items" verify step ~1.47 → ~1.38 s (4-core Linux, usual mods, 3 interleaved runs, −73 to −101 ms each). Test: `item_spawn_fast_paths_same_items` (every item group spawned from fixed seeds, every item and its contents compared, and the messages) | `item_group.cpp` `load_perf::item_spawn_type_cache`; every spawn | **now** |
| `CATA_NO_TRAIT_GROUP_EMPTY_CHECK=1` | on | The item constructor looked up its type's trait group (a map lookup) though almost no item type has one: ~8% of the constructor. An empty trait group id, which is never a valid group (the test checks), is now skipped before the lookup. Every item made, in play too. Test: `item_spawn_fast_paths_same_items` | `item.cpp` `load_perf::trait_group_empty_check`; every item made | **now** |
| `CATA_NO_POCKET_INSERT_ONE_CHECK=1` | on | `item_contents::insert_item` (every `item::put_in`) picks a CONTAINER, MAGAZINE or MAGAZINE_WELL pocket with `item_pocket::can_contain( it )`, then `item_pocket::insert_item` asked `can_contain` again with the same arguments, nothing having changed: the fit check (volume, weight, stacking) ran twice per insert, ~27% of the "Items" verify step together. The pocket and item just checked are now noted (`item_pocket_perf::prechecked_pocket`, thread-local, for the one following insert only) and the second check is skipped; with `ignore_contents` or other pocket types it still runs. Every `put_in`, in play too. Cold "Items" verify step ~1.23 → ~1.11 s (4-core Linux, usual mods, 3 interleaved runs, −103 to −131 ms each). Test: `pocket_insert_one_check_same_items` (every item group spawned both ways, and the item checks' messages and item uids) | `item_contents.cpp`, `item_pocket.cpp` `item_pocket_perf::insert_one_check`; every insert | **now** |
| `CATA_NO_OPAQUE_SCAN_BY_MASK=1` | on | Tiles only. Baking the tileset finds each sprite's opaque bounds (`tileset_perf::compute_opaque_rect`, every pixel of every sheet). Each pixel went through `GetRGBA` → `SDL_GetRGBA` with `SDL_GetPixelFormatDetails`, which looks the format up in a global table under a read lock: about 80% of the tileset step in a profile (~0.85 s with Chibi_Ultica and the usual mods). Now the format is looked up once per sprite and a pixel is opaque when it has a set bit in the alpha mask (or the format has no alpha), which is when `SDL_GetRGBA`'s alpha is above 0. Indexed formats keep the old path. Test: `opaque_scan_by_mask_same_bounds` | `tileset_loader.cpp` `tileset_perf::opaque_scan_by_mask`; every tileset load | **next load** |
| `CATA_NO_ARMOR_COVERAGE_ONCE=1` | on | `Item_factory::finalize_post_armor` merges each armor's portions into one entry per limb. For every limb a portion covers it called `armor_portion_data::max_coverage( bp )`, which walks all the portion's sub-limbs with id lookups, and in the merge branch again twice per material. Now each portion's sums per parent limb are made in one pass and looked up (integer sums, so the same values), the merge branch reuses the two values it already had (the entry's sub-limbs only change after the materials), and a new per-limb entry is moved into the list instead of copied. Most of the "Items" load step was here. Test: `armor_setup_same_data` | `item_factory.cpp` `item_factory_perf::armor_coverage_once`; every load | **next load** |
| `CATA_NO_AMMO_INDEX=1` | on | `Item_factory::finalize_pre` listed the ammo items each magazine and gun takes (`cached_ammos`) by scanning every item type (~13,000 with the usual mods) once per magazine or gun and ammo type, through a `std::function` whose lambda captured the whole item type by value. Now one index of the non-blacklisted ammo items by ammo type is built per finalize (again if the item list changes) and read. Nothing in `finalize_pre` changes an ammo item's type or the blacklist. "Items" finalize ~470 → ~440 ms (4-core Linux, noisy). Test: `ammo_index_same_cached_ammos` | `item_factory.cpp` `item_factory_perf::ammo_index`; every load | **next load** |
| `CATA_NO_FAULT_FIX_ONE_PASS=1` | on | The same for `fault_fix::finalize`: a pass per fault fix (~73 with the usual mods), before the "Crafting requirements" step, so the first passes still change the table. Each fix runs a pass until one reports no change, then the rest are skipped. The first fix still copies its requirement sets before any pass and the later ones copy what they did before. The "Faults" load step, ~0.17 s → a few ms. Test: `fix_requirement_passes_same_data` | `fault.cpp` `fault_perf::one_pass`; every load | **next load** |
| `CATA_NO_BUILD_SEQUENCE_MEMO=1` | on | `get_build_reqs_for_furn_ter_ids` (faction camp blueprint requirements) remembers each target's shortest construction route; its filter and starting terrain never change, so the route depends only on the target and the loaded constructions. A load called `find_build_sequence` 6,106 times for 102 distinct targets, each call rebuilding a table of every construction (3.8 million inserts). Cleared by `reset_constructions` and `finalize_constructions`. Same routes (`build_sequence_memo_matches_search`) | `construction.cpp` `construction_perf::build_sequence_memo`; every load (with the blueprint census) | now |
| `CATA_NO_MAPGEN_CHECK_ONCE=1` | on | Verification: `jmapgen_objects::check` checks a piece once per mapgen when its check does not read the position (`jmapgen_piece::check_uses_position`: vehicles, sealed items and nests do) and reported no error; after an error every placement is checked, so messages are unchanged. A cold load checked 7.0 million placements of 199,000 distinct pieces | `mapgen.cpp` `mapgen_perf::check_pieces_once`; verification | **next load** |
| `CATA_NO_NESTED_TERRAIN_MEMO=1` | on | Verification: the nested mapgen overlap check works out each nested variant's terrain once per verification (668,000 computations of 1,873 variants on a cold load). Its recursion cache, a function-local static that outlived a data reload, is now cleared at the start and end of each verification (`mapgen_checks_same_messages`) | `mapgen.cpp` `mapgen_perf::nested_terrain_memo`; verification | **next load** |
| `CATA_NO_ASCII_GLYPH_SPLIT=1` | on | `utf8_display_split_into` takes printable ASCII (0x20-0x7E: one byte, width 1) without `UTF8_getch` and `mk_wcwidth`; same pieces (`utf8_display_split_ascii_fast_path`). Mapgen rows at load | `catacharset.cpp` `catacharset_perf::ascii_glyph_split`; per character | now |
| `CATA_NO_STAMP_ERROR_REPLAY=1` | on | Write the verification stamp (and blueprint census) after loads that reported errors; a load using the stamp reports verification's errors again ([STARTUP.md](STARTUP.md)). Off: the old rule, no stamp after any error, and stamps written after loads with errors are not used | `load_cache.cpp` `stamp_error_replay_enabled`, startup; when verification would run | **next load** |
| `CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1` | on | Building the achievement watchers on load or game start: event sets read in place, each event transformation computed once per call instead of once per statistic using it ([ACHIEVEMENTS_LOAD.md](ACHIEVEMENTS_LOAD.md)) | `event_statistics.cpp` `achievements_load::fastpath`, startup; per `init_watchers` call and per statistic value | now: the remembered transformations live only inside one `init_watchers` call |
| `CATA_NO_LOAD_ERRORS_ONCE=1` | on | Pop-ups for game data errors (loading and verification, foreground or background load) show only on the first load with a given load cache key (mods, data files, binary, options); later loads log them to debug.log only. Errors during play always pop up. Tests are unaffected (test mode shows no pop-ups; capture and `debug_has_error_been_observed()` as before) ([STARTUP.md](STARTUP.md)) | `load_cache.cpp` `load_error_popups_once`, startup; at the end of each data load; marker `errors_shown.json` in the key directory | **next load** |
| `CATA_NO_FAST_JSON_KEYS=1` | on | JSON object member lookup (game data, saves, map loading: an item read from a save asks for ~45 members, most absent) compares each stored key byte by byte and stops at the first difference, instead of measuring the key (`strlen`) and then comparing. Same order (unsigned bytes, as memcmp), same answers (`flexbuffer_key_cmp_matches_string_view_cmp`) | `flexbuffer_json.cpp` `json_fast_keys::enabled`; every object lookup | **now** |
| `CATA_NO_JSON_KEY_FILTER=1` | on | A JSON object with 4 or more members builds, on its first lookup, a 64-bit summary of its member names (one bit per name, from its first three bytes); a lookup whose bit is not set answers "absent" without the binary search. Equal names always share a bit, so present members are always found (`json_key_filter_same_answers`). An item read from a save asks for ~45 members and has a handful | `flexbuffer_json.cpp` `json_fast_keys::filter`; every object lookup | **now** |
| `CATA_NO_SAVE_LOAD_POPUPS_ONCE=1` | on | Error pop-ups while a save loads are collected and shown at the end of the load, one per source line, the first one noting how many more there were; every error is still in debug.log as it happens. Off: each pops up as it happens (a bad spot in a save could raise dozens). Also: the first error from each debugmsg source line gets a backtrace in debug.log, outside the 60 s cool down (at most 32 lines) | `load_cache.cpp` `save_load_popups_once`; `game::load` | **next load** |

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

**Totals:** 99 entries in a console build (106 with TILES): 82 change in a
running game (76 "now" + 6 "cache flushed"; 86 with TILES), 8 apply at the next
load, 7 are restart only (10 with TILES), 2 are game options. 5 of the
changeable ones are code-only knobs. 81 are checked by the mid-run flip test
(all runtime ones except `CATA_NO_VEH_STABLE_ORDER`, which changes results).

### Not registered

- `SDL_GPU_DRIVER`, `SDL_VIDEODRIVER`: SDL's own, read by SDL at startup.
- `HOME`, `XDG_*`, `LOCALAPPDATA`, `USER`, `PATH`: paths, not switches.
- Test-only variables, read by test cases, not by the game: `CATA_BENCH_ONLY`,
  `CATA_PERF_*` (scene and size selectors in `tests/perf_*`), `CATA_DET_*`
  (determinism test), `CATA_FIELD_DIGEST_PRINT`, `CATA_PERF_SWITCHES_OUT`.
- Test-only flags with no variable that would be unsafe or meaningless in a
  game: `overmap_safe_scan_skip_all_for_test`.

### Exact changes without a switch

A data type change can't be switched at runtime. Each one here was checked by
comparing the old and new builds' output instead.

- **Armor sub-limb coverage as a sorted vector** (`armor_portion_data::sub_coverage`,
  `std::set` → `cata::flat_set`, `itype.h`). Armor setup copies a portion for every
  limb it covers, and each copy allocated a set node per covered sub-limb: most of
  `finalize_post_armor`'s time went to those allocations and their page faults. Same
  contents in the same order (both sort with `operator<`). Checked with the hidden test
  `armor_description_to_file` (`CATA_ARMOR_DESCRIPTION_OUT=<file>`): the whole armor
  setup with the usual mods is byte-identical between the two builds (3,515 lines), and
  `[armor],[load_equivalence]` pass. "Items" finalize ~440 → ~266 ms (4-core Linux,
  usual mods, 3 runs each).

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
- `when`: `now`, `flushed`, `next_load` (see the table above). If a flip in a
  running game could leave a cache inconsistent and there is no flush, use
  `next_load` or `PERF_STARTUP` instead of `now`.

The tests pick the new entry up by themselves: `perf_switches_registry`
(well formed, reads back), `perf_switches_seeded_from_env` (a child process with
`flip_env` set reports it flipped, origin `env`), and, for `now`/`flushed`
entries without `changes_results`, `perf_switches_flip_mid_run`. Then add a row
to the inventory above.
