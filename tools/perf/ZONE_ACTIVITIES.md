# Zone jobs next to a big stockpile

**At a glance.**

| | |
|---|---|
| Equivalence tests (normal, `[zones]`) | `zone_queries_match_legacy`, `zone_sort_activity_matches_legacy` (tests/zone_sort_equivalence_test.cpp); `zone_job_requirement_check_matches_legacy`, `zone_job_construction_check_matches_legacy`, `zone_jobs_match_legacy` (tests/zone_jobs_equivalence_test.cpp) |
| Perf scenes (hidden) | `perf_zone_sort_scaling` (tests/perf_zones_test.cpp), `perf_zone_jobs` (tests/perf_zone_jobs_test.cpp), `perf_autosort` (tests/perf_autosort_test.cpp) |
| Kill switches (env, read by game and tests; `=1` runs the old path) | `CATA_ZONE_LEGACY` (round 1: zone queries, sort scans), `CATA_ZONE_LEGACY_REQ_INVENTORY`, `CATA_ZONE_LEGACY_CONSTRUCT_INVENTORY`, `CATA_ZONE_LEGACY_DEST_CAPACITY`, `CATA_ZONE_LEGACY_SCAN_ZONE_MEMO`, `CATA_ZONE_LEGACY_BATCH_ZONE_PREFILTER`, `CATA_ZONE_LEGACY_BATCH_ORDER` |
| Old vs new in one run | `perf_zone_sort_scaling` honours `CATA_PERF_ZONE_LEGACY=1`; the others honour the switches above |

Zone auto-activities (construction blueprints, farm plots, chop-tree zones,
butchering corpses, and loot sorting) run by the player or by NPC followers,
when the base holds a stockpile of tens of thousands of items. What is slow,
what changed, how it was shown not to change the game, and what is left.

## The test base

`tests/zone_jobs_fixture.*` builds on `tests/zone_base_fixture.*` (the loot
sorting base):

- A 7×7 unsorted pile of N items next to the worker, in a fixed mix of
  clothing, food, tools, spare parts, firewood, containers and junk, plus 20
  category and custom loot zones.
- One kind of work zone, with 20 sites in a row 3 tiles south of the pile.
  Sites in the middle of the row are within reach (`PICKUP_RANGE`) of the pile.
  - *construct, materials missing*: half walls with wood-wall blueprints; no
    wood panels or nails anywhere.
  - *construct, materials in stockpile*: the same, with the panels and nails in
    the pile.
  - *farm*: untilled dirt plots, with the hoe in the pile.
  - *chop trees*: trees, with the axe in the pile.
  - *butcher*: chicken corpses, with the knife in the pile.
- The worker is either the avatar or an NPC follower given the order. Both
  carry a backpack, a hammer and a saw, and have the skill to build.

`perf_zone_jobs` (hidden) runs every job for the avatar and for an NPC at
N = 1k, 5k and 20k for 2000 turns. It reports ms per turn (mean, p95, max),
total ms, units of work finished, ms per finished unit, and the fitted
exponent of total time against N. Timing is plain `steady_clock`, no profiler.

- Avatar: only the activity is timed (walking is a teleport).
- NPC: the whole NPC turn is timed (`process_npc_turn`).

```bash
./tests/cata_test "perf_zone_jobs"
```

```bash
CATA_PERF_JOB_ONLY=0,20000,1 ./tests/cata_test "perf_zone_jobs"
```

The second runs one scene (job 0-4, N, NPC 0/1) and prints every turn.
`CATA_PERF_JOB_TURNS` and `CATA_PERF_JOB_SITES` set turns and sites.

## What was slow

Every multi-activity turn scans its work sites (`multi_zone_activity_actor::
simulate_turn`). At each site it asks whether the job can be done
(`multi_activity_can_do`). If materials or tools are missing, it then asks
whether they are anywhere in the loot zones (`check_requirements` →
`are_requirements_nearby`), and either sends the worker to fetch them or skips
the site.

1. **"Are the materials anywhere?"** (`are_requirements_nearby`). It built an
   inventory of every item in every loot zone tile and checked the
   requirement against it. That is one full walk of the stockpile per
   requirement line, for every site that lacks something. With 20 wall
   blueprints and no nails: 20 × 20k items × 4 lines per scan. Camp workers
   rescan every 10 minutes (`npc::find_job_to_perform`).
2. **"Can I build here?"** (construction `find_base_construction`). For each
   site it built the worker's full crafting inventory around the site
   (`Character::crafting_inventory( site, PICKUP_RANGE )`) and checked the
   construction against it. With sites next to the stockpile, that is most of
   the pile, per site.

The same call (1) also dominated the one-turn spikes of the other jobs when
the tool has to be fetched. The rest of those spikes is fetch planning
(`fetch_required_activity_actor::requirements_map`), see Overlap.

## What changed (each behind its own switch)

| switch | change |
|---|---|
| `CATA_ZONE_LEGACY_REQ_INVENTORY=1` | old path for (1) |
| `CATA_ZONE_LEGACY_CONSTRUCT_INVENTORY=1` | old path for (2) |

The switches are read at start-up by the game and by the tests
(`src/zone_perf.h`; tests can also set them directly). `CATA_ZONE_LEGACY=1`
still restores the earlier loot-sorting changes.

**Why it is exact.** `requirement_data::can_make_with_inventory` reads an
inventory in only these ways:

- a component line counts items of exactly its type (`item_comp::has`);
- a quality line counts providers whose level reaches the line's
  (`quality_requirement::has` → `has_provider_quality`);
- `check_enough_materials` re-counts component types.

An item's quality comes only from its own type's `qualities` /
`charged_qualities`, or from items inside it. So an item where no node (in any
pocket, mods included) has a component type or a type listing a required
quality adds nothing to any count. Leaving it out changes neither the answer
nor the availability marks the check leaves on the requirement
(`relevance_of`, `item_matters` in `activity_item_handling.cpp`).

Requirements with tool lines, or with a component a tool could stand in for,
are not filtered: a tool's charges can come from other items (UPS, linked
power).

**(1)** `are_requirements_nearby` adds only those items. The relevance test
runs before the carry weight/volume test, which also has no side effects.
Inside one scan of sites (`zone_perf::requirement_scan_scope`, opened in
`simulate_turn`), each tile is sorted out once and reused by later sites. The
remembered tiles are dropped after any routing or work step. The scope is not
used for study, disassembly, reading or fetch jobs, whose site checks mark or
move items.

**(2)** Inside a scan, `simulate_turn` has just dropped the worker's cached
crafting inventory before the site check. So the check first builds the
reachable inventory with only the relevant loose map items
(`Character::form_crafting_inventory`, sharing `Character::crafting_inventory`'s
body; `form_from_map` takes an optional item filter). If that cannot build the
construction, the site cannot be built: the full inventory has the same counts
for every line the check looks at. The site is then answered without building
the cache, which stays dropped, as it was. The next reader rebuilds it from the
same unchanged map (in practice `remove_met_requirements` reads with other
parameters straight after). A site that *can* be built goes through the
original code, so the cache and marks are as before.

## Equivalence evidence

`tests/zone_jobs_equivalence_test.cpp` (normal tests, `[zones][activities]`):

- `zone_job_requirement_check_matches_legacy`: 8 requirements (wood wall;
  DIG; AXE; CUT+BUTCHER; nails+HAMMER; nails by charge; panels or nails; a
  tool line) × 4 spot lists (including duplicated tiles) × loot-zone or not ×
  weight-checked activity or not. Each is checked alone and twice inside one
  scan, for the avatar and an NPC, on a pile with providers loose, nested in
  backpacks and scattered among junk. The answer and every availability mark
  are identical, old vs new (384 checks per worker).
- `zone_job_construction_check_matches_legacy`: every one of 30 sites, in and
  out of a scan, materials missing and present, avatar and NPC. Reason,
  can-do, chosen construction and the requirement's marks are identical.
- `zone_jobs_match_legacy`: the five jobs × avatar/NPC, run for 300-4000
  turns on a stocked base (walls built, plots tilled, trees felled). Compared:
  every turn's moves, position, activity, backlog, destination and progress;
  the final terrain, furniture and items on every tile; what the avatar and
  worker carry; messages; and the next random roll. All are identical old vs
  new, and the new path run again on the same seed matches as well.

All three: 242 assertions pass, alone and after the achievement tests in the
same process. The existing `[crafting]`, `[zones]`, `[activities]`,
`[construction]`, `[npc]`, `[camp]`, `[basecamp]` and `[fetch]` tests also pass
(495 cases).

Full suite: 2343 of 2350 cases pass. Excluding my own test (since fixed), these
failures are unrelated:

- `map_helpers_tests`, `reloadables` and `speed_description` failed before
  these changes too.
- `flood_fill_zone_equivalence` (creature vision zones) and
  `npc_craft_cache_equivalence` pass alone; the other branch already has an
  ordering fix for the latter.
- `stats_tracker` reads past-game achievement files left in the test machine's
  config directory.

## Numbers (old paths → new, `perf_zone_jobs`, ms)

| scene, N = 20k | old | new |
|---|---|---|
| construct, materials missing: the scan (one turn), avatar | 261 | 36 |
| the same, NPC | 259 | 39 |
| construct, materials in stockpile: worst turn, avatar | 45.7 | 35.5 |
| construct, materials in stockpile: worst turn, NPC | 46.8 | 34.9 |
| farm: worst turn (hoe fetch), avatar / NPC | 26.3 / 26.9 | 12.4 / 12.3 |
| farm: total over 2000 turns (11 plots), avatar | 53.1 | 28.8 |
| butcher: worst turn (knife fetch), avatar / NPC | 27.1 / 26.1 | 11.9 / 12.4 |
| chop trees: worst turn, avatar / NPC | 0.16 / 2.2 | 0.13 / 1.5 |

With only REQ_INVENTORY new, the missing-materials scan is 69 ms; adding
CONSTRUCT_INVENTORY brings it to 36 ms.

How the missing-materials scan grows with N (fitted exponent k of time
against N):

| path | N = 1k | N = 5k | N = 20k | k |
|---|---|---|---|---|
| old | 17.6 | 67.9 | 261 | 0.90 |
| new | 10.3 | 14.4 | 36.4 | 0.42 |

What is left in it is the per-site crafting inventory walk of the tiles in
reach, and the requirement over the items that do count (every hammer in the
pile counts for HAMMER).

Mean ms per turn is small for every job: work turns (ACT_BUILD, ACT_CHOP_TREE,
...) do no zone work. For NPCs the mean (0.2–0.5 ms) is mostly NPC needs (see
below).

## Overlap with other sessions

- **Fetch planning** (`claude/perf-npc-craft-cache`). After the change, the
  remaining fetch spikes (12–35 ms at 20k) are
  `fetch_required_activity_actor::requirements_map`, which that branch speeds
  up (its tally loop and `fetchable_items_at`). I did not edit
  `requirements_map`. It calls `are_requirements_nearby` and
  `fill_requirement_inventory`, which I changed: `fill_requirement_inventory`
  is refactored with unchanged behaviour (same items, same order), and the
  filtered path is only inside `are_requirements_nearby`. A merge should be
  clean: different hunks of `activity_item_handling.cpp`.
- **NPC needs** (same branch). An NPC worker's per-turn cost next to the pile
  is `npc::find_nearby_food` (≈ 87% of an NPC farming turn at 20k), not zone
  work.
- **Item weight** (`claude/perf-item-weight-cache`). The carry check in
  requirement checks calls `item::weight()` / `volume()`. It now runs only for
  items that count, and is otherwise untouched.
- **Shared crafting code.** `Character::crafting_inventory`'s body moved into
  a static helper (`fill_crafting_inventory`, crafting.cpp), and
  `temp_crafting_inventory::form_from_map` got an optional item filter
  (default none). Both headers changed (`character.h`,
  `temp_crafting_inventory.h`), so expect a full rebuild.

## Left alone

- Fetch planning and NPC needs: see above.
- `fetch_required_activity_actor::fetch_activity` weighs items it might pick
  up (`item::volume`, ~20% of a fetch turn).
- The per-site `route_adjacent` in construction can-do (pathfinding, ~8% of
  the scan).

# Auto-sort ("sort out loot") in a large base

## Scene and measurement

`perf_autosort` (hidden, `tests/perf_autosort_test.cpp`) uses the loot-sorting
base (`tests/zone_base_fixture.*`): a 7×7 unsorted pile of N items next to the
sorter, and Z destination zones of 3×3 tiles. With `fill` set, every
destination tile already holds that many items (an established base). The
sorter is the avatar (walking is a teleport and is not timed) or an NPC
follower ordered to sort (the whole NPC turn is timed). Every run is seeded and
repeatable. The scene reports per-turn p50/p95/p99/max, total ms over 600
turns, items moved, and ms per item moved.

```bash
./tests/cata_test "perf_autosort"
```

```bash
CATA_PERF_SORT_ONLY=20000,20,300,0 CATA_PERF_SORT_REPS=3 ./tests/cata_test "perf_autosort"
```

The second runs one scene (N, Z, fill, NPC 0/1);
`CATA_PERF_SORT_VERBOSE=1` prints every turn.

## Where a sort pass spends its time

A sort pass is one dispatch of `zone_sort_activity_actor::stage_do`. Median
turns are cheap (0.05–0.2 ms). The cost is in one spike per delivery cycle:
after picking something up, the sorter looks for more to carry along on the
way (*batching*). That look runs through every item on every unsorted tile
closer than the drop-off, until one would go to the same drop-off and fits. On
a big pile with a full pack, nothing qualifies, so it looks at every item.

Profile of the sorting time before this round (N = 20k, Z = 20, fill 300, avatar),
split into the four costs you asked about:

| cost | share | where |
|---|---|---|
| matching items to zones | ~24% | `get_near_zone_type_for_item`, mostly custom filters rendering item names |
| does it fit in the pack | ~49% | `carry_gate_check` → `Character::can_add` → pocket search, for every item in the batching look |
| is the destination full | ~18% | `dest_has_capacity` → `map::free_volume`, which sums the volume of every item on the tile, per item per destination tile |
| route planning | <1% | `route_length` (already cached per start position) |
| re-scanning the unsorted tiles | small | THINK's `has_items_to_sort` stops at the first sortable item; DO resumes from `num_processed` |

## Changes (each behind its own switch)

| switch (`CATA_ZONE_LEGACY_<NAME>=1` restores the old path) | change |
|---|---|
| `BATCH_ORDER` | The batching look tests an item's zone before whether it fits. The previous round had put the fit test first, which made a full pack pay a pocket search for every item. All of these tests are free of side effects, so the first item passing them all is the same in any order. |
| `BATCH_ZONE_PREFILTER` | An item can share the drop-off only if its destination type is the type of a zone on a drop-off tile: at range 0, `get_near_zone_type_for_item` answers only types whose zone covers the tile. The types it can answer for an item are few and fixed by the item (filtered and default zones; wood for firewood; corpse and dissect for corpses; the category's priority and own zones; the food zones for food). An item that can go to none of the drop-off tiles' types is passed over before its destination (custom filters, item names) is worked out. |
| `DEST_CAPACITY` | A destination tile's free volume is summed once per stretch in which no item changes. The memo is dropped after every delivery and pickup, and after `unload_item` whenever its unload/strip-corpses condition holds, which is the only case in which it moves items. The THINK scan, which changes nothing, shares one memo for all its checks. |
| `SCAN_ZONE_MEMO` | Inside an unchanging stretch (`filter_memo_scope`), "is there a zone of this type near here?" is answered once per place and range. "Does a filtered zone in range take this item?" asks only the enabled zones covering a tile in range; this applies only while no vehicle waits to refresh its zones. Measured gain is within noise; kept because it is exact and cuts work on bases with many custom zones. |

The memos also stopped zeroing every bucket of an empty or oversized hash map
each time a scope closed (a `memset` that was 8% of sorting time after big
scans). That is container housekeeping only and has no switch.

## Equivalence

`zone_sort_activity_matches_legacy` (normal test, `[zones][sorting]`) runs
every switch old, then new, then new again, from the same seed and date. Each
run sorts to completion or a turn cap. Compared: every dispatch's moves,
position, activity and destination; the final layout of every item on every
tile, in vehicle cargo and carried; messages; and the next random roll. New
sections:

- an established base (60 items on every destination tile);
- a destination zone packed to under 3 L free, so it fills up mid-run and later
  items must go elsewhere;
- an NPC sorter with a filling destination;

alongside the existing avatar, carts, nothing-sortable, cart-only and NPC
sections. `zone_queries_match_legacy` and the zone-job tests also pass with the
new switches. Avatar perf runs move the same items in every rep, old and new.

## Numbers

This round's four switches all old → all new. Median of 3 interleaved reps, 600 turns per run; per-turn ms; the spread is half the range of totals across reps. 'moved' is old / new (identical in every rep).

Avatar:

| who | fill | Z | N | p50 | p95 | p99 | max | total ms/600 turns (spread) | moved |
|---|---|---|---|---|---|---|---|---|---|
| avatar | 0 | 20 | 5000 | 0.04 → 0.04 | 0.21 → 0.21 | 6.6 → 0.9 | 89.8 → 42.2 | 400 → 160 (±20) | 338 / 338 |
| avatar | 0 | 20 | 20000 | 0.05 → 0.05 | 0.26 → 0.24 | 0.7 → 0.5 | 457.2 → 177.2 | 1596 → 522 (±33) | 340 / 340 |
| avatar | 0 | 50 | 5000 | 0.05 → 0.05 | 0.34 → 0.26 | 9.7 → 1.4 | 146.3 → 61.4 | 554 → 217 (±38) | 338 / 338 |
| avatar | 0 | 50 | 20000 | 0.04 → 0.05 | 0.25 → 0.25 | 0.4 → 0.6 | 485.6 → 280.7 | 1675 → 772 (±54) | 340 / 340 |
| avatar | 300 | 20 | 5000 | 0.16 → 0.15 | 1.67 → 1.04 | 6.9 → 2.2 | 94.8 → 40.5 | 685 → 337 (±9) | 338 / 338 |
| avatar | 300 | 20 | 20000 | 0.16 → 0.16 | 1.63 → 1.17 | 3.1 → 2.4 | 449.4 → 169.6 | 1749 → 702 (±64) | 340 / 340 |
| avatar | 300 | 50 | 5000 | 0.16 → 0.15 | 1.73 → 1.18 | 8.9 → 2.5 | 117.8 → 61.5 | 773 → 405 (±10) | 338 / 338 |
| avatar | 300 | 50 | 20000 | 0.17 → 0.17 | 1.70 → 1.53 | 2.9 → 2.9 | 575.6 → 312.0 | 2105 → 1062 (±141) | 340 / 340 |

NPC follower (whole NPC turn timed, walking included):

| who | fill | Z | N | p50 | p95 | p99 | max | total ms/600 turns (spread) | moved |
|---|---|---|---|---|---|---|---|---|---|
| NPC | 0 | 20 | 5000 | 0.05 → 0.06 | 1.01 → 1.01 | 1.7 → 1.6 | 99.1 → 44.5 | 285 → 183 (±17) | 44 / 44 |
| NPC | 0 | 20 | 20000 | 0.04 → 0.04 | 3.06 → 3.02 | 5.5 → 5.0 | 383.8 → 160.6 | 588 → 352 (±30) | 43 / 43 |
| NPC | 0 | 50 | 5000 | 0.05 → 0.05 | 0.91 → 0.91 | 1.8 → 1.5 | 125.2 → 62.8 | 330 → 207 (±6) | 44 / 44 |
| NPC | 0 | 50 | 20000 | 0.04 → 0.04 | 2.78 → 3.02 | 5.2 → 5.0 | 472.3 → 252.7 | 667 → 445 (±102) | 43 / 43 |
| NPC | 300 | 20 | 5000 | 0.05 → 0.05 | 1.55 → 1.26 | 2.3 → 2.1 | 99.6 → 42.5 | 338 → 206 (±14) | 44 / 44 |
| NPC | 300 | 20 | 20000 | 0.04 → 0.05 | 3.29 → 3.22 | 5.3 → 5.5 | 394.2 → 168.3 | 658 → 428 (±31) | 43 / 43 |
| NPC | 300 | 50 | 5000 | 0.05 → 0.05 | 1.56 → 1.25 | 2.3 → 2.0 | 123.6 → 62.4 | 389 → 258 (±22) | 44 / 44 |
| NPC | 300 | 50 | 20000 | 0.05 → 0.05 | 3.08 → 3.41 | 5.0 → 5.1 | 489.1 → 270.3 | 756 → 524 (±28) | 43 / 43 |

Median turns are unchanged. The worst turn (one per delivery cycle, the
batching look) drops 1.7–2.7×, and total sorting time drops 2–3× for the avatar
and 30–40% for an NPC, whose turn also includes walking and NPC upkeep. p95 is
lower or unchanged where destinations hold items (the capacity memo). No
change raises a percentile beyond the run-to-run spread.

What is left in the worst turn: the cycle whose drop-off is a custom-filter
zone. There every item may go there, so each item's custom filter (which
renders its name) runs once per cycle. Remembering those answers across turns
would not be exact: names change with temperature and rot.
