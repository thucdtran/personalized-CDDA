# NPC AI churn (personal fork)

Hotspot #1 in [UPSTREAM_HOTSPOTS.md](UPSTREAM_HOTSPOTS.md): NPCs catching up on
load, sleeping followers, followers fighting (upstream #77406, #78989, #67505,
#85342, #88869, #85552). What the bench scenes show, where the time goes, what
was made faster without changing the game, and what would need a behaviour
change.

**Short answer.**
- **Fighting followers** are the expensive case. About 78% of a fight turn was
  NPC pathfinding (`npc::update_path` → `map::route`), and most of that was one
  callback, the NPC's "should I avoid this tile?" test, asked up to 8 times per
  tile in one search. Remembering its answer for the length of one search
  makes a fight turn **34–48% faster** (median 7.1 → 4.3 ms over 300 turns,
  15.3 → 8.0 ms over 1000), and p95/p99 about **halve**. The game is
  identical, random numbers included. Kill switch `CATA_NO_NPC_ROUTE_MEMO=1`.
- **Catch-up on load** isn't a stall in this fork. 6 followers on a
  tree-chopping job, back after 12 hours, spend their pile of missed moves in
  the first turn: 120 trees felled in about 40 ms. Zone-job pruning recomputed
  the follower's light test (blindness, limb scores, own light) for every zone
  tile. Working that out once per pruning cuts the pile turn by about 17%
  (max 47.2 → 39.2 ms). Kill switch `CATA_NO_DARK_PRUNE_HOIST=1`.
- **Sleeping followers** are cheap: 0.17 ms per turn median, 2 ms p95. Nothing
  to fix here.
- `regen_ai_cache` (upstream's suspect in #77406) is 3–6% here. Running it less
  often would change the RNG stream (§6).

All numbers are from a 4-vCPU VM, `RELEASE=1 TILES=0`, gcc, frame pointers,
**no profiler attached**. Every comparison is interleaved A/B (fast, off, fast,
off, ...) with the kill switch as the only difference.

## 1. Scenes

`tests/perf_bench_test.cpp`, `bench_turns` (hidden). The BENCH| format is the
same as the other scenes: median, plus `.p50/.p95/.p99/.max/.spikes`.

```bash
CATA_BENCH_ONLY=npc_fight_turn,npc_catchup_load,npc_sleep_turn \
  ./tests/cata_test --rng-seed 1 bench_turns
```

| id | what | sanity lines |
|---|---|---|
| `npc_fight_turn` (existed) | 6 armed followers (crowbar, knife, sledge) and 40 zombies closing in; HP and stamina reset every turn; at least 300 turns timed (`CATA_BENCH_TURNS` raises it) | `npc_fight_zombies_left` 28, `npc_fight_npcs_left` 5 |
| `npc_catchup_load` (new) | 6 followers told to chop trees (a CHOP_TREES zone of 120 trees, axes carried) work 5 turns, leave the bubble (`game::unload_npcs`), 12 hours pass, and `game::load_npcs()` brings them back. `npc::on_load` runs `update_body` over the gap and gives NPCs on an activity the missed moves (2.88M each). Needs are topped up after the load (a crew back from a meal), then 20 turns are timed. The main value is load + 20 turns. The tail covers the load and each turn; `.max` is the pile turn. | `npc_catchup_onload` (load alone), `npc_catchup_trees` 119–120 of 120 |
| `npc_sleep_turn` (new) | 6 tired followers (sleepiness 350–450, allowed to sleep), 3 beds, a pillow and a blanket, a 5k mixed stockpile in sight; the avatar asleep. 600 turns (10 minutes). | `npc_sleep_asleep` 6 of 6 |

Notes on the catch-up scene:
- With 2 days or more away (`on_load` caps the gap at 2 days), the followers
  load exhausted and thirsty: they drop the job, fall asleep at once, and no
  pile is spent. That's realistic, but there's nothing to time, so the scene
  uses 12 hours and tops their needs up after the load.
- The chop job breaks distance ties between trees in `unordered_set` order,
  which depends on what ran earlier in the process. `npc_catchup_trees` is 120
  when `npc_fight_turn` runs first in the same process and 119 when the scene
  runs alone. Both values are the same with every fast path on or off.
- The scene uses `game::unload_npcs()`, which is private. `perf_bench_compat.h`
  reaches it the same way it reaches `game::gamemode`.

## 2. Where the time goes (before)

`perf record -g --call-graph fp`, shares of all samples in the timed part.

**Fight (1000 turns).** `npc::move` 52% of the process, almost all of it
`npc::execute_action` → `npc::update_path` → `map::route` (47%):
- `npc::path_avoids` 31%. Inside it: `creature_tracker::creature_at` 12%,
  `map::is_open_air` 8%, `sees_dangerous_field` (field lookup) 4%.
- `map::route` self 9%, heap push/pop 3–4%.
- `regen_ai_cache` 3% (`assess_danger` 3%). Monster turns 3.4%. Pain and
  wound code (`Character::get_pain`) 2.4%.

Why the avoid test dominates: `map::route()` tests `avoid( p )` for every
neighbour of every node it expands, **before** it looks at the closed set. So
one search asks about the same tile up to 8 times. Targets in a melee move every
turn, so each NPC re-routes each move. When a target is boxed in by zombies,
the search fails after expanding the whole box around the start and target
(16 tiles of padding).

**Catch-up (the pile turn and the load).**
- `npc::move` 47% → the chop activity 35%. Of that,
  `multi_activity_actor::prune_dark_locations` 13%: `fine_detail_vision_mod`
  per zone tile, which is `is_blind()` → `get_limb_score` (11%) each time.
- `npc::on_load` 22% (`update_body` 12.5%, `shop_restock` 7.5%).
- `regen_ai_cache` 6%.

**Sleep.** 0.17–0.4 ms per turn. Nothing stands out; NPCs asleep skip
`npc::move`.

## 3. What changed

All of it is behind switches in `src/npc_ai_perf.h`, set from environment
variables at startup and registered in `src/perf_switches.cpp` (debug menu,
[SWITCHES.md](SWITCHES.md)). Tests flip them at runtime.

| switch | read | remembered state lives | flipping mid-game |
|---|---|---|---|
| `CATA_NO_NPC_ROUTE_MEMO=1` | `npc_ai_perf::memo_avoid`, set at startup, read on every NPC route call | one route call (or one `route_trip` loop over goals); nothing across turns | safe at once (`now`) |
| `CATA_NO_DARK_PRUNE_HOIST=1` | `npc_ai_perf::dark_prune_hoist`, set at startup, read on every location pruning | one pruning call | safe at once (`now`) |

Neither keeps anything across calls, so there is nothing to flush and no
"nothing found" answer to go stale when the area changes.

### 3.1 One avoid answer per tile per NPC search (`CATA_NO_NPC_ROUTE_MEMO=1`)

`memoized_avoid()` (src/pathfinding.cpp) wraps an avoid callback. It
remembers each tile's answer in a bubble-sized table stamped with a generation
number, so nothing is cleared between searches. This is the monster version
from [MONSTER_TURNS.md](MONSTER_TURNS.md) §3.1, generalised. Used for:
- `npc::update_path` (all NPC walking, following, fleeing and attacking routes);
- `npc::route_trip` (one memo for its loop over goals: nothing changes between
  those searches);
- `map::route( who, target )` when `who` is an NPC (activities, fetches, trade).

**Why exact.** Nothing changes while `route()` runs: it's a `const` map
function on one thread. `npc::path_avoids()` only reads state that doesn't
change during a search: the creature tracker, the map's terrain, furniture,
fields and vehicles, the NPC's ally rules, and the avatar's position. Its door
tests run with `check_only = true`, which never sets terrain or makes sound.
`doors::can_unlock_door`, `Character::is_immune_field` and
`craft_reservation::bashing_would_break_reservation` are read-only. It draws
no random numbers. So the second and later answers for a tile equal the first.
The search itself (order of expansion, ties, costs) is untouched.
Two wrappers alive at once take different generations: a stamp matches only an
answer its own wrapper wrote.

### 3.2 Zone-job light test worked out once per pruning (`CATA_NO_DARK_PRUNE_HOIST=1`)

`multi_activity_actor::prune_dark_locations` asked
`fine_detail_vision_mod( p )` for every candidate tile. The function first
checks blindness (`is_blind()`, which walks limb scores), the boomered and
darkness effects, the PER_SLIME_OK trait and the character's own light
(`active_light()`, an inventory visit), none of which depend on `p`.
`Character::fine_detail_vision_mod_for_tiles()` runs those steps once and
returns a function that does only the per-tile part (ambient light at `p`). The
expressions and their order are the same, so the floats are the same.
It applies to every zone job (chop, farm, butcher, construction, ...), for NPCs
and the avatar. **Why exact:** nothing in the pruning loop changes the
character; the loop only erases set elements. None of the hoisted calls draw
random numbers.

### 3.3 NPC vision memo for one danger check (`CATA_NO_NPC_VISION_MEMO=1`)

Profile of a real save (refugee center hall, 30 NPCs in the bubble, avatar
reading; macOS arm64): `npc::assess_danger` was 56% of `game::do_turn`, and
`Character::get_vision_threshold`, reached through `sees` ->
`Creature::sees` -> `sight_range` three times per creature, was 31% of the
turn on its own (limb score night_vis, the NIGHT_VISION flag, worn GNV items).
`monster::attitude_to` was another 28% of `assess_danger`, mostly building the
NPC's functioning-mutation list twice per monster.

`npc::assess_danger` now opens an `npc_vision_memo::scope` on the NPC
(`src/npc_vision_memo.h`). While it is alive:

- `get_vision_threshold( light )` keeps the clamped `range` (everything but
  `dimming_from_light`), computed by the same lambda in the same order, so the
  float is the same bits;
- `sight_range( light )` keeps its answers keyed on the exact bits of the light
  asked about and of the ambient light at the NPC's tile (it reads both);
- `monster::attitude` reads a kept list of the NPC's functioning mutations that
  have `ignored_by` or `anger_relations`, in the original order; it skipped
  every other mutation already, so the answer is the same.

**Why exact:** inside `assess_danger` nothing changes the NPC's perception,
vision modes, worn items, mutations, enchantments, body part hp, `sight_max` or
position. The one thing it can add is the `npc_fire_bad` effect when fire is
near; the memo is dropped right after (`scope::invalidate()`). Nothing in the
memo draws random numbers. With Verify caches each hit is recomputed and
compared ("NPC vision memo").

Tests: `[npc_vision]` (tests/npc_vision_memo_test.cpp) compares the answers
with and without a scope for NPCs with night vision traits, a GNV head rig,
damaged eyes and relation mutations, by day, dusk and night, and plays a hall
scene with monsters coming in and raiders outside, by day, dusk and night, with
the memo off, on, flipped through the registry mid-run and with Verify caches:
every turn's digest (NPC positions, hp, moves, attitudes, danger, combat memory,
targets; monster positions, hp, attitudes; next random number) must match.

Bench `perf_npc_refugee_hall` (tests/perf_scenarios_test.cpp: 30 idle NPCs in a
walled hall, 40 zombies outside, avatar waiting; 600 turns per run, 5 reps
interleaved, order swapped each rep; 4-vCPU Linux VM, ms per turn):

| | mean | p50 | p95 | p99 | max |
|---|---:|---:|---:|---:|---:|
| night, memo off | 5.02 | 4.47 | 7.06 | 9.26 | 20.3 |
| night, memo on | 2.54 | 2.66 | 4.46 | 5.28 | 16.1 |
| day, memo off | 2.33 | 2.07 | 3.67 | 4.48 | 26.5 |
| day, memo on | 2.01 | 1.77 | 3.19 | 4.64 | 14.7 |

Per-rep p50: night off 4.41-4.62, on 1.74-2.78; day off 2.01-2.16, on
1.70-1.86 (no overlap).

## 4. Equivalence

`tests/npc_ai_equivalence_test.cpp`, tag `[perf_equivalence]` (regular tests):

- **`npc_route_memo_routes_match`**: mid-fight (40 turns into the fight scene,
  with walls so that some routes go round or fail), every NPC's route to every
  monster, every other NPC and 24 offsets, with and without bashing, plus
  `map::route( npc, adjacent )`, with the memo and without, compared tile by
  tile. Over 100 are non-empty, and some are empty (failed whole searches).
- **`npc_dark_prune_hoist_matches`**: `fine_detail_vision_mod_for_tiles()` against
  `fine_detail_vision_mod()` on every tile within 40, for the avatar, a plain
  follower, one carrying a lit flashlight in a dark room and a blinded one, at
  noon and at 11 pm, and on another z-level. Some answers fall on each side of
  the activity threshold.
- **`npc_ai_fast_same_game`**: the fight, a smaller catch-up (4 followers, 16
  trees in a row, 6 hours away) and the sleep scene, each played from the
  same seed with every fast path on and with every one off. After every turn
  these must match: each NPC's position, hp, moves, stamina, activity, goal,
  path length and end, carried weight and volume, sleepiness, sleep and
  attitude, every monster's position and hp, and the avatar's hp. The next 8
  random numbers at the end must match too. A second all-off run checks that
  the scene replays at all. In the catch-up scene the trees sit in one row, so
  the job's tie-breaking order (§1) can't make two runs differ.

Checked to catch a broken memo: a memo that wrongly avoided every tile with
`x % 7 == 0` failed 902 assertions across both route tests.

## 5. A/B

Interleaved; median over runs, with [min..max] of the per-run values. "Fast" is
the default build; "off" sets that one kill switch. Sanity lines were
identical in every run (`npc_fight_zombies_left` 28 or 27, `npc_fight_npcs_left` 5
or 4, `npc_catchup_trees` 119, `npc_sleep_asleep` 6).

**Route memo, `npc_fight_turn`, 300 turns, 5 runs each (ms per turn):**

| | fast | off | change |
|---|---|---|---|
| median (p50) | 4.32 [4.09..4.73] | 7.14 [6.63..7.29] | **−39%** |
| p95 | 8.24 [7.27..8.35] | 15.36 [14.20..16.59] | **−46%** |
| p99 | 8.77 [7.62..9.10] | 16.36 [14.97..20.34] | **−46%** |
| max | 9.30 [8.25..10.50] | 18.20 [16.03..24.85] | **−49%** |
| turns over 2× median | 1 | 49 | |

**Route memo, `npc_fight_turn`, 1000 turns (`CATA_BENCH_TURNS=1000`), 3 runs each:**

| | fast | off | change |
|---|---|---|---|
| median (p50) | 7.99 [7.24..8.40] | 15.27 [14.95..15.86] | **−48%** |
| p95 | 9.97 [9.92..10.93] | 20.57 [20.17..21.33] | **−52%** |
| p99 | 11.42 [10.68..11.45] | 21.45 [20.78..24.07] | **−47%** |
| max | 14.49 [13.49..14.90] | 22.62 [22.34..28.57] | **−36%** |

The fast and off ranges don't overlap on any line.

**Light-test hoist, `npc_catchup_load`, 5 runs each:**

| | fast | off | change |
|---|---|---|---|
| load + 20 turns (ms) | 64.5 [63.5..77.0] | 72.9 [71.9..77.1] | −11% (ranges touch at the top) |
| pile turn (`.max`) | 39.2 [37.5..45.8] | 47.2 [46.9..50.9] | **−17%**, no overlap |
| load alone (`npc_catchup_onload`) | 13.5 [13.4..15.0] | 13.3 [13.2..14.5] | no change (expected) |
| p50 turn | 0.44 | 0.44 | no change |

**Route memo, `npc_catchup_load` and `npc_sleep_turn`, 5 runs each:** within
run-to-run spread. Catch-up load + 20 turns: 61.0 [60.6..68.4] against 68.3
[61.4..111.0]. Sleep median: 0.166 against 0.173. Sleep p99: 1.97 [1.90..2.39]
against 2.47 [1.90..2.88]. They don't count as gains.

**With the user's mods** (`--mods=magiclysm,mindovermatter,xedra_evolved`),
the fight plays out cheaper (about 3.2 ms per turn either way) and the memo
makes no measurable difference: `npc_fight_turn` median 3.16 [3.11..3.84]
fast against 3.49 [3.12..3.85] off (5 runs each); p95 4.67 against 5.10, also
overlapping. Catch-up and sleep with mods are also within spread. The
equivalence tests pass with those mods too (54,676 assertions).

## 6. Not done: bigger wins that change behaviour

These would change what NPCs do or the RNG stream, so they're left for the
user to decide. Estimates are from the profiles above, with the fast paths on.

1. **Re-route less often in melee.** After the memo, `map::route` is still about
   60% of a fight turn (its own loop, the heap and the open/closed layers).
   NPCs chase moving targets, so `update_path` re-routes on every move. Keeping
   the old path while the target is within 1–2 tiles of its end (or re-routing
   every other move) would change paths, step timing and from that the RNG
   stream. **Estimated gain: 25–35% of a fight turn.**
2. **Bound failing searches.** A target boxed in by zombies makes the search
   expand the whole box (start/target + 16 tiles). Giving up after N expanded
   nodes, or checking first that the target has a free neighbour, would change
   which long detours NPCs take. **Estimate: 10–20% of a fight turn**; it
   depends on how crowded the fight is.
3. **`regen_ai_cache` once per turn, not once per `npc::move()` call.** This is
   upstream's #77406 suspect. `assess_danger` draws `rng( 0, 5 )` for each
   hostile it weighs, and its warnings have cooldowns, so running it fewer
   times shifts the RNG stream. **Estimate: about 9% of a fight turn, 6% of the
   catch-up pile turn.** It grows with the number of `move()` calls per turn,
   which is what a big bandit camp catching up has.
4. **Spread the catch-up pile over several turns.** `on_load` grants up to 2
   days of moves, all spent in the first turn. Spending at most, say, an hour of
   moves per turn bounds the first-turn stall. The total work stays the same,
   and the world sees the job finish later. **Here** the pile turn is 40 ms; in
   a big camp it scales with the work done (about 0.3 ms per felled tree here).

## 7. Tests

- The `[perf_equivalence]` cases above pass (54,658 assertions).
- Full suite (`./tests/cata_test --rng-seed 1`, achievements cleared):
  2406 test cases, 2405 pass. The one failure is `available_reloadables`
  (known, upstream). The run is also marked failed for two errors logged by
  other threads' tests: "Globally unique overmap special placed more than once:
  evac_center" (`overmap_safe_scan_matches_full`) and "Labrador mutt can't move
  to its location" (`reachability_fast_predicate_same_game`). A second full run
  with both kill switches set (`CATA_NO_NPC_ROUTE_MEMO=1
  CATA_NO_DARK_PRUNE_HOIST=1`) gives exactly the same result, so neither comes
  from this change.
- Clang (`clang++-18 -std=c++17 -fsyntax-only -Werror -Wall -Wextra`) is clean
  on every changed file.
