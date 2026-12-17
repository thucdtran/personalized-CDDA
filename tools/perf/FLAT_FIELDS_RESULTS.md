# Flat fields: results (FLAT_DATA.md's recommendation, done in sequence)

Branch `claude/perf-flat-fields`, built on `claude/kind-maxwell-wrs7lx` plus the
study (`claude/perf-flat-data`, FLAT_DATA.md). Every change is exact: same scan
order, same world-RNG draws in the same order, same state after every turn.
No game rule changed. Timings are CPU time of the main thread, **unprofiled**,
on the shared 4-core VM (±10–15% between processes; A/B numbers come from one
process where possible).

## Step 1: fire fuel summary

### What changed

A burning tile walked every item on it every turn (`will_explode_in_fire()`,
then `burn_item_in_fire()`). Items that are *inert* take no burn, add no fuel
or smoke, draw no random numbers and are left untouched, so the fire now walks
a per-tile list of the other items (`src/fire_fuel.h`).

- **Inert** (`item_fire_inert()`, `item_degrade.cpp`): no corpse, no craft
  data, not liquid; the type can't explode in fire, isn't counted by charges,
  isn't liquid, and its cached per-type burn result (the cache
  `item::burn_amount()` already reads) is zero burn, fuel and smoke at
  intensities 1–3. That is exactly the case where `burn_amount()` returns 0
  from the cache without touching the `fire_data`. Verified against the code:
  for such items `burn_item_in_fire()` returns `took_burn = false` and
  changes nothing, and neither `will_explode_in_fire()` nor `burn_amount()`
  draws from the RNG. Charges, damage, burnt, temperature and contents can't
  make an inert item burn (count-by-charges types are never inert; melting
  returns an item to its type's phase, which isn't liquid for an inert type).
- **Summary** per tile (`fire_fuel_tile`, stored per submap): the non-inert
  items as colony iterators in colony order, and whether anything on the tile
  can explode (then the fire runs its original walk for that tile).
- **The walk** (`field_processor_fd_fire`): jumps from candidate to candidate
  and does exactly what the original loop does for each, including the
  `2 × intensity` destruction cap. When a burnt item spawns burn products
  (which may land after the cursor in the colony, where the original loop
  would meet them), it continues by walking the colony itself from the
  cursor, exactly like the original.

### Invalidation (derived cache, never saved)

A tile's summary is reused only if both of these are unchanged since it was
built:

1. **The tile's item stamp** (`submap::item_stamp()`): a value never used
   before is written on every *non-const* access to the tile's colony
   (`submap::get_items()`), i.e. under every `i_at()`, `add_item`,
   `add_item_or_charges`, `spawn_item(s)`, `i_rem`, `i_clear`, `map_stack`
   insert/erase, item_location removal, and on submap load, revert, merge
   and tile swaps (the only code that writes the colony arrays directly).
   This is complete by construction: the colonies are private to `submap`
   and only reachable through `get_items()`. It over-invalidates (a
   read-only caller using the non-const overload renews the stamp too); the
   readers that run every turn on burning tiles were moved to const access
   (`maptile::get_item_count()`, `map::flammable_items_at()`). The one gap
   would be a mutable colony reference or `map_stack` held across a fire
   turn; no member or long-lived holder of one exists (checked by grep).
2. **The item key epoch** (`item_fire_key_epoch`), for in-place changes that
   no stamp sees (an item reached through an `item_location` or a pointer).
   Inertness reads only the type, corpse, craft data and liquid phase, all
   private to `item` except `type`, whose only writers are item's own
   constructors and `convert()`. The epoch advances in `item::convert()`,
   `item::set_mtype()`, `item::deserialize()`, and in item's assignment
   operators when the assignment changes one of those four (an empty base
   class, `item_assign_hook`, whose assignment runs first inside item's
   defaulted assignment, while both items still hold their old values); and
   when the per-type burn cache is cleared.

Vehicle cargo: fire doesn't walk it (only damages the part); cargo spilled
by a destroyed part reaches the tile through `add_item` (stamp).

Kill switch: `CATA_NO_FIRE_FUEL_SUMMARY=1` (also off whenever
`fire_fast_paths` is off). `CATA_FIRE_FUEL_VERIFY=1` rebuilds every reused
summary and compares (debugmsg on a difference); the tests run with it.

### Equivalence

`tests/fire_fuel_summary_test.cpp` (`[fire][fire_fuel]`):

- a 16×16 burning block with a mixed item load (inert metal, stone, glass;
  wood, cloth, food some frozen, bottled water, charcoal, lamp oil, corpses,
  dynamite), wind 20, half under a roof, 40 turns; mid-run it converts an
  inert item to wood in place, assigns a t-shirt over another, makes a third a
  corpse (all through held pointers, behind the stamp's back), adds and
  removes items. Off vs on (with and without the verify mode): **every
  item on every tile (serialized, in order), every field entry, scent and the
  next world roll identical after every turn**;
- the 4×4 burning city with 4 inert items per burning tile, 30 turns, same
  checks;
- sanity: inert types really burn to nothing at intensities 1–3 (contained or
  not), the epoch moves on key-changing assignment and `convert()`, and not on
  same-key assignment.

The test has teeth: with the epoch check removed, it reports the 3 stale
summaries on the 3 planted tiles and the item lists diverge (checked, then
restored).

Whole game: `[determinism]` (200 turns of `game::do_turn()`: fire, smoke,
animals, cars) gives byte-identical digests with the summary on and off, and
`perf_city_game_turns` (40 `do_turn()`s in the 10×10 burning city, seed 11)
ends on the same next roll both ways.

Suites (all pass): `[field]` 23 cases, `[fire]` 23, `[map]` 30, `[vision]` 90,
`[shadowcasting]` 31, `[vehicle]` 136, `[item]` 143, `[light]` 10,
`[smooth_lighting]` 55, `[light_color]` 27, `[save]` 8, `[scent]` 4, every
test whose name contains `field` (40) or `fire` (31). (`[lightmap]` and
`[savegame]` match no test in this tree; `[light]` and `[save]` are the
nearest.)

### Time saved

`perf_flat_fuel_summary`, 10×10 burning city after 10 turns, `process_fields()`
CPU median in alternating blocks of 10 turns in one process (the first turn
of each "on" block rebuilds every summary, because the original walk's
`i_at()` renews every stamp, and is left out):

| inert items added per burning tile | items on burning tiles (not inert) | summary off | summary on | saved |
|---:|---:|---:|---:|---:|
| 0 | 25.4k (25.3k) | 21.8 / 25.4 / 24.2 | 22.2 / 25.6 / 25.8 | −0.4 / −0.2 / −1.6 (noise, small upkeep) |
| 8 | 85.4k (25.3k) | 31.0 / 29.3 / 31.1 | 27.8 / 25.4 / 27.4 | **3.2 / 3.8 / 3.7** |

So about **−3.5 ms per turn per 60k inert items** on burning tiles (the
study's estimate was −4 to −6 ms from the walk alone). Summaries were reused
in 96% of fire turns (205k reuses, 8.4k rebuilds over 30 turns). In the
synthetic city without added inert items, and in the 40-turn game run
(`perf_city_game_turns`: 22.4–28.9 ms/turn both ways, run-to-run noise
larger than any difference), there is nothing to skip: every item there is
2x4s or ash. The user's save (~75k items on ~7.2k burning tiles, mostly
metal, glass and stone after hours of burning) is the case it is for; its
share of inert items isn't measured.

What remains in the fire item walk is the burnable items themselves
(`burn_amount()`'s flag and corpse checks on 2x4s: ~10% of `process_fields`).
