# Batch E combined (`claude/perf-e-combined`)

One branch with every batch E (experimental, across-turn) cache. It is
`claude/features` plus four `--no-ff` merges, in this order:

1. `claude/perf-save-e`: known-missing submaps ([SAVE_E.md](SAVE_E.md))
2. `claude/perf-mapcache-e`: sight cast memo, level reach scan ([MAPCACHE_E.md](MAPCACHE_E.md))
3. `claude/perf-monmove-e`: monster-move caches ([MONMOVE_E.md](MONMOVE_E.md))
4. `claude/perf-keepdata-e`: keep game data between games ([KEEP_DATA.md](KEEP_DATA.md))

`claude/perf-keepworld-e` and `claude/perf-turn-anatomy` are **not** in it.

Every E switch is **off by default**. With every switch off, the game runs the
same code as `claude/features`.

## The switches

All of them are in the debug menu under **Info → Performance switches**. Each
one can also be set from the environment at start-up (`NAME=1`).

| Switch (debug-menu name) | What it keeps across turns | Applies | Default | Verify |
|---|---|---|---|---|
| `CATA_SAVE_E_MISSING` "Known-missing submaps (experimental)" | Which map quads are not on disk and, for compressed worlds, which quads each region file holds. It is dropped when a quad is written, when the world or dimension changes, or when the switch is flipped. | cache flushed | off | Verify caches (all) |
| `CATA_SEEN_CAST_MEMO` "Sight cast memo (batch E, experimental)" | While the avatar stays on one tile, the 24 parts of its sight cast and the tiles each part read. A recast redoes only the parts that read a changed tile. The memo is keyed on the distance metric too (see the fixes below). | now | off | Verify caches (all) |
| `CATA_LEVEL_REACH_SCAN` "Level reach scan (batch E, experimental)" | Nothing: no state. It tests whether the view reaches the level below by ORing blocks of cells. | now | off | Verify caches (all) |
| `CATA_REACHABILITY_ROWS` "Reachability flood: kept tile-test rows" | The reachability flood's tile test as bit rows, kept from one flood to the next. | cache flushed | off | Verify caches (all) |
| `CATA_CHAR_FLAG_SOURCES` "Character flags: body part and buff sources" | Per-character tables of which body parts and buffs give each flag. | now | off | Verify caches (all) |
| `CATA_WOUND_PAIN_HOIST` "Character pain: one immunity test" | Nothing: no state. It runs the pain-immunity test once per call instead of once per wound. | now | off | Verify caches (all) |
| `CATA_ROUTE_FAIL_MEMO` "Monster route: failed-route memo" | Monster routes that failed, until the map changes. | cache flushed | off | Verify caches (all) |
| `CATA_KEEP_DATA` "Keep game data between games (experimental)" | The loaded game data (JSON) from one game to the next in the same session, so loading another save skips the data load. | next load | off | `CATA_KEEP_DATA_VERIFY` "Verify kept game data" (Verify caches (all) also turns it on) |

That makes 9 registry entries: the 8 switches above plus `CATA_KEEP_DATA_VERIFY`.
[SWITCHES.md](SWITCHES.md) has the full registry and its totals.

Two markers exist for "experimental". mapcache-e uses `as( role::experimental, … )`.
monmove-e uses the `experimental( … )` wrapper, which keeps the role as fast_path
and sets `e.experimental`. Both count as "on is 1" in the random-actions test's
"all fast paths on" run. On this branch, `CATA_SAVE_E_MISSING` was moved from
`flip(…)` to `experimental(…)` so that it is included in that run too. Its
default is still off.

## Merge conflicts and fixes made here

- **`src/loading_ui.cpp`** (save-e against features). Kept both sides:
  - features' remembered title screen choice and its null-safe surface;
  - save-e's load-phase timings and "Load phase timings" debug log.
- **`src/map.cpp`**: include list only. Kept both `save_e.h` and `seen_cast_memo.h`.
- **`src/perf_switches.cpp`** (keepdata). Kept both `CATA_NO_BG_LOAD_NEW_WORLD` and the `CATA_KEEP_DATA` entries.
- **`tools/perf/SWITCHES.md`**:
  - Kept every table row and every how-to bullet from all sides.
  - Recounted the Totals paragraph from the registry: 111 entries in a console build, 118 with TILES. `perf_switches_print` agrees.
- **Fix, sight cast memo.** The memo did not include the distance metric (trigdist) in its key. Under Verify, `light_cache_optimised_matches_reference` runs with both metrics and failed with `CATA_SEEN_CAST_MEMO=1` alone. The memo now stores and compares `trigdist` (`src/seen_cast_memo.h`, `src/lightmap.cpp`).
- **Fix, test only.** In `monmove_e_fight_with_map_edits`, the avatar's killer could point at a monster that had already been freed. With mods, all switches on and after other tests, this crashed in `Creature::check_dead_state`. The test now clears the killer every turn, as other play-loop tests do.

## Test results

Build: `RELEASE=1 TILES=0 … TESTS=1`. It builds with no warnings. All 42 changed
`.cpp` files pass `clang++-18 -fsyntax-only -Werror -Wall -Wextra`. No JSON
file changed.

Tags run: the equivalence set, each E branch's own tags (`[save_e]`,
`[mapcache_e]`, `[monmove_e]`, `[keep_data]`), `[random_actions]` and
`[background_load]`. Every run used `--rng-seed 1`, once with no mods and once
with `--mods=magiclysm,mindovermatter,xedra_evolved`.

Every run exits 1, because tests log errors on purpose.

### All E switches off (default)

- **No mods: 334 of 337 pass.** Three tests fail, and each passes when run alone:
  - `eoc_fastpaths_whole_run_matches_original`: a known order-dependent flake;
  - `random_actions_fast_paths_on_and_off_agree`: its own diagnosis says the result "depends on what ran before, not on the switches";
  - one load_cache stamp test.
- **Mods: 332 of 337 pass.** The five failures came from running two `cata_test` processes in the same directory at once (see "Needs attention"). All five pass when run alone.

### All E switches on, plus Verify

Environment: every switch in the table `=1`, plus `CATA_KEEP_DATA_VERIFY=1` and `CATA_VERIFY_CACHES=1`.

- **No mods: 334 of 337 pass.** Failures:
  - `keep_data_plays_like_fresh_data`, by design: under `CATA_KEEP_DATA_VERIFY` the setup reports "verify" where the test expects "kept";
  - the two order-dependent tests above.
- **Mods, first half: 276 of 279 pass.** Failures:
  - `keep_data`, as above;
  - `reachability_fast_predicate_same_lists` and `zone_jobs_match_legacy`, both known with mods.
- **Mods, second half: 60 of 62 pass** (rerun after the portal fix below; it took 75 min). Failures:
  - `keep_data`, as above;
  - `save_e_missing_cache_equivalence_compressed`. This was not batch E: it was the load cache's verification stamp, fixed since. See "Needs attention".
  - Before the fix, `portal_storm_dungeon_arrival_is_safe` crashed (SIGSEGV) in this half. It crashed with Verify alone too. It passes now.

Verify mismatches logged with everything on. None comes from an E cache:

- transparency cache, gas fields: a known open finding;
- `near_om_location verify` and `item weight 600000 != 120000`: deliberate, they test the checker;
- burn simulation, "glass_shard at intensity 3: cached burn 1000, fresh 166667", in `perf_fire_over_items`. This also happens with `CATA_VERIFY_CACHES=1` alone and every E switch off. It appears only when the whole `[fire]` tag runs, not when that test runs alone. So it is an existing order-dependent finding, not batch E.

## Timing: all E off against all E on

Method:

- Interleaved runs: off, on, off, on, off, on. Three reps of each, `--rng-seed 1`, no mods, Verify off.
- The 4-core container was otherwise idle.
- Per-turn scenes: the per-turn p50 / p95 / max of each run, then the median over the three reps.
- Wall-clock scenes: median over reps, with the range in brackets.

| Scene | Off p50 / p95 / max | On p50 / p95 / max | p50 change |
|---|---|---|---|
| quiet town, 150 monsters (ms/turn) | 1.74 / 2.76 / 3.17 | 1.71 / 2.58 / 3.13 | −2% (noise) |
| fight, 8 + 60 zombies (ms/turn) | 5.75 / 7.62 / 11.03 | 1.64 / 3.15 / 3.44 | **−71%** |
| burning town (ms/turn) | 10.05 / 11.18 / 11.60 | 9.11 / 10.04 / 10.94 | −9% |
| 2 h wait, quiet town (ms/turn) | 0.67 / 0.80 / 2.86 | 0.66 / 0.79 / 2.37 | −1% (noise) |
| 2 h wait, wall (s) | 4.87 [4.84–5.56] | 4.75 [4.69–4.97] | −2% |
| world load, town with 20k items (ms) | 247 [233–249] | 241 [238–249] | −3% (noise) |

The fight gain matches MONMOVE_E.md (−69%): it comes from the reachability flood rows.

**Save and explore.** `perf_save_e_missing` runs off and on alternately inside one process, 5 reps. Times are p50 in ms; p95 and max are within 3% of p50.

| Scene | zzip off → on | plain off → on |
|---|---|---|
| reload world from disk | 138 → 115 | 100 → 95 |
| walk 12 OMTs into new ground | 561 → 486 | 507 → 494 |
| teleport 4× into new ground | 216 → 195 | 228 → 207 |
| mapgen questions, 25×25 new OMTs | 77 → 1.8 | 70 → 1.8 |
| `is_omt_generated` 60×60 sweep | 30 → 11 | 15 → 9 |
| load far tinymaps ×20 | 22 → 20 | 23 → 20 |

`CATA_KEEP_DATA` saves the whole data load when a second game is loaded in
the same session. [KEEP_DATA.md](KEEP_DATA.md) has its own timing. Its
`switch-timing.py` tool drives the game through tmux and was not re-run here.

To reproduce the turn timing:

```
for r in 1 2 3; do for v in 0 1; do
  env CATA_SAVE_E_MISSING=$v CATA_SEEN_CAST_MEMO=$v CATA_LEVEL_REACH_SCAN=$v \
      CATA_REACHABILITY_ROWS=$v CATA_CHAR_FLAG_SOURCES=$v CATA_WOUND_PAIN_HOIST=$v \
      CATA_ROUTE_FAIL_MEMO=$v CATA_KEEP_DATA=$v \
      CATA_BENCH_ONLY=quiet_town_turn,fight_turn,burning_city_turn,wait_8h_wall CATA_BENCH_WAIT_HOURS=2 \
      ./tests/cata_test --rng-seed 1 bench_turns | grep '^BENCH|'
done; done
```

## How to playtest

1. Build this branch and start the game.
2. Open the debug menu, then **Info → Performance switches**.
3. Turn on **"Verify caches (all)"** first. With it on, every E cache checks
   itself against a fresh answer and writes any mismatch to the debug log as
   `cache_verify: …`. It also turns on "Verify kept game data". The game is
   slower with it on.
4. Turn on the experimental entries, either one at a time or all together:
   - "Known-missing submaps (experimental)"
   - "Sight cast memo (batch E, experimental)"
   - "Level reach scan (batch E, experimental)"
   - "Reachability flood: kept tile-test rows"
   - "Character flags: body part and buff sources"
   - "Character pain: one immunity test"
   - "Monster route: failed-route memo"
5. "Keep game data between games (experimental)" takes effect at the **next
   load**. Turn it on, quit to the main menu, and load a game: the second load
   reuses the data.
6. Play: fight a crowd, set a town on fire, travel into new ground, take a
   portal or dimension trip, and save and load. Then check `config/debug.log`
   for `cache_verify` lines. The three known ones (transparency gas,
   `near_om_location verify`, item weight) and the burn simulation finding are
   not caused by batch E.
7. Once you trust them, turn Verify off and time the game with the E switches
   on. Or start it with the variables set: `CATA_REACHABILITY_ROWS=1 … ./cataclysm`.

## Needs attention

- **Portal dungeon crash: fixed on this branch** (d75a412, the same change as 9493c63 on main). `portal_storm_dungeon_arrival_is_safe` crashed (SIGSEGV) with mods in the second half's order. It also crashed with only `CATA_VERIFY_CACHES=1`, so it was not batch E. The cause: `game::travel_to_dimension` calls `MAPBUFFER.clear()` and then loads an overmap. That runs `npc::load` → `unset_mutation` → `recalc_speed_bonus` → `weight_carried` → `best_nearby_lifting_assist` → `map::sees`, which rebuilt the scene caches from the freed submaps. Now, while `npc::load` runs, the weight check skips the lifting-assist map scan, and the weight cache is cleared when the load ends. After the fix, the second half passed the portal test with all switches on plus Verify.
- **Load cache verification stamp: fixed on this branch** (3c42008, 9c1f74b; the bug came from `claude/features`). On the first load after a build, the JSON consistency check runs. Later loads skip it with the stamp. The check makes about 1.6 million temporary items, and each one draws an item seed and takes an item uid. A load that skipped the check therefore left the item-seed engine and the uid counter in a different place. The first map generated after the load differed, and so did item processing order, which follows uids. Bisected to the Items, Monster types and Ammunition types checks: all three construct items. The fix has two parts. Verification now snapshots both random engines and restores them afterwards. The stamp records `item_uids_used`, and a skip advances the uid counter by that much. Older stamps without the count are ignored, so they get re-verified and rewritten. Result: the save-e scenario child's whole output is now identical on a cold and a warm cache. `[load_cache]`, `[load_equivalence]` and `[save_e]` all pass from a cold cache, with and without mods (25 of 25 each). The same two commits apply to `claude/kind-maxwell-wrs7lx` and `claude/features`, which have the same code.
- Two `cata_test` processes in the same working directory collide: background_load, keep_data, load_cache and save_e start child processes that write fixed directories in the current directory. Run the suites one at a time.
- Order-dependent failures that pass alone: `eoc_fastpaths_whole_run_matches_original` and `random_actions_fast_paths_on_and_off_agree`. With mods, also `reachability_fast_predicate_same_lists` and `zone_jobs_match_legacy`.
- `keep_data_plays_like_fresh_data` fails whenever `CATA_KEEP_DATA_VERIFY` is on. That is how the test is designed, not a bug.
- The burn simulation Verify finding is described in the test results.
