# Reachability zones: does the order matter, and what can be made faster (personal fork)

`creature_tracker::flood_fill_zone` answers "which creatures can reach which"
for monster planning. After any change that invalidates it (terrain or
furniture whose movement cost changes, a floor appearing or disappearing,
"transparent without fields" changing, two monsters in different zones
swapping places), the first creature that asks floods its connected area. The
flood lists every creature it meets, in the order it meets them, grouped by
faction. In a burning city a wall burns down nearly every turn, so this runs
about once per turn. In the user's save it cost about 12.6 ms per turn under a
profiler.

**Short answer.**
- The order matters: three of the four consumers draw random numbers or break
  ties while walking the lists. I checked this by playing the same scene from
  the same seed with only the order changed; the game diverged on the first
  turn.
- An exact speed-up is built: the same flood, with a cheaper tile test that
  gives the same values. It takes one rebuild from 8.5 to 5.1 ms, and the
  game, the lists and the random numbers are identical.
- A labelling approach (connected components) can't reproduce the order
  without running the flood itself, so it would gain nothing while exact.
- Going further needs a behaviour change: a different but deterministic order.
  The cheapest one already exists as an option, and with it a rebuild takes
  3.5 ms. That is the owner's decision.

All numbers are from a 4-thread Xeon VM at 2.3 GHz with `RELEASE=1`, **no
profiler attached**. The profiled figures from the user's save are about 1.6×
these.

## 1. Who reads the flood's results, and whether the order matters

The flood's output has three parts:
- each creature's `reachable_zone` number;
- `creatures_by_zone_and_faction_`: zone → faction → `std::vector` of
  creatures, in visit order;
- the faction maps are `std::unordered_map`s, so their iteration order is set
  by the order the factions were first inserted, which is also visit order.

Everything reads them through `find_reachable` (`src/creature_tracker.h`):

```cpp
flood_fill_zone( origin );
const auto map_iter = creatures_by_zone_and_faction_.find( origin.get_reachable_zone() );
...
for( auto& [faction, creatures] : map_iter->second ) {
    if( !faction_fn( faction ) ) { continue; }
    for( std::size_t i = 0; i < creatures.size(); ) {
        if( Creature *other = creatures[i].get(); is_present( other ) ) {
            if( creature_fn( other ) ) { return other; }   // first match wins
            ++i;
        } else {
            swap( creatures[i], creatures.back() );         // dead or gone: swap-remove
            creatures.pop_back();
        }
    }
}
```

The walk itself depends on order twice. It returns the **first** match. It
also edits the list: a creature that has gone is swapped with the last entry,
so after the first query the list order also depends on which queries came
before. Zone **numbers** are only ever compared for equality (the lookup
above, and `swap_positions`); no consumer uses their values.

| consumer | what it does with the list | depends on order? | what changes in play |
|---|---|---|---|
| `monster::plan`, hostile targets (`src/monmove.cpp` ~685) | rates every reachable hostile monster | **yes**: ties draw random numbers, and capped sums depend on order | which of several equally rated targets is attacked; how many `one_in` draws happen, which shifts every later random roll; anger and morale |
| `monster::plan`, group morale and swarming (`src/monmove.cpp` ~763) | walks allies | **yes** | which ally a swarm follows; the random wander step when it's crowded |
| `mattack::parrot_at_danger` (`src/monattack.cpp` 3429) | `find_reachable` with `one_in( 20 )` per candidate | **yes**: first match, one draw per creature tried | which creature a parroting monster mimics, how many draws |
| berserk check when moving (`src/avatar_action.cpp` 223) | "is there a visible hostile I'd move away from?" | **no** for the result (a pure any/all), though `sees()` is called a different number of times | nothing observable |

The quotes behind the "yes" rows:

```cpp
// monmove.cpp, hostile targets: reservoir sampling among ties, and state that
// depends on how many targets were seen so far
float rating = rate_target( mon, mon_plan.dist, mon_plan.smart_planning );
if( rating == mon_plan.dist ) {
    ++valid_targets;
    if( one_in( valid_targets ) ) {          // random draw per tie
        mon_plan.target = &mon;
    }
}
if( rating < mon_plan.dist ) { mon_plan.target = &mon; mon_plan.dist = rating; valid_targets = 1; }
if( rating <= 5 ) {
    if( anger <= 30 ) { anger += mon_plan.angers_hostile_near; }   // capped: order decides who adds
    ...
```

```cpp
// monmove.cpp, swarming
if( rating < 5 ) { // Too crowded here
    wander_pos = pos_abs();
    while( wander_pos == pos_abs() ) {
        wander_pos += point( rng( -3, 3 ), rng( -3, 3 ) );   // random draws
    }
    ...
} else if( rating < FLT_MAX && rating > mon_plan.dist && wandf <= 0 ) {
    mon_plan.target = &mon;   // strict >: the first of equally far allies wins
```

```cpp
// monattack.cpp, parrot_at_danger
Creature *other = get_creature_tracker().find_reachable( *parrot, [parrot, &here]( Creature * creature ) {
    if( !creature->is_hallucination() && one_in( 20 ) ) {   // one draw per creature tried
        ...
```

**Measured, not just read.** `reachability_fast_equivalence_test` plays a
scene twice from the same seed. I ran it once with only the order changed,
using the existing open-sky shortcut, which gives exactly the same members in
a different order. The burning city (78 monsters) diverged in monster state
on **turn 1**, and the random numbers drawn after 15 turns were different. The
quiet scene happened not to diverge within 15 turns.

## 2. The exact path

### Where the time goes

`./tests/cata_test perf_reachability_breakdown`, burning city, 143 monsters:

| | ms |
|---|---|
| all monsters ask once after an invalidation (1 flood: everything outdoors connects through the sky) | 8.40 |
| one flood alone (171,140 tiles visited; tile tests: 496k horizontal, 154k up, 42k down) | 8.18 |
| the same flood with the tile test read from precomputed bitmaps (the walk alone) | 1.72 |
| walking the finished lists for every monster again (20,592 entries) | 0.10 |

So about 6.5 of the 8.2 ms is the tile test. Each test goes through
`map::maptile_at`, `map::passable`, `map::is_transparent_wo_fields` and
`ter_t` flag lookups. Remembering each test's answer for the duration of the
flood gains almost nothing (8.08 → 7.44 ms), because repeat tests were already
cheap. The cost is the first evaluation of each tile.

### Why labelling can't reproduce the order cheaply

The visit order comes from the scanline fill (`ff::flood_fill_visit_10_connected`).
It keeps a stack of spans per level, always drains the current level's stack
before switching, then takes the highest non-empty level, and pushes spans in
a fixed sequence (back the way it came, onward, up, down, around corners).
Where a creature lands in its list is its position in that walk. It is not a
function of distance, tile index or any label a union-find would produce. The
walk is decided by the passability of every tile it touches, so working out
the order means doing the walk. A label-based zone can reproduce membership
and zone numbers exactly, but it would still have to run the flood to order
the lists, so nothing is saved. The walk itself (1.7 ms) is the exact floor
with today's data layout.

### What was built: the same flood with a cheaper tile test

`fast_flood_predicate` in `src/creature_tracker.cpp` is on by default. Kill
switch: `CATA_NO_FAST_REACHABILITY=1`, or `reachability_fast_predicate =
false` in tests. The flood runs as before, with the same visit order and the
same visitor, so the lists are produced in exactly the same way. Only the tile
test is computed differently:

- each 12×12 submap's pointer is fetched once per flood, through the same
  public `map::maptile_at` as before;
- terrain and furniture ids are read from the submap. What the test needs of
  their types comes from small tables indexed by id, built from the same
  `ter_t` and `furn_t` fields: null terrain, `movecost != 0`, `NO_FLOOR` or
  `GOES_DOWN`, and furniture `movecost >= 0`;
- "transparent without fields" is read from the level cache's bitset, which is
  exactly what `map::is_transparent_wo_fields` returns;
- `map::passable` is still called, as before, for tiles that aren't
  transparent;
- the original's quirk is kept: its downward check reads the upper tile's
  terrain twice (`down_ter = up.get_ter_t()`).

It is used only when every tile the fill can ask about is inbounds, which is
always the case for the reality bubble; anywhere else the original calls run.
Nothing changes the map during a flood, so the per-flood memos (submap
pointers, level caches) are exact.

### Equivalence (`tests/reachability_fast_equivalence_test.cpp`, regular tests)

- **`reachability_fast_predicate_same_lists`** covers two scenes: a burning
  city (6×6 houses, 120 monsters on two levels), and a quiet scene with 150
  monsters, six roofed buildings, doors that open and close, a ladder to a
  roof and a window. Each scene plays 12 real game turns. After every turn,
  every creature's list is built from scratch with the original test and with
  the fast one, in query order as monster planning does it. The test compares
  each list entry by entry (faction grouping included) and each zone number.
- **`reachability_fast_predicate_same_game`** plays each scene for 15 turns
  from the same seed: a warm-up run, two runs with the original test, and one
  with the fast test. After every turn it hashes, for each monster, position,
  hp, attack target position, wander target, anger and morale. It also
  compares the next 8 random numbers at the end. The two original runs must
  match first, which proves the scene can be replayed and the comparison means
  something. The fast run must then match them.
- **Sensitivity:** with the order-changing sky shortcut turned on for the
  compared run, the game test fails at turn 1 in the burning city (§1).
- The existing `flood_fill_zone_*` tests (doors, windows, stairs, open air,
  hallucinations, NPCs) run on the fast path by default and pass. The
  `[creature]`, `[monster]`, `[npc]` and `[perf_equivalence]` suites pass:
  358 cases, 113,537 assertions.

## 3. The smallest behaviour change that would unlock more

Exact is about 5 ms per rebuild in these scenes: the walk (1.7 ms) plus the
remaining tile tests. Getting under that means not visiting every reachable
tile, which changes the order:

- **Smallest step: switch on the existing open-sky shortcut**
  (`REACHABILITY_SKY_SHORTCUT`, a debug option, off by default). Sky levels
  that are entirely open air get handled in one step. Every creature gets
  exactly the same set of candidates, so who can reach whom doesn't change;
  only the order they're considered in does. With the fast tile test, a
  rebuild takes 3.5 ms instead of 5.1 ms in the burning city, and 3.0 ms
  instead of 4.8 ms in the quiet scene (table below). Further gains are
  available on that path: its "is this level open sky" scan still calls
  `maptile_at` per tile and could use the same tables.
- **What it looks like in play:**
  - a monster with two or more equally rated reachable targets may pick a
    different one;
  - a swarming monster may follow a different equally distant ally;
  - a parroting monster may mimic a different creature;
  - the number of random draws differs, so from then on the game takes a
    different (equally valid) path from the same seed.

  Nothing becomes reachable that wasn't, or the other way round. Same-seed
  runs stay deterministic, because the new order is fixed too, but old
  recordings won't replay identically.
- **A larger step** would be a canonical order, such as sorting each list by
  creature id or position. With that, any algorithm would do: labelling over
  flat passability bitmaps, or incremental relabelling around changed tiles.
  It changes the same things as the shortcut. The gain would mostly come from
  not re-testing tiles that didn't change. But today's invalidation doesn't say
  where the change happened, and a vehicle moving changes `passable()` without
  any notice, so this needs change tracking first. Not measured.

## 4. Numbers

No profiler attached. Hidden tests: `./tests/cata_test perf_reachability_turns`
(real `game::do_turn()`, 30 turns, 150 monsters) and `perf_reachability_breakdown`.

**Flood time per turn, real turns** (`do_turn`; "invalidated every turn" means
one invalidation per turn, as when a wall burns down each turn):

| scene | original | exact fast test | fast test + sky shortcut (changes order) |
|---|---|---|---|
| burning city, 10×10 houses, invalidated every turn (1.0 floods/turn) | **8.52** | **5.15** | 3.52 |
| quiet, 6 closed buildings, invalidated every turn (3.5–4.2 floods/turn) | 7.72 | 4.76 | 2.96 |
| burning city as it happened to play (0.03 floods/turn: nothing structural burned in 30 turns) | 0.28 | 0.17 | n/a |
| quiet as it happened to play (0.1 floods/turn) | 0.27 | 0.17 | n/a |

**Consumers.** Walking the finished lists for all 143 monsters costs 0.10 ms.
Everything else the consumers do (`rate_target` and so on) is monster
planning's own cost and doesn't change.

**The earlier estimate.** The earlier estimate was "about −12 ms profiled per
burning-city turn", which assumed the whole flood could go. Corrected:

- In the user's save the flood costs about 12.6 ms profiled, about 7.9 ms
  real, at roughly one rebuild per turn.
- The exact change removes about 40% of it: about −3.4 ms real, or about
  −5 ms profiled, per burning turn.
- The sky shortcut on top brings it to about −58%: about −4.6 ms real, or
  about −7.5 ms profiled.
- Removing the flood entirely is not possible while it must produce a visit
  order. Even with a canonical order, a rebuild still has to test the tiles
  that changed.

## 5. Decision needed

- **Nothing for the exact change.** It is on by default and can be switched off
  with `CATA_NO_FAST_REACHABILITY=1`.
- **Whether creature order within a zone may change.** If yes, the immediate
  step is to turn on `REACHABILITY_SKY_SHORTCUT` (about 1.6 ms more per
  rebuild here), then decide whether to adopt a canonical order and build
  incremental zones on top of it.
