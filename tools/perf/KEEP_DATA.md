# Keeping game data between games (batch E, experimental)

`CATA_KEEP_DATA=1` (debug menu → Info → Performance switches: "Keep game data
between games (experimental)"). Off by default. Verify: `CATA_KEEP_DATA_VERIFY=1`
("Verify kept game data", also on with `CATA_VERIFY_CACHES`). Code:
`src/keep_data.{h,cpp}`; test: `tests/keep_data_test.cpp` (`[keep_data]`).

## The problem

Every game start or save load ran `game::load_core_data()`: `DynamicDataLoader::unload_data()`,
then the core JSON, the world's mods and finalization (4-5 s on the Mac, ~5 s here),
even when the world before had the same mods. On the way back from a game the main
menu also reloaded the core JSON (unfinalized) when it opened. The background load
(`background_load.h`) hides this only for the last-played world and only if the
player lingers at the menu long enough.

## What is kept

All finalized game data (everything `unload_data()` resets). When the switch is on:

- `game::setup()` → `keep_data::try_keep()`: if finalized data is held, the active
  world's **predicted** load cache key equals the key of the held data, and no
  generic factory changed since finalization, the data is used as is: no unload, no
  JSON read, no finalization, no verification. Per-game state is reset (below).
- The predicted key (`load_cache::predict_key_for_active_world()`) is the key the
  load would compute (`load_cache.h`: binary, data file contents, mod list, world
  and game options, translations), from the world's mod list: the same data paths
  `load_core_data()` + `load_world_modfiles()` note (core, each mod, each mod's
  `mod_interactions`, the world's own `mods/` folder and its `mod_interactions`),
  without loading anything. `keep_data_predicted_key_matches_load` checks it against
  the key of the real load.
- The main menu does not reload the core data when it opens while data is held, and
  does not start its background load when the last-played world's predicted key is
  the held one (the worker would unload the held data first). For another world it
  starts it as before, which drops the held data.

## What is reset (`keep_data::reset_for_new_game()`)

From an audit of everything that writes to loaded data after finalization:

| what play changes | where | reset |
|---|---|---|
| Placeholder item types for ids a save names that no longer exist (`find_template` → `add_runtime`), and the "DEBUG:" types the faction camp code asks for | `Item_factory::m_runtimes` | the set present after loading is remembered (`snapshot_runtimes()`); extra ones are dropped, the `all()` cache and the armor container cache rebuilt (`restore_runtimes()`) |
| Placeholder monster groups for unknown ids (`GetMonsterGroup`) | `MonsterGroupManager::monsterGroupMap` | keys remembered; extra ones erased |
| Requirements saved by fetch activities (hashed ids) and by a save's activity backlog (can overwrite an entry) | `requirements_all` | a copy taken after loading; extras erased, every remembered entry assigned back in place (references stay valid) |
| Order of the overmap terrain mapgens' weighted lists: entries with computed weights are removed and re-added at the end on every `generate()`, so the same roll picks a different mapgen after play | `mapgen_basic_container::weights_` | copied after loading (`mapgen_snapshot_weights()`), put back (`mapgen_restore_weights()`) |
| The item type of the last trap placed, written on the shared trap type (`trap::set_trap_data`) | `trap::trap_item_type` | cleared on every trap (JSON never sets it) |
| Start dates chosen in character creation, written on the scenario | `scenario::_start_of_*` | `reset_calendar()` on every scenario (what loading does) |

`game::setup()` itself already resets the rest of the per-game state on both paths
(missions, factions, globals, EOC queues, kill and achievement trackers, scent,
sounds, messages, uid counters, calendar settings from options).

**Safety net.** Every `generic_factory` now registers itself
(`generic_factory_base::all_factories()`, `generic_factory.h`) and exposes its
version, which counts inserts and resets. Each factory's version is remembered when
the data is noted; if any moved (an object was inserted or replaced during play), or
a factory that did not exist then now holds objects, the data is not kept and loads
fresh ("game data changed during play: <factory> ..." in debug.log). The audit found
no such insertion during normal play (inline EOCs, talk topics, spells, vehicle parts
and mapgen are registered while loading only); the test checks that an inline EOC
loaded at run time is caught.

Left as they are (lazy caches that give the same answer when rebuilt, or that
already leaked between games before this switch): `Item_group` cumulative
probabilities, recipe subset indexes, scenario permitted professions, name caches,
widget heights written while drawing (they correct themselves on the next draw),
turn- or position-keyed file statics (item info cache, overmap weather cache,
`season_of_year` memo, dream timers in `addiction.cpp`, ...: these leak between
games today too, kept data or not).

## Known differences from a fresh load

- **Random numbers.** A fresh load draws random numbers (verification, random camp
  blueprint requirements), so the random state when the next game starts differs
  between the two paths; with the same seed set after the data is ready, games
  play identically (test). Random camp blueprint requirements keep the values of the
  load that is kept.
- **Inline item group names** come from a counter that runs on across loads in one
  process: a second fresh load names them differently, kept data keeps the first
  load's names (as a first load of a new process would). Verify counts them.
- **Birthday of items baked into vehicle blueprints** is `calendar::turn` at load
  time; a fresh reload after a game bakes in the previous game's last turn, kept data
  the turn of the first load. Neither is meaningful.

## Verify

Where the data would be kept, `try_keep()` resets the per-game state, takes a digest
(`keep_data::digest()`: every generic factory's name, size and a hash of its ids;
item types, item groups, monster groups and their sizes, nested and update mapgen;
the content digest of item types, recipes, requirements, monsters, terrain and
furniture from `background_load::load_digest`), then loads fresh as without the
switch and digests again. Each line that differs goes to
`cache_verify::mismatch( "keep data", <registry>, line )`, factories changed during
play as "changed during play". The game runs on the fresh data.

Findings: none in the equivalence test (game 1 played, every change above made,
then verify: 0 mismatches) or in the timed runs. Limits: the digest sees ids and
sizes of every registry but the contents only of the six biggest; a change to an
object's fields in place (through a `const_cast` the audit did not find) would not
show.

## Measured

Linux container, 4 cores, `RELEASE=1 TILES=0`, curses build driven through tmux
(`tools/perf/switch-timing.py`), interleaved, 3 reps, 2 s at the main menu before
each pick (the background load runs then). World W1 with characters A and B, W2
with the same mods and character C. "load" is the wall time from picking the save
to the game screen; "switch" is save-and-quit + 2 s + load. Before = the same commit
without this branch; after = this branch with `CATA_KEEP_DATA=1`.

Default mods (dda, no_npc_food, personal_portal_storms), p50 / p95 / max seconds:

| step | before | after |
|---|---|---|
| quit A to menu | 0.49 / 0.50 / 0.50 | 0.31 / 0.34 / 0.34 |
| load B (same world) | 1.25 / 1.73 / 1.79 | 0.33 / 0.34 / 0.34 |
| load C (other world, same mods) | 8.35 / 8.71 / 8.75 | 3.11 / 3.12 / 3.12 |
| switch A→B total | 3.74 / 4.23 / 4.29 | 2.64 / 2.65 / 2.66 |
| switch B→C total | 10.68 / 11.00 / 11.03 | 5.24 / 5.25 / 5.25 |

(Loading C reports a pre-existing error in every configuration, "Tried to add a
basecamp faction_camp at (13,54) when basecamp Isherwood Stables is already present";
its backtrace costs ~3 s of each C load above, before and after.)

With magiclysm, mindovermatter, xedra_evolved:

| step | before | after |
|---|---|---|
| quit A to menu | 0.74 / 0.77 / 0.77 | 0.41 / 0.42 / 0.42 |
| load B (same world) | 2.65 / 3.05 / 3.09 | 0.31 / 0.31 / 0.31 |
| load C (other world, same mods) | 8.74 / 8.89 / 8.91 | 0.28 / 0.30 / 0.31 |
| switch A→B total | 5.39 / 5.82 / 5.87 | 2.69 / 2.73 / 2.73 |
| switch B→C total | 11.16 / 11.26 / 11.27 | 2.41 / 2.45 / 2.45 |

The first load of a run is unchanged (nothing is held yet): 5.9 vs 6.3 s p50 (default
mods), 8.0 vs 8.5 s (mods), within the spread. The check itself (predicting the key:
hashing every data file) takes 50-70 ms; the reset 5-7 ms.

## Risks

- Any write to loaded data during play that the audit missed and that bypasses
  `generic_factory::insert` (a `const_cast`, `get_all_mod()`, a mutable member)
  leaks into the next game. Verify catches registry-level differences only.
- The predicted key relies on the load's data paths staying as
  `load_world_modfiles()` makes them; if that changes, the prediction differs and
  the data simply loads fresh (never the other way round: a matching key means the
  same inputs).
- Memory: the held data stays allocated at the main menu (as during play).

# Keeping the world's maps between games (batch E, experimental)

`CATA_KEEP_WORLD=1` ("Keep world maps between games (experimental)"), needs
`CATA_KEEP_DATA=1`. Verify: `CATA_KEEP_WORLD_VERIFY=1`. Code: `src/keep_world.{h,cpp}`;
test: `tests/keep_world_test.cpp` (`[keep_world]`).

## What is kept

After **save and quit** (`QUIT_SAVED`, data held), `turn_handler::cleanup_at_end()`
no longer clears `overmap_buffer` and `MAPBUFFER`. `game::setup()` →
`keep_world::at_setup()` uses them when the next game is in the same world on kept
game data; they are exactly what the save just wrote, so the load finds them in
memory instead of reading and parsing the overmap and map files again.

## What is reset

- Each overmap's **view** belongs to the character (`#<name>.seen.x.y`: seen and
  explored tiles, notes, map extras): `overmap::reload_view()` clears it and, once
  the new character's save id is known (`game::load`, after "Character save"), reads
  that character's file, as `overmap::open()` does for an overmap read from disk.
  The view's save hash is dropped, so the next save writes the file.
- The **overmap global state** (unique specials placed, highway intersections,
  regions) is cleared; the load reads it from the dimension data as before.
- A character in **another dimension**: the kept maps are dropped (the global state
  the character's load read is kept).
- The buffers are dropped (cleared) before anything unloads the game data (their
  items point at the loaded item types): `DynamicDataLoader::unload_data()` on the
  main thread, and the main menu's background load start (its worker unloads).
  Also when the next game is in another world, the data was loaded again, or the
  switch is off.

- **NPCs and basecamps hold pointers into per-game lists** (an NPC's faction and
  missions; a camp's companions), which `game::setup()` clears and the load makes
  anew. A kept overmap with NPCs or camps is therefore dropped from the buffer (read
  again from disk when used, as before), and if a kept submap holds a basecamp
  nothing is kept. (Found in the timed run: with the NPCs kept, drawing one walked a
  freed faction's relationship map and the game hung at 100% CPU.)

## Verify

When kept buffers are used, every kept overmap is read again from disk into a scratch
`overmap` and every kept submap into a scratch `mapbuffer`; their serializations are
compared (`cache_verify::mismatch( "keep world", "overmap" | "submap", ... )`).
Submaps whose quad is not on disk (all-uniform quads are not saved) are counted and
skipped: they are generated again on use either way.

Findings: an overmap's city tiles are an unordered set, written in hash order, so a
kept overmap and the same overmap read back serialize in a different order; the
compare is therefore order-insensitive (sorted tokens). With that, 0 mismatches in
the test (4 overmaps, 204 submaps compared; 2820 submaps of all-uniform quads are not
on disk) and in the timed runs.

With magiclysm, mindovermatter and xedra_evolved: an item's `uid` is given anew
whenever it is read from disk (20293 read back where the kept item still has 19003),
so the compare ignores uid values. This is also a real difference: kept items keep
the last game's uids while `game::setup()` starts the counter at 1 again, so a new
item can later get a uid a kept item has. Nothing found that relies on uids being
unique across a map yet, but it is a risk of this switch.

## Equivalence

`keep_world_switch_matches_fresh_loads`: two characters (and an NPC) in one world;
from the same files, A → B → A with kept maps and with every map read from disk give
the same map, items, fields, monsters, avatar and overmap views. Reading an overmap
from disk draws random numbers (`city::city` and `radio_tower` pick names the save
then overwrites); a kept overmap is not read, so where one is kept the random state
after the load differs and monsters spawned on load stand elsewhere. In the test (and
the timed worlds) every overmap holds NPCs and is read again, so even that matches.

With the three mods, reading submaps from disk also draws random numbers, so B's
monsters spawned on load differ there too (the test then checks everything but
their positions).

**Open finding:** with the three mods, the test's child process (characters made,
saved, loaded and saved again in one process, data loaded fresh each game) crashes
at exit, in the static destructor of the `start_location` factory (heap state
corrupted earlier). It happens with `CATA_KEEP_WORLD` and `CATA_KEEP_DATA` both off
too (the test's `CATA_KEEP_WORLD_NO_KEEP_DATA`, `CATA_KEEP_WORLD_ONLY_FRESH`,
`CATA_KEEP_WORLD_SKIP_VERIFY`), so it is not this switch's code; whether base shows
it with the same flow was not checked (the flow needs this test). Without mods it
exits cleanly. Worth a run under AddressSanitizer.

## Measured

Same harness as above (3 reps, interleaved, 2 s at the menu), p50 / p95 / max s:

| step | before | keep data | keep data + keep world |
|---|---|---|---|
| load B (same world), default mods | 1.83 / 2.22 / 2.27 | 0.34 / 0.36 / 0.37 | 0.32 / 0.32 / 0.33 |
| switch A→B total, default mods | 4.43 / 4.60 / 4.62 | 2.69 / 2.72 / 2.72 | 2.63 / 2.69 / 2.69 |
| load B (same world), 3 mods | 3.11 / 3.18 / 3.18 | 0.32 / 0.36 / 0.36 | 0.32 / 0.36 / 0.37 |
| switch A→B total, 3 mods | 5.88 / 5.89 / 5.89 | 2.77 / 2.79 / 2.79 | 2.77 / 2.82 / 2.82 |

**No gain beyond keeping the data**, within the spread. With kept data a same-world
load B takes ~0.3 s, of which reading the save's overmaps and submaps is a small
part: the one overmap of these worlds holds NPCs and is read again anyway, and the
~200 submaps of the bubble read in tens of ms. Keeping the world maps is not worth
its risk as it stands; it would pay off only with many overmaps loaded and no NPCs
in them, or if the NPCs were made per-game-safe (their faction and mission pointers
resolved again after the load).
