# Repeated per-item lookups: item::weight and friends

Personal-fork notes. Measured on this branch (fire burn cache already in), Linux,
`RELEASE=1 BACKTRACE=1`, 4 cores, shared machine.

## Reproduction

`tests/perf_scenarios_test.cpp`, hidden scenario `perf_burning_base_lookups`:
a 20x20 block on fire next to an unburnt 20x20 stockpile, each tile holding
`CATA_PERF_BASE_PER_TILE` items (default 6) cycling through packed backpacks
(nested bottle of water), double-barrel shotguns (every other one sawn off:
barrel and stock), full 5.56 belts, loose clutter, and a killed-zombie corpse on
every 4th tile. It prints:

* per-lookup microbenchmarks over every top-level item, timed on the reference
  (original) and the fast path **in the same process, interleaved, best of 7**,
  with a check that both paths return the same sum;
* `has_effect_with_flag` on an avatar with 11 effects, same A/B method;
* mean ms per full `do_turn` while waiting (`CATA_PERF_LOOKUP_REFERENCE=1`
  runs those turns on the reference paths).

```
CATA_PERF_BASE_PER_TILE=20 ./tests/cata_test perf_burning_base_lookups
```

The reference paths stay in the code behind one kill switch,
`item_lookup_reference::use_reference` (`src/item_lookup_reference.h`). The game
never sets it.

## What the burning-base profile looks like now

`perf record -g` of the scenario, self time as a share of `game::do_turn`
(20 items/tile, 100 turns). `item::weight` and `item::get_value` **no longer
appear**: the per-type fire burn cache took weight out of the burning path.

| self % of do_turn | function | owner |
|---:|---|---|
| 17 + 13 | `cast_zlight` + segments (seen cache) | draw/lighting session |
| 10.9 | `expf` (sight/transparency) | draw/lighting session |
| 8.3 | `item_pocket::is_type`, from `item_contents::heat_up` in `item::apply_burn` | see option F |
| 3.2 | `item::has_temperature` (apply_burn) | see option F |
| 2.6 | `item::has_flag` | – |
| 2.1 | `map::set_pathfinding_cache_dirty` | – |
| 2.0 | `std::_Rb_tree_increment` (`build_scene_caches` via `map::sees`) | draw/lighting session |
| 1.1 / 0.9 | `get_all_field_types`, `field::find_field` | gas session (option G) |

## Implemented (all exact, each with a Catch2 equivalence test)

| change | file | A/B result (same process) |
|---|---|---|
| A. `item::weight`: walk gunmods only for items whose type has a MOD pocket (guns, tools, JSON-declared), and once instead of three times (multiplier loop + two `gunmod_find`s, each building a vector) | `src/item.cpp` | `weight(false)` **1.9–2.95x** faster (161 → 74 ns/item at 6/tile; 422 → 220 at 40/tile) |
| B. ammo-belt linkage weight from one cached prototype per linkage type instead of constructing a temporary `item` per call (dropped when the item factory reloads) | `src/item.cpp` | part of A/B numbers; belts are 1/6 of the scenario items |
| C. `item_pocket::item_weight_modifier`: empty pockets return at once; the MOD check and multiplier are read once per pocket, not once per contained item | `src/item_pocket.cpp` | `weight(true)` **1.15–1.7x** faster (284 → 188 ns/item at 6/tile) |
| E. `item::apply_burn`: skip heating contents (a walk over every pocket) for items whose type has neither a CONTAINER nor a MOD pocket and that have no attached pocket items. Those are the only ways to get a CONTAINER pocket, and only CONTAINER pockets are heated. Corpses, wood, belts and scrap skip the walk; clothes and bags still walk | `src/item_degrade.cpp` | burn path (`burn_amount` + `apply_burn`) **1.05–1.18x** faster per item (e.g. 546 → 462 ns/item at 40/tile) |
| D. `string_id<effect_type>::obj()` / `is_valid()`: hash index over the `std::map` of effect types (pointers into the map, rebuilt lazily, cleared on every change) | `src/effect.cpp` | `has_effect_with_flag` **1.78x** faster (126 → 71 ns/call, 11 effects) |

Equivalence tests (`tests/item_lookup_equivalence_test.cpp`, tag `[lookup]`):

* `item_weight_fast_matches_reference_every_itype`: every itype as spawned and
  solitary, count-by-charges stacks at 5 sizes, items with `weight` /
  `integral_weight` / unrelated vars, tools with a sawn-off stock in their MOD
  pocket; each item and everything nested in it, all four
  `weight(include_contents, integral)` combinations. 51,538 items.
* `..._guns`: every gun, with barrel / stock / both sawn off, and loaded. 4,811.
* `..._ammo_belts`: every linked magazine, empty and at 1, 2, 17 and full. 39.
* `..._corpses`: every monster's corpse, all 32 butcher-flag combinations on a
  sample of types (all on `mon_zombie`). 1,358.
* `..._containers`: a deeply nested backpack (sawn-off gun, belt, bottle of
  water, inner backpack) and every container type with contents. 1,326.
* `item_burn_fast_matches_reference`: `burn_amount` and `apply_burn` from the
  same RNG state on both paths, comparing return values, fuel/smoke and the
  whole serialized item (uids stripped): every itype as spawned, every
  container with food in it, every monster's corpse, food nested in bottles in
  backpacks, and a 2x4 (no CONTAINER pocket in its type) given an attached
  plastic bag with meat inside, checked to come out HOT. 12,657 items.
* `effect_type_lookup_fast_matches_reference`: `is_valid()` and `obj()` address
  for every effect type plus missing ids, twice (cold and cached). 1,322.

## Measured but not changed

* **`get_value` / `get_var` string allocation.** Not an allocation on this
  toolchain: libstdc++ keeps strings up to 15 chars inline, and `"weight"`,
  `"integral_weight"` and `"gun_heat"` all fit. GCC 13's `unordered_map` also
  scans small tables linearly without hashing. `get_var("gun_heat")` measures
  6–10 ns/item. What the old profile charged to `get_value` is the cache miss on
  `item_vars`, a separately heap-allocated map that `item_vars.empty()` must
  dereference on every read, even when the item has no vars. See option E.
* **`item_contents::heat_up`** (8% of a burning turn via `is_type`). Testing
  `pocket.empty()` before `is_type()` is exact but only moved the cache miss
  from the `pocket_data` read to the pocket list node; no measurable gain, so it
  was reverted. E (skip the walk by type) is what helped.
* **A per-type side table** (hash map from `itype *` to precomputed "type has
  UNBREAKABLE", "type can hold container items" bits, cleared on item factory
  reload) was **slower** than reading the type directly: 0.88–0.96x on the
  burn path. The hash probe plus the reload check cost more than the type reads
  they replace, because the few burning types' data is already in cache. So
  `burn_amount`'s `has_flag( UNBREAKABLE )` stays as is. A per-type bit only
  pays if it lives in `itype` itself (an `itype.h` change, full rebuild). Even
  then the saving is the item's first touch of its type, which the next check
  pays anyway.
* **`item::will_explode_in_fire`** (2.7% self in the real-save profile) is the
  first function to touch each item on a burning tile. Its self time is that
  item's cache miss plus its type's. A "never explodes" bit would only move
  the miss to `burn_amount` on the next line.
* **`item::has_temperature`** (heating contents of bags and clothes) and
  **`processing_speed`**: their self time is the first touch of each item (and
  its itype) in a pile, not the logic. Nothing exact to gain from the lookup.
* **Turn level.** On this synthetic base, full-turn means are within noise
  (±15% between processes on this machine) with the fast paths on or off,
  because weight is no longer on the burning hot path. A–C pay off where weight
  is summed over many items: inventory and AIM listings, pickup and
  `Character::weight_carried`, vehicle cargo, containers' `contains_weight`.

## Options not implemented

**E. Skip the `item_vars` cache miss** (helps `weight`, `get_var`,
`processing_speed`, every `has_var`). Make `item_vars` nullable (null while
empty) or keep a "has vars" hot bit. Exact. Touches `item.h` (layout: full
rebuild) and every `item_vars` writer, all private to `item*.cpp`
(`set_var`, `remove_var`, `erase_var`, `clear_vars`, deserialize, the
constructor's `type->item_variables`, migration `reset_item_vars`), plus
`item_group.cpp`/`item_factory.cpp`, which build their own maps. About 12% of
`weight()` samples in the profile and most of `get_var`'s on items without vars. Medium
risk: `cata::heap` deliberately never holds null today.

**F. Burning containers' `heat_up`, the rest.** E removed the walk for items
that can't hold anything. Clothes and bags still walk every pocket every turn,
mostly finding them empty: 22–24% of `process_fields` in the synthetic base.
Exact option: a per-item count of items held in CONTAINER pockets, maintained
by the `item_pocket` insert/erase/spill/restack paths, so empty containers skip
the walk. Estimated up to ~20% of `process_fields` while clothes burn. Medium
risk: many insert/erase paths in `item_pocket.cpp`, plus `item.h`/`item_contents.h`
layout changes.

**G. `field::find_field` / `get_all_field_types`** (gas session's area).
Per-tile `std::map<field_type_id, field_entry>`; a sorted small vector would be
exact for iteration order, but `find_field` hands out pointers that
`add_field` on the same tile could invalidate (fire adds smoke where it burns),
so every caller holding a `field_entry &` across an `add_field` needs auditing.
`int_id<field_type>::obj()` goes through `get_all_field_types()`'s function
static each call; caching the list pointer would save the guard check only.
Estimated 2–4% of process_fields. Implement only together with the gas session.

**H. Per-item cached weight with invalidation** (done as cached *pocket* weights, see [ITEM_WEIGHT_CACHE.md](ITEM_WEIGHT_CACHE.md)) (like `craft_data_->cached_weight`).
Inputs that would need invalidation: `charges` (a public member written directly
from hundreds of call sites, with no setter), contents (every
`item_pocket` insert/erase/restack/spill/combine, and **any change to any nested
item**: items have no parent pointer, so a container cannot learn that a bottle
three levels down lost charges), vars, own and inherited flags, `corpse`
(changed by `apply_burn`), `type` (`convert`), magazine ammo (belts), gunmods,
additional pockets. Risk: high; a missed invalidation is a silent wrong weight
in encumbrance, pickup limits and vehicle physics. Gain: weight(true) of a
container becomes O(1) after first use, instead of O(nested items).
A safer alternative with most of the gain: a **scoped memo** (RAII, like
`temp_crafting_inventory::query_cache_scope`) keyed by item address, opened only
in read-only loops that sum many weights (inventory/AIM list rebuilds,
`weight_carried`, pickup checks, vehicle cargo totals). Exactness then holds per
call site by construction; each site can be tested old vs new.
