# Batch E: monster-turn answers kept across turns (personal fork)

Batch D made each monster turn cheaper within a turn. Batch E looks for answers
that monster turns work out again every turn although their inputs did not
change, keeps them, and proves the game is the same. Everything here is
**experimental and off by default** on this branch, until it has been played
with Verify caches on (see "Turning it on").

**Short answer.**

| switch (debug menu, Performance switches) | what is kept | where it pays |
|---|---|---|
| `CATA_REACHABILITY_ROWS` "Reachability flood: kept tile-test rows" | the reachability flood's tile test, as rows of bits, from one flood to the next; the flood itself walks a word at a time | fights and busy scenes: the flood was 73-78% of monster time there |
| `CATA_CHAR_FLAG_SOURCES` "Character flags: body part and buff sources" | which character flags a body part or a martial arts buff can grant at all (from the loaded data) | monsters looking at or hitting the player |
| `CATA_WOUND_PAIN_HOIST` "Character pain: one immunity test" | nothing (asks once per call instead of once per wound) | monsters hitting a wounded player |
| `CATA_ROUTE_FAIL_MEMO` "Monster route: failed-route memo" | the area a monster's failed route search explored | monsters trying to reach a target they can't (a sealed shelter) |

With all four on (4-thread cloud VM, user's mods, no test data, interleaved
A/B; details in section 7):

- **Fight** (8 zombies on the avatar, 60 more, a far door toggling): whole
  turn p50 7.98 → 2.49 ms (−69%), p99 11.2 → 5.2 ms.
- **Burning town + 200 monsters**: whole turn p50 27.2 → 21.6 ms (−20%), p99
  35.2 → 28.6 ms.
- **300 monsters attacking the player** (quiet scene): monster time mean 11.2
  → 9.4 ms (−15%), p50 −27%; whole turn −19%. Tails unchanged.
- **Siege** (300 ferals that can't reach the sealed player): monster time mean
  36.7 → 22.2 ms (−39%).
- Quiet town (walled-in player, wandering monsters), town: no difference
  beyond the run-to-run spread.

The game is the same: `[monmove_e]` plays every scene off, on and verified
and compares every turn and the random numbers; Verify caches finds nothing.

## 1. Where monster time goes (profiles)

`perf record -g` (frame pointers), the user's mods that exist in the repo
(`magiclysm, xedra_evolved, mindovermatter, no_npc_food, personal_portal_storms,
package_bionic_professions, bombastic_perks, perk_melee_system, MMA,
Tamable_Wildlife, translate_dialogue`; `stk_eoc` is not in the repo), and
**`CATA_TEST_NO_TEST_DATA=1`**, so the test-data mod is not loaded, as in the
game. (It matters: the test-data mod defines a field that blocks monsters, and
with it loaded the town scene spends half its monster time on failed route
searches that the real game doesn't make.) Shares are of samples under
`monmove` (do_turn.cpp), inclusive.

| scene | monster time is mostly |
|---|---|
| fight (`bench_turns` fight_turn: 8 zombies around the avatar, 60 more; a far door toggles every turn) | the reachability flood 78% (one per turn); hits on the player 8% |
| burning town + 200 monsters (city_turn) | the flood 73%; `parrot_at_danger` 33% of it is the flood it triggers |
| quiet town, avatar in the open, 300 monsters close in (perf_monster_turns quiet) | `Character::has_flag` on the player 27%: per-wound pain immunity 18%, invisibility checks from `sees()` 10%, the martial arts buff walk 12.6% (string compares per effect); `parrot_at_danger` 12% |
| town, avatar hidden, 300 monsters wander (town) | `parrot_at_danger` 27% (one `one_in( 20 )` per creature: the behaviour); routes 7%; `sees` 4% |
| quiet_town_turn bench (150 monsters, walled-in avatar) | spread: parrot 16%, plan 13%, sees 9%, routes 7% |

Why the flood runs every turn in the fight and the burning town: any change to
terrain that matters for movement or see-through-ness (a door opened anywhere,
a wall burnt down) invalidates the reachability zones, and the next monster
that plans floods the whole bubble again, sky levels included (about 190,000
tiles). The bench toggles a far door every turn on purpose; in play, doors,
bashing, fire and map shifts do it.

## 2. Candidates, and whether their answers can be kept across turns

| candidate | kept? | why |
|---|---|---|
| **Reachability zones and creature lists** (the flood's result) | no | The lists' order is the order the flood meets creatures, and that depends on where the first monster to ask stands; after an invalidation the original floods again from wherever that monster is now. Three consumers depend on the order (REACHABILITY_ORDER.md). An old result, or one flood from a remembered origin, gives a different order. Deferring the flood until someone needs a non-trivial answer would keep the origin, but every scene with two hostile factions needs it on the first ask. |
| **The flood's tile test** (per tile: see-through without fields, or passable; and the two vertical tests) | **yes: `CATA_REACHABILITY_ROWS`** | A function of map data with known writers; kept per row, each row redone when something under it changes (section 3). The flood then runs a word at a time, same visits in the same order. |
| **Failed route searches** | **yes: `CATA_ROUTE_FAIL_MEMO`** | When nothing the search reads changed, a later search from inside the explored area can only explore a part of it (section 4). |
| Successful routes | no (already kept) | `monster::move` keeps its path and only searches again when the destination moved or the monster left the path: the inputs did change. Searches that repeat with the same start and destination took 24 ms in 200 turns of the town scene. |
| `plan()` target scans, faction and ally lists | no | They read the creature lists (above), positions that change every turn, anger and morale, and draw random numbers on ties; nothing repeats. |
| `sees()` between creatures that did not move | no | Also reads light (the light map is rebuilt every turn and fires flicker), the transparency cache, both creatures' effects and flags, and the target's visibility (worn items, effects). The map already keeps line-of-sight answers within a turn (`skew_vision_cache`). What is repeated is the player's own flag lookups inside it, handled by the flag-source tables. |
| The player's flags (`has_flag( INVISIBLE )`, `PAIN_IMMUNE` ...) as a per-turn cache | no; the data part **yes: `CATA_CHAR_FLAG_SOURCES`** | A full answer depends on traits, bionics (both already cached upstream), effects (including their intensity), body part HP and encumbrance (conditional flags), and martial arts buffs; monster attacks and the EOCs they trigger (mods) change those mid-turn. Which flags a body part type or a buff can grant at all only depends on loaded data, and for nearly every flag the answer is "none": the two walks are skipped. |
| Pain summed over wounds | stateless: **`CATA_WOUND_PAIN_HOIST`** | Every wound asked the character `has_flag( PAIN_IMMUNE ) or narcosis`; the answer is the same for all wounds of one call. |
| Special attack readiness | no | Cooldowns already gate the attacks; the checks inside them read positions and draw random numbers. |
| `parrot_at_danger` | no | Its cost is the `one_in( 20 )` per candidate; the rolls stay. |
| Wandering destinations | no | Set from sounds heard this turn. |

## 3. Reachability rows (`CATA_REACHABILITY_ROWS`)

Files: `src/flood_fill_rows.h` (the traversal), `src/creature_tracker.cpp`
(`reach_rows_cache`, used from `flood_fill_zone`).

**The traversal.** `ff::flood_fill_visit_10_connected_rows` is
`ff::flood_fill_visit_10_connected` step for step: the same span stacks, the
same spans pushed in the same order with the same clamping (`ff::add_span`),
the same choice of level when a stack runs dry, and the visitor called on the
same tiles in the same order (leftward runs right to left, rightward runs left
to right). Each run of tiles is found with word operations on a row of bits
(`pass & ~visited`) instead of one predicate call per tile. Two exact
shortcuts:

- where the original steps one tile at a time without pushing anything (past
  tiles that fail the test, then past tiles already visited) until it reaches a
  tile it can visit or the end of the span, it jumps there;
- it calls the visitor only on occupied tiles; the reachability visitor returns
  at once everywhere else.

`tests/flood_fill_rows_test.cpp` runs both on random multi-level grids (sky,
ground with walls and rooms, rock below, random vertical passages; 12 seeds,
each a grid with every tile occupied, so the whole visit order is compared,
and a sparse one, 3 start points on each: 72 floods) and on an all-open map
from its corners and edges: every visited tile, in order, must be the same.

**What is kept.** Per level and row y: `horizontal` (the test at direction 0:
`transparent_cache_wo_fields` or `map::passable`), `up` and `down` (the
vertical tests). Every row is filled by asking `fast_flood_predicate` (the
batch D predicate, itself checked against the original lambda) for each tile,
so a row holds exactly what the flood would ask.

**What a row reads, and how a change is noticed.** At the start of every flood
`reach_rows_cache::refresh()` compares each level with what its rows were
built from:

| input | read by | noticed by | rows dropped |
|---|---|---|---|
| `transparent_cache_wo_fields` | horizontal, up, down | a copy of the level's bitset, compared word by word | the rows of every changed tile |
| terrain and furniture | horizontal (passable), up, down (the tile above's terrain) | each submap's pointer and terrain stamp: `submap::set_ter`, `set_furn`, `set_all_ter`, `set_all_furn`, reverting and (now) `rotate` and `mirror` renew it; a new submap has a new stamp | the submap's 12 rows on its level, and the down rows of the level below |
| vehicle parts (passable reads `veh_at`, which reads the level's vehicle cache) | horizontal | the rows holding a vehicle tile now or at the last flood (doors open and close without a tile changing) | those rows, every flood |
| fields | horizontal, but only when some loaded field type is impassable at some intensity (`map::passable` then depends on fields; Xedra Evolved has two) | the submaps holding fields now or at the last flood (`submap::field_count`) | those submaps' rows, every flood |
| the map and its position | everything | map pointer, `get_abs_sub()` | all |

Rows are filled lazily (a level the flood never reaches, such as solid rock
below, is never filled). The switch's setter drops everything
(`set_reachability_rows`, "flushed").

**Why exact.** A kept row equals what the predicate would answer now: every
input of the predicate is in the table above, and every write to it either
changes the compared copy or stamp, or is in a row dropped every flood. The
traversal is the original algorithm on the same answers.

**Verify caches.** Every flood with rows also (1) compares every kept row with
a fresh fill (`reachability rows / horizontal|up|down`), and (2) runs the
original span fill, recording the occupied tiles it meets, and compares that
order with the row flood's (`reachability rows / order`). Random numbers are
not involved.

## 4. Failed-route memo (`CATA_ROUTE_FAIL_MEMO`)

Files: `src/route_fail_memo.{h,cpp}`, hooks in `map::route`
(`src/pathfinding.cpp`), `monster_route` (`src/monmove.cpp`).

**What is kept.** Per monster (keyed by address, checked through a weak
pointer, so a new monster at the same address never matches), for its last
complete failed search: the target and radius, the search box, the tiles the
A* search expanded, and what the search read (below).

**When a search is skipped.** `map::route` still runs its prelude (start equals
target, bounds, target clipping, the straight-line check, the `max_dist`
check). Just before its A* part it asks `route_fail_memo::before_search`; the
search is skipped (empty route, as it would return) only if all of these hold:

- same monster, same target and radius, start and target on one level;
- the new search box lies inside the remembered one;
- the monster now stands on a tile the remembered search expanded;
- the monster's type, size, flight, digging and (when fields matter) its
  immunity to each impassable field type are the same;
- the same map and map position; the level's `geometry_revision` (bumped by
  every terrain and furniture write), the level's `field_revision` when some
  loaded field type can block a monster or be impassable, and two new counters:
  writes of the level's pathfinding cache and of its outside cache;
- the outside cache is built (not waiting for a rebuild);
- no vehicle tile in or next to the box.

**When a failure is remembered.** The search ran its A* part, ended because
its open set ran out (not on `max_length`), never touched another level (no
stairs, ramps, ledge or pit tests), no vehicle near the box, the outside cache
built, and the creature rule below holds.

**Why exact.** For one level and one monster, whether the search may step from
a tile to a neighbour depends only on that pair of tiles: the avoid test's tile
half (`can_move_to`, bashing) reads the tile, the monster and the map; the
cost's sign reads the tile, the settings and, for doors, the tile stepped from
(inside or outside); a tile closed as impassable is impassable from anywhere;
nothing reads the search order or the start. So a complete failed search
expanded every tile reachable from its start within its box, and the target was
not among them. A later search from one of those tiles, in a box inside the old
one, over the same graph, can only reach a subset: it fails too. (Its costs may
differ; only reachability matters, and the old search was not cut short by
`max_length`.) The straight-line check still runs first, as before.

**Monsters that avoid crowds** (`PATH_AVOID_DANGER`, `PRIORITIZE_TARGETS`:
dogs, ferals) also avoid tiles with a creature on them near themselves, which
moves with them. `get_path_avoid()` is now `path_avoid_tile || path_avoid_creature`
(same code, split in two), and a traced search records which tiles were
avoided only for a creature. The old search explored the graph without those
tiles; adding them back can't lead anywhere new if every neighbour of each, in
the box, was expanded, blocked for this monster, or itself avoided for a
creature, and none of them is a ledge or pit. Only then is the failure kept.
The later search avoids its own crowd: fewer tiles, still a subset.

**Left out:** `SUNDEATH` (sunlight), one-dimensional and `AQUATIC` monsters
(they ask whether they themselves stand on a vehicle), NPCs and the player.

**Verify caches.** When the memo would skip, the search runs anyway; a route
found is reported (`monster failed-route memo / route found`). Breaking the
terrain check on purpose makes the bunker test report 35 of these and fail.

**What it is worth.** Without the test-data mod, failed searches are rare in
the bench scenes (town 0.02 ms per turn, quiet 0.09, burning town 0.5 of 7 ms
of monster time), so the memo shows nothing there. It is for sieges: monsters
that keep trying to reach a player they can't (a sealed shelter, a roof, across
water); see the numbers.

## 5. Character flag sources and pain (`CATA_CHAR_FLAG_SOURCES`, `CATA_WOUND_PAIN_HOIST`)

Files: `src/char_flag_sources.h`, `src/bodypart.cpp`, `src/martialarts.cpp`,
`src/character.cpp` (`Character::has_flag`), `src/wound.cpp`,
`src/character_health.cpp` (`Character::get_pain`).

**Flag sources.** `Character::has_flag` is traits, bionics, effects, body
parts, martial arts buffs, in that order. The body part walk can only answer
yes for a flag some body part type lists (flags or conditional flags); the buff
walk (which looks every effect up as a buff by name) only for a flag some buff
lists. Two sets of flag ids are built from the factories and rebuilt whenever
their version changes (load, finalize, reset). A flag in neither set skips the
walk: the walk would have returned false. Verify caches computes the full
original answer too and compares (`character flag sources / has_flag`).

**Pain.** `Character::get_pain` asked every wound for its pain, and every wound
asked the character `has_flag( PAIN_IMMUNE ) || has_effect( narcosis )`. With
the switch on, the character is asked once (only when it has a wound); wounds
of an immune character add 0, as before. `wound::get_pain_not_immune()` holds
the arithmetic `get_pain` always used (it now calls it), so both paths give
the same numbers. Verify caches sums the per-wound answers too and compares
(`wound pain hoist / pain`).

## 6. Tests

`[monmove_e]` (`tests/monmove_e_test.cpp`, `tests/flood_fill_rows_test.cpp`):

- Scenes played from the same seed with all four off (twice: the scene must
  replay), all on, and all on with Verify caches. After every turn a digest of
  every monster in list order (position, HP, destination, attack target,
  wander target, anger, morale, wander urge, moves, and which monsters share a
  reachable zone), the avatar (position, HP, pain) and the creature count must
  match; at the end the next eight random numbers. Verify caches must report
  nothing (open findings warn), and must have checked something.
  - fight: monsters close in on the avatar; a door, a wall, a fire and an
    impassable field change under them;
  - bunker: ferals that know where the avatar is, sealed in a wall nothing
    can bash; the failed-route memo must be used (hits > 0); a save and reload,
    then a door opens;
  - fleeing: monsters with no morale;
  - two levels: a building with stairs, monsters on the roof, a hole made in
    the roof;
  - a small burning town (fire changes terrain every turn);
  - a parked car among the monsters.
- `monmove_e_rows_follow_map_edits`: edits that leave the transparency cache as
  it was (a wall to closed curtains, furniture on them, a hole in the roof
  above, an impassable field), each followed by a flood with Verify caches.
  With the submap stamp check switched off it fails on 6 edits; with the field
  check off, on the 2 field edits.
- `flood_fill_rows_*`: the traversal against the original (section 3).
- `monmove_e_switches_registered`: the four switches are in the registry,
  marked experimental, runtime, and off by default.
- `[random_actions]`: the "all fast paths on" run now turns the experimental
  switches on (`fast_path_value` gives 1 for an experimental entry), so the
  random-actions scene (vehicles driven and damaged, crafting, fires, save and
  reload, monsters and an NPC) also runs with batch E on, and with Verify.
- Not covered by a game test: SUNDEATH and digging monsters, mods' own
  impassable fields placed by monsters mid-fight (the field rule is covered by
  the rows test and Verify).

**Results.** `[monmove_e]`: 10 test cases pass, three runs in a row
(6,272-6,498 assertions; the count moves with the replay retries). With the
four switches on in the random-actions test's fast run, and the whole set the
task asked for, on this branch (one run, 12 minutes):

```
./tests/cata_test "[eoc_fastpath],[perf_equivalence],[flat_fields],[determinism],[load_equivalence],[scent],[npc_craft_cache],[lookup],[fire],[names],[zones],[light],[vision],[weight],[perf_switches],[nutrient_memo],[load_cache],[stats],[cache_verify],[random_actions],[monmove_e]"
```

All 308 test cases pass (502,896 assertions). The run ends with exit code 1
because other tests log errors; the same ones as the base commit
(93347141) running the same set without `[monmove_e]`: the EOC near-overmap
and item-weight verify reports, the transparency open finding, "evac_center
placed more than once", a basecamp placed twice. None comes from batch E.
`eoc_fastpaths_whole_run_matches_original` failed once in an earlier full run
on this branch (its own check that the original path replays failed) and
passed alone on both builds and in the final run: order-dependent, not batch E
(it runs before any batch E test, with batch E off).

- **Replays.** Some scenes don't replay with everything off: about one run in
  three of the fight scene differs from the previous one from its first turn,
  with batch E off on both sides (layout-dependent, like the open finding in
  SWITCHES.md). The harness therefore needs two agreeing runs off first (up to
  four tries) and checks a differing run on against a fresh run off before
  counting it.
- **Fixed on the way:** an early version of the scenes left the avatar's
  `killer` pointing at a monster that was gone (`clear_avatar()` keeps it); a
  later test whose fire killed the avatar (`perf_draw_caches_burning_block`,
  pulled in by `[light]`) then crashed. The scenes now clear it, and the map.

## 7. Numbers

All on a 4-thread Xeon cloud VM (noisy; the user's Mac will differ),
`RELEASE=1`, frame pointers, no profiler, the user's mods, `CATA_TEST_NO_TEST_DATA=1`.

**Whole turns** (`bench_turns`, interleaved processes, all four switches off
then on, alternating which side goes first; mean of the reps' values, [range
over reps]):

| scene (reps × turns) | stat | off | on | change |
|---|---|---:|---:|---:|
| fight (4 × 120) | p50 | 7.98 [7.62–8.38] | 2.49 [2.39–2.60] | −69% |
| | p95 | 9.93 [9.07–11.28] | 4.34 [4.01–4.64] | −56% |
| | p99 | 11.17 [10.02–13.18] | 5.19 [4.59–6.16] | −54% |
| | max | 11.41 [10.12–13.27] | 5.53 [4.92–6.52] | −52% |
| burning town + 200 monsters (4 × 120) | p50 | 27.20 [26.15–28.08] | 21.63 [21.27–21.81] | −20% |
| | p95 | 32.16 [29.81–36.17] | 25.71 [23.95–28.59] | −20% |
| | p99 | 35.24 [33.70–37.19] | 28.63 [26.04–31.85] | −19% |
| | max | 38.12 [34.34–44.10] | 32.25 [27.25–35.39] | −15% |
| quiet town, 150 monsters (6 × 200) | p50 | 1.82 [1.58–2.03] | 1.68 [1.50–2.22] | inside spread |
| | p95 | 4.13 [3.79–4.65] | 3.77 [3.55–3.91] | inside spread |
| | p99 | 5.41 [4.49–6.34] | 4.80 [4.51–5.09] | inside spread |
| | max | 8.12 [5.38–12.66] | 5.60 [4.99–6.36] | inside spread |

(A first 4-rep quiet-town run gave p50 −5% and p95 +7%, both at the edge of
the spread; the 6-rep run above shows no difference either way. Nothing in
batch E runs there: no flood, no attacks on the player.)

**Monster time** (`perf_monster_turns_ab`, one process, sides alternating;
"mon" is time inside `monmove`, "turn" the whole turn; all ms per turn):

| scene | cache(s) | reps × turns | side | mean | p50 | p95 | p99 | max | rep means |
|---|---|---|---|---:|---:|---:|---:|---:|---|
| quiet, 300 monsters attacking the player | all four | 5 × 150 | mon off | 11.16 | 9.12 | 24.50 | 32.10 | 41.34 | 10.03–11.61 |
| | | | mon on | 9.44 | 6.67 | 24.76 | 31.49 | 39.61 | 9.13–9.76 |
| | | | turn off | 13.70 | 12.14 | 26.56 | 35.12 | 44.30 | 12.62–14.12 |
| | | | turn on | 11.15 | 8.40 | 26.50 | 33.46 | 41.70 | 10.76–11.54 |
| same | flag sources alone | 3 × 150 | mon off / on | 10.92 / 10.09 | 8.85 / 7.25 | 25.04 / 26.21 | 31.47 / 32.41 | 42.54 / 40.12 | 9.48–11.82 / 9.64–10.44 |
| same | pain hoist alone | 3 × 150 | mon off / on | 11.09 / 10.26 | 9.04 / 7.32 | 24.47 / 25.02 | 32.66 / 31.30 | 41.10 / 39.24 | 9.81–11.96 / 10.12–10.48 |
| siege, 300 ferals, sealed player | all four (the memo: 846 hits in one rep) | 4 × 40 | mon off | 36.73 | 8.08 | 249.5 | 278.0 | 284.5 | 36.07–37.15 |
| | | | mon on | 22.20 | 6.74 | 215.2 | 283.7 | 287.4 | 21.73–22.77 |
| town, 300 wandering | all four | 4 × 40 | mon off / on | 9.43 / 9.22 | 8.18 / 8.24 | 17.12 / 17.06 | 22.22 / 21.42 | 22.91 / 23.36 | 8.99–10.23 / 8.85–9.77 |
| burning, 154 monsters | rows alone | 4 × 40 | mon off / on | 7.05 / 6.81 | 6.32 / 6.21 | 11.13 / 11.15 | 17.05 / 13.45 | 17.24 / 13.73 | 6.56–7.65 / 6.55–7.22 |

- Counted as gains (outside the spread): the fight and burning-town whole
  turns; all four on the attack scene (mean and rep means don't overlap; the
  gain is at p50, tails unchanged); the siege.
- Not counted: flag sources or pain alone (each −7 to −8% mean, −18% p50, rep
  means overlap); town; the burning scene of `perf_monster_turns`, where the
  flood rarely runs (MONSTER_TURNS.md §8).
- The siege's p95-max are the turns where every feral searches at once; the
  memo can't skip the first search of each.
- **Before the field refinement**, rows were refilled for every submap holding
  any field when a field type can be impassable (Xedra Evolved has two), and
  the burning scene was slightly slower with rows on (monster mean 8.34 → 8.87,
  inside the spread). Rows are now refilled only for submaps holding a field of
  an impassable type.

**Where the fight's time goes now** (all four on, `perf record` at 8 kHz over
300 turns): 2.56 ms per turn in `do_turn`, 1.77 ms of it in `monmove`. The
flood is 21% of monster time, about 0.37 ms per turn (it was about 78% of
6.8 ms, 5.3 ms, before), and half of what's left of it is span bookkeeping.
Monster time is now mostly hits on the player (`melee_actor::call` 29%) and
the effect-on-condition events they send (`eoc_events::notify` 19%: the mods
react to damage), then `plan()` 28% (the flood included).

## 8. Measuring on the Mac (macOS arm64, clang, 10 cores)

```sh
# build (from the repo root; CCACHE=0 if ccache isn't installed)
git fetch origin claude/perf-monmove-e && git checkout claude/perf-monmove-e
CXXFLAGS="-fno-omit-frame-pointer" make -j10 RELEASE=1 TILES=0 SOUND=0 LOCALIZE=0 \
    BACKTRACE=1 CCACHE=1 ASTYLE=0 LINTJSON=0 TESTS=1 RUNTESTS=0
MODS=magiclysm,xedra_evolved,mindovermatter,no_npc_food,personal_portal_storms,package_bionic_professions,bombastic_perks,perk_melee_system,MMA,Tamable_Wildlife,translate_dialogue

# 1. equivalence first (with the test-data mod, as the suite runs; and with the mods)
./tests/cata_test "[monmove_e]"
./tests/cata_test --mods=$MODS "[monmove_e]"
./tests/cata_test "[random_actions],[perf_switches]"

# 2. whole turns, interleaved, batch E off then on, 3 reps (more is better)
for rep in 1 2 3; do
  for on in 0 1; do
    CATA_TEST_NO_TEST_DATA=1 CATA_REACHABILITY_ROWS=$on CATA_ROUTE_FAIL_MEMO=$on \
    CATA_CHAR_FLAG_SOURCES=$on CATA_WOUND_PAIN_HOIST=$on \
    CATA_BENCH_ONLY=fight_turn,city_turn,quiet_town_turn CATA_BENCH_TURNS=120 \
      ./tests/cata_test --mods=$MODS "bench_turns" | grep BENCH | sed "s/^/on=$on rep=$rep /"
  done
done

# 3. monster time only, one cache or all, interleaved in one process
#    (rows, route_fail, flag_sources, pain_hoist, batch_e)
CATA_TEST_NO_TEST_DATA=1 CATA_PERF_MT_AB_PATH=batch_e CATA_PERF_MT_SCENES=burning,quiet,town \
CATA_PERF_MT_COUNTS=150,300 CATA_PERF_MT_TURNS=60 CATA_PERF_MT_REPS=4 \
  ./tests/cata_test --mods=$MODS "perf_monster_turns_ab"
# siege (failed-route memo): add CATA_PERF_MT_MEMO_COUNTS=1 to see hits per side
CATA_TEST_NO_TEST_DATA=1 CATA_PERF_MT_AB_PATH=route_fail CATA_PERF_MT_SCENES=siege \
CATA_PERF_MT_COUNTS=150 CATA_PERF_MT_TURNS=60 CATA_PERF_MT_REPS=4 CATA_PERF_MT_MEMO_COUNTS=1 \
  ./tests/cata_test --mods=$MODS "perf_monster_turns_ab"
```

Use `CATA_TEST_NO_TEST_DATA=1` for timing (the game doesn't load the
test-data mod; with it, monsters spend their time differently). Run nothing
else that uses the test user directory at the same time (two `cata_test`
processes share its save files).

In the game: Debug menu → Info → Performance switches: turn "Verify caches
(all)" on, then the four "(experimental)" entries; play; `debug.log` lists any
mismatch with a backtrace (search for `cache_verify:`). For a before/after on
your own save, `tools/perf/attach-profile.sh` with the switches off, then on.

## 9. Turning it on

Each default is one constant:

| switch | constant |
|---|---|
| `CATA_REACHABILITY_ROWS` | `reachability_rows_default` in `src/flood_fill_rows.h` |
| `CATA_ROUTE_FAIL_MEMO` | `route_fail_memo::default_enabled` in `src/route_fail_memo.h` |
| `CATA_CHAR_FLAG_SOURCES` | `char_flag_sources::default_enabled` in `src/char_flag_sources.h` |
| `CATA_WOUND_PAIN_HOIST` | `wound_pain_hoist::default_enabled` in `src/char_flag_sources.h` |

Flip it to `true` (and the expectation in `monmove_e_switches_registered`). The
environment variable overrides it either way (`=1` on, `=0` off), and the
registry reads the constant as the entry's default, so the menu and the
`perf_switches` tests follow.

## 10. Risks and what's left

- The row cache trusts that every terrain or furniture write goes through a
  submap setter that renews the stamp. `submap::rotate` and `mirror` did not in
  every branch; they now renew it at the start (more renewals only mean more
  rebuilding, for the flat-fields facts too). A direct write to the submap
  arrays elsewhere would be missed; Verify caches would report the row.
- The memo trusts `geometry_revision` (bumped by `ter_set` / `furn_set`) for
  terrain on the search's level, and `field_revision` for fields when they
  matter. Map loads and shifts are caught by the map position and by the
  pathfinding cache being rebuilt.
- The flood itself still runs once per invalidation; what's left of it is the
  span bookkeeping. Keeping its result across an invalidation is not exact
  (section 2).
- Not done: a per-turn cache of the player's whole flag answers, `sees()`
  between creatures that did not move (needs a light-map revision), the
  lazy flood.
