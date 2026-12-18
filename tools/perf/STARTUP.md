# Startup and world-load time

What happens between "Load" and being in the game, what makes it slow, and what
you can switch off. Measurements were taken on Linux (4 cores, curses build,
`RELEASE=1`) with the in-repo mods Magiclysm, Mind over Matter and Xedra Evolved.

## Where the time goes

The main menu itself comes up in a few seconds: the game does not read mod data
until you load or create a world. Loading a world runs three phases, then
reads the save:

1. **JSON load**: reads every mod's files. The per-mod time is logged as
   `<mod> pack load time` in `config/debug.log`.
2. **Finalizing**: resolves cross references (recipes, mapgen, items, ...).
3. **Verifying**: consistency checks that only report errors. `--noverify`
   skips this phase.

Since this branch, `debug.log` also gets a per-phase table after each of the
last two phases, slowest first:

```
INFO : Load phase timings: Finalizing total 3020 ms
    1321 ms  Mapgen weights
    ...
INFO : Load phase timings: Verifying total 3773 ms
    2208 ms  Mapgen definitions
    ...
```

On a tiles build the *Tileset* step appears in the Finalizing table, so you can
see what your tileset choice costs.

### Measured (DDA + Magiclysm + MoM + Xedra Evolved)

Curses game, from pressing *New Game* on an existing world to the character
creation screen (all mod data loaded), mean of 3 runs (2 for `--noverify`):

| | before | after |
|---|---|---|
| world data load | 24.4 s | 14.4 s |
| world data load, `--noverify` | 17.7 s | 9.8 s |
| time to main menu | < 1 s | < 1 s |

Per phase (test binary, same data, mean of 3 runs; the machine was noisy, ±20 %):

| phase | before | after |
|---|---|---|
| JSON load | 5.7 s | 2.8 s |
| Finalizing | 12.5 s | 8.2 s |
| ↳ Crafting recipes (camp blueprints) | 7–11 s | 3.6–4.3 s |
| Verifying | 7.1 s | 5.7 s |
| ↳ Ammunition types | 2.3 s | 0.01 s |

## What was slow, and what changed

* **Exceptions as control flow in JSON reading.** Values that may be a number,
  a variable (`{"u_val": ...}`) or math (`{"math": [...]}`) were read by trying
  each form in turn. Each failed try threw an exception whose message re-read
  the source file to find the line number. That was more than half of all JSON
  load time, and C++ exceptions are slower on macOS than on Linux. The reader
  now checks the JSON shape first and only tries forms that can match.
* **Faction camp blueprints ran real map generation, including items.** To
  work out the building materials of each camp blueprint, the game runs the
  blueprint's map update on a scratch map and counts terrain and furniture. Two
  radio tower blueprints drop 870 and 1080 bags of soil on one tile, and each
  insert re-sums the tile and pathfinds to neighbours once it is full
  (quadratic). That took ~5 s. Item placement is now skipped for this count
  only; real camp construction is unchanged.
* **Ammo-type check** built a temporary item for every item type, once per
  ammo type (~2 s). It now builds them once.
* **Recipe removal for migrated items** scanned all recipes once per item
  migration. It now scans once.

## Cached between runs (load cache)

The second and later loads of the same data are faster: results that depend only
on the game data are kept in `<config dir>/load_cache/<key>/` (never in a save).
The key is a hash of everything the load reads: the game version, the
executable's path, size and modification time, every file under every loaded
data folder (core JSON, each mod in load order, the world's own mods folder,
`data/core`, `data/raw`), the translation files' sizes and times, all global and
world option values, and the data, config and user directory paths. Change any
of them and the key changes; nothing old is used. The 8 most recent keys are kept.

* **Verification stamp.** After a load's verification ran, the key is recorded
  together with the errors verification reported. A later load with the same key
  skips verification, like `--noverify`, but only when nothing changed, and
  reports those errors again (see *Loads with errors* below). Item types that
  verification creates (placeholders for camp buildings) are recreated, so the
  loaded data is the same. Not used with `--check-mods`, or while recording
  or replaying input (`--record`/`--replay`), because verification draws random
  numbers and a replay must load the same way it was recorded.
* **Camp blueprint census.** The terrain/furniture counts behind faction camp
  blueprint requirements (about 1800 small map generations). Only results that
  drew no random number are cached (about 1700 of 1840 with the in-repo mods);
  the rest are random by design and recomputed every load.

Turn them off with `CATA_NO_VERIFY_STAMP=1` and `CATA_NO_BLUEPRINT_CACHE=1`.
Deleting `<config dir>/load_cache` is always safe.

### Loads with errors

Third-party mods often report errors on every start (a text style complaint in a
`modinfo.json` — every `modinfo.json` under `data/mods` is read at startup, even
for inactive mods — a profession listed twice in a scenario, a tileset that is
"not compatible"). At first the stamp was written only after a load that
reported no error at all, so with such mods it was never written and every start
paid for verification.

Now the stamp is written after any load whose verification ran to the end:

* While verification runs, every debugmsg it reports is recorded (file, line,
  function, text; `debug_error_record.h`). They are stored in the stamp
  (`verified.json`, `"errors"`). A load that uses the stamp reports them again
  through the same `realDebugmsg()`, in the same order, at the point where
  verification would have run: same text in `debug.log`, same popups (or the same
  buffered popups shown when the screen exists), same "ignore this message" and
  repetition handling.
* Only verification's errors are stored. Errors from the rest of the load (mod
  discovery, JSON loading, finalization, the tileset) are not skipped by the
  stamp, so they are reported by every load anyway, once.
* If verification logs an error other than a debugmsg (a plain
  `DebugLog( D_ERROR, ... )` line, whose text can't be recorded), no stamp is
  written. None of the checks does today. Warnings and info lines from a skipped
  verification are not replayed.
* Verification changes a little data when it finds errors: `Skill::check_consistency`
  drops trait ids that don't exist, and `scenario::check` fills the permitted
  professions cache of blacklist scenarios (whose computation reports its own
  errors). A load that uses the stamp does both, silently
  (`redo_check_side_effects()`), so the data is the same and nothing is reported
  twice. A new check that changes data must do the same.
* The key is unchanged. Stamps written before this have no `"errors"` (they
  were only written after loads without errors).
* Blueprint census entries are stored only for computations that reported no
  error, and the census file is written after any load (before: only after loads
  without errors).

Measured (4-vCPU cloud VM, `cata_test` start: DDA + Magiclysm + MoM + Xedra
Evolved, with an inactive mod in the user mods folder whose `modinfo.json` fails
the text style check; wall time to the end of a trivial test, 5 interleaved
runs each, warm cache):

| | median | runs |
|---|---|---|
| stamp + replay (default) | 15.3 s | 14.9, 15.0, 15.3, 15.6, 15.6 |
| `CATA_NO_STAMP_ERROR_REPLAY=1` | 19.7 s | 19.4, 19.5, 19.7, 20.1, 20.3 |

The difference is the verification step (median 4.4 s here), which every start
paid before. The modinfo error is reported once by every run either way.

`CATA_NO_STAMP_ERROR_REPLAY=1` restores the old rule: no stamp (and no census
file) after a load with any error, and a stamp written after a load with errors
(`"clean_load": false`) is not used.
Tested by `verification_stamp_replays_errors`
(`tests/load_cache_error_replay_test.cpp`): four child test processes load a mod
with a `modinfo.json` style error, a scenario with a duplicate profession and a
skill requiring a missing trait, and must report the same errors and load the
same data with and without the stamp, and with the switch.

Measured (curses game, DDA + Magiclysm + MoM + Xedra Evolved, *New Game* to
character creation, mean of 3 runs; this machine was slower than for the table
above):

| | before | first load (cold) | later loads (warm) |
|---|---|---|---|
| normal | 14.3 s | 14.2 s | 6.7 s |
| `--noverify` | 9.6 s | 9.5 s | 6.7 s |

The key costs about 0.1 s per load.

## Loading in the background at the main menu

While the main menu waits for input, the game data for the last-played world (the
one the Load tab opens on) is loaded on a second thread. Load that world and the
data is already there; pick another world, change options or mods
first, or anything else that could change the data, and it loads as before.

What the player sees and the random numbers are the same as loading in order:

* The worker runs exactly the code `game::setup()` runs, from the same random state.
  The menu draws no random numbers; if anything on the main thread draws one while
  the result is pending, the result is thrown away. The worker still makes the
  loading screen's random choices (title art, tip, image), and the next loading
  screen reuses them, as the foreground load's screen would still be open.
* The menu waits for the worker before acting on anything but cursor movement
  (Enter, hotkeys, Escape, ...), showing "Please wait while the world data loads".
* Nothing UI-related runs on the worker. Loading screens and input pumping are
  skipped; any other UI (a popup or redraw) marks the result unusable. Error
  messages and log lines are held and shown or written when the result is used.
  The tileset (tiles builds) is loaded on the main thread then.
* Not used for `--record`/`--replay` (the recording seeds the RNG just before
  the load) or with `--world` (no menu).

**Threads:** one extra thread, alive only while the menu is open and a load is
running; it does what the main thread would do later. On a 4-core machine (or
Apple Silicon) it uses one core for the length of the load (about 7 s warm,
14 s cold here) while the main thread sleeps waiting for input.

**Turning it off:** set the environment variable `CATA_NO_BG_LOAD=1` when starting
the game, e.g. `CATA_NO_BG_LOAD=1 ./cataclysm-tiles` (macOS app:
`open --env CATA_NO_BG_LOAD=1 -a Cataclysm` (macOS 13+), or `export CATA_NO_BG_LOAD=1` in the launcher
script). The data is then loaded after you pick the world, exactly as before.

It was briefly off by default (opt-in with `CATA_BG_LOAD=1`) after a crash in the character creator
(`Item_factory::find_template` from `player_difficulty`). The cause was not the
worker: every menu path that uses game data already goes through `game::setup()`,
which waits for or discards the worker. It was an older bug in loading a second
world with different mods in one session, which the background load makes common
(it loads the last-played world first, then you start a character in another):

* `player_difficulty` kept an "average" NPC whose profession pointer came from the
  first load. It is now rebuilt after the data is unloaded.
* `unload_data` did not clear several registries (attack vectors, dimensions and
  their region layouts, end screens, profession groups, fault groups) or the
  similar-body-part caches, so a world with fewer mods kept the first world's
  entries and failed with "invalid body part id" errors.

Reproduction: `tools/perf/newchar-world-switch.sh <curses binary> <userdir>`
(new character in one world, back out, new character in a world with other mods;
`REVERSE=1` for the other order, `GAME_ENV=CATA_NO_BG_LOAD=1` without the
background load). It crashes or fails on the code before the fix, with or without the
background load, and passes in all four combinations after it.

`debug.log` says "Background data load used" or "... not used: <reason>" for each load.

Measured (curses game, DDA + Magiclysm + MoM + Xedra, small save; *Enter to in
game* is from pressing Enter on the Load tab until the game screen):

| time on the menu before Enter | in order | background |
|---|---|---|
| 10 s (warm load cache) | 7.4 s | 0.8 s |
| 3 s (warm) | 7.4 s | 4.3 s |
| 0 s (warm) | 7.4 s | 7.3 s |
| 20 s (no load cache) | 15.3 s | 0.8 s |
| 5 s (no load cache) | 15.2 s | 10.0 s |

Equivalence check (reproducible): `tools/perf/bg-load-equivalence.sh <binary>
<userdir>` loads a save in order and in the background with the same `--seed`
and compares a digest of the loaded item types, recipes, requirements, monsters,
terrain and furniture, the random engines after the data and after the save, the
avatar, and the full sequence of random draws. Identical with the load cache
(496 draws) and without it (verification on the worker, 2,073,910 draws).

## `--noverify`: what it skips, and is it safe?

`--noverify` (or Options → Debug → *Skip verification step during loading*)
skips only the Verifying phase. That phase reports broken JSON as error
pop-ups. It does not change the loaded game data, with two narrow exceptions,
both only with broken or unusual data:

* A skill whose JSON names a trait that doesn't exist: verification removes the
  bad trait (and reports an error). Without it, that skill can become unusable.
* Camp-building placeholder item types are created by verification; without
  it they appear the first time something asks for them.

(A third, scenario profession lists depending on whether the player or an NPC
asked first, is fixed: the player and NPC lists are now cached separately.)

Verdict: **safe for a player with a mod list that already loads without
errors.** With the load cache you rarely need it: a warm load already skips
verification, and only when nothing changed.

Command line: `cataclysm-tiles --noverify` (macOS app: add the argument in a
launcher script, or set the debug option above, which persists).

## Options that speed up loading

* **Nothing to do for the load cache**: the second load of the same world and
  mods is the fast one.
* **Skip verification** (above).
* **Tiles**: every tileset in use is loaded, and so is its mod-tileset data:
  main (`TILES`), distant (`USE_DISTANT_TILES` + `DISTANT_TILES`), portrait
  (`PORTRAIT_TILES`) and overmap (`OVERMAP_TILES`). Turning off *Use separate
  tileset for far*, or using the same tileset for all of them, avoids extra
  tileset loads. Check the *Tileset* line in the Finalizing table to see what
  your setup costs.
* **Fewer mods** is the only other lever. JSON load and finalizing scale with
  the amount of content.

## Reproducing the measurements

```bash
./tests/cata_test --mods=magiclysm,mindovermatter,xedra_evolved \
    --user-dir=/tmp/ud/ "months_and_days_over_time" 2>&1 | \
    grep -E "pack load time|Load phase|^    [0-9]+ ms"
```

The equivalence tests for these changes are tagged `[load_equivalence]`:

```bash
./tests/cata_test "[load_equivalence]"
./tests/cata_test --mods=magiclysm,mindovermatter,xedra_evolved "[load_equivalence]"
```

Profile a load with `perf record -g` on the command above, then
`stackcollapse-perf.awk` (see README.md).
