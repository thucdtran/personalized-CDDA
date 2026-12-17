# Monster turns with many monsters (personal fork)

What a busy turn spends on monsters (planning, sight, pathfinding), what was
made faster without changing the game, and what's left.

**Short answer.**
- In a burning city, pathfinding was about two thirds of monster time. Most of
  it was one callback, the monster's "should I avoid this tile?" test, asked
  again and again about the same tiles within one search. Remembering its
  answer for the length of one search cuts monster time per turn by about
  30% in that scene (median of 8 runs against a fair baseline, §5). The game
  is identical, random numbers included.
- In a quiet town, monster time is spread thin. When the player is in the
  open, most of it is monsters fighting the player (Character pain and wound
  code, not monster code). Changes here are small: medians a little faster,
  within noise.
- Kill switch for everything below, and for the earlier monster fast paths:
  `CATA_NO_FAST_MONSTER_TURNS=1`.

All numbers are from a 4-thread Xeon VM with `RELEASE=1`, **no profiler
attached**, measured with `./tests/cata_test "perf_monster_turns"`.

## 1. Scenes

`tests/perf_monster_turns_test.cpp` (hidden, `[.][perf][monsters]`):

| scene | what it is |
|---|---|
| `burning` | `build_burning_city( 10 )` after 30 turns of fire. Zombies, ferals and dogs spawned in streets and houses. About 187 monsters fit. |
| `quiet` | Six closed, roofed buildings with doors. Monsters spawned outside, the avatar standing in the open: they close in and fight. |
| `town` | The same, with the avatar shut in a closed room: monsters don't notice the player and wander. |

The real game loop runs (`game::do_turn`). The avatar stands still and is kept
alive. Reported: mean ms per turn, and mean ms per turn inside `monmove` (from
the `cata_timer` tree). Env: `CATA_PERF_MT_COUNTS`, `CATA_PERF_MT_TURNS`,
`CATA_PERF_MT_SCENES`, and `CATA_PERF_MT_AB=1` to run each scene with the
original and then the fast paths in one process.

## 2. Where the time went (before)

Profiled with `perf record` at 300 requested monsters, 150 turns, counting
only samples under `monmove`.

**Burning city:**

| function (inclusive) | share of monster time |
|---|---|
| `monster::move` | 84% |
| `map::route` | 64% |
| the route's avoid callback (`monster::get_path_avoid`) | 49% |
| `monster::will_move_to` (inside it) | 43% |
| straight-line route check | 8% |

**Quiet town, player in the open:**

| function (inclusive) | share of monster time |
|---|---|
| monsters hitting the player (`melee_actor::call`, `Character::deal_damage`) | 17% |
| `Character::get_pain` → `wound::get_pain` | 14% |
| `gun_actor` (ferals throwing) | 11% |
| `mattack::parrot_at_danger` | 9% |
| `Creature::sees` | 9% |
| `map::route` | 6% |

The pain cost grows with wounds the test player keeps collecting. It is
Character code and outside this study.

**Why the route was slow.** `map::route` (src/pathfinding.cpp) is an A*
search. For every neighbour of every tile it expands, it calls the avoid
callback before it checks whether that neighbour is already closed:

```cpp
if( !target.contains( p ) && avoid( p ) ) {
    layer.closed[index] = true;
    continue;
}
if( layer.closed[index] ) {
    continue;
}
```

So each tile is tested once for every neighbour that expands it, up to 8
times. For a monster the test is `can_move_to` (which includes
`will_move_to`: a walk over the tile's fields, terrain and furniture flags,
water, sunlight and passage size), a bashing check, and a creature lookup
for monsters that avoid crowds. In a burning city every tile has fields, so
each test is costly.

## 3. What changed

All of it sits behind `monster_perf::reference_paths` (src/monster_perf.h).
That flag now starts true when `CATA_NO_FAST_MONSTER_TURNS` is set, and then
the original code runs everywhere.

1. **One avoid answer per tile per search** (`monster_route`,
   src/monmove.cpp). Monster movement's three route calls (`monster::move`,
   `will_reach`, `turns_to_reach`) go through a wrapper around the monster's
   avoid callback. The wrapper remembers each tile's answer in a bubble-sized
   table stamped with a search number, so nothing is cleared between searches.
   - **Why exact:** nothing changes while `route()` runs. It's a `const` map
     function, and the callback only reads the map, the monster and the
     creature tracker; it draws no random numbers and writes nothing. So the
     second and later answers for a tile are the same as the first. The
     search itself (order of expansion, ties, costs) is untouched.
   - **Scope:** NPC and player routes don't use it. Their avoid callbacks (door
     rules, dangerous fields, crafting reservations) weren't audited for
     purity.
2. **`get_path_avoid` no longer copies a map per call.** `!bash_skill().empty()`
   copied the monster type's `std::map` of bash damage on every test;
   `type->bash_skill.empty()` reads the same map.
3. **`will_move_to` walks the tile's fields once instead of twice.** It returns
   at the first field that blocks this monster type, as before (the original
   did the same in a second loop). It builds the list of impassable fields,
   which allocates, only when there is one; the list is used only further
   down.

The earlier monster fast paths (`is_present` record, `anger_cub_threatened`
early return, repeated `sees()` skips; commits 65ae9773, f0f256a4) are
unchanged and now also covered by the env switch.

## 4. Equivalence

`tests/monster_turns_equivalence_test.cpp`, tag `[perf_equivalence]`
(regular tests):

- **`monster_turns_fast_routes_match`**: in a burning city (120 monsters) and
  a quiet town (150), every monster's route to four destinations (the player,
  another monster, two offsets) is computed with and without the memo and
  compared tile by tile. More than 50 of these routes are non-empty in each
  scene.
- **`monster_turns_fast_will_move_to_matches`**: every monster against every
  tile within 6 of it in the burning city, including burning tiles.
- **`monster_turns_fast_will_move_to_matches_with_blocking_fields`**: the
  base game has no fields that block a monster type or are impassable. The
  test-data mod now defines one of each (`fd_test_blocks_zombie`,
  `fd_test_impassable`, in data/mods/TEST_DATA/fields.json). Zombies, dogs,
  ferals and chickens are checked against tiles carrying them, alone,
  together, and with smoke.
- **`monster_turns_fast_same_game`**: burning city (80 monsters), quiet town
  (150, player in the open) and town (150, player hidden). Each plays 15 real
  turns from the same seed four times: a warm-up, two runs on the original
  paths, then one on the fast paths. After every turn it hashes, for every
  monster in list order, position, hp, destination, attack target, wander
  target, anger, morale, wander urge, moves and whether it has a zone, plus
  the player's hp and the creature count. At the end it compares the next 8
  random numbers. The two original runs must match first, which proves the
  scene replays at all.
- **Sensitivity**, checked by breaking the code on purpose:
  - Letting the memo's answers leak from one search into the next fails the
    route test and the same-game test (52 assertions).
  - Making the blocking-field check never match fails the blocking-fields
    test.
- `[field]`, `[fields]`, `[monster]`, `[creature]`, `[npc]`, `[pathfinding]`,
  `[vision]` and `[perf_equivalence]`: 492 cases. One failure,
  `npc_nearby_scans_match_original`, fails the same way on main without
  these changes.
- clang 18 `-fsyntax-only -Werror -Wall -Wextra` is clean on every changed
  file.

## 5. Numbers (no profiler)

**Burning city.** Fair baseline: the same tree (main d53595c2 merged) with
only src/monmove.cpp, src/monster.cpp and src/monster_perf.h reverted to
main. 8 runs per binary, alternating which goes first, 20 turns per run.
Median [min–max]:

| monsters | ms/turn before | after | monster ms/turn before | after | µs per monster before | after |
|---|---|---|---|---|---|---|
| 47 | 36.1 [30.6–40.6] | 35.8 [28.4–42.7] | 4.00 [3.08–4.24] | 2.70 [2.15–4.19] | 85 | 57 |
| 187 | 47.4 [42.2–54.1] | 42.1 [38.3–48.9] | 11.46 [10.0–13.7] | 8.05 [6.7–10.1] | 61 | 43 |

- **Where the whole turn goes.** With `CATA_PERF_MT_PHASES=1`, the split is
  fields ≈ 27–29 ms, monsters 3–11 ms and map caches ≈ 3 ms. Fields are the
  same code on both sides and swing about ±5 ms between runs, so whole-turn
  differences at 47 monsters are noise. Only the monster phase moved.
- **Earlier table corrected.** The first version of this table (commit
  f304d881) compared against an older main (f9ebf895) with 3 runs. It
  overstated the saving: whole turn −10 ms and monster time −58% at 47
  monsters.
- **Scaling.** Per-monster cost falls as the count grows: there's a fixed
  per-turn part, such as the first flood and refreshing the pathfinding cache
  after fields change. Fitted k for monster time between 47 and 187
  monsters: 0.76 before, 0.79 after.

**Top costs left at 187 monsters** (perf profile of the after binary, share
of samples under `monmove`):
1. **Pathfinding, 54%.** The first evaluation of each tile's avoid test is
   30%. The straight-line check is 13%, which includes refreshing the
   pathfinding cache after fields change. A* bookkeeping is the rest.
2. **Monsters standing in fields (fire), 8.5%** (`map::creature_in_field`).
3. **Combat and deaths:** monster deaths with item drops 5.6%, special melee
   attacks 5%, planning 4.8%.

**Quiet town, player in the open** (6 alternating runs, 30 turns, median
monster ms/turn):

| monsters | before | after |
|---|---|---|
| 150 | 2.03 | 1.68 |
| 300 | 5.30 | 4.61 |

Single runs vary by up to ±40% here, so read this as "no slower, probably a
little faster".

**Town, player hidden.** This scene isn't in main's binary, so it is compared
within one binary, original paths against fast paths (`CATA_PERF_MT_AB=1`).
That reference also turns off the earlier monster fast paths. Monster
ms/turn, 2 runs:

| monsters | original | fast |
|---|---|---|
| 50 | 0.70 / 0.87 | 0.51 / 0.70 |
| 300 | 5.94 / 7.97 | 4.56 / 6.17 |

## 6. What's left, and options

- **Wound pain in combat** (`Character::get_pain` → `wound::get_pain`, 14% of
  monster time when monsters are hitting the player). Character code. It
  recomputes pain from every wound on every hit; a cached total would need
  invalidation on wound changes.
- **`parrot_at_danger`** (9–18% of monster time). Now almost all of it is the
  `one_in( 20 )` draw per reachable creature, which is the behaviour.
- **Sight checks.** `Creature::sees` is 5–9%. About half is
  `Character::is_invisible` → `has_flag` for the player, asked again by every
  monster. A per-turn answer would need invalidation hooks on the player's
  traits, effects, bionics and worn items.
- **Route for NPCs and the player.** The same memo would apply if their avoid
  callbacks were shown to be pure. They read door and lock rules, dangerous
  fields and crafting reservations. More generally, checking `closed` before
  `avoid` inside `route()` would be exact for any pure callback.
- **`calc_movecost`** walks up every z-level for the snow check
  (`is_roofed`) before reading the snow depth. Reading the depth first is
  exact, but `get_snow_depth_mm` scans the whole snow map when the tile has
  no entry, so it may be slower on some saves.
- **The reachability flood** is covered in REACHABILITY_ORDER.md.

## 7. Risks

- `monster_route` keeps two static tables the size of the reality bubble
  (1.8 MB). They stay valid across map shifts because every search uses a new
  stamp.
- The memo assumes nothing called from a monster's avoid callback changes
  the map or draws random numbers. The equivalence tests would catch a future
  change that broke this in the covered scenes; mods with exotic fields or
  monsters (SUNDEATH, one-dimensional, digging) aren't covered by a game
  test, only by reading the code.
- Adding two field types to the test-data mod changes nothing outside tests.

## 8. Round 2: pathfinding, spikes, and per-path switches

**Per-path switches.** Each fast path added from here on has its own name.
`CATA_NO_FAST_MONSTER=tile_flags` (comma-separated, or `all`) turns
individual paths off; `CATA_NO_FAST_MONSTER_TURNS=1` still turns everything
off. `perf_monster_turns_ab` compares one path, or all of them
(`CATA_PERF_MT_AB_PATH=`), against the original code. It interleaves runs in
one process, alternating which side goes first, and reports per-turn mean,
p50, p95, p99 and max for the whole turn and for monster time, plus each
rep's mean as the spread. `CATA_PERF_MT_EACH=1` prints every turn with the
reachability flood's count and time.

**`tile_flags`.** `will_move_to` (the avoid test inside every route search)
asked the map about the tile's terrain and furniture flags up to ten times,
and each query did its own bounds check and submap lookup. It now fetches
the tile once and reads every flag from it. `map::has_flag( f, p )` is
"terrain has f or furniture has f", so the answers are the same.
- Equivalence: `monster_turns_tile_flags_will_move_to_matches` crosses 18
  terrains × 6 furnitures, covering every flag `will_move_to` reads, with 10
  monster types that walk, fly, swim, dig or are large. It compares the
  original against all fast paths, and against only `tile_flags` off. Making
  the fast path ignore furniture flags fails it.
- Numbers, interleaved A/B with 4 reps × 20 turns per side at 187 or 300
  monsters, monster ms per turn:

| scene | original mean / p50 / p99 | `tile_flags` mean / p50 / p99 | rep means original | rep means fast |
|---|---|---|---|---|
| burning, 187 | 7.80 / 7.04 / 18.6 | 7.42 / 6.69 / 18.5 | 7.22–8.76 | 6.36–8.57 |
| quiet, 300 | 6.07 / 6.13 / 9.20 | 5.66 / 5.55 / 8.35 | 4.77–6.59 | 4.97–6.13 |
| town, 300 | 4.64 / 4.61 / 6.13 | 4.62 / 4.60 / 6.28 | 4.54–4.73 | 4.52–4.79 |

  About 5% lower in the busy scenes, but inside the run-to-run spread, so it
  doesn't count as a measured gain. It is kept because it is exact, small,
  and removes work the profile shows.

**Where the spikes come from.** In the burning city, monster time per turn
has p50 7 ms but p99 18.6 ms. `CATA_PERF_MT_EACH=1` shows two things:
- The reachability flood didn't run in any timed turn, so it isn't the cause
  here.
- The slow turns are the first turns after the scene starts (9–14 ms
  against 5–8 ms later). Every monster then plans a fresh route to the
  player; later turns reuse their paths.

A profile of only those first turns: route search 42% of monster time,
planning 22%, and refreshing the pathfinding cache (`update_pathfinding_cache`
after the map changed) 15%. So spikes are mass repaths, which is real work.
Exactly, each search can only be made cheaper.

**Option, not done: share the avoid answers between monsters within a
turn.** Monsters of the same type searching the same area evaluate
`will_move_to` on the same tiles again. A per-turn table keyed by monster
type and tile would remove most of the first-evaluation cost (30% of monster
time at 187 monsters). The problem is exactness: the answer depends on
- the tile's fields, which monsters create during the turn (blood, acid);
- terrain and furniture, which bashing changes;
- vehicles, and sunlight for SUNDEATH;
- for some types, the monster's own position.

It would need a map revision counter that every one of those changes bumps.
Field changes don't have one today, and adding it touches field code (owned
by another session). Estimate: up to a third off monster time in spike
turns.

**Flaky test seen on main.** `reachability_fast_predicate_same_lists` failed
1 in 3 runs of `[perf_equivalence]` with all monster fast paths off
(`CATA_NO_FAST_MONSTER_TURNS=1`), and once with them on. It passes alone.
The assertion count of the set varies between runs, so something in it isn't
deterministic. Not caused by this work.

## 9. Round 3: repath spikes, `field_facts`

**What a spike turn costs.** I profiled only the opening turns of the
burning city, when every monster plans a fresh route; 8 runs, 9,999 Hz.
- Inside the route search, the avoid test is 46%; nearly all the rest is the
  straight-line check, and that is the pathfinding-cache refresh.
- Inside the avoid test, `will_move_to`'s walk over the tile's fields is about
  70%: `int_id<field_type>::obj()` 454 samples, `get_intensity_level` 275 and
  `field::begin` 356, out of about 1,130.
- Burning tiles carry fire and smoke, and each field was looked up through
  the generic factory twice: once for `block_mtypes`, once for the
  intensity's move cost.

**`field_facts`** (src/monmove.cpp). A table by field type id says whether
the type can block some monster type (non-empty `block_mtypes`) and whether
any of its intensity levels is impassable (`move_cost < 0`).
- `will_move_to` reads a field's full data only for types the table marks,
  and skips the field loop entirely when no loaded type is marked. The base
  game has none, so in normal play the loop never runs.
- The table is rebuilt whenever the field type factory's version changes.
  The version changes on every load, finalize and reset, so it can't go stale
  across data reloads or mods.
- **Why exact:** a field type that can't block and can't be impassable can't
  make the loop return false or mark the tile impassable, so skipping it
  gives the same answer.
- Switch: `CATA_NO_FAST_MONSTER=field_facts`.
- **Equivalence:** every `will_move_to` comparison (burning city, blocking
  fields, the tile grid) now checks the original against all fast paths and
  against each fast path turned off alone. `monster_turns_field_facts_match_loaded_types`
  checks the cached table against a fresh computation.
  - The test-data mod defines a blocking field and an impassable one, so
    under tests the per-type branch is what runs.
  - Ignoring the "blocks" entry fails the blocking-fields test.
- **Timing setup.** `CATA_TEST_NO_TEST_DATA=1`, a new tests-only switch in
  tests/test_main.cpp, leaves the test-data mod out. The A/B then runs what
  the real game runs, with the loop skipped.

**Numbers.** Interleaved A/B in one process, alternating order, 20 turns per
run, monster ms per turn:

| scene | reps | original mean / p50 / p95 / p99 / max | `field_facts` mean / p50 / p95 / p99 / max | rep means original → fast |
|---|---|---|---|---|
| burning, 121 | 6 | 6.43 / 6.22 / 8.95 / 10.10 / 12.63 | 4.99 / 4.86 / 6.68 / 7.29 / 8.60 | 6.07–6.76 → 4.74–5.24 |
| burning, 187 | 6 | 9.95 / 10.07 / 12.70 / 15.10 / 15.26 | 7.68 / 7.60 / 10.39 / 11.24 / 13.94 | 9.09–11.45 → 7.11–8.32 |
| burning, 187 | 4 | 7.88 / 7.54 / 11.99 / 13.65 / 13.65 | 6.35 / 6.34 / 9.15 / 9.68 / 9.68 | 7.54–8.27 → 6.00–6.73 |
| quiet, 300 | 4 | 6.32 / 6.29 / 8.10 / 9.43 / 9.43 | 6.10 / 6.18 / 7.78 / 8.75 / 8.75 | 6.17–6.48 → 5.81–6.48 |
| town, 300 | 4 | 6.28 / 6.30 / 8.45 / 9.04 / 9.04 | 6.26 / 6.14 / 9.00 / 9.51 / 9.51 | 6.18–6.42 → 5.44–6.64 |

- **Burning city:** −19 to −23% monster time at the mean, and −26 to −29% at
  p99. The rep ranges don't overlap. Whole turn at 187 monsters: mean
  39.5 → 36.7 ms, p99 55.3 → 46.4 ms. The whole-turn spread is larger because
  fields dominate it.
- **Quiet and town:** few fields, so no change beyond noise.
