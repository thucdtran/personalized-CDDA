# Zone jobs next to a big stockpile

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
