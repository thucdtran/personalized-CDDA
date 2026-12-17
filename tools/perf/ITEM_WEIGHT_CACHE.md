# Cached item weights (pockets)

Personal-fork note. Option H of [LOOKUPS.md](LOOKUPS.md) ("cached item weight"),
done as an exact cache with invalidation on every mutation path. Branch
`claude/perf-item-weight-cache`, on top of main `f9ebf895`.

## Where weight time actually goes now

Profiled on main (`perf record -g`, share of each scene's test-body samples
whose stack contains `item::weight`):

| scene | `item::weight` inclusive | through |
|---|---:|---|
| `perf_fields_city` (burning city) | **0%** | (weight left the burning path with the fire burn cache) |
| `perf_pickup_scaling` | 23% | `item_pocket::remaining_weight`, from `best_pocket`/`can_contain` |
| `perf_aim_scaling` | 44% | `item_pocket::remaining_weight`, from `put_in` → `insert_item` |
| `perf_zone_sort_scaling` | 1% | `remaining_weight`, `_can_contain` |

Almost all of it is one pattern: putting an item into a pocket asks
`remaining_weight()`, which re-weighs everything already in that pocket
(`contains_weight()` = sum of `weight()` over the contents, recursively). Filling
a pocket item by item is therefore O(N²) `weight()` calls. A per-*item* weight
cache would not remove that sum, so the cache sits on the **pocket**.

## How to reproduce (exact tests and switches)

Equivalence (normal tests, run in the default suite):

```
./tests/cata_test "[weight_cache]"   # item_weight_cache_each_mutation_invalidates,
                                     # item_weight_cache_fill_one_by_one,
                                     # item_weight_cache_random_mutations
```

Verify mode, every cache hit recomputed (a mismatch is a debugmsg, which fails
the run):

```
CATA_ITEM_WEIGHT_CACHE_VERIFY=1 ./tests/cata_test                 # whole suite
CATA_ITEM_WEIGHT_CACHE_VERIFY=1 ./tests/cata_test perf_aim_scaling
CATA_ITEM_WEIGHT_CACHE_VERIFY=1 ./tests/cata_test perf_zone_sort_scaling
```

A/B timing: the default build has the cache on; `CATA_ITEM_WEIGHT_CACHE=0`
turns it off, so run each scene both ways, interleaved:

```
./tests/cata_test perf_item_weight_cache_fill            # in-process A/B, no env needed
./tests/cata_test perf_item_weight_cache_insert_latency  # in-process A/B: p50/p95/p99/max per insert
./tests/cata_test perf_pickup_scaling   ;  CATA_ITEM_WEIGHT_CACHE=0 ./tests/cata_test perf_pickup_scaling
./tests/cata_test perf_zone_sort_scaling;  CATA_ITEM_WEIGHT_CACHE=0 ./tests/cata_test perf_zone_sort_scaling
./tests/cata_test perf_aim_scaling      ;  CATA_ITEM_WEIGHT_CACHE=0 ./tests/cata_test perf_aim_scaling
./tests/cata_test perf_fields_city      ;  CATA_ITEM_WEIGHT_CACHE=0 ./tests/cata_test perf_fields_city   # digests must match
```

## With main's pocket sum cache

Main also has `pocket_sum_cache` (commit d3241a76): volume and weight sums per
pocket, used only inside explicit scopes (`Character::try_add`, one
`Pickup::do_pickup`) and dropped when each scope starts and ends. The two
combine. Inside such a scope, `contains_weight()` and `item_weight_modifier()`
answer from the scoped sums first (they also cover volume). Everywhere else
(AIM moves, zone sorting, `put_in` from activities, crafting, UI), the
persistent cache here answers. Both stay exact on their own terms, and an
append updates both.

## What is cached

`item_pocket` keeps two mutable cached values, each with a stamp:

* `contains_weight()`, the summed `weight()` of the pocket's contents (behind
  `remaining_weight()`, `can_contain()`, `best_pocket()`).
* `item_weight_modifier()`, the pocket's share of its owner's `weight( true )`.
  A container's weight no longer walks its whole subtree while nothing in it
  changed.

When an item is inserted into a pocket whose `contains_weight` cache is current
(`insert_item()` and `add()`, the paths of `put_in` and `Character::i_add`), the
cached sum is updated by adding the new item's weight instead of being dropped.
This is exact because the sum is of int64 masses. It is skipped when restacking
merged the item into another stack. `item_weight_modifier()` sums float-valued
terms into an int64 (order-dependent), so it is only ever recomputed in full,
never updated incrementally.

`item::weight()` itself is not cached per item: it is ~75 ns after the earlier
lookup work, and a per-item cache would cost memory on every item.

## Invalidation

Items have no parent pointers, so a change deep inside a container can't
invalidate that container's cache directly. Instead there is one global
counter, `item_weight_epoch::value` (`src/item_weight_epoch.h`). A cache entry is
valid only while the counter still equals its stamp, and **every change to
anything `item::weight()` reads, on any item, bumps the counter**:

| input of `weight()` | how its changes bump |
|---|---|
| `charges` (public, written directly at ~275 call sites) | the member's type is now `item_charges`: reads like an int, every write (`=`, `+=`, `-=`, `++`, …) bumps |
| a pocket's item list, an item's pocket list, its attached pockets | the members' type is now `weight_tracked<…>`: every change to the sequence (insert, erase, push, splice, clear, sort, assign, move-from…) bumps; reaching an element doesn't, because changing an element goes through that element's own tracked members |
| item / pocket assignment, `std::swap` | through the tracked members above (`item_charges` and `weight_tracked` assignment bump) |
| `type` (`item::convert`) | explicit bump |
| `corpse` (`set_mtype`, a corpse burning into another monster's) | explicit bump |
| item vars `weight` / `integral_weight` (`set_var`, `remove_var`, `erase_var`), `clear_vars` | explicit bump (only for those two keys, or any `clear_vars`) |
| hot flag bits `NO_DROP`, `REDUCED_WEIGHT`, `CORPSE`, butcher states | bump in `set_flag`, `unset_flag`, `unset_flags`, `update_inherited_flags`, `heat_up` when one of these bits changes |
| item deserialization | bump at the end of `item::deserialize` |
| item type reload | bump in `Item_factory::clear` |

Things deliberately not bumping (each provably can't change a cached value):

* constructing a new item (it is in no container yet): the constructors
  initialise `charges` and the pocket list without bumping;
* scratch copies that are never put in a container: the linkage prototype in
  `weight()` and the one-charge probe in `remaining_capacity_for_item()` use
  `charges.set_untracked()`;
* a cache computed while the counter moved is not stored.

Craft items keep their own `craft_data_->cached_weight` exactly as before; the
pocket cache sums the same values the uncached path does.

Every caller compiles unchanged except where `charges` met a template that
needs an exact `int` (`std::min`/`std::max`, `sum_no_wrap`, `archive.io`,
`set_var`, `mass / charges`): those ~30 sites got a `static_cast<int>`.
`item_charges` has `format_as` (fmt) and a `std::hash`.

## Kill switch and verification

* `CATA_ITEM_WEIGHT_CACHE=0` disables both caches (every read recomputes, as
  before). `item_weight_epoch::set_cache_enabled()` does the same from tests.
* `CATA_ITEM_WEIGHT_CACHE_VERIFY=1` recomputes on **every cache hit** and raises
  a debugmsg on any difference (a debugmsg fails a test run).

## Equivalence evidence

* `tests/item_weight_cache_test.cpp` (`[weight_cache]`, 3 cases, 1,915
  assertions). Each check warms every cache over two or three item trees
  (a packed backpack with a bottle of water, a bag of beans and 9 mm, a full
  belt and a modded double barrel; a dressed zombie corpse), applies one
  mutation through a pointer taken *before* the warm-up (so only the
  mutation's own invalidation can save a stale cache), then compares every
  `weight(true/false, integral)`, `contains_weight`, `remaining_weight` and
  `item_weight_modifier` of every nested item and pocket, cache on vs off.
  * every `charges` write form, liquid charges, weight vars set/remove/erase/
    clear, REDUCED_WEIGHT / NO_DROP / `unset_flags`, `convert`, nested
    `put_in` (new and stacking), `remove_items_if`, `add_pocket`,
    `clear_items`, gunmod install, belt `ammo_consume` / `ammo_unset`, corpse
    butcher flags, `set_mtype`, `apply_burn`, copy- and move-assignment of a
    nested item, deserializing over a nested item;
  * filling a backpack one item at a time (the incremental path), checked after
    every insert;
  * 600 random mutations of random nested items across three trees.
  * Sensitivity check: with the bump in `set_var` removed, two of the three
    cases fail.
* The **whole default test suite under `CATA_ITEM_WEIGHT_CACHE_VERIFY=1`**,
  twice (random seed, and `--rng-seed 42`): zero cache mismatches. With seed 42
  main and this branch fail exactly the same 5 cases / 8 assertions
  (`map_helpers`, `npc_nearby_scans_match_original`, `available_reloadables`,
  `monster_speed_description`, `stats_tracker`). Those are seed-dependent on
  main too: e.g. `available_reloadables` fails on seeds 3, 10, 12, 13 of 1–20
  on both binaries, `reachability_fast_predicate_same_lists` on seeds 2 and 4
  of 1–6 on both.
* `perf_zone_sort_scaling`, `perf_aim_scaling` and the container fill probe in
  verify mode: zero mismatches.
* `perf_fields_city`: the burning-city digests are identical on main, with the
  cache, and with `CATA_ITEM_WEIGHT_CACHE=0`.

## Measurements

4-core shared container, `RELEASE=1`. Wall-clock between processes varies by
±15–30% here, so in-process A/B and profiler sample shares are the reliable
numbers. "Before" is this branch with `CATA_ITEM_WEIGHT_CACHE=0`; the cache
off computes exactly what main computes, and `perf record` shows no
tracking overhead (burning city: 7,157 vs 7,123 samples under
`map::process_fields`, main vs this branch).

### Stakes per scene, on main merged in (0f334a26)

| scene | `item::weight` share, cache off | with cache | measured change |
|---|---:|---:|---|
| burning city (`perf_fields_city`) | 0% of samples | 0% | none; digests identical on/off |
| pickup (`perf_pickup_scaling`) | covered by main's scoped `pocket_sum_cache` | same | none: `i_add` N=16000 is 15.3–15.7 s off, 15.4–16.4 s on (3 reps each) |
| AIM (`perf_aim_scaling`) | timed probes: ~0 (weight was in container setup) | same | probes unchanged; setup-style fills 1.6–2.0× (below) |
| zone sort (`perf_zone_sort_scaling`) | 2.4% of samples | 0.9% | ~1.5% of the scene's CPU (estimate from samples). Per-turn wall clock at N=20000 is 6.3–8.3 ms in both modes over 3 reps, too noisy to resolve that |

So on current main the cache pays where items are put into containers
outside a pickup scope: AIM moves, activities filling containers, crafting
output, NPC hauling, and building bases.

### Container fill (in-process A/B, weights identical)

`perf_item_weight_cache_fill`, `put_in` N items into one container:

| N | cache off | cache on | |
|---:|---:|---:|---:|
| 500 | 21.8 ms | 13.4 ms | 1.6× |
| 1000 | 97.0 ms | 51.9 ms | 1.9× |
| 2000 | 576 ms | 286 ms | 2.0× |
| 4000 | 2,710 ms | 1,525 ms | 1.8× |

(On the earlier base, f9ebf895: 2.0× at all four sizes.)

### Per-insert latency and invalidation bursts

`perf_item_weight_cache_insert_latency`: 1000 `put_in`s into a container
already holding 2000 items, 3 interleaved reps; the "invalidate /50" rows
change an unrelated item's charges before every 50th insert, which invalidates
every cache (the worst case: the next insert re-weighs the whole pocket).

| case | total ms (3 reps) | p50 µs | p95 µs | p99 µs | max µs |
|---|---|---:|---:|---:|---:|
| cache off | 1013 / 933 / 943 | 948–969 | 1184–1468 | 1311–1848 | 1830–2971 |
| cache on | 531 / 546 / 512 | 512–530 | 649–716 | 738–833 | 1802–3385 |
| cache off, invalidate /50 | 945 / 930 / 942 | 951–965 | 1174–1203 | 1279–1482 | 1803–2598 |
| cache on, invalidate /50 | 523 / 517 / 526 | 478–534 | 679–715 | 886–935 | 2065–2687 |

Medians and p95/p99 roughly halve. An invalidation costs one full re-weigh,
which is what every insert costs with the cache off. It shows as a few
slower inserts (p99 886–935 vs 738–833 µs), not as a spike above the uncached
cost. The max is dominated by allocator/OS noise in both modes (same range).

### Earlier, on main f9ebf895 (before main's scoped pocket sums)

Pickup `i_add` N onto a backpack, N=16000: main 22.0 s, cache off 23.7 s, cache
on 17.1 s; per-item `i_add` with 16000 carried 3.14 → 2.42 ms. Main's
`pocket_sum_cache` now covers that path.

## What still makes filling a pocket O(N²)

After this change, `Character::i_add` with 12,000 items carried spends its time
in: `item_pocket::remaining_volume` (re-summing contents volume, 34%),
`best_pocket_in_contents` (walking every contained item's pockets, 29%), and
`restack` inside `add` (17%). The same epoch mechanism could cache
`contents_volume()`, but volume reads many more inputs (phase, frozen state,
fill state of soft containers, `volume` vars, collapsed volume…), so it needs
its own audit.
