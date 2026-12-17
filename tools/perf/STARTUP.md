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

* **Verification stamp.** After a load whose verification reported no error at
  all, the key is recorded. A later load with the same key skips verification,
  like `--noverify`, but only when nothing changed. Item types that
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

Measured (curses game, DDA + Magiclysm + MoM + Xedra Evolved, *New Game* to
character creation, mean of 3 runs; this machine was slower than for the table
above):

| | before | first load (cold) | later loads (warm) |
|---|---|---|---|
| normal | 14.3 s | 14.2 s | 6.7 s |
| `--noverify` | 9.6 s | 9.5 s | 6.7 s |

The key costs about 0.1 s per load.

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
