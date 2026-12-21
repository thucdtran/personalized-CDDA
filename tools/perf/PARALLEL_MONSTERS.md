# Can monster turns run in parallel with the same game? (personal fork)

Question: can monster turns use more cores and still give **exactly** the same
game (same state, same random numbers drawn in the same order)?

**Short answer.**
- **An exact parallel version can't come close to the goal.** Even if every
  monster turn ran perfectly in parallel, the rest of the turn stays serial.
  - The ceiling is about 2.2× on 10 cores, or 1.8× on 4, for the whole wait.
  - The realistic exact designs get **2–8%**, at high risk.
- **The two biggest monster costs are serial by nature.**
  - The zombie danger call is almost entirely random draws, and they must stay
    in order.
  - The movement check is cheap work repeated in a bad order.
- **Better route: two exact serial changes**, together worth about 10–15% of
  the wait (§5). Neither needs threads.

Measured on a 4-thread Xeon VM, `RELEASE=1`, curses, branch head 5c9ee35 (fast
dice on). Benchmark: `eoc_wait_8h_wall`, seed 1, 8 mods.
- 8 h of waiting took 37.1 s here: 1.29 ms per turn mean, 1.15 ms p50.
  The Mac takes about 25 s.
- Profile: `perf record -F 999 --call-graph fp`, 36,862 samples under
  `game::do_turn`. Shares below are inclusive, of `do_turn`.

## 1. Where a waiting turn goes now

| part | share of turn | ms per turn | s per 8 h |
|---|---:|---:|---:|
| monster turns (`monmove`) | 60.8% | 0.78 | 22.5 |
| — `monster::move` | 44.3% | 0.57 | 16.4 |
| — — danger call `parrot_at_danger` | 11.3% | 0.145 | 4.2 |
| — — "any free neighbour?" loop (`monmove.cpp:1402`) | 11.1% | 0.143 | 4.1 |
| — — `push_to` / `move_to` / `stumble` / `attack_at` | 8.8% | 0.11 | 3.3 |
| — `map::creature_in_field` | 3.7% | 0.05 | 1.4 |
| — `monster::plan` | 3.3% | 0.04 | 1.2 |
| — `monster::process_turn` | 1.9% | 0.02 | 0.7 |
| — reachability flood | 1.0% | 0.01 | 0.4 |
| avatar `update_body` + `process_turn` | 12.5% | 0.16 | 4.6 |
| `map::process_fields` | 7.2% | 0.09 | 2.7 |
| `game::mon_info_update` | 3.3% | 0.04 | 1.2 |

Random draws (`rng` and `rng_get_engine`, all callers) are 6–8% of the turn.

**Inside the danger call** (11.3%):
- 5.6%: the `one_in( 20 )` draws themselves;
- 1.7%: `is_present`;
- 1.4%: `as_monster` / `is_dead`;
- 1.3%: the loop itself;
- 0.01%: `sees`. The predicate almost never runs, and when it does, zombies
  don't hate zombies.

So the cost is **about 150 random draws per monster per turn**, not checks.

**Inside the "any free neighbour?" loop** (11.1%):
- `can_reach_to` 5.6%, `will_move_to` 3.5%, `creature_at` 2.1%.
- `points_in_radius( pos, 1, 1 )` walks z − 1 first. The 9 points below a
  ground-level monster each fail `can_reach_to` (floor checks) before any
  point on the monster's own level is tried.

## 2. What a monster's turn reads and writes

Per monster, in this order (`monmove()` in src/do_turn.cpp):

| step | reads | writes | random draws |
|---|---|---|---|
| impassable-tile rescue | map, own position | position, may die | no |
| `process_turn` | own effects, map | own effects, hp, moves, sounds | yes |
| `creature_in_field` | fields at own tile | own effects and hp, **fields** | yes |
| `plan` | player, NPCs, reachable creatures (positions, factions, anger), sight | own anger, morale, destination, wander target | yes (`one_in` tie-breaks, `x_in_y` aggro, swarm `rng`) |
| `move`: behaviour tree, special attacks | depends on attack; danger call reads reachable creatures | sounds, moves, anything an attack does (other creatures, player, items, fields, EOCs in mods) | yes (danger call: one per reachable creature) |
| `move`: free-neighbour loop, choice of step | 26 neighbouring tiles, creatures there, path | path, `wandf` | yes (`x_in_y` when choosing among steps) |
| `move`: attack, open door, bash, push, step | target tile, creatures | **other creatures** (hp, position when pushed), **terrain** (doors, bashing), **fields** (blood), sounds, tracker | yes |
| `process_triggers`, `creature_in_field` again | | own state, fields | yes |

The loop repeats `plan` + `move` while the monster has moves left, so one
monster can take several steps in a turn.

**What one monster sees of another.** Monsters are handled one at a time, in
list order. Monster *i* sees, from monsters before it:
- positions: who stands where, so free neighbours and push targets;
- blood and other fields;
- bashed or opened terrain;
- anger, and pushes and attacks on it;
- the random stream advanced by every earlier draw.

**`const` doesn't mean thread-safe here.** Several `const` queries write hidden
caches:
- `map::sees` fills a shared line-of-sight cache (`skew_vision_caches`). Its
  key ignores which creature looks and which is seen, so whoever fills an entry
  first decides the answer for the other direction too. Worker threads filling
  it would change answers, not just timing.
- `level_reached`, the pathfinding cache and the scene caches are rebuilt
  lazily from `const` calls.
- `creature_tracker::find_reachable` drops stale entries while it iterates,
  and runs the flood when it's dirty.

## 3. Where the random draws are, and why they block threads

- All world draws come from one engine (`cata_minstd_rand0`). Each value
  depends on how many draws came before it, from any monster.
- How many draws a monster makes depends on what it decides:
  - the danger call stops at the first creature that counts as danger;
  - the step choice draws only while candidates remain;
  - attacks draw for hit, damage and effects.

  So monster *i*'s starting position in the stream isn't known until every
  earlier monster has finished.
- A precompute on a worker can't draw. It can only compute facts that don't
  depend on random values, and the serial pass then draws exactly as before.
- **The danger call can't be precomputed usefully.** Its cost *is* the draws.
  Knowing the predicate for every pair would be about 22,000 `sees`-level
  checks per turn, far more work than the draws.

## 4. Designs considered

Ceiling first. With all 22.5 s of monster time perfectly parallel and nothing
else changed, Amdahl's law gives:

| cores | 8 h wait here | on the Mac (25 s) |
|---|---:|---:|
| 1 | 37.1 s | 25 s |
| 4 | 20.2 s (1.8×) | 13.6 s |
| 10 | 16.8 s (2.2×) | 11.3 s |

No exact design gets near this. The ones that could exist:

### A. Parallel read-only precompute, then serial apply in the original order

- **How.** At the start of `monmove`, workers compute, for each monster at its
  current tile, facts that use no random numbers:
  - the free-neighbour answer;
  - `can_move_to` for the 26 neighbours;
  - candidate-step terrain flags.

  The serial loop uses a precomputed fact only if nothing it depends on
  changed since the snapshot. Otherwise it computes the fact again.
- **Validation needs per-tile change stamps** for terrain, furniture, fields,
  vehicles and occupancy. Today only coarse dirty flags exist. Every
  `ter_set`, `furn_set`, field add, remove or intensity change, vehicle move
  and creature move would have to bump a stamp. Missing one write path would
  silently desync the game; a Verify mode would catch it in tests, not in play.
- **Only covers each monster's first step.** After that it has moved, and its
  own effects may have changed (from `process_turn` and `creature_in_field`,
  which run before `move`). `will_move_to` reads the monster's own flags, size
  and field immunities.
- **Covers:** the free-neighbour loop (11.1%) and part of the step choice
  (~1.6%). `sees` in `plan` (3%) is out: the shared cache can't be filled from
  workers (§2). `creature_in_field` is out: it writes fields and draws.
- **Gain:** 4 threads × ~12% × ¾ ≈ 9% of the turn, minus a fork/join per turn
  (estimated 10–30 µs, 1–2% of a 1.3 ms turn) and the stamp checks.
  **About 5–7%.** After the serial fix in §5.1, the same work is mostly gone
  and **about 2%** is left to split.
- **Risk: high** (every map write path must bump stamps). **Size:** large,
  touching map, field, vehicle and tracker code.

### B. Speculative parallel turns, validated and replayed

- **How.** Run each monster's `plan` + `move` on a worker against a snapshot,
  recording what it read (tiles, creatures, random values used), what it would
  write and how many draws it made. Commit in list order. Keep the result if
  its reads are unchanged and its random draws start where the serial stream
  actually is; otherwise run it again serially.
- **Problems:**
  - The random stream position depends on every earlier monster's draw count.
    Speculating it needs a guessed starting offset. The danger call's count is
    nearly predictable (number of reachable non-hallucination creatures), but
    attacks, the step choice and `plan`'s tie-breaks are not.
  - `move` reaches into melee, sounds, messages, item drops, effects and,
    with mods, EOCs. All of that would need to write into a buffer instead of
    the world, and every global and lazy cache it touches must be made
    thread-safe. That is an engine rewrite, not a feature.
- **Gain:** up to the ceiling above, less validation and replays. In a dense
  town many monsters touch each other's tiles and replays would be common.
- **Risk: very high. Size: very large.** Not recommended.

### C. Run other parts of the turn alongside monsters

- The avatar's body update (12.5%) and field processing (7.2%) both draw
  random numbers and interact with monsters (fields, attacks on the avatar).
- Overlapping them reorders the stream, so it isn't exact. Not pursued.

## 5. Exact serial wins found on the way (recommended instead)

These don't use threads and change nothing about the game.

1. **Same-level neighbours first in the free-neighbour loop**
   (`monmove.cpp:1402`).
   - The loop only asks "is there *any* free neighbour?", and every test in it
     is a pure query. So the order can't change the answer.
   - Trying the 8 same-level points before the 18 above and below skips most
     of the failing floor checks.
   - Expected: most of `can_reach_to`'s 5.6%, with part of the rest. About
     **5–8% of the turn** (2–3 s of the 8 h wait here, 1.5–2 s on the Mac).
   - Small change, low risk. Needs a kill switch, a `SWITCHES.md` row, and a
     same-game test over the wait scene.
2. **Tighter loop in the danger call.**
   - Fetch the engine once per scan and roll `one_in( 20 )` inline with the
     fast dice formula.
   - Make the presence check per creature cheaper (`is_present`, with its
     virtual `as_monster` and `is_dead` calls, 3.1% together). For example,
     use a scan that knows its entries are monsters.
   - Same draws, same order. Expected: 11.3% → about 6%, so **about 5% of the
     turn**.
   - Going further: the engine can jump ahead exactly (x·16807^k mod 2^31 − 1),
     so the draws for one scan could be computed several at a time with SIMD.
     That adds little once the loop is tight, because the walk over creatures
     (`is_present`) stays.

Together: about **10–15% of the wait** (37 → about 32 s here; 25 → about 22 s
on the Mac).

## 5a. Built: both serial changes (default on)

Both are now monster fast paths, on by default:
`CATA_NO_FAST_MONSTER=same_level_first` / `danger_roll_run` (or `all`) turns
them off, and `CATA_NO_FAST_MONSTER_TURNS=1` turns off every path. Both appear
in the debug menu and in [SWITCHES.md](SWITCHES.md).

- **Own level first** (`any_free_neighbour`, src/monmove.cpp). One gap: for
  `SUNDEATH` monsters the check reads weather conditions from JSON, and if a
  mod wrote a random roll into one, the order would change which rolls
  happen. No loaded data does this.
- **One roll run** (`one_in_run`, src/rng.h). It fetches the world engine once
  per danger scan and rolls with the fast dice formula. It falls back to
  `one_in()` while draws are recorded or traced, while a background load
  watches draws, or with `CATA_NO_FAST_RNG`.

**Equivalence** (8 mods, seed 1, fresh user dir):
- `monster_same_level_first_free_neighbour_matches`: every monster in the
  burning city and two quiet towns, plus probes on stairs, ramps and roofs.
  Both orders give the same answer.
- `one_in_run_matches_one_in`: 7 chances × 4 seeds × 3,000 rolls, with
  other draws in between, fast dice on and off. Same rolls, same engine
  state at the end.
- `monster_serial_paths_same_game`: 60 turns of three scenes, paths off
  twice and then on. Every monster's state after every turn, and the next 8
  random numbers, match.
- `[load_equivalence],[random_actions],[rng],[determinism]` pass with the
  paths on and with them off: 37,581 assertions in 34 cases each.
- **Sensitivity**, by breaking the code on purpose:
  - rolling one in 19: the same-game test fails on every turn of every scene
    (183 assertions);
  - never checking the levels above and below: the free-neighbour test fails
    (37 assertions).
- Found on the way, in the test only: the healed avatar kept a pointer to the
  monster that last brought it to 0 hp. With the 8 mods that monster could be
  freed before the next drop to 0 hp, which then crashed. The scenes now
  clear it each turn.
- Not from this change: with the 8 mods, `npc_ai_fast_same_game`
  (tree-chopping followers) fails its own replay check. It fails the same way
  with every monster fast path off.

**Speed.** On this VM, wall time for the 8 h wait varies 28.8–44.0 s between
identical runs, so 7 alternating runs could not show a 10% effect, and there
are no hardware counters. CPU-time samples from `perf record`, 999 Hz, one
run each:

| part | paths off | paths on | change |
|---|---:|---:|---:|
| whole turn (`do_turn`) | 33,644 | 30,530 | −9.3% |
| monster turns | 20,321 | 17,188 | −15% |
| danger call | 3,768 | 1,923 | −49% |
| free-neighbour test | 4,508 | 3,022 | −33% |

The two pieces lost 3,331 samples and the whole turn lost 3,114: the saving
is where it was expected, and nothing else moved. On the Mac that would be
about 25 → 22.7 s for the 8 h wait, if its split is similar.

## 6. Recommendation

- Don't build a parallel monster turn. The best exact parallel design (A)
  saves less than the serial fix in §5.1 alone, with much higher risk. The
  only design that could approach 2× (B) is an engine rewrite.
- Do the two serial changes in §5, each behind a default-OFF switch, with a
  same-game test on the wait scene (state digest and random stream, on vs off).
- **The 2–5 s goal for an 8 h wait isn't reachable exactly.** Monster time
  alone is 60% of the turn, and its biggest items are draws that must happen
  in order. Getting there would need a rules decision, which isn't for this
  session to make. One option already in PERF_WAIT.md: one danger roll per
  zombie instead of one per creature it can reach.
