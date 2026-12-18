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

## Inventory

"Startup" means the variable is read during static initialisation (before
`main`) into a global, or on first use into a function-local static; "per use"
means the code reads that variable every time it runs. Defaults are the values
with the variable unset. Code-only knobs have no variable; tests set them.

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

### Items

| switch | default | what it does | read where / when | in-game change |
|---|---|---|---|---|
| `CATA_NO_ITEM_FASTPATH=1` | on | Per-turn item processing fast paths ([ITEM_PROCESSING_RESULTS.md](ITEM_PROCESSING_RESULTS.md)) | `map_items.cpp` `item_processing_fastpath::enabled`, startup; per use | now |
| `CATA_NO_HEAT_TER_MEMO=1` | on | Heat scan reuses the last terrain's heat | `item_processing_fastpath::heat_ter_memo`, startup; per scan | now (memo lives for one scan) |
| `CATA_NO_LAZY_WATERTIGHT=1` | on | Watertight container check only when it can matter | `item_processing_fastpath::lazy_watertight`, startup; per item | now |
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
| `CATA_NO_BG_LOAD=1` | on | Main menu loads the last world's data in the background | `background_load.cpp` `background_load::enabled`, startup; when the main menu starts a load | **next load**. Was `const` |
| `CATA_NO_BG_LOAD_BROWSE=1` | on | While the background load runs, the Load tab opens and browses worlds and characters without waiting; the menu waits only when a save is picked, or for new games, settings, the world tab, help and the tutorial ([STARTUP.md](STARTUP.md)) | `background_load.cpp` `browse_while_loading`, startup; per main menu action | now |
| `CATA_NO_BG_LOAD_PROGRESS=1` | on | When the menu has to wait for the background load, the loading screen shows the worker's current step (its image and tip too). Off: a static "Please wait" pop-up | `background_load.cpp` `progress_screen`, startup; per wait | now |
| `CATA_NO_BG_LOAD_EARLY_ERRORS=1` | on | The background load's held error messages are reported as soon as it finishes, at the main menu (same messages, same order). Off: after a save is picked | `background_load.cpp` `early_messages`, startup; main menu loop | now |
| `CATA_NO_BG_LOAD_TILESET=1` | on | The background load also parses the tileset(s) and decodes and bakes the atlas images (up to 384 MB of baked surfaces), leaving only the texture upload on the main thread after a save is picked ([STARTUP.md](STARTUP.md)). Tiles builds only | `background_load.cpp` `prepare_tileset`, startup; when the main menu starts a load | **next load** |
| `CATA_NO_BG_LOAD_AGAIN=1` | on | Back at the main menu from a game, the background load starts again, so a second load in the same run is as quick as the first. Off: only the first main menu of a run starts one ([STARTUP.md](STARTUP.md)) | `background_load.cpp` `again_after_game`, startup; when the main menu opens | **next load** |
| `CATA_NO_BG_LOAD_COSMETIC_SOUNDS=1` | on | While a background load's result waits at the main menu, menu sound effects choose their variant with the cosmetic random engine. Off: the world engine, and a draw from it on the main thread discards the background load (with sound on, a cursor move at the menu made the next load a foreground one) | `background_load.cpp` `cosmetic_menu_sounds`, startup; `sdlsound.cpp` per sound (sound builds) | now |
| `CATA_NO_VERIFY_STAMP=1` | on | Skip JSON verification for data verified before ([STARTUP.md](STARTUP.md)) | `load_cache.cpp`, startup; when data loading begins | **next load**. Was `const` |
| `CATA_NO_BLUEPRINT_CACHE=1` | on | Reuse parsed mapgen blueprints | same | **next load**. Was `const` |
| `CATA_NO_STAMP_ERROR_REPLAY=1` | on | Write the verification stamp (and blueprint census) after loads that reported errors; a load using the stamp reports verification's errors again ([STARTUP.md](STARTUP.md)). Off: the old rule, no stamp after any error, and stamps written after loads with errors are not used | `load_cache.cpp` `stamp_error_replay_enabled`, startup; when verification would run | **next load** |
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
| `CATA_NO_OM_TILE_CACHE=1` | cache on | Tiles: overmap tile graphics resolved the slow way ([OVERMAP_UI.md](OVERMAP_UI.md)) | `cata_tiles.cpp` `om_resolve_switches()`, first `draw_om`; per frame (TILES only) | now (entries depend on the tileset only). Was a `static const` |
| `CATA_OM_TILE_CACHE_VERIFY=1` | off | Tiles: every overmap tile cache hit resolved the slow way too | same | now |
| `CATA_DISABLE_SPRITE_SHADERS=1` | off | Tiles: no shader variant path | renderer probe at startup (TILES only) | **restart only** |
| `CATA_FORCE_ATLAS_VARIANTS=1` | off | Tiles: bake variants into the atlas | tileset load (TILES only) | **restart only** |
| `CATA_PREFILTER_LOOKUP=manual` | unset | Tiles: skip the hardware lookup probe | renderer probe (TILES only) | **restart only** |
| Profiling window | — | Debug menu → Info → Profiling hooks; `kill -USR1` | — | (its own page) |

**Totals:** 84 entries in a console build (90 with TILES): 71 change in a
running game (65 "now" + 6 "cache flushed"; 74 with TILES), 4 apply at the next
load, 7 are restart only (10 with TILES), 2 are game options. 4 of the
changeable ones are code-only knobs. 70 are checked by the mid-run flip test
(all runtime ones except `CATA_NO_VEH_STABLE_ORDER`, which changes results).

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
- `when`: `now`, `flushed`, `next_load` (see the table above). If a flip in a
  running game could leave a cache inconsistent and there is no flush, use
  `next_load` or `PERF_STARTUP` instead of `now`.

The tests pick the new entry up by themselves: `perf_switches_registry`
(well formed, reads back), `perf_switches_seeded_from_env` (a child process with
`flip_env` set reports it flipped, origin `env`), and, for `now`/`flushed`
entries without `changes_results`, `perf_switches_flip_mid_run`. Then add a row
to the inventory above.
