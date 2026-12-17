# Monster turns with many monsters (personal fork)

What a busy turn spends on monsters (planning, sight, pathfinding), what was
made faster without changing the game, and what's left.

**Short answer.**
- In a burning city, pathfinding was about two thirds of monster time. Most of
  it was one callback, the monster's "should I avoid this tile?" test, asked
  again and again about the same tiles within one search. Remembering its
  answer for the length of one search cuts monster time per turn by about
  40–55% in that scene. The game is identical, random numbers included.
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

Main (f9ebf895) against this branch, the same scenes, alternating binaries,
20 turns per run, mean of 3 runs:

**Burning city**

| monsters | ms/turn before | after | monster ms/turn before | after | change |
|---|---|---|---|---|---|
| 47 | 39.5 | 29.5 | 4.79 | 2.01 | −58% |
| 92 | 41.9 | 32.3 | 6.49 | 3.74 | −42% |
| 121 | 43.2 | 34.9 | 10.29 | 5.83 | −43% |
| 187 | 45.3 | 41.0 | 12.50 | 7.42 | −41% |

Whole turns in the burning city are mostly fields and vary by several ms
from run to run, so the monster column is the reliable one. Fitted k for
monster time: 0.73 before, 0.98 after. The cut is largest at low counts, so
the exponent rises; the absolute time is lower at every count.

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
