# Benchmark: before vs after the perf work (items, crafting, NPC crafting)

How much the fork's perf work actually changed (a) handling lots of items, (b) the crafting
menu and crafting, and (c) several NPCs crafting next to a big stockpile. Also: where the time
goes now. Machine-readable version: [benchmark_results.json](benchmark_results.json).

**Builds.** BEFORE is `6d6f18f3`, the fork base (upstream master at fork time), with the perf
test files copied in. AFTER is `2ad732a2`, where the perf work stands.
Both are built the same way: `RELEASE=1 TILES=0 BACKTRACE=1`, gcc 13.3,
`-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer`.

**BEFORE tree.** Only test code was adapted, and no game code changed
([before_tests.diff](benchmark/before_tests.diff), [before_compat.h](benchmark/before_compat.h)):
- Kill switches that don't exist there became stand-in flags.
- Save tests and the burning-city tests were dropped.
- `game::ensure_gamemode()`, which the perf branch added, doesn't exist there. In its place,
  `before_compat::ensure_gamemode()` sets the private `game::gamemode` with the
  explicit-instantiation access rule, so the old `do_turn()` doesn't crash.

**Runs.**
- One VM: Intel Xeon @ 2.1 GHz, 4 vCPUs, 15 GB.
- The machine was otherwise idle. Each scenario ran BEFORE then AFTER, alternating, 3 times;
  the tables give the median.
- Exception: AIM sections 1–2 ran once on BEFORE, because they take 75–90 s per operation
  there (quadratic). With gaps of ~1000×, more reps change nothing.
- Item counts: 16k for the menus, as in the existing probes; 20k for zones, crafting starts
  and NPCs.

**Breakdowns.** "Where the time goes" comes from `perf record -g --call-graph fp` on the AFTER
binary, counting only samples inside the timed operation (setup excluded). Each sample goes to
the first bucket in the list whose function appears anywhere in its stack. Script:
[bucket_profile.py](bucket_profile.py).

## Headline

- **Item menus with distinct items** (AIM, examine container, pickup menu, all at 16k): from
  64–93 *seconds* to 60–90 ms (900–1500×). The old code was quadratic in items that don't
  stack.
- **Inventory menu, 16k salt carried (#87034):** 5.3 s → 100 ms (53×).
- **Picking up 50 items with 16k carried:** 6.5 s → 0.6 s (11×). **Zone sort:** 2.35× per turn.
  **Crafting menu:** 1.6–2.8× (open, tab switch, filter).
- **Unchanged:** starting a craft (26 ms at 20k items), crafting-inventory rebuild and
  queries, and everything NPC crafting does. Nothing in the NPC multi-activity path was
  optimised. It isn't the disaster expected, though:
  - 8 **fed** NPCs crafting next to 20k items cost ~1.5 ms per turn.
  - The real NPC costs are **fetch planning** (~5–7 ms per plan at 20k, 100–225 ms single
    turns) and, by far the worst, **hungry NPCs scanning the stockpile for food**.
- **Regressions:**
  - Menus where all 16k items are identical are 20–30% slower: AIM tile 7.2→9.2 ms, pickup
    menu 13.7→17.1 ms, examine 28→35 ms. Most of it is the display stack key.
  - NPC fetch planning is 10–25% slower; the cause is not isolated.

## Results

### Items

| scenario | unit | before | after | speedup |
|---|---|---:|---:|---:|
| pickup activity: 50 items from the ground, 16k carried | ms per action (50 items) | 6.5 s | 602 | 10.8× |
| add one item to inventory, 16k carried | ms per action | 5.00 | 2.06 | 2.4× |
| carry 16k items: i_add 16k one by one (total) | ms total | 40.4 s | 16.5 s | 2.5× |
| inventory menu build (#87034), 16k salt carried | ms per action | 5.3 s | 100 | 53× |
| nearby item list, 16k salt on 9 tiles | ms per action | 23.0 | 26.1 | 0.88× |
| AIM open one tile, 16k identical rods | ms per action | 7.20 | 9.17 | **0.79×** |
| AIM open one tile, 16k of 10 kinds | ms per action | 231 | 20.2 | 11× |
| AIM open one tile, 16k distinct (labelled) rods | ms per action | 75.8 s | 65.3 | 1160× |
| AIM filter "rod", 16k distinct rods | ms per action | 85.7 s | 88.3 | 970× |
| AIM move 1 item + refresh, 16k of 10 kinds | ms per action | 235 | 19.9 | 12× |
| AIM open all 9 tiles, 16k distinct rods | ms per action | 7.4 s | 108 | 68× |
| AIM open container, 16k distinct rods | ms per action | 63.7 s | 69.8 | 913× |
| examine container menu, 16k identical | ms per action | 28.0 | 35.3 | **0.79×** |
| examine container menu, 16k distinct | ms per action | 93.4 s | 85.5 | 1090× |
| V list open, 16k of 10 kinds on 9 tiles | ms per action | 44.6 | 42.6 | 1.05× |
| V list open, 16k distinct on 9 tiles | ms per action | 325 | 77.0 | 4.2× |
| pickup menu (g), 16k identical on 1 tile | ms per action | 13.7 | 17.1 | **0.80×** |
| pickup menu (g), 16k distinct on 1 tile | ms per action | 93.0 s | 60.0 | 1550× |
| zone sort (sortable), 20k items, 20 zones | ms per turn | 22.0 | 9.37 | 2.35× |
| zone sort first scan, 20k items, 20 zones | ms per action | 1.67 | 1.59 | 1.05× |
| zone sort scan, 20k items with nowhere to go | ms per action | 104 | 75.5 | 1.37× |
| drop 4000 items onto one tile one by one (total) | ms total | 235 | 238 | 0.98× |
| world turn while waiting, 16k items nearby | ms per turn | 0.105 | 0.093 | 1.1× |
| world turn while waiting, 16k items carried | ms per turn | 1.39 | 1.55 | 0.89× |
| add one item to a tile holding ~6000 items | ms per action | 0.248 | 0.208 | 1.2× |
| spawn_items onto a crowded tile, per item | ms per action | 0.234 | 0.004 | 55× |

### Crafting

The `crafting menu …` rows model one menu session (`perf_crafting_menu_ops`). The
`#87034` / `#89633` rows are the issue probes: they invalidate the inventory and rebuild the
recipe set on every tab switch.

| scenario | unit | before | after | speedup |
|---|---|---:|---:|---:|
| crafting menu open (FOOD tab), 16k salt carried | ms per action | 129 | 74.9 | 1.7× |
| crafting menu tab switch FOOD->ARMOR, 16k salt carried | ms per action | 73.6 | 28.0 | 2.6× |
| crafting menu type filter "salt" (4 keys), 16k salt carried | ms per action | 339 | 217 | 1.6× |
| crafting menu info panel frame, 16k salt carried | ms per action | 0.999 | 1.03 | 0.97× |
| crafting menu open (FOOD tab), 16k salt nearby | ms per action | 128 | 68.8 | 1.9× |
| crafting menu tab switch FOOD->ARMOR, 16k salt nearby | ms per action | 74.4 | 27.0 | 2.75× |
| crafting menu type filter "salt" (4 keys), 16k salt nearby | ms per action | 328 | 199 | 1.65× |
| crafting menu open (FOOD tab), 16k rods boxed | ms per action | 93.3 | 54.8 | 1.7× |
| crafting menu tab switch FOOD->ARMOR, 16k rods boxed | ms per action | 52.2 | 24.8 | 2.1× |
| crafting menu type filter "salt" (4 keys), 16k rods boxed | ms per action | 264 | 182 | 1.45× |
| #87034 crafting tab FOOD, 16k salt carried | ms per action | 124 | 68.8 | 1.8× |
| #87034 crafting tab ARMOR, 16k salt carried | ms per action | 128 | 72.6 | 1.75× |
| #89633 crafting tab ARMOR, 16k rods in wooden boxes | ms per action | 93.1 | 64.0 | 1.45× |
| #89633 crafting tab ARMOR, 16k rods loose | ms per action | 143 | 79.4 | 1.8× |
| crafting inventory rebuild, 16k items in reach | ms per action | 2.36 | 2.35 | 1.0× |
| crafting inventory amount_of query, 16k items | ms per action | 1.97 | 1.92 | 1.0× |
| start a craft (make_craft cudgel), 20k items around | ms per action | 26.4 | 26.2 | 1.0× |
| start a craft (make_craft cudgel), 5k items around | ms per action | 7.02 | 6.97 | 1.0× |
| can_start_craft batch 20, fresh inventory, 20k items | ms per action | 6.09 | 5.96 | 1.0× |
| expected_time_to_craft batch 20 (batch time calc), 20k items | ms per action | 0.622 | 0.627 | 1.0× |

### NPC crafting (new test: `tests/perf_npc_crafting_test.cpp`, tags `[.][perf][npc_craft]`)

The scenes:
- K follower NPCs each craft a cudgel (CUT 1 + a 2×4) through the zone multi-activity
  (`ACT_MULTIPLE_CRAFT`). Their knives lie in an N-item stockpile within 6 tiles.
- The stockpile is rods, rocks, socks, cans of beans, t-shirts and bottles.
- Times are for real `game::do_turn()` calls: the mean over 60 turns from the start of the
  crafts.
- The NPCs are **fed** unless the row says hungry.

| scenario | unit | before | after | speedup |
|---|---|---:|---:|---:|
| 8 NPCs crafting, 1k-item stockpile (fed) | ms per turn | 0.684 | 0.643 | 1.06× |
| 8 NPCs crafting, 5k-item stockpile (fed) | ms per turn | 0.886 | 0.925 | 0.96× |
| 1 NPC crafting, 20k-item stockpile (fed) | ms per turn | 0.565 | 0.638 | 0.89× |
| 2 NPCs crafting, 20k-item stockpile (fed) | ms per turn | 0.724 | 0.745 | 0.97× |
| 4 NPCs crafting, 20k-item stockpile (fed) | ms per turn | 0.898 | 1.01 | 0.89× |
| 8 NPCs crafting, 20k-item stockpile (fed) | ms per turn | 1.61 | 1.47 | 1.09× |
| 8 NPCs starting crafts, 20k stockpile: first 15 turns | ms per turn | 4.50 | 4.03 | 1.1× |
| NPC make_craft (start), 20k stockpile, per NPC | ms per action | 25.4 | 24.5 | 1.04× |
| 1 NPC fetching a tool from a 20k loot zone, then crafting | ms per turn | 1.21 | 1.23 | 0.98× |
| 4 NPCs fetching a tool from a 20k loot zone, then crafting | ms per turn | 2.72 | 3.20 | 0.85× |
| 8 NPCs fetching a tool from a 20k loot zone, then crafting | ms per turn | 5.20 | 6.29 | 0.83× |
| 8 NPCs planning a fetch, 20k loot zone: first 15 turns | ms per turn | 5.72 | 7.30 | 0.78× |
| 8 NPCs fetching a tool from a 5k loot zone, then crafting | ms per turn | 2.07 | 2.14 | 0.97× |
| avatar crafting with 1 helper NPC, 20k stockpile | ms per turn | 0.594 | 0.619 | 0.96× |
| avatar crafting with 3 helper NPCs, 20k stockpile | ms per turn | 0.555 | 0.652 | 0.85× |
| multi-activity craft check (can_do), fresh inventory, 20k items | ms per action | 3.05 | 3.45 | 0.88× |
| multi-activity craft check (can_do), inventory cached, 20k items | ms per action | 1.04 | 1.08 | 0.96× |
| NPC crafting inventory rebuild at the craft spot, 20k items | ms per action | 1.96 | 2.27 | 0.86× |
| fetch planning: requirements_map over the loot zone, 5k items | ms per action | 1.44 | 1.63 | 0.88× |
| fetch planning: requirements_map over the loot zone, 20k items | ms per action | 5.30 | 7.18 | 0.74× |
| 8 hungry NPCs crafting next to a 5k stockpile with food | ms per turn | 9.91 | 10.0 | 0.99× |
| 1 hungry NPC crafting next to a 20k stockpile with food | ms per turn | 5.73 | 4.90 | 1.2× |
| 4 hungry NPCs crafting next to a 20k stockpile with food | ms per turn | 17.4 | 13.9 | 1.25× |
| 8 hungry NPCs crafting next to a 20k stockpile with food | ms per turn | 10.3 | 10.0 | 1.03× |

Notes on the NPC rows:

- **Hungry rows are noisy.** The costly branch runs on `one_in(3)`, and the NPCs walk toward
  food, so the cost depends on where they stand (4 NPCs cost more than 8 here).
- **A standalone run was worse.** With 8 hungry NPCs and 120 turns at 20k: 32–39 ms per turn,
  92% of it in `find_nearby_food`.
- **Fetch rows** (plan → walk → pick up → craft) needed the NPCs to wear a backpack. Without
  one, every fetch failed with "failed to fetch tools" and the NPC dropped its craft.
- **The `can_do` rows** are single calls (median over many):
  - fresh: the crafting inventory is invalidated first;
  - cached: the inventory was already built this turn.
- **Fetch planning slowdown.** BEFORE→AFTER is 0.74–0.88× (5.3→7.2 ms in reps 2–3, and
  5.9→6.6 ms under perf). In the profiles it is spread over `item_location` construction and
  `item_pocket::is_type`, with no single new hotspot. Cause not isolated.

## Where the time goes now (AFTER), and what would help

Estimated gains are the bucket's share of the measured time, reduced for what a fix can
plausibly remove. They are estimates, not measurements.

### Items

**Pickup and i_add with many items carried.** Pickup of 50 items: 602 ms; one `i_add`:
2 ms at 16k.
- 79% `best_pocket` → `item_pocket::can_contain` → `remaining_volume()` /
  `remaining_weight()`, which re-sum every item already in the pocket for every candidate
  pocket, for every item added.
- *Fix:* keep a running content volume and weight per pocket, updated on add/remove and on
  contained-item changes (or memoised and dropped on change, like `add_items_batch`).
- *Gain:* ~75% of pickup (≈600 → 150 ms for 50 items). Carrying 16k items one by one goes
  from O(N²) to O(N).

**Zone sort, sortable.** 9.4 ms per turn.
- 53%: the carry check per item, `carry_gate_check` → `Character::can_add` → `best_pocket`.
  Same root cause as pickup; the same fix gives ~45%.
- 42%: the destination zone lookup per item (`get_near_zone_type_for_item`); `LOOT_CUSTOM`
  filters match item names (`tname` + `lcmatch`).

**Zone sort, nothing sortable.** The scan takes 75 ms.
- 98% is that per-item lookup.
- *Fix:* memoise the destination per (item type, variant, relevant flags) for the length of
  one scan. `zone_perf::filter_memo_scope` exists but doesn't cover this call.
- *Gain:* ≈75 → ~10–15 ms.

**Inventory menu, 16k carried (100 ms).**
- 69% `item::aggregated_contents` → `stacks_with` over each container's contents (pairwise
  within a container).
- *Fix:* group by the display stack key (as AIM now does) instead of pairwise
  `stacks_with`. *Gain:* ~60%.

**AIM, V list, pickup menu, examine.** The pair-wise work is gone. What's left is per-item
work:
- `tname` builds 46–50% of AIM pane and V-list time.
- Entry caches (`inventory_entry::update_cache`, which also builds names) are 37–38% of the
  pickup and examine menus.
- The V list also checks `sees` for every tile in radius 60: 24%, independent of item count.
- *Fix:* build the name once per display stack (key) rather than per item, and in the V list
  visit only tiles that have items. *Gain:* 30–45% on those menus.

**Identical-items regression (20–30%).**
- The display stack key is computed for every item. The old code's first `stacks_with` check
  against the previous stack exited quickly when all items were the same.
- At 4k items: BEFORE 3.1–3.2 ms; AFTER 4.0–6.2 ms; AFTER with `CATA_PERF_AIM_REFERENCE=1`
  3.5–3.7 ms. So most of the gap is the key; ~10% remains with the switches off.
- *Fix:* try the cheap `stacks_with` against the current group's head first and compute the
  key only on a mismatch. Or cache the key on the item, invalidated where its stacking
  inputs change.

**Dropping onto one tile** is still O(N²) outside `add_items_batch` scopes: 4000 drops take
238 ms (k≈2).
- *Fix:* a persistent per-tile stored-volume cache that is invalidated on change, rather than
  only inside batch scopes.

### Crafting

**Crafting menu (open / tab / filter).** 25–217 ms at 16k items.

| bucket | share |
|---|---:|
| availability (requirement checks against the inventory) | 37% |
| `recipe::result_name()` in the recipe sort | 30% |
| crafting inventory build + query index | 27% |

- *Fix for the sort:* take each recipe's name once per list instead of per comparison.
  `result_name()` constructs a temporary `item` every time.
  - **Caveat:** item construction can draw a random variant, so caching changes how many RNG
    draws a menu session makes.
  - The exact fix is a `result_name` that doesn't construct an item. With that, ~30% off
    open/tab/filter (filter 217 → ~150 ms).
- In the `#87034` / `#89633` tab-switch probes, 64–79% is the recipe set
  (`get_group_available_recipes`), rebuilt after each inventory invalidation.
  - *Fix:* reuse the recipe subset while the known recipes and nearby books are unchanged.

**Starting a craft: 26 ms at 20k items, unchanged.**

| bucket | share |
|---|---:|
| component checks (`amount_of` walks every item) | 41% |
| tool-quality checks (`has_quality` walks every item) | 32% |
| crafting inventory build | 16% |
| book bonuses scan of nearby items | 10% |

- The type index and the quality index exist, but only inside a
  `temp_crafting_inventory::query_cache_scope`. `craft_command::execute` and
  `can_start_craft` don't open one.
- *Fix:* open a scope around the checks, and close it before components are consumed.
- *Gain:* ~70% (26 → ~8 ms). The same applies to the NPC `make_craft` start (24 ms per NPC).

**Batch time calc** (`expected_time_to_craft` with batch 20) is 0.6 ms and not a problem.

### NPC crafting

**Fed NPCs crafting** cost 1.5 ms per turn for 8 NPCs at 20k items (3,625 samples).

| bucket | share |
|---|---:|
| other NPC turn | 26% |
| NPC AI cache / danger / vision | 19% |
| monsters / world | 17% |
| `workbench_crafting_speed_multiplier` → `best_nearby_lifting_assist` | 14% |
| craft progress | 9% |
| multi-activity craft check (crafting inventory build) | 8% |
| other | 6% |

- `best_nearby_lifting_assist` visits every item within reach for a LIFT tool on every craft
  turn. *Fix:* cache it for the craft and refresh on item changes nearby (~14%).
- Starting is costlier: 4–4.5 ms per turn for the first 15 turns, plus 25 ms per NPC for
  `make_craft`.

**NPCs fetching a missing tool from a 20k loot zone.** 6.3 ms per turn on average over 60
turns, but single planning turns reach 100–225 ms. `requirements_map` costs 5–7 ms per call
at 20k.

| bucket | share |
|---|---:|
| `fetchable_items_at` (an `item_location` per item on every loot tile) | 30% |
| requirement inventory over the loot zone (`fill_requirement_inventory` / `are_requirements_nearby`) | 21% |
| per-item quality/type matching in `requirements_map` | 19% |
| the craft check | 6% |
| lifting assist | 6% |
| pathing | 2% |

`requirements_map` runs in `multi_activity_locations` and again in `fetch_activity`.
Fixes:
1. Keep the plan from the first call for the same dispatch (~40%).
2. In `requirements_map` and `fill_requirement_inventory`, skip items whose type can't match
   any requirement line, using the type and quality candidate sets before building an
   `item_location` (another ~50% of what's left).

Together, about 5–7 → ~1.5 ms per plan.

**Hungry NPCs next to a stockpile with food: the worst NPC case found.**
- 92% is `npc::find_nearby_food`. It rates every item within 6 tiles (`will_eat`,
  `compute_effective_nutrients`, vitamins) on one turn in three while the NPC is above the
  hunger/thirst threshold.
- Hungry NPCs stay hungry when the food nearby is sealed cans; this is a plausible reason,
  not verified.
- Each NPC pays this on its own: 10–17 ms per turn for 4–8 NPCs at 20k, up to 39 ms in a
  longer run.
- This is not crafting-specific. Any follower next to a food stockpile pays it.
- *Fix:*
  - Prefilter by item type: `is_comestible` from the itype before any per-item work.
  - Rate each (itype, rot state) once per scan.
  - Share the candidate list across NPCs on the same turn, or remember a failed scan for a
    few turns.
- *Gain:* 80–90% of these turns.

## What was not measured

- **The burning-city scenes.** Skipped: already measured, and their tests need
  `cata_timer` stats that the BEFORE tree lacks.
- **Real saves.** All scenes are synthetic.
- **Drawing** (tiles build), and the real UI loop around the menus. The menu probes time the
  same functions the menus call.
- **Basecamp NPC crafting** (camp missions), **more than 3 crafting helpers** (the game caps
  helpers at 3), and NPC crafting **with recipe steps**.
- **AIM sections 1–2 on BEFORE:** one repetition only. Section 3 (examine, V list, pickup
  menu) has 3.
- **The NPC fetch-planning slowdown:** measured but not attributed.

## Reproducing

**1. Build BEFORE.**

```bash
git worktree add ../before 6d6f18f309e7aaf1a4c601d09739da15cd43f707
cp tests/{perf_scenarios_test,perf_pickup_test,perf_aim_test,perf_zones_test,crowded_tile_perf_test,perf_npc_crafting_test,zone_base_fixture}.cpp tests/zone_base_fixture.h ../before/tests/
cp tools/perf/benchmark/before_compat.h ../before/tests/
(cd ../before && git apply ../personalized-CDDA/tools/perf/benchmark/before_tests.diff)
```

Optionally remove unrelated `tests/*_test.cpp` in `../before` to shorten its build. Then
build both trees with the flags above.

**2. Benchmark.**

```bash
BENCH_DIR=/tmp/bench BEFORE_TREE=../before AFTER_TREE=. \
  tools/perf/benchmark/run_bench.sh 3 pickup aim aim3 zone1 zone0 items salt boxes menu crowded \
  npcturns npcfetch helpers npcprobes craftstart npchungry
```

**3. Profiles** (AFTER), for the breakdowns:

```bash
BENCH_DIR=/tmp/bench AFTER_TREE=. FREQ=9999 tools/perf/benchmark/profile_scenario.sh npcturns \
  perf_npc_craft_turns CATA_PERF_NPC_NS=20000 CATA_PERF_NPC_KS=8 CATA_PERF_NPC_TURNS=300
```

**4. Table and JSON.**

```bash
BENCH_DIR=/tmp/bench python3 tools/perf/benchmark/assemble.py
BENCH_DIR=/tmp/bench python3 tools/perf/benchmark/assemble.py json out.json
```

The profile keys and filters are listed in `BUCKETS` in `assemble.py`.
