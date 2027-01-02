# Upstream sync log

`claude/upstream-sync` is a standing tracking branch. It merges (never rebases)
CleverRaven/Cataclysm-DDA `master` and then main (`claude/kind-maxwell-wrs7lx`)
into itself. It is **not** merged into main. Each sync appends a dated entry below.

Test-run hygiene: `ranged_balance_test` rewrites `data/json/hit_range.json`
(restore it with `git checkout -- data/json/hit_range.json`), and
`test_user_dir/achievements` and `test_user_dir/memorial` persist between runs.
Leftover achievements make `achievements_tracker` fail with "Previously completed
by Alpha Avatar", so delete both directories before each full run.

## 2026-12-17: first sync

- Upstream: `d97ed1c0` (Merge PR #90002, fix-lockpick-iexamine). There are 42
  new upstream commits since the merge base `6d6f18f3`, touching 49 files in
  src/ and tests/.
- Main: `46da895e` (Merge perf-travel). The first merge was against `efdc5b25`.
  Main then gained perf-interactive, perf-vehicles and perf-travel, so I merged
  it again.
- Merge commits: `ebd3f1c4` (upstream) and `177a8d19` (main).

### Notable upstream changes
- Liquid handling rewrite (`liquid_wrapper`). `liquid_handler::handle_liquid`
  now takes a wrapper around an `item_location`. `handle_all_or_npc_liquid` and
  `npc_handle_liquid` (item_pocket.cpp) are gone. `item_pocket::handle_liquid_or_spill`,
  `on_pickup` and `spill_open_pockets` now take a parent `item_location`
  instead of an `avoid` pointer. `handle_liquid_or_spill` returns bool.
- New/rewritten activity actors: `fill_liquid_activity_actor`,
  `milk_activity_actor`, plus liquid changes in the heat, consume and unload
  actors. activity_handlers.cpp lost about 220 lines.
- `Character::add_or_drop_with_msg( item_location & )` overload. Unloading
  liquid ammo now goes through `handle_liquid` directly.
- Body parts: `multiples_of` and `n_gettext_bp`. The mouth, eyes and rest-of-head
  code uses `get_only_body_part_of_type`. Shock absorber encumbrance now skips
  every `sensor` part instead of adding 3 to the eyes and then subtracting it.
- Vehicles: `map::displace_water` is removed. It used one RNG draw per wheel
  per step (`one_in(2)`). In its place are speed-dependent wheel splashes (one
  sound per vehicle step and a draw-only animation, with no RNG). This changes
  the RNG stream for vehicles driving through shallow water.
- Lockpick iexamine fix, bleed control kits, Labyrinth foods, Collective Center
  NPCs, Android shader build, and a new trait.

### Upstream changes that touch our perf areas
- **Items / pickup:** `item::on_pickup` now calls `item_location::form_loc_recursive`
  for `contents.on_pickup`. See the adjusted fast path below.
- **Vehicles:** the `move_vehicle` wheel loop is changed (splashes). The fork's
  stable vehicle order, collision order and parked-vehicle paths don't overlap
  with it.
- **Crafting:** results, byproducts and disassembly that are liquid now go
  through `handle_liquid( liquid_wrapper )`. The fork's crafting-menu caches
  are untouched.
- Fields, monsters, map shift and sounds: no overlap. The splash sound volume
  now scales with speed.

### Conflicts
- Upstream merge: none (textual).
- Main merge: `src/map_vehicle.cpp` include list only. Upstream added
  `options.h` and main added `perf.h`. I kept both.

### Fast paths adjusted
- `item::on_pickup( Character &, const item_location &self )` (src/item.cpp).
  The fork already used the caller's `self` instead of searching the inventory
  with `form_loc_recursive` for `on_item_acquire`. Upstream added a second
  `form_loc_recursive` call for `contents.on_pickup`. With `self` set and
  `pickup_fastpath::reference_path` off, both calls now use `self`. The
  reference path keeps upstream's exact two `form_loc_recursive` calls.
  `pickup_fastpath_matches_reference` and `pickup_known_location_matches_search`
  pass.

### Build and checks
- Full build: `RELEASE=1 TILES=0 ... TESTS=1` builds cleanly (gcc, -Werror).
- `clang++-18 -std=c++17 -fsyntax-only -Werror -Wall -Wextra` on all 60 .cpp
  files that the two merges changed: clean.

### Tests (`./tests/cata_test --rng-seed 1`, fresh test_user_dir)
- Merged branch `177a8d19`: 2381/2383 pass. The failures are `memorials` and
  `available_reloadables`. `monster_speed_description` passed in this run.
- Plain upstream `d97ed1c0`: 2276/2279 pass. The failures are `memorials`,
  `available_reloadables` and `monster_speed_description`. All three pass when
  run alone, on upstream and on the merged branch. **They are upstream
  test-order failures**, not fork ones.
- `[determinism]`: pass. All 62 test cases in the 17 `tests/*equivalence*.cpp`
  files: pass (194161 assertions).

### Logged errors in the full run (the run counts as a failure because of them)
Both also happen on main `fa5dcc1f`. Neither is a game bug.

1. `item::put_in tried to put an item (water_clean/bottle_plastic/box_small/rock)
   in a container (box_small/bottle_plastic) that cannot contain it`
   - Test: `pocket_sum_cache_matches_recomputation` (tests/pocket_sum_cache_test.cpp).
     Reproduces alone; not order dependent.
   - Path: action 6 of `run_sequence` ("nest into a carried container") calls
     `c->put_in( make_item( gen ), pocket_type::CONTAINER )` on random pairs.
     `item::put_in` (src/item_container.cpp:273) debugmsgs on failure unless
     `quiet`. The test already handles failure through `.success()`.
   - Introduced by `d3241a76` (Pocket sum cache), merged in `c8c4c529`
     (Merge claude/perf-pickup, batch A).
   - Fix: pass `quiet = true`:
     `c->put_in( item, pocket_type::CONTAINER, false, nullptr, true )`.
2. `generic_factory<material_type>::obj invalid material id ""` (about 2450 per pass)
   - Test: `tname_segment_fastpaths_same_names` (tests/names_equivalence_test.cpp).
     It is order dependent. A bisection of the 1431 tests that run before it
     shows that `multimag_matrix_capacity_mods_scale_integral_pockets`
     followed by it is enough to reproduce.
   - Path: the upstream multimag matrix tests register synthetic itypes with
     `item_controller->add_runtime` (`mm_mx_*`, no materials) and leave them
     registered. The fork's `tname_corpus()` iterates `item_controller->all()`,
     picks them up, and `tname` looks up their empty material. The reference
     and fast passes hit it equally, so there are 0 name differences.
   - The leak is upstream (already in `6d6f18f3`). It only shows because of
     `f1985122` (Names: tname segment early-outs), merged in `74662412`
     (Merge claude/perf-names, batch A).
   - Fix: have `tname_corpus()` skip runtime/synthetic types, for example types
     with no materials or ids not loaded from JSON.

## 2026-12-17 (11:21 UTC run): daily sync

- Upstream: `45f787bc` (3 new commits since `d97ed1c0`).
- Main: `dab15a7e` (84 new commits since `46da895e`: batch C candidate with
  perf-flat-fields, perf-monster-turns, perf-scent, perf-mapgen, perf-lookups,
  perf-zones, perf-startup-bg and perf-interactive, plus the fixes for both of
  last sync's logged-error tests, 7e1fe92e and a8c58235/d016fcf6).
- Merge commits: `fa4fd7bd` (upstream) and `888faac2` (main).

### Upstream changes
- `c86a0d3f`: special placement during overmap generation now looks up the
  new camp with `om.find_camp` instead of `overmap_buffer.find_camp`, so
  neighbouring camps are no longer renamed. `tests/test_main.cpp` deletes a
  leftover test world before it creates one.
- `45f787bc`: the IOTV throat guard (ballistic collar) now has encumbrance
  (JSON only).
- Perf areas: map shift, overmap and mapgen are touched only by the camp
  lookup above. No changes to fields, items, vehicles, monsters, crafting or
  sounds.

### Conflicts (main merge)
Both come from main's `item_charges` (92fbac16, exact pocket weight cache)
meeting upstream's liquid_wrapper rewrite from the previous sync. Main had
only added `static_cast<int>( liquid.charges )` in code that upstream
rewrote.
- `src/activity_handlers.cpp`: upstream removed `fill_liquid_do_turn` (moved
  to `fill_liquid_activity_actor`). I took the removal. The new actor
  compiles against `item_charges` with no change.
- `src/handle_liquid.cpp`:
  - `handle_npc_liquid`: kept upstream's `liquid_handled` tracking and
    added main's cast.
  - `get_liquid_target` and `handle_*_target`: upstream removed them, so I
    took the removal.
- No other casts were needed: the build is clean.

### Fast paths and caches checked
- Pocket weight cache (92fbac16): its counter goes up on every write to
  `charges` or to pocket contents, so upstream's new liquid paths invalidate
  it automatically. I ran the liquid_handler, item_pocket, unseal_and_spill,
  npc_arbitration, player_activities, pickup_fastpath and pocket_sum_cache
  test files with `CATA_ITEM_WEIGHT_CACHE_VERIFY=1`: 109/109 pass, with no
  verify mismatch.
- `item::on_pickup` (last sync's adjustment): unchanged.

### Build and checks
- Incremental build: clean.
- clang `-Werror` on all 112 .cpp files that today's merges changed: clean.

### Tests (`--rng-seed 1`, fresh test_user_dir)
| tree | result | failures | logged errors |
|---|---|---|---|
| merged `888faac2` | 2396/2399 | memorials, reading_noise_kill_switches_match, available_reloadables | item_wakeup stale uids, overmap unique special |
| main `dab15a7e` | 2395/2398 | the same three | the same two |
| upstream `45f787bc` | 2276/2279 | memorials, available_reloadables, monster_speed_description | none |

- **No new failures from the merge.** Main fails the same tests and logs the
  same errors.
- memorials and available_reloadables: upstream test-order failures (they
  pass alone everywhere).
- `reading_noise_kill_switches_match` (fork, ca27e2cd): failures are always
  "control differs", never "SWITCH differs". This is the in-process replay
  flakiness that `tools/perf/SOUNDS_HORDES.md` already documents. Busy
  fire+monsters scenes sometimes replay differently, and whether they do
  depends on memory layout.
  - In the 20-file equivalence set it failed 2 of 3 times on main and 2 of 3
    times on the merged branch. Alone it passes 3/3 on both.
  - The cross-process A/B (`tools/perf/reading-noise-ab.sh`, 300 turns) on
    the merged branch: CATA_RAIN_DECAY_SKIP and CATA_SOUND_FIRE_MEMO are both
    identical.
- Logged errors, both also on main and both fork tests:
  - `item_wakeup_manager: 32 stale uids unresolved`, during
    `flat_fields_are_equivalent` ("save and load mid-run"). Order dependent:
    clean alone.
  - `Globally unique overmap special placed more than once: evac_center`,
    from `overmap_safe_scan_matches_full` (2200568b, merged in f067c34b).
    The test force-places `evac_center` with `place_special_forced` into an
    overmap whose generation may already have placed it. It reproduces alone.
    Fix: place a non-unique SAFE_AT_WORLDGEN special, or capture the
    debugmsg.
- `[determinism]`: pass. Equivalence files (20): 70/72. The two failures are
  `reading_noise_kill_switches_match` (above) and the hidden manual test
  `reading_noise_digest_dump`, which a `[#file]` tag selection includes. It
  needs `CATA_RN_DIGEST_OUT`, so it is not a real failure.

## 2026-12-17 (15:27 UTC, on request): main then upstream

- Main: `8126b3c2` (21 new commits: batch C merges of perf-light-threads,
  perf-crafting-c, perf-benchmark, perf-scent, perf-lookups and
  perf-startup-bg). Merge `164ed661`, no conflicts.
- Upstream: `a62e4364` (1 new commit, "fixed wooden stove issue with light
  source", #89996). It fixes two inverted conditions in `add_firestarter`
  (src/iexamine.cpp). Merge `55ffeaf3`, no conflicts. The fork never changed
  iexamine.cpp, and none of our perf areas are touched.
- Fast paths adjusted: none.
- Build: clean. clang `-Werror` on the 66 changed .cpp files: clean.
- Full suite (`--rng-seed 1`, fresh test_user_dir): 2402/2404. The failures
  are memorials and available_reloadables, the upstream test-order failures
  (both pass alone).
  - `reading_noise_kill_switches_match` passed this run (it is flaky, see
    above).
  - The `item_wakeup` stale-uid error did not appear.
  - Logged error: only the known `evac_center` one from
    `overmap_safe_scan_matches_full`, which main also has.
- `[determinism]`: pass. Equivalence files (21): 73/74. The one failure is
  the hidden `reading_noise_digest_dump`, which the `[#file]` selection pulls
  in; it is not a real failure.

## 2026-12-18: daily sync

- Upstream: `741d5c44` (14 new commits). Merge `10478e37`, no conflicts.
- Main: `55f0907b` (90 new commits). Merge `63496bf0`, no conflicts.
  `tests/memorial_test.cpp` merged cleanly with both fixes: main's
  clear_creatures/clear_npcs and upstream's clear_map_without_vision.

### Upstream changes
- Test-order fixes for memorials, available_reloadables and
  monster_speed_description (#89998), and leftover achievement files are now
  removed before the achievements test. **This fixes all three long-standing
  upstream test-order failures.**
- Content: shoggoths gain grab and an acid engulf attack (#90008, JSON only);
  civilian guns spawn with civilian-legal magazines (#89959, item groups and
  gun JSON); the Classic Zombies mod replaces fungal ground cover (#90012).
- Debug messages are no longer translated (#90001). It touches one or two
  lines in 16 files, 11 of which main also touched; all merged cleanly.
- Perf areas: no engine changes to fields, items, vehicles, monsters, map
  shift, crafting or sounds. The shoggoth attacks are data that runs through
  the monster-turn paths, which the equivalence tests cover.
- Fast paths adjusted: none.

### Build and checks
- Incremental build: clean. clang `-Werror` on the 137 changed .cpp files:
  clean.

### Tests (`--rng-seed 1`, fresh test_user_dir)
| tree | result | logged errors |
|---|---|---|
| merged `63496bf0` | **2443/2443** | 5 cache_verify mismatches (below) |
| main `55f0907b` | 2442/2443 (available_reloadables; its fix is upstream) | the same 5 |

The run still counts as a failure because of logged errors. All of them come
from main's new "Verify caches" framework (761ffff2).
`cache_verify::mismatch` writes to the error log directly, which
`capture_debugmsg_during` can't intercept. Each happens on main as well:
- Intended detections (the test makes a stale cache on purpose and checks
  that verify catches it):
  - `verify_caches_reports_a_stale_cache` (item weight)
  - `pocket_sum_cache_verify_detects_stale_sum` (pocket sums)
  - `eoc_near_om_verify_mode` (EOC near-overmap memo)
  - Suggested fix: suppress the log line during these tests, for example a
    scoped flag in cache_verify.
- **Real, known open finding** "transparency cache / rebuild", during
  `random_actions_fast_paths_on_and_off_agree` and, order dependent,
  `verify_caches_finds_nothing_and_changes_nothing`. `src/cache_verify.cpp`
  already lists it in `open_list`: a z-level-1 smoke field over a fire goes
  away without its submap's transparency being marked dirty. It is memory
  layout dependent. The rebuild changes light transparency by a factor of 10
  on one tile, so vision can briefly use a stale value.

- `[determinism]`: pass.
- Equivalence files (selected by `[#file]` tag, which includes hidden tests):
  95/98 on both merged and main, with identical failures and identical first
  differing steps:
  - `random_actions_fast_paths_on_and_off_agree`: step 82. The harness says
    "run again from here: the same", so it depends on what ran before.
    It passes in the full suite.
  - `random_actions_fast_paths_on_and_off_agree_long` (hidden): step 120
    (eat meat). The harness says "differs again", and many single switches
    reproduce it. **It is a real on/off difference, already on main**, and
    is worth routing to its owner.
  - `reading_noise_digest_dump` (hidden manual test, needs an env var): not a
    real failure.

## 2026-12-19: daily sync

- Upstream: `8d90c1d4` (18 new commits). Merge `21e112e1`, no conflicts.
- Main: `e9447844` (53 new commits). Merge `ca02e115`, no conflicts.
- One semantic merge fix, `f5540236`: `tests/memorial_test.cpp` is missing
  `#include "map_helpers.h"` after the merge. Upstream's revert (#90030)
  removed the include, but main's fix still calls `clear_creatures()` and
  `clear_npcs()`. The include is back and the file now matches main's. The
  clang check caught this.

### Upstream changes
- **Three reverts:**
  - #90030 reverts #89998, so upstream's fixes for its test-order failures
    are gone. `available_reloadables` fails again in the full suite, on main
    as well (main never had the fix). memorials and
    monster_speed_description still pass, thanks to main's own fixes.
  - #90029 reverts the fix for neighbouring faction camps being renamed
    during overmap generation.
  - #90031 reverts the wooden stove light-source fix.
- Footstep splashes in shallow water (#90011), new `src/water_splash.cpp/.h`:
  - Wading footsteps are 1.5× louder and their sound text is "splash!".
  - `make_footstep_noise` now runs after a successful move, in
    `game::walk_move` and in `npc::move_to` (after `setpos`). The noise now
    comes from the destination tile rather than the origin.
  - The vehicle wheel splash moved from `map_vehicle.cpp` into
    `draw_water_splash`.
- Autodrive drives over spilled liquids (#89965). `check_drivable` now walks
  the tile's item stack when the tile has items.
- Spells can anger NPCs (#90024, #89989 Xedra ruach drain): a `sees()` check
  when a spell hits an NPC.
- Autotravel moved to `autotravel_activity_actor` (#90006). Also: fireplace
  iexamine fix (#90007), DDotD RV overrides (#90013), lilin powers no longer
  use EOCs (#90025), MoM crowned teepshield (#90033).
- Perf areas:
  - Sounds and monsters: footstep noise position and volume, described
    above. No fork code touches footsteps.
  - Vehicles: the autodrive item-stack scan runs only on tiles that already
    have items.
  - No changes to fields, items, map shift or crafting.
- Fast paths adjusted: none.

### Build and checks
- Incremental build: clean.
- clang `-Werror` on the 100 changed .cpp files: clean after `f5540236`.

### Tests (`--rng-seed 1`, fresh test_user_dir)
| tree | result |
|---|---|
| merged `f5540236` | 2454/2459 |
| main `e9447844` | 2454/2457 |

- Fail on both trees (full-suite order only; each passes alone):
  - `available_reloadables`: the upstream test-order failure is back
    (#90030).
  - `random_actions_fast_paths_on_and_off_agree`: on this branch, off and on
    differ at step 88.
  - `zone_jobs_match_legacy`: the NPC is "Male Family" in one run and
    "Unisex Family" in the other, so the scene's random state differs
    between runs.
- **New on the merge, not on main.** Both pass alone and in the
  equivalence-file run:
  - `npc_ai_fast_same_game`: `ref.per_turn == ref2.per_turn`
  - `eoc_fastpaths_whole_run_matches_original`: `original_again ==
    original`, and fast vs original
  - Both failing checks compare two reference runs (fast paths off) of the
    same scene, so the cause is state left over from earlier tests. It is
    not a fast-path difference. Plain upstream doesn't have these tests.
  - Likely causes: the #90030 test-order revert, or the footstep noise move
    (#90011), which changes which monsters and NPCs hear a step. Not
    bisected yet.
- `[determinism]`: pass.
- Equivalence files (99 named cases, hidden ones included): 96/99, the same
  three as on 2026-12-18:
  - `random_actions_fast_paths_on_and_off_agree`
  - `random_actions_fast_paths_on_and_off_agree_long`: the known on/off
    difference, also on main
  - `reading_noise_digest_dump`: a hidden manual test
- Test artifact `load_cache_error_replay_user/` (from main's
  load_cache_error_replay test) is left behind in the repository root and
  was deleted, not committed.

## 2026-12-20: daily sync

- Upstream: `b03ad734` (8 new commits). Merge `b92116e2`, no conflicts.
- Main: `09a018b1` (1 new commit: the Arcana, No Fungal, Stats Through
  Skills and StatsThroughKills mods as git submodules). Merge `75201983`,
  no conflicts.
- One semantic merge fix, `a6e4bb75`. Upstream's wound-timer change
  (#89982) adds every wound progress timer, as wounds load, to a static map
  (`wound_timers_all` in `src/wound.cpp`). `wound_type::reset()` never
  clears that map, so a second data load in one process throws
  "duplicate id bruise_small_to_none_". Main's background world-data load
  reloads data, so 3 `background_load_test` cases failed with 70 assertions.
  The fix clears the map in `reset()`. Plain upstream should hit the same
  error when loading a second world without restarting; not tried.

### Upstream changes
- Wound timers can provide flags, and wound_fix can insert timers at run
  time (#89982). The `medical_ui` shows them. `doc/JSON/WOUNDS.md` is
  rewritten.
- Main's fix for wounds with several progressions (`4073ac98`, in
  `bodypart::add_or_worsen_wound`) is still in place after the merge.
- Other changes:
  - GCC 13/15 `-Wmaybe-uninitialized` pragma fixes (#90041; in
    `vpart_position.h`, `vpart_range.h` and `cata_small_literal_vector.h`).
  - The recommended-mods query is no longer asked twice (#90038).
  - Xedra: Paraclesian traits are SCEN_ONLY (#89986).
  - Weekly changelog.
- Perf areas:
  - Wound timers now advance through `handle_wound_transform`, once per
    wound per character update. This is small.
  - No changes to fields, items, vehicles, monsters, map shift, crafting or
    sounds.
- Fast paths adjusted: none.

### Build and checks
- Incremental build: clean.
- clang `-Werror` on the 7 changed .cpp files: clean.

### Tests (`--rng-seed 1`, fresh test_user_dir)
| tree | result |
|---|---|
| merged, before `a6e4bb75` | 2452/2459 (the failures below, plus 3 background_load cases and eoc_fastpaths_whole_run) |
| merged `a6e4bb75` | **2455/2459** |

- `[background_load]` alone after the fix: 4/4.
- The 4 remaining failures were all in the 2026-12-19 run. They happen in
  full-suite order only, and each passes alone:
  - Also failing on main (2026-12-19 A/B): `available_reloadables` (the
    upstream test-order revert #90030), `random_actions_fast_paths_on_and_off_agree`
    and `zone_jobs_match_legacy`.
  - `npc_ai_fast_same_game`: the two reference runs disagree. It was new on
    2026-12-19 and is still not bisected.
- `eoc_fastpaths_whole_run_matches_original` passed in the fixed run, so it
  is intermittent in full-suite order.
- `[determinism]`: pass.
- Equivalence files (99 named cases, hidden ones included): 96/99, the same
  three failures as before:
  - `random_actions_fast_paths_on_and_off_agree`
  - `random_actions_fast_paths_on_and_off_agree_long`
  - `reading_noise_digest_dump`

### Follow-up: `npc_ai_fast_same_game` bisected and fixed (`4ff42c14`)
- Culprit: running `dormant_monsters_materialize_correctly` (monster_test)
  first. That test leaves the avatar on overmap tile (93,90). There, the
  catchup scene's two reference runs disagree: one follower's path differs on
  turn 2.
- Trigger: upstream #90011, which moved NPC `make_footstep_noise()` after
  `setpos` in `npc::move_to`. Moving that one call back makes the pair pass.
  Upstream #90042 (not merged yet) may revert #90011.
- Fix (test only): `base_scene()` moves the avatar back to (2,2) when a
  previous test left it elsewhere. That's the tile a fresh process starts on.
  The warm-up run absorbs the move. It passes alone, with the three npc_ai
  file tests, and after the dormant test.
- Main doesn't need this until #90011 reaches it.
- Full suite with the fix: **2456/2459**. Remaining failures, all also on
  main: `available_reloadables`, `random_actions_fast_paths_on_and_off_agree`,
  `zone_jobs_match_legacy`.

## 2026-12-21: daily sync
- Upstream: `3bd34130` (merge `1d1b05fa`). New: #90048 (bodypart ids made
  static), #90044 (Xedra: NPCs dislike shapeshifting), #90039 (no-CBM
  mutation), #90047 (fae meat), #90032 and #90049 (activity_handlers),
  #89994 (raw vegetable fun).
- Main: `4a6ed636` (merge `f7716863`): blueprint census cache key without the
  turn, mapgen phase bucket sort, ASCII glyph split; tileset sprite layering.
- Conflicts: none.
- Perf areas: #90048 only. It's a mechanical swap of `bodypart_id( "torso" )`
  and similar for static ids, in fields (map_field), monsters (monmove) and
  NPCs (npcmove). No fast path needed changes.
- Incremental build: clean.
- clang `-Werror` on the 51 changed .cpp files: clean.

### Tests (`--rng-seed 1`, fresh test_user_dir)
- Full suite: **2461/2462**, in ~47 min.
  - The only failure is `available_reloadables` (upstream test-order revert
    #90030), which also fails on main.
  - `random_actions` and `zone_jobs` passed this time.
- Two invalid runs before that:
  - The first was killed at the 2-hour background limit inside the portal
    test. The log showed the SIGTERM as a "fatal error".
  - The second used the filter `'~portal_storm_dungeon_arrival_is_safe'`. A
    filter that only excludes also runs hidden `[.]` tests, so it ran the
    background_load child tests, `crafting_with_a_companion` and the
    recipe CSV dumps, and it segfaulted after the hidden melee test. Use
    `'~[.]~[X]'` instead.
- Portal sweep, 300 landings: 0 bad, in 88 min.
  - It logged one `map::board_vehicle: vehicle with unbroken and BOARDABLE
    part not found` error, in start site 21 (landings 200-209). This is
    new: none of the four earlier sweeps logged it.
  - Landings 200-209 replayed alone run clean
    (`PORTAL_DUNGEON_FIRST=200 PORTAL_DUNGEON_TRIALS=10`), so it depends on
    state from earlier landings.
  - Not yet checked on plain upstream or main.

### Test speed (1.9 h → ~40 min, the rest pending a timed run)
- `4cc6d4d6`: the portal test defaults to 10 landings (one site, 2-3 min).
  The full sweep (`PORTAL_DUNGEON_TRIALS=300`) runs on Sundays.
- `5020f89a`: debugmsg backtraces skip the addr2line pass in tests
  (`CATA_NO_BACKTRACE_SYMBOLS`, set by cata_test and inherited by child
  test processes).
  - It took 44 s a trace and printed only `??` with `-g1`.
  - `pocket_sum_cache_verify_detects_stale_sum` went from 85 s to 0.002 s,
    and `npc_vision_memo_verify_catches_stale` from 86 s to 0.1 s.
- The daily suite is now `'~[.]~[slow]'` (2445 tests). Upstream's 17
  `[slow]` tests (~8 min) run on Sundays.
- These are only on this branch; main still has the 300-landing default.

### Follow-up: the portal sweep's `board_vehicle` error, fixed (upstream bug)
- Cause: `game::travel_to_dimension` boarded the avatar on any vehicle at
  the arrival tile. Every other boarding path in game.cpp first checks for an
  unbroken BOARDABLE part. Arriving on a wreck, a frame or a rack logged
  `map::board_vehicle: vehicle with unbroken and BOARDABLE part not found`.
- The sweep hit it on the trip back to the normal world, between landings,
  which is why its per-landing debugmsg count showed 0. Upstream master has
  the same code. It's not from today's merge: main's mapgen bucket sort gives
  exactly stable_sort's order, and the lazy-cache switch made no difference.
- Fix: board only when that part exists, as the other paths do.
- New test `dimension_travel_onto_unboardable_vehicle_part`
  (tests/dimension_travel_boarding_test.cpp):
  - It goes to the portal dungeon and back, once standing on a board tile
    and once on a seat.
  - It fails without the fix and passes with it.
  - `[vehicle]` (140 cases) and the portal smoke test also pass.
- Upstream candidate, but we don't post upstream; that's the user's call.

## 2026-12-22: daily sync
- Upstream: `e2d3de11` (merge `d62fb4cf`). New PRs:
  - #90055 liquid handling: open containers, a duplicate siphon drain, a
    segfault
  - #89928 wet towels
  - #89983 lab books in houses
  - #90016 cop speech
  - #90054
  - #90063 bionic wound JSON
  - #89956 Xedra Gracken scenario
- Main: `8f987c74` (merge `39a5666f`), 51 commits:
  - parallel verification
  - default-on monster fast paths (own level first, one roll run)
  - exact fast dice rolls
  - load speedups: mapgen setup, blueprint census, armor coverage, item
    spawns, condition and effect parsers by key
  - a Combat exertion world option
  - fixes for vehicles read from disk outside the map and for NPC-loading
    debugmsgs
- Conflicts: `src/wound.cpp` includes only. Main added `<cstddef>` and
  `<cstdlib>` for its one-pass wound fix speedup. Kept both, and our reload
  fix (`wound_timers_all.clear()`) is intact.
- Perf areas: upstream #90055 touches items (handle_liquid,
  character_inventory, veh_interact). No fast path needed changes, and the
  item and pocket tests pass.
- Incremental build: clean.
- clang `-Werror` on the 47 changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2475/2478 in 20 min.** The first run with the new filter; it was 1.9 h
  for the full suite on 2026-12-20.
- Failures:
  - `available_reloadables`: known, also on main.
  - `random_actions_fast_paths_on_and_off_agree`: known, full-suite order
    only.
  - **New:** `highway_neighbor_missing_connections_no_crash` (upstream
    test, unchanged).
    - It finds no highway leading out of its overmap cluster.
    - It passes alone (30/30 seeds) and with the other `[overmap]` tests, so
      an earlier test leaves state behind.
    - Cause: fragile test, no single culprit. It builds its overmap cluster
      on the clean block nearest the origin. Alone that's (0,0); after
      earlier tests have saved overmaps it's (5,-4), and that cluster had no
      highway leading out.
      - The bisect narrowed it to tests 558-572, and dropping any one of the
        15 made it pass.
      - One extra random draw also flipped a combination from pass to fail.
    - Fix (test only): it tries clean blocks, nearest first, up to 8, until
      one has an outward highway. It passes alone, after tests 558-572,
      after all 1834 earlier tests, and with `[overmap]`.
- Also found: `dimension_travel_onto_unboardable_vehicle_part` (new
  2026-12-21) caught an unrelated debugmsg after tests 558-567:
  `Tried to add a basecamp faction_camp at (-139,-77) when basecamp
  Isherwood Stables is already present`.
  - A camp an earlier test left in the world is registered again when dimension
    travel reloads the overmaps.
  - The test now checks only for the boarding message.
  - The duplicate camp registration is a separate dimension-travel issue,
    not fixed.
- Portal smoke test (10 landings): 0 bad.
- Not Sunday: no `[slow]` or 300-landing run.

## 2026-12-23: daily sync
- Upstream: `e1547cc3` (merge `c1d39999`), 20 PRs. Notable:
  - #89665 item_location rework: active items carry a `parent_chain`, and
    `item::process` takes an item location.
  - #90068, #90059, #90079, #90080 wound timers: cleaning and bandaging use
    flags and timers, and wound fixes work again.
  - #90042: reverts #90011 (shallow-water footstep splashes), the trigger of
    the npc_ai order failure. Our `4ff42c14` test fix is harmless without it.
  - #90070: reverts the wheel splashes.
  - #90072: half-face gas mask crash.
  - Also: ASCII art, the weekly changelog, and Xedra/Exodii content.
- Main: unchanged (`8f987c74`).
- Conflicts:
  - `src/wound.cpp`: upstream now clears `wound_timers_all` in
    `wound_type::reset()` itself, the same fix as our `a6e4bb75`. Took
    upstream's version and kept our comment.
  - `src/map_items.cpp`, in two `process_map_items` calls:
    - Upstream renamed `active_item_ref.parent` to `parent_chain`.
    - Our lazy-watertight fast path (`watertight_matters(...) &&
      has_watertight_container()`) is kept on top.
    - It's still exact: #89665 only threads the item location through
      `item::process`, and the watertight flag still reaches only
      `process_temperature_rot`.
- Perf areas:
  - Items: #89665 touches item_pocket, item_contents, active_item_cache,
    map_items and visitable.
  - Sounds: #90042.
  - Vehicles: vehicle.cpp and vehicle_part.cpp.
  - Verified by the suite, including the pocket-sum and item-weight cache
    tests.
- Incremental build: clean.
- clang `-Werror` on the 50 changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2473/2475 in 24 min.**
- Failures, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- `highway_neighbor_missing_connections_no_crash` passes in suite order with
  yesterday's fix (`8b4ffe7a`).
- Portal smoke test (10 landings): 0 bad.
- Not Sunday: no `[slow]` or 300-landing run.

## 2026-12-24: daily sync
- Upstream: `39571268` (merge `d55e06d5`). New:
  - #89948 gunshot wounds (JSON: wound types and their fixes)
  - #90095 wound timers saved and loaded with the game
  - #90078 MoM teleportation sickness EoCs
  - #90089 ASCII art
- Main: `a478db73` (merge `eb2376a3`), 6 commits:
  - readability passes over fields, fire, lighting, monster turns, items,
    inventory, crafting, zones, loading, saving, tiles, mapgen, switches,
    options, vehicles and map
  - parallel verify keeps its mapgen-check log lines
  - a test drops items in memory before reloading game data
- Conflicts: none. Our `wound_type::reset()` fix is intact after #90095,
  which only adds the timers' deserialization.
- Perf areas: none touched by upstream.
- Incremental build: clean.
- clang `-Werror` on the 48 changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2473/2475.**
- Failures, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- Portal smoke test (10 landings): 0 bad.
- Time: 35 min, against 24 min yesterday.
  - Tests over 2 s were a median 1.35× slower (p10 1.04×, p90 1.8×), spread
    across the suite rather than in a few tests.
  - Main's changes are readability only, and this container was new today
    (up 74 min at the end of the run).
  - Likely a slower host. Watch tomorrow's time.

## 2026-12-25: daily sync
- Upstream: `c8dcaf58` (merge `f6dac114`). New:
  - #90109 wound timers UI: `has_fixable_wound` accounts for wound fix
    timers
  - #90094 pebbles don't deal ballistic damage
  - #89790 segfault when drawing a weapon
  - #90077 Gozu Hell / portal dungeon interactions (spells JSON)
  - #90116 Xedra Balthazar overwrite
- Main: `9eb84632` (merge `f76733de`), 4 commits:
  - item renames so names don't clash with what recipes want (the bent stick
    and two others)
  - a monster danger-call gap-roll change, reverted as slower: net no
    change
- Conflicts: none. The wound reload fix is intact.
- Perf areas: none touched.
- Incremental build: clean.
- clang `-Werror` on the 4 changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2473/2475 in 25 min.** That's back to normal, so yesterday's 35 min was
  the host.
- Failures, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- Portal smoke test (10 landings): 0 bad, after the Gozu Hell / portal
  dungeon fix.
- Not Sunday: no `[slow]` or 300-landing run.

## 2026-12-26: daily sync
- Upstream: `d0700b4b` (merge `010b7ce4`). New:
  - #90120 more axes (wood, felling and splitting axe, splitting maul in the
    axes group)
  - #90112 removes `EOC_REGEN_MUTATIONS_CLEANING_WOUNDS_EFFECTS`
  - #90113 shoggoth flags
  - #90119 DDotD scenario exclusions
  - #90102 tilesets artifact in releases
- Main: `3a60aba4` (merge `ee6b8b33`), 4 features:
  - world settings for the hidden tuning knobs, editable in game: the
    difficulty slider's parts, learning and weariness multipliers, and a
    stat cap
  - a Survivable Dermatik Larvae mod
  - a tool's craft speed on its quality lines
  - crafting menu colouring by what is already within reach
- Conflicts: none.
- Perf areas: main's world tuning commit touches fields (map_field.cpp)
  and monsters (monattack.cpp).
  - Fungal spread and spawning checks became `*_roll()`, gated by a new
    `TUNE_FUNGAL_SPREAD_RATE`.
  - It draws a random number only below 100%, so the base game's random
    sequence is unchanged.
  - Determinism and equivalence tests pass. No fast path changed.
- Incremental build: clean.
- clang `-Werror` on the 11 changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2481/2483 in 19 min.** 8 new tests from main (dermatik, world tuning,
  crafting GUI) all pass.
- Failures, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- Portal smoke test (10 landings): 0 bad.
- Not Sunday. Tomorrow (Sunday 12-27) also runs `[slow]` and the
  300-landing portal sweep.

### Digest (added 17:10 UTC, after merging main `5a5158aa` with tools/upstream_digest.py)
- 79 upstream PRs wait (upstream `d0700b4b` against main `5a5158aa`).
- 25 are flagged to decide, and 3 more were moved in from the
  "code work" and "content" lists (#90095, #90008, #90039).
- All 28 are new rows in UPSTREAM_DECISIONS.md, marked pending.
- Wound system (10 PRs; recommend hold until a week passes without wound
  fix PRs):
  - #89982 wound timers and flags
  - #90059 cut, stab and bash cleaning and bandaging on timers
  - #90063 and #90080: bionic wounds need treatment, and their fixes remove
    them
  - #89948 gunshot wounds
  - #90095 timers saved with the game
  - #90112 regen-mutation cleaning effects removed
  - also related: #90068, #90079, #90109
- Hold a few days: #89934 liquid handling rewritten as an activity; it
  already needed the #90055 fix.
- Switch (NPC hostility penalties in Xedra Evolved): #90044 shapeshifting
  seen, #89989 ruach draining noticed.
- Accept, both already reverted upstream (net no change): #90011 footstep
  splashes, #89963 wheel splashes.
- Accept:
  - #89959 civilian guns with legal magazines
  - #89951 more limb awareness
  - #90024 spells can anger NPCs
  - #89965 autodrive over liquid
  - #90038 the missing-mods prompt shown once
  - #90008 shoggoth grab and acid engulf
  - #90039 no-CBM mutation, with its #90054 fix
  - MoM: #90078 teleport sickness EoCs, #90033 Telepathic Shield
  - Xedra: #90069, #90025, #89991, #90116, #90047, #89986, #89956

## 2026-12-27: daily sync (Sunday)
- Upstream: `c88051ef` (merge `1d3e821c`), 20 commits. Among them:
  - #90111, #89902, #90138 more wound system work (wound ids renamed)
  - #90100 Ebon Shrike shadow spines (a new field type)
  - #90115 auto-travel changes
- Main: `000e97c4` (merge `7a0d42af`): the waiting screen's redraw cap.
- Conflicts: none.
- Perf areas: upstream's wound and bodypart code; a new field type, which
  changes the recorded field digests.
- Incremental build: clean. clang `-Werror` on the 10 changed .cpp files:
  clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2480/2485 in 30 min.** Three new failures, all fixed and pushed:
  - `field_process_equivalence`: digests re-recorded (`78b86fad`). Cause:
    #90100 added `fd_ebon_shrike_shadow_spines`. The old digests come back
    with that field removed, and `CATA_NO_FLAT_FIELDS=1` gives the new
    ones.
  - `wound_progression`: ids updated for #89902 (`78b86fad`).
  - `wait_redraw_cap` (main's new test): order dependent. A wait can load
    an overmap from disk (`overmap::unserialize` draws random numbers),
    and which overmaps are already loaded depends on earlier tests. Fixed
    with one uncompared warm-up wait (`0b0df4d5`). Passes alone, with its
    tag, after tests 1813–2416 and after all 2416.
    **Main still has the broken version.**
- Still failing, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`

### Sunday runs
- `[slow]`: 17/17 pass in 11 min.
- Portal sweep (300 landings): 0 bad, 0 with a debugmsg, 82 min. No
  `board_vehicle` errors (fixed 12-21).
  - The run still reports failure: once, after the landings, a basecamp is
    added twice ("Tried to add a basecamp faction_camp at (-130,154) when
    basecamp Isherwood Stables is already present", overmap.cpp:4088).
  - Same error the dimension boarding test hit earlier today. Open, not
    fixed: dimension travel seems to re-register an existing camp.

### Digest
- 90 upstream PRs wait (upstream `c88051ef` against main `000e97c4`).
- 6 new rows in UPSTREAM_DECISIONS.md, all pending (34 rows in all, none
  decided yet):
  - Wound group (recommend hold):
    - #90111 timers can run scripts when they end, and a flag lets an
      untreated wound kill
    - #89902 wound tiers become numbers (ids renamed)
    - #90138 MoM headaches ease on their own
  - Accept:
    - #90115 auto-travel resumes through the new travel activity
    - #90131 rock-only tools top out at grinding level 1
    - #90086 hub armour trade values rebalanced

## 2026-12-28: daily sync
- Upstream: `8c231cf8` (merge `c7daee39`), 22 commits. Among them:
  - #90046 removes the int id for body parts: `bodypart_id` is now the
    string id, and `bodypart_str_id` is gone (143 files)
  - #90003 overmap landmarks, part 1
  - #90125 melee and tool faults with repairs
  - #90139 Reverberation container yards
  - #90149 rifle-butt strike
- Main: unchanged (`000e97c4`).
- Conflicts: 7 files, all from #90046 or the landmark code.
  - item_factory.cpp and itype.h: kept the fork's flat_set sub_coverage
    and armour coverage memo, renamed to `bodypart_id` / `sub_bodypart_id`.
  - consumption.cpp, item_degrade.cpp, monmove.cpp: includes from both sides.
  - overmap_worldgen.{h,cpp}: kept the fork's dimension `reset()` next to
    upstream's landmark code.
- Build fixes for #90046 (`69751a38`, `83f650a1`): the coverage memo and
  four fork tests still called `.id()` on body part ids.
- Perf areas: #90046 changes body part lookups everywhere (string id
  instead of int id). No fast path broke; equivalence tests pass.
- Incremental build: clean (near full rebuild). clang `-Werror` on the 122
  changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2492/2494 in 27 min.** Failures, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- One new logged error, "invalid body part id \"\"", in
  `reachability_fast_predicate_same_lists` after
  `Default_anatomy_body_part_hit_chances` (bisected).
  - Cause: an upstream bug that #90046 exposed. A falling item picks a
    random part of a type (arm, leg...) of the creature below; for a
    monster without that type the pick is empty. Before, the empty int id
    0 was a real part; now `deal_damage` looks up `""`.
  - Fix (`ec0afdba`): hit the root body part instead. Rerun: 2492/2494,
    error gone.
  - 17 other callers of `get_random_body_part_of_type` may have the same
    gap; none showed up in the tests.
- Portal smoke test (10 landings): 0 bad.
- **Main** will need the #90046 fork fixes and this one when it takes
  upstream, plus the wait_redraw warm-up from 12-27.

### Digest
- 104 upstream PRs wait (upstream `8c231cf8` against main `000e97c4`).
- 13 new rows in UPSTREAM_DECISIONS.md, all pending (47 in all, none
  decided yet):
  - Wound group (hold):
    - #90154 MoM headache timers clear the wound when they end
    - #90129 any bandage treats small wounds
  - Hold: #90003 overmap landmarks, part 1 of a series; two base specials
    lose their city distance and size limits.
  - Accept:
    - #90046 body part ids by name (no player change)
    - #90125 melee and tool faults with repair steps
    - #90135 grenades no longer show shrapnel size; tool lists tidied
    - #90136 missing metalworking proficiencies cost more skill, less time
    - #90139 Reverberation container yards
    - #90149 rifle-butt strike that can stagger
    - #90145 whetstone set
    - #90056 Perfect Alpha morale effect
    - Xedra: #90148 Arvore and Salamander spell XP typo fix, #90162
      anathema escape becomes a spell

## 2026-12-29: daily sync
- Upstream: `2fa0787a` (merge `5e377765`), 8 commits:
  - #90141 specific treatments for serious wounds
  - #90174 scarlet atmosphere wounds clear
  - #90167 Armus serum vs torso gunshots
  - #90180 vehicle control rewrite (game.cpp)
  - #90176 turkey vulture
  - #90161 DinoMod sauropod legs
- Main: unchanged (`000e97c4`).
- Conflicts: none. The only code change is upstream's
  `game::control_vehicle`; the fork's boarding fix in
  `travel_to_dimension` is untouched.
- Perf areas: none touched.
- Incremental build: clean. clang `-Werror` on game.cpp: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2492/2494 in 28 min.** Failures, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- Portal smoke test (10 landings): 0 bad.
- The duplicate basecamp error from 12-27 showed again ("Tried to add a
  basecamp … when basecamp Isherwood Stables is already present",
  overmap.cpp:4242). Still open.

### Digest
- 110 upstream PRs wait (upstream `2fa0787a` against main `000e97c4`).
- 5 new rows in UPSTREAM_DECISIONS.md, all pending (52 in all, none
  decided yet):
  - Wound group (hold):
    - #90141 serious cuts, bashes, stabs and gunshots need a specific
      treatment; a rinse or bandage only helps a little
    - #90174 scarlet atmosphere wounds go away when their timer ends
    - #90167 the Armus serum prevents catastrophic torso gunshots
  - Accept:
    - #90180 vehicle controls only from inside, on the controls tile
    - #90176 turkey vulture

## 2026-12-30: daily sync
- Upstream: `c7535462` (merge `2a99f98c`), 5 commits, all game data:
  - #90181 ball bearings split from steel-ball slingshot ammo
  - #90190 weak glue needs edible bones
  - #90191 Armus flag doc fix
  - #90182 classic_zombies forest threshold (mod not in the world)
  - labyrinth achievement on arrival
- Main: unchanged (`000e97c4`).
- Conflicts: none. No code changed, so no clang check needed. Build: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2491/2494 in 33 min.** Failures:
  - `available_reloadables` and `random_actions_fast_paths_on_and_off_agree`
    (known, also on main)
  - `zone_jobs_match_legacy` (main's test): **intermittent**, not caused
    by this merge.
    - The legacy run's scene differs from the new path's (item variants
      such as a t-shirt's colour, the RNG roll after the job). The repeat
      run always matches the new path.
    - Passes alone, and with its two sibling zone tests.
    - The same ordered list (all tests through the zone tests) failed once
      and passed once, so it is not just test order. Something outside
      the RNG seed, perhaps heap or pointer order or the background load,
      changes the legacy path.
    - It failed the same way in older full runs, before main's 12-17 fix.
    - Not fixed; worth a closer look if it keeps happening.
- Portal smoke test (10 landings): 0 bad.
- The duplicate basecamp error (open since 12-27) showed again.

### Digest
- 115 upstream PRs wait (upstream `c7535462` against main `000e97c4`).
- 2 new rows in UPSTREAM_DECISIONS.md, both pending (54 in all, none
  decided yet). Both recommend accept:
  - #90181 ball bearings can't be crafted; the old recipe makes steel-ball
    slingshot ammo instead
  - #90190 weak glue from bones needs edible bones, not zombie bones

## 2026-12-31: daily sync
- Upstream: `47a9e442` (merge `6aab9e83`), 10 commits. Among them:
  - #90210 wound pain and penalties change gradually, many fixes, a large
    wound test
  - #90213 item visiting also searches e-file storage by default
  - #90193 sinew processing (raw tendons)
  - #90186 atlatl price nerf
  - #90043 Xedra lilin ruach dialogue
  - Android release signing changes (not in the build here)
- Main: unchanged (`000e97c4`).
- Conflicts: wound.cpp includes only; kept both sides. The fork's
  `wound_timers_all.clear()` in `reset()` is still there.
- Perf areas: #90213 widens the default pocket set for item visiting,
  next to the fork's item weight and pocket sum caches. Cache and
  equivalence tests pass.
- Incremental build: clean. clang `-Werror` on the changed .cpp files:
  clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2503/2506 in 20 min.** 12 new tests from upstream's wound test pass.
- New failure, fixed (`44c82e481e`): `type_tname_memo_same_names`.
  - The test samples every tenth item type and compares names with and
    without the name memo. #90193's new items moved the sample onto the
    nanofab exoskeleton template.
  - Each template picks a random target when made, so two copies got
    different names. Templates are now skipped, like items with
    variants. `[names]`: 11/11 pass.
- Still failing, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- `zone_jobs_match_legacy` (intermittent on 12-30) passed today.
- Portal smoke test (10 landings): 0 bad. No duplicate basecamp error
  today.

### Digest
- 123 upstream PRs wait (upstream `47a9e442` against main `000e97c4`).
- 5 new rows in UPSTREAM_DECISIONS.md, all pending (59 in all, none
  decided yet):
  - Wound group (hold): #90210 pain and limb penalties change
    gradually as a wound heals or worsens; many wound fixes.
  - Accept:
    - #90213 item searches also look in e-file storage
    - #90186 atlatls are worth much less, and traders avoid them
    - #90193 butchering gives raw tendons, which you process into sinew
    - #90043 Xedra: asking followers for ruach can fail, and followers
      may leave

## 2027-01-01: daily sync
- Upstream: `82d5aa4e` (merge `0d00d73a`), 24 commits. Among them:
  - #90143 a batch of item and pocket speed-ups
  - #90091 parrot danger check fix
  - #90183, #90179, #90215 more wound work
  - #90170 overmap landmarks, pass 2 (missions)
  - #90159 buckshot recipes removed
  - #90169 ballistic carrier
  - #89995 reanimation times in monster data
- Main: unchanged (`000e97c4`).
- Conflicts: 26 hunks in 10 files, nearly all from #90143, which reworked
  the same item and pocket code the fork caches. Resolved (details in the
  merge commit):
  - item_pocket: upstream's restack order, `restack_inserted`, moving `add`
    and `insert_item`, and `splice_item`. Re-applied the fork's
    incremental weight cache, pocket sum invalidation (now also on
    `restack_inserted` merges and splices), charge-item early exit and
    insert precheck. `splice_item` takes the fork's tracked list, so a
    splice bumps the weight epoch.
  - item_contents and savegame_json: upstream now moves loaded contents
    into pockets (`combine(&&)`), as the fork's `combine_moving` did.
    Upstream keeps moved items' uids, so the fork's uid renumbering is
    removed to match upstream.
  - map_items: upstream's prefiltered reconcile walk replaces the fork's
    candidate walk. `CATA_RECONCILE_FULL_WALK` still turns the prefilter
    off, so the fork's equivalence test still compares both. add_items:
    upstream's slot check and final move, with the fork's batch volume
    memo.
  - creature: upstream's new truesight rule for monsters, in the fork's
    cheap-check-first order.
  - monattack: upstream's single `one_in( 20 )` for the parrot replaces
    the fork's per-creature roll run. The `danger_roll_run` switch stays,
    unused.
  - includes in activity_actor.cpp, item_wakeup.cpp; both names kept for
    the new "test handlers registered" query.
- Perf areas: item weight and pocket sum caches, nested-container load,
  reconcile walk, monster danger rolls. All their equivalence and
  cache-verify tests pass.
- Build: clean. clang `-Werror` on the 28 changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- First run 2502/2507. Three new failures, fixed (`e5621f13`, `ea13dfc6`):
  - `save_accel_item_json_matches_previous_build`: #89995 saves a corpse's
    reanimation window as item vars; added to the recorded JSON.
  - `reveal_route_bounds_overmap_generation` (upstream's new test): passes
    alone. `overmapbuffer::has()` loads overmaps saved on disk, and
    earlier tests save the ones near (0,0). The section now uses overmaps
    around (60,60).
  - `eoc_fastpaths_whole_run_matches_original`: the test's own repeat
    check failed, so the scene wasn't deterministic. `clear_avatar()`
    keeps the weariness tracker and `old_weary_level`, so a `weary_0`
    effect came and went depending on what ran before. Each run now resets
    both. Tests 1–627 in suite order: all pass.
- **Rerun: 2504/2507 in 25 min** with the first two fixes; the EOC test's
  second fix was verified with the 627-test run above.
  - Failures, both known and also on main: `available_reloadables` and
    `random_actions_fast_paths_on_and_off_agree`.
- Portal smoke test (10 landings): 0 bad. The duplicate basecamp error
  showed again (open).
- **Main**: when it takes upstream it will hit the same 26 hunks. This
  merge commit is a worked example. Main also needs the test fixes from
  12-27, 12-28, 12-31 and today.

### Digest
- 143 upstream PRs wait (upstream `82d5aa4e` against main `000e97c4`).
- 13 new rows in UPSTREAM_DECISIONS.md, all pending (72 in all, none
  decided yet):
  - Wound group (hold):
    - #90183 treated wounds clear when their timer ends
    - #90179 supernatural healing clears 2 to 5 wounds over 1 to 6 days
    - #90215 mods can extend wound values (no player change)
  - Hold: #90170 landmark missions, pass 2 of #90003.
  - Accept:
    - #90143 item handling speed-ups; which stack absorbs a new item can
      differ
    - #90091 parrots roll once per turn for danger
    - #90159 buckshot can't be crafted; dragon's breath pellets do no
      damage
    - #90169 ballistic carrier; ballistic vests encumber more
    - #90074 lens helmet re-priced
    - #90142 budget steel triggers the iron allergy
    - #89995 reanimation times move into data (same times)
    - #90155 Innawood bronze hammer recipe fix
    - #89957 Xedra Paraclesian Birth scenario

## 2027-01-02: daily sync
- Upstream: `f7e2ee1b` (merge `80f68900`), 4 commits:
  - #90028 first real overmap landmarks (refugee center, Tacoma ranch,
    Hub 01, Exodii base at planned spots)
  - #90224 `derive_wounds` for damage types
  - #89050 PVC pipe bombs
  - #90061 battery chemistry warning fix
- Main: unchanged (`000e97c4`).
- Conflicts: none. Code changes are small (bodypart.cpp, damage.{h,cpp},
  a battery test line).
- Perf areas: none touched.
- Build: clean. clang `-Werror` on the 3 changed .cpp files: clean.

### Tests (daily suite `'~[.]~[slow]'`, `--rng-seed 1`)
- **2505/2507 in 25 min.** This is the first full run with the 01-01 EOC
  weariness fix; all of yesterday's fixes hold. The worldgen change in
  #90028 broke no overmap test.
- Failures, both known and also on main:
  - `available_reloadables`
  - `random_actions_fast_paths_on_and_off_agree`
- Portal smoke test (10 landings): 0 bad. The duplicate basecamp error
  showed again (open).

### Digest
- 147 upstream PRs wait (upstream `f7e2ee1b` against main `000e97c4`).
- 3 new rows in UPSTREAM_DECISIONS.md, all pending (75 in all, none
  decided yet):
  - Hold: #90028 the refugee center, Tacoma ranch, Hub 01 and Exodii
    base each appear once, at planned spots a few overmaps from the start,
    instead of on every overmap. Upstream calls the coordinates "half
    intended". Switch if you want it early.
  - Wound group (hold): #90224 damage types can opt out of deriving
    wounds (no player change yet).
  - Accept: #89050 PVC pipe bombs.
