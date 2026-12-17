# Per-turn item processing in big stockpiles

Branch `claude/perf-item-processing` (on top of `claude/kind-maxwell-wrs7lx`
@ f9ebf895). Release build with frame pointers, 4 cores, shared machine.
Numbers are medians of 3 alternating runs unless noted.

## Scenes (`tests/perf_stockpile_items_test.cpp`, hidden)

```bash
CATA_PERF_VERBOSE=1 ./tests/cata_test "perf_stockpile_items"
```

* **stockpile**: 20k items next to the player, ~50 per tile; 55% loose
  perishable food (apple, meat, bread, cheese, egg, potato, carrot, cooked
  meat, canned beans, flour), 5% cooked meat in sealed jars, 5% milk or clean
  water in bottles, the rest goods (wood, rocks, clothes, scrap, nails, pipes).
* **fridges+freezers**: the same mix, with a quarter of the food in 4 fridges
  and 4 freezers (appliances, switched on, next to a storage battery).
* **cooking fire by stockpile**: the stockpile with a burning fireplace two
  tiles away and meat on and around it.

Each scene reports `map::process_items()` alone (ms per turn, two full
10-minute cycles after a warm-up cycle), game turn ms while waiting (30 min
after 10 min warm-up), and wall time for waiting 8 hours (28,800 turns) with
the cata_timer phase split. Wandering monsters are cleared and the player
healed every 60 turns, outside the timed region, so the wait isn't cut short.
`CATA_PERF_STOCKPILE_SCENE`, `CATA_PERF_STOCKPILE_ITEMS`, `CATA_PERF_WAIT_HOURS`
select scene, size and wait length.

## Where a waiting turn goes (before, 8 h of waiting)

| phase (us/turn) | stockpile | fridges+freezers | cooking fire |
|---|---|---|---|
| whole turn | 116 | 112 | 99 |
| process_items | 24.5 (21%) | 31.2 (28%) | 25.5 (26%) |
| update_bodytemp | 28.4 | 21.3 | 21.3 |
| process_turn | 29.9 | 16.6 | 16.5 |
| avatar_update_body | 9.6 | 8.5 | 8.4 |
| vehmove | - | 11.8 | - |
| process_fields | 2.1 | 2.1 | 7.7 |
| **8 h wall time** | 3.4 s | 3.2 s | 2.9 s |

Inside `process_items` (perf, all three scenes):

* ~30%: `weather_manager::get_temperature` -> `get_heat_radiation`, the
  13x13-tile scan behind each item's 10-minute temperature update. With
  12k perishables about 20 items come due per turn, on different tiles (items
  on one tile come due on different turns), so the per-turn temperature cache
  rarely helps. Fridge and freezer items pay it too: their temperature is
  min(environment, fridge).
* ~9%: `active_item_cache::get_for_processing` (copying item references out
  of the per-submap lists; memory-bound).
* The rest is per-item flag checks spread thin: `has_temperature()`
  (`has_flag(NO_TEMP)`), `has_watertight_container()` for nested items,
  `item::weight()` inside `calc_temp`, the processing gate itself.
* Rot (`calc_rot`) and the temperature maths are under 2%.
* Item wakeups: `item_wakeup_manager::process` runs every turn but only
  passive crafts schedule wakeups; with none queued it is a heap-empty check.

## Changes (exact, one env kill switch each)

1. **Terrain memo in the heat scan** (`src/game.cpp`): reuse the last
   terrain id's `heat_radiation` instead of calling `int_id<ter_t>::obj()` on
   each of the 169 tiles. Terrain data can't change during the call.
   `CATA_NO_HEAT_TER_MEMO=1` turns it off.
2. **Lazy watertight check** (`src/map_items.cpp`, map and vehicle paths):
   whether an item sits in a watertight container is only read in
   `process_temperature_rot`, for items that decay in air, which also need a
   transform. The pocket chain is now only walked for items with a transform.
   `CATA_NO_LAZY_WATERTIGHT=1` turns it off.

Both also follow the existing master switch `CATA_NO_ITEM_FASTPATH=1`.

## Equivalence

`tests/item_processing_equivalence_test.cpp`, tag `[item_processing]`,
3 cases, 75 assertions, all pass:

* `heat_radiation_fast_path_matches_reference`: original vs fast scan on every
  tile (fires, lava, walls, the player's tile), with the memo on and off,
  bit-exact, plus the next RNG roll.
* `item_processing_fast_paths_match_reference`: 3 hours of map + carried
  processing (now also bottled water, which decays in air, and milk), original
  vs fast, full serialized item state + exact temperature/energy bits + next
  RNG roll.
* `stockpile_processing_fast_paths_match_reference` (new): same seed, 8 hours
  of stockpile processing (2k items: food loose and in jars, water and milk in
  bottles, powered fridge and freezer, cooking fire) with the original code,
  all fast paths, and each switch off on its own; same comparison. It also
  checks the scene covers what it tests (something froze, >100 items rotting).

Mutation check: zeroing the memoised heat, or treating every item as not
needing the watertight check, each fails 2 of the 3 cases.

Regressions: `[temperature],[rot],[active_item],[item_wakeup]` +
item-processing (78 cases), `[vehicle]` (136), `[vision],[npc]` (382) pass.

## Before / after (switches off vs on, median of 3)

| measurement | old | new | new/old |
|---|---|---|---|
| one heat scan, no fire near (us) | 0.90 | 0.70 | 0.77 |
| one heat scan, next to fires (us) | 0.96-1.02 | 0.76-0.77 | 0.76-0.79 |
| process_items alone, stockpile (ms/turn) | 0.0219 | 0.0189 | 0.86 |
| process_items alone, fridges+freezers | 0.0276 | 0.0242 | 0.88 |
| process_items alone, cooking fire | 0.0243 | 0.0217 | 0.89 |
| 8 h wait wall, stockpile (s) | 3.69 | 3.55 | 0.96 |
| 8 h wait wall, fridges+freezers | 3.48 | 3.38 | 0.97 |
| 8 h wait wall, cooking fire | 3.01 | 2.88 | 0.96 |

Game-turn ms over 30 minutes is within noise. The gains are constant-factor
and small, because a 20k stockpile already costs only ~25-30 us per turn here.

## Not done, and why

* **Hoisting per-tile lookups** (furniture/terrain flags) across items in
  `process_items_in_submap`: items come out of the active list in list order,
  not tile order, and processing an item can change the furniture (mills,
  smoking racks), so a memo is not provably exact. They are cheap anyway.
* **Avoiding the item_reference copies** in `get_for_processing`: needs
  `active_item_cache.h`, which is included almost everywhere; ~9% of
  process_items. Worth doing with the next header-touching change.
* **Body temperature and process_turn** are larger than item processing in
  these scenes (character code: body parts, effects, traits), out of scope.
* **NaN specific heat** of 59 comestibles (see ITEM_PROCESSING_RESULTS.md)
  still makes those items redo the temperature update every time they're
  processed; fixing the data changes their temperatures.

## Overlaps

* Item weight: `calc_temp()` calls `item::weight()` on every temperature
  update (`item::get_value` shows up under it). Nothing here touches weight
  code; the weight-cache branch (`claude/perf-item-weight-cache`) will help
  this path.
* Fire and field code untouched (`field.cpp`, `map_field.cpp`). The heat
  scan only reads fields.
