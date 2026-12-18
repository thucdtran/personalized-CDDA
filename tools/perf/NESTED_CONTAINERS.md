# Nested containers in bulk (MREs on shelves)

Upstream #50932: shelves of sealed MREs freeze the game for 5–10 s on entering
the area, and half a day of crafting next to them takes minutes instead of
~10 s. Branch `claude/perf-nested-containers`, on `claude/kind-maxwell-wrs7lx`
@ 5f0d5921. Release build with frame pointers, 4 vCPUs, shared machine.

## Scenes (`tests/perf_bench_test.cpp`, `bench_mre`, hidden)

```bash
./tests/cata_test bench_mre                     # all scenes
CATA_BENCH_ONLY=mre_load,mre_load_empty ./tests/cata_test bench_mre
```

2,000 MREs from the game's own `MRE` item group (fixed seed) on 40 display
racks next to the avatar, 50 per rack. Each MRE is a sealed package holding
sealed bags, a plastic bag and zipper bags with food inside: three levels, about
25 items per MRE, ~50k items in all. `CATA_BENCH_MRE_COUNT` changes the number.

| id | what |
|---|---|
| `mre_load` | the bubble's submaps dropped and loaded back from the save a day later (entering the area: read + catch-up), median of 5 |
| `mre_load_empty` | the same with the racks empty: the MREs' share is the difference |
| `mre_items` | `map::process_items()` alone per turn, 1,200 turns after a 600-turn warm-up (mean, p50/p95/p99/max) |
| `mre_wait_8h_wall` | 8 hours of waiting next to them (`CATA_BENCH_WAIT_HOURS`), plus per-turn tail |
| `mre_craft_turn` | crafting a scavenged anvil next to them (the `craft_20k_turn` craft, MRE racks instead of the 20k pile) |

## What it costs in the fork (before this branch; single runs)

| scene | 2,000 MREs | without them |
|---|---|---|
| entering (`mre_load`) | 1,228 ms | 166 ms (racks empty) |
| `process_items` per turn | 0.034 ms (p99 0.06) | 0.0003 ms |
| 8 h of waiting | 6.0 s (0.21 ms/turn) | 4.2–4.4 s (1 MRE) |
| crafting the anvil (37k turns) | 8.0 s (0.22 ms/turn) | 6.2 s (10 MREs) |

Earlier fork work already removed most of upstream's per-turn cost (weight
cache, pocket sum cache, lazy watertight check, heat-scan memo): waiting and
crafting next to 2,000 MREs costs +0.06 ms per turn, about 1.5–2 s over 8 hours
or a 10-hour craft, nowhere near minutes. What is left of the issue is the
freeze on entering: ~1.06 s for 2,000 MREs.

### Where entering goes (perf, timed loads only)

Almost all of it is reading items from the save (`mapbuffer::unserialize_submaps`
92%): JSON parsing 21%, `item::io` 28% (member lookups, `item::convert` on
the type), and `item_contents::combine` 17%, which puts the saved contents
back into the pockets rebuilt from the item type. Inside `combine`:

* **deep copies, once per nesting level.** `combine` copies each saved item into
  its pocket, contents and all, and the copy is thrown away right after. An item
  three levels down is copied three times. ~25% of `combine`.
* **`pocket_data::volume_capacity()` scans every item type** for an
  ammo-restricted pocket (the MRE's matches): `Item_factory::find` with a
  `std::function` over ~5k types, on every load of a box of matches. ~33% of
  `combine`, 5.6% of the whole load.
* **`item::length()` twice** in `item_pocket::is_compatible` (it walks the
  item's contents each time). ~25% of `combine`.

Item processing per turn (the waiting scene, `process_items` is 22% of the turn
with the MREs): the temperature update of the ~37 food items due each turn
(`calc_temp` → `weight()` reading item vars, the heat scan), then
memory-bound bookkeeping (pocket-chain spoil multipliers, `get_for_processing`,
furniture/terrain flags). Spread thin; nothing worth a cache across turns.

## Changes (exact; `CATA_NO_NESTED_LOAD_FASTPATH=1` restores the original code)

`src/nested_load_fastpath.h`. Nothing is remembered between calls.

1. **Move, don't copy, in `item::deserialize`** (`item_contents::combine_moving`,
   `item_pocket::insert_item( item && )`): the read contents are moved into the
   pockets. A failed insert leaves the item where it was, so the fallback paths
   (mismatched pockets, items that no longer fit, migration pockets) copy as
   before.
   *Item uids:* copying an item draws a fresh uid from the global counter for it
   and everything inside it; moving keeps them. The original load therefore
   renumbers nested items at every level. To stay exact, each moved item draws
   new uids for itself and its contents in exactly the copy constructor's order
   (`item::renumber_uids_as_copied`: components, pockets' items, additional
   pockets, then the item itself), so the same uids are drawn in the same order.
2. **`item::length()` once** in `item_pocket::is_compatible`.
3. **Ammo pocket size check without the type scan** (`pocket_data::volume_fits`):
   on load (`_can_contain` with `ignore_contents`), when the item's own ammo type
   is one the pocket takes, its own term of the maximum in `volume_capacity()`
   is a lower bound; if the item fits that, it fits. Otherwise the full scan
   runs as before.

The switch is registered in `src/perf_switches.cpp` (Debug menu → Info →
Performance switches, takes effect at once) and listed in [SWITCHES.md](SWITCHES.md).

## Equivalence

`tests/nested_containers_equivalence_test.cpp`, tag `[nested_containers]`,
in the normal suite (3 cases, ~64.6k assertions):

* `nested_load_items_match_reference`: 60 MREs, a loaded pistol, a backpack of
  nested things (water bottle, an MRE), an anvil forced into a plastic bag (loads
  into a migration pocket) and a magazine forced to 400 rounds (falls back to the
  full scan): each serialized, loaded on both paths, compared as full JSON
  (uids drawn during the load written relative to the counter), weight,
  volume, item count, and number of uids drawn.
* `ammo_pocket_volume_fits_matches_capacity`: every ammo-restricted pocket of
  every item type × every ammo type it takes × volumes around the item's own
  term and the capacity: `volume_fits` == `vol <= volume_capacity()`.
* `nested_load_submap_matches_reference`: two submaps of MRE racks stored the
  way the save does and loaded back on both paths (and again on the original
  path): identical JSON and uid draws.

With the uid renumbering removed, the first and third cases fail.

## Measurements

Interleaved A/B on one binary (`CATA_NO_NESTED_LOAD_FASTPATH=1` vs default),
5 rounds each, median [min–max] over rounds:

| scene | original | fast | change |
|---|---|---|---|
| `mre_load` (ms) | 1,228 [1,224–1,266] | 1,112 [1,085–1,134] | **−9.4%** (ranges don't overlap) |
| MREs' share (`mre_load` − `mre_load_empty`) | 1,062 | 943 | **−11%** |
| `mre_load_empty` (ms) | 166 [162–169] | 169 [165–180] | none (inside spread) |
| `mre_items` (ms/turn) | 0.035 [0.034–0.035] | 0.035 [0.034–0.036] | none (not touched) |
| `mre_wait_8h_wall` (s, 3 rounds) | 5.38 [5.31–5.59] | 5.33 [5.23–5.51] | none (not touched; −1% inside spread) |
| `mre_wait_8h_turn` p99 (ms) | 0.305 [0.302–0.365] | 0.300 [0.289–0.319] | none |
| `mre_craft_wall` (s, 3 rounds) | 2.82 [2.76–2.92] | 2.80 [2.77–2.83] | none (same 20,578 turns) |

The craft ran after the wait scene in the same process and took 20,578 turns
there (37,083 when run on its own); both sides of the A/B are the same run.
With `--mods=magiclysm,mindovermatter,xedra_evolved`: `mre_load` 1,058 ms (fast),
`mre_load_empty` 164 ms; the equivalence tests pass (74.6k assertions).

Full suite (`./tests/cata_test --rng-seed 1`): 2,426 of 2,427 pass; the one
failure is the known `available_reloadables`.

## Not done

* The rest of the load is generic item reading: JSON parsing (23% after the
  change) and `item::io` member lookups (31%). Not specific to containers.
* `item::convert` during `item::io` copies the fresh item to rebuild its
  pockets (~6% of the load). Exact skipping is possible (one uid must still be
  drawn) but worth ~2.5%; left alone.
* Per turn: what remains (+0.06 ms per turn for 2,000 MREs) is the 10-minute
  temperature update of each food item and memory-bound bookkeeping. A cache
  across turns could skip sealed items' rot, but their temperatures still move
  with the weather; no branch `-e` was made since nothing big needs one.
