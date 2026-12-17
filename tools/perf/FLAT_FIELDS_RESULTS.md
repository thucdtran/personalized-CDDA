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

## Step 2: flat field store with the EXACT kernel

### Design as built, and where it differs from FLAT_DATA.md §3.1

- **Per-submap blocks, not per-level planes.** Submaps own their fields:
  they move in and out of the bubble on every map shift, live on in the
  mapbuffer, and tinymaps (mapgen, NPC planning) reach the same submap
  objects. Planes owned by the map would need an export/import on every
  shift and would be invisible to tinymaps. So each submap holds a
  `field_block` (`src/field.h`): per field type present in the submap a
  *slot* with SoA arrays `field_plane_data` (intensity, age, decay turn,
  alive; 144 tiles each), plus a 64-bit type mask per tile (bit = slot,
  slots kept in type-id order, so walking the bits is the `std::map`'s
  order). Tiles are numbered in the game's scan order (local x, then y), so
  a block is FLAT_DATA's "contiguous run of 144 tiles" and a level is the
  submaps' blocks side by side.
- **`field` / `field_entry` keep their API; no call site changed** (two
  spelled-out `std::map` iterator types in `submap.cpp` became
  `field::iterator`). A block also keeps one `field_entry` object per entry,
  at a fixed address, so the ~130 places holding `field_entry *` /
  `field_entry &` work unchanged; such an entry's accessors read and write
  the block's arrays (`field_entry::home`), the field loop reads the arrays
  and never touches the objects. Pointers stay valid exactly as long as a
  `std::map` node's would (until the entry is removed).
- **Causer side table**: `field_entry::causer` moved to a table keyed by the
  entry's address (set on few entries: fire, some attacks); copies copy it,
  destruction drops it. `sizeof( field_entry )` 64 → 40 bytes (it also carries the block pointer).
- **Iteration semantics kept**: type-id order; an entry added during the
  walk is visited if its type comes later; removing the current entry with
  `remove_field( it++ )` works; the iterator carries the current type id, so
  it survives slots being added or dropped meanwhile.
- **Copies are snapshots**: copying a `field` (e.g. `field fields_here =
  here.field_at( p )`) copies its entries into the copy's own `std::map`;
  `maptile_soa` copies (revert submaps) get no block. Assigning into a block
  field keeps its storage.
- **Kill switch `CATA_NO_FLAT_FIELDS=1`**: submaps keep their fields in the
  original `std::map`s and the field loop runs the original code. Each
  `field` supports both storages, and `submap::set_flat_fields( bool )`
  converts a submap in place (every value, decay timer and causer kept), so
  tests run both from one state in one process.
- **Save format unchanged**: `submap::store()` / `load()` go through the
  `field` API as before.
- 64 field types per submap at most (a debugmsg beyond that; the game has
  ~100 types in all, a submap typically holds a handful).

### The EXACT gas kernel (stage a: gas processors and hot air)

`map::process_fields_in_submap()` on a block-backed submap:

- skips tiles by their mask word instead of touching 144 `field` objects
  (in a block the mask is non-zero exactly when the field's displayed type
  is set, which is what the original test asks);
- for an entry whose type's only processor is `spread_gas` (hot air 1–4,
  smoke, dust, splinters, toxic gas, ...), does `spread_gas_fast()`'s steps
  up to the spread roll (scent, outdoor ageing, shelter, local wind, the
  roll) and `field_entry::do_decay()` directly on the slot's arrays; an
  entry that passes its roll (≈1 in 10) continues in the original
  `spread_gas_fast()` code (`gas_move_request`), whose neighbour tests read
  the arrays too (`map::gas_can_spread_to()`);
- everything else (fire, acid, electricity, vents, spawns, slime,
  radiation, wandering fields, newborn and dead entries) runs the original
  code on the entry objects, in the same position of the same scan.

Fire's hot air is gas added through `map::add_field()`; it lands in the
blocks and is then processed by the kernel. `creature_in_field()` when gas
is added on the player's tile runs where it always did (inside
`map::add_field()`), so stage (d) needed nothing special; the creature
scene below checks it, with monsters too.

**Terrain facts**: gas passability (move cost > 0 or PERMEABLE, terrain plus
furniture) is a per-submap bitset (`submap::gas_passable()`), rebuilt when
the submap's terrain stamp changes. The stamp is renewed by every write to
terrain or furniture: `set_ter`, `set_furn`, `set_all_ter`, `set_all_furn`,
`ensure_nonuniform`, load, revert, merge, rotate. `ter`/`frn` are private
to `submap`, so this is every change (same argument as the item stamp in
step 1), including map shifts (the facts travel with the submap) and
mapgen. Outside is read from the map's existing `outside_cache` (the same
read `map::is_outside()` makes). Shelter and local wind are **not** cached:
they're computed per entry as before (only for entries above intensity 1),
so no vehicle-movement or weather invalidation is needed; shelter's vehicle
lookup is skipped when indoors or underground decides it (the same boolean,
`veh_at()` has no side effects). Check: with `CATA_FLAT_FIELDS_VERIFY=1`
(set by the tests) every fact used is compared with a fresh computation,
and the tests also compare every bubble tile's fact after every turn.

**Batched `on_field_modified()`** (`src/field_batch.h`): during one
`process_fields()` pass a tile's repeated notifications with flags it
already had are skipped (everything the function does is idempotent except
the field revision); each level notified takes one more new cache
generation when the pass ends, so the revision is newer than anything seen
during the pass.

### Equivalence

`tests/flat_fields_equivalence_test.cpp` (`[field][fire][flat_fields]`):
each scene built from a fixed seed, run on the original storage twice (the
scene must replay exactly, else the comparison means nothing) and on flat
fields; after every turn: every field entry on every level (type,
intensity, alive, age, **decay timer**, causer), scent, the transparency
and outside caches (rebuilt incrementally every 5 turns), the avatar's and
every monster's hit points and effects, the next world roll; plus every
terrain fact against a fresh computation.

| scene | turns |
|---|---:|
| 6×6 burning city (fire, hot air, smoke, dust) | 30 |
| 4×4 burning city, wind 35 | 30 |
| a room with a cellar below and an open floor above, smoke and toxic gas falling through holes and rising; at turn 8 a wall opens, a hole closes, a table appears | 40 |
| avatar and monsters standing in smoke, tear gas and toxic gas, full `game::do_turn()` | 20 |
| acid (falling, on two levels), blood, electricity, dust next to the fires | 30 |
| 6×6 city with every bubble submap saved (`submap::store`) and loaded (`submap::load`) at turn 12 | 25 |

Plus `flat_fields_storage_matches_map`: 20,000 random operations (add,
remove, find and modify, walk while adding and removing, copy, assign,
clear, storage conversion) on four block fields and four `std::map` fields
side by side; contents, order, displayed type and count identical after
each.

All identical. Whole game: `[determinism]` (200 `do_turn()`s) gives the same
digest file with flat fields on, off, and from the step-1 binary; the
burning-city digests of `perf_fields_city` (10×10 calm, 4×4 and 10×10 wind
30) are the same as before step 2.

### Stage (b): fire lookups

`maptile::find_field()` (fire's neighbour checks for fire, smoke, hot air)
and `field::add_field()` on an existing entry (hot air: 5 adds per fire per
turn, nearly all onto existing entries) answer from the block's arrays
without touching the field or entry objects; the causer flag moved into
the arrays too, so only setting or dropping a real causer touches an entry.
Same values, same order.

### Stages (c) and (d)

Acid, electricity, vents, spawns, slime, radiation, wandering fields and
every other non-gas processor run their original code on the entry
objects, which read and write the arrays through `field_entry`'s
accessors; `creature_in_field()` runs where it always did. Covered by the
"rare fields" and "creatures in gas (do_turn)" scenes and by the existing
suites; no separate kernel was written for them (rare per turn, as the
study expected).

### Time saved (step 2)

Same process, alternating blocks of 10 turns between the original storage
and flat fields (`submap::set_flat_fields()` converts the bubble; both
give identical states, so the run continues exactly). CPU median per turn,
**unprofiled**, 3 runs each:

| measurement | original storage | flat fields | ratio |
|---|---:|---:|---:|
| `perf_fields_city`, 10×10, gas only (fires put out after warm-up): `process_fields()` | 4.54 / 4.41 (stage a: 4.96 / 4.07 / 4.38) | 2.47 / 2.58 (stage a: 2.87 / 2.40 / 2.60) | **0.54–0.59** |
| `perf_fields_city`, 10×10 with fire: `process_fields()` | 28.4 / 25.9 / 25.3 | 27.0 / 23.1 / 22.4 | **0.89–0.95** (−1.4 to −2.9 ms) |
| `perf_city_game_turns`, 10×10 burning city, whole `game::do_turn()`, 80 turns | 26.8 / 26.0 / 25.0 | 25.8 / 23.8 / 23.3 | **0.92–0.96** (−1.1 to −2.1 ms) |

The study's prototype (`perf_flat_fields`, EXACT on per-level byte planes,
outside the game) runs the gas-only scene in ~1.0–1.2 ms against the game's
4.1–5.5 ms; the in-game kernel reaches ~2.5 ms. The rest of the gap: the
in-game kernel still goes through the per-entry loop shared with every
other processor (iterator, type lookups, probes), its planes are per
submap with int32 intensities rather than per-level bytes, and entries that
pass their spread roll continue in the original object-based spread code.
With fire, 57% of `process_fields()` is fire's own logic, of which item
burning (`burn_amount()`'s flag and corpse checks on burnable items) is a
third; flat storage doesn't touch that.

What was **not** done from the brief, and why:

- **Per-level planes**: per-submap blocks instead (see Design); the scan
  order and RNG draws are the same.
- **Terrain facts for shelter, wind, can-fall/can-rise**: not cached. Shelter
  and wind are computed per entry as before (only for entries above
  intensity 1, ~a third), and the fall/rise test only for the ~10% that
  pass their spread roll, so caching them would save little and need
  vehicle-, weather- and two-level invalidation; gas passability (asked for
  up to 10 neighbours of every spreading entry) is the one fact cached.
  Outside comes from the map's existing `outside_cache`.
- **Kill switch scope**: `CATA_NO_FLAT_FIELDS` is read at startup; the
  storage of an existing submap changes only through
  `submap::set_flat_fields()` (tests, perf A/B).

No game rule had to change; every comparison above is exact.

Test flake, found and fixed (test pollution, not a flat-fields
difference): `flat_fields_are_equivalent` failed a scent comparison for
some seeds (`--rng-seed 6` reproduced it every time, even run alone). In
both cases the **first** original-storage run of the `do_turn` creature
scene differed from the second original-storage run, so the harness wasn't
replaying; the flat run matched the second. Two pieces of state survived
between runs: `scent_map::reset()` clears the scent grid but not its
"player last moved" tracking (which decides whether scent updates at all),
and the avatar's own `scent` strength (it drifts by one per turn towards its
norm; `clear_avatar()` leaves it). The scene build now gives both a fixed
start. After the fix: `./tests/cata_test --rng-seed N "*field*"` (43 test
cases, default order) passes for N = 1–14, including 5 and 6, which failed
before.

### After merging main (d53595c2+), hot-air adds on the arrays

`map::create_hot_air()` now applies the common case (a puff onto an existing
hot-air entry without a causer) straight to the slot's arrays, without the
field object; anything else goes through `field::add_field()` as before.

Same-process A/B, alternating blocks of 10 turns, CPU ms per turn,
**unprofiled**, 3 runs (40 turns per side each):

| scene | storage | p50 | p95 | p99 | max |
|---|---|---:|---:|---:|---:|
| 10×10 city, gas only, `process_fields()` | std::map | 4.54 / 4.66 / 4.30 | 5.67 / 9.05 / 5.81 | 10.4 / 13.7 / 9.3 | 10.4 / 13.7 / 9.3 |
| | flat | **2.52 / 2.52 / 2.38** | 3.42 / 4.06 / 3.18 | 4.74 / 5.06 / 3.27 | 4.74 / 5.06 / 3.27 |
| 10×10 city with fire, `process_fields()` | std::map | 26.2 / 27.7 / 27.6 | 28.8 / 34.5 / 30.7 | 28.9 / 34.9 / 30.9 | 28.9 / 34.9 / 30.9 |
| | flat | **22.7 / 25.2 / 24.2** | 24.8 / 29.0 / 26.0 | 24.9 / 30.2 / 26.2 | 24.9 / 30.2 / 26.2 |
| 10×10 city, whole `game::do_turn()` | std::map | 25.7 / 30.7 / 30.1 | 32.7 / 43.7 / 33.4 | 33.7 / 46.1 / 33.9 | 33.7 / 46.1 / 33.9 |
| | flat | **24.2 / 28.0 / 27.9** | 26.1 / 34.2 / 32.2 | 26.3 / 34.3 / 33.5 | 26.3 / 34.3 / 33.5 |

Ratios: gas 0.54–0.56; with fire 0.87–0.91 (−2.5 to −3.5 ms, larger than
the run-to-run spread of the medians within each side); whole turn −1.5 to
−2.7 ms. Tails drop with the medians; no added periodic spikes (the block
storage has no deferred or periodic work; slots are allocated when a field
type first appears in a submap). Digests: `[determinism]` identical with
flat fields on and off; `perf_fields_city` 10×10 calm `cc069ec652c41074`
and wind 30 `19969df9f4e14509`, the same as before step 2.

### Budget: where the remaining time goes (flat fields on)

Profile of whole `do_turn()`s in the 10-house burning city (2 kHz
cpu-clock, scaled to the unprofiled 31.5 ms median), ms per turn:

| bucket | ms | what moving it onto arrays would take | est. saving | exact? |
|---|---:|---|---:|---|
| fire: burning items (`burn_amount()`'s UNBREAKABLE flag and corpse checks on burnable items) | 7.7 | item-side, not field storage: memo per candidate in the fuel summary, with an epoch for item flag changes | 2–3 | yes |
| fire: other logic (processor self 4.0, RNG 1.7) | 6.6 | tile flags from terrain facts; the draws stay | 1–1.5 | yes |
| gas loop and kernel (hot air, smoke, dust; decay; newborn) | 4.1 | prototype-style pass over per-level arrays (no iterator or type lookups; dense planes) | 1.5–2 | yes |
| hot-air creation (10 rolls + 5 adds per fire) | 2.9 | done above for existing entries | (in the table above) | yes |
| gas spread continuation (≈10% of entries) | 1.8 | already array-based neighbour tests (0.7); `valid_move` up/down (0.3) needs a two-level terrain fact; the spread itself (0.4) on arrays | ~0.7 | yes |
| fire neighbour lookups | 1.3 | neighbour index tables + mask reads | ~0.8 | yes |
| transparency cache, field part (`get_intensity_level()` per entry) | 1.1 | from type masks and intensity planes | ~0.8 | yes |
| `on_field_modified()` | 0.6 | per-level commit after the pass | ~0.3 | yes |

Not started: the prototype-kernel port (per-level dense planes, one pass,
commit-back). The continuation that the study's port would replace is
already mostly on the arrays; what remains in the gas bucket is the
per-entry loop and the per-submap layout.

### Step 2 (d'): transparency cache from the arrays

`map::build_transparency_cache()` reads a block-backed submap's fields from
the tile's mask bits and the slots' intensity arrays (same entries, same
type order, so the same float products) instead of walking `field` objects
and touching every entry. Own switch: `CATA_NO_FLAT_TRANSPARENCY=1`
(also off whenever flat fields are). Checked by `[flat_fields]` (compares
the transparency cache every 5 turns in every scene), `[vision]`, `[light]`,
`[shadowcasting]`; `[determinism]` digest identical with the switch on and
off. Profile share of the transparency build in whole turns (profiled,
2 runs): 6.0% → 5.4% and 8.2% → 6.8%, about −0.5 to −0.7 ms per turn.

A/B recipe for this step (separate processes, the switch is read once):
`CATA_NO_FLAT_TRANSPARENCY=1 ./tests/cata_test --rng-seed 11 "perf_city_game_turns"`
vs the same without the variable.

## Batch C

### C1: UNBREAKABLE as a hot flag (fire: burning items)

`item::burn_amount()` asked `has_flag( UNBREAKABLE )` (the type's flags,
then the inherited-flag cache, then the item's own flags: three set
lookups) for every burnable item on every burning tile every turn.
UNBREAKABLE is now a hot flag (`hot_flag_bit::UNBREAKABLE`), so the item's
combined hot bits (type bits | own bits | inherited bits) answer it.
Those bits are kept by every writer of item flags (`set_flag`,
`unset_flag`, `unset_flags`, `heat_up`, deserialize, the inherited-flag
rebuild, the type's finalize), the same mirror `is_corpse()` already relies
on. Switch: `fire_fast_paths::hot_unbreakable` (`CATA_NO_HOT_UNBREAKABLE=1`
at startup).

Checks: `hot_flag_bits_unbreakable_agrees_with_has_flag` (type flag, set,
copy, unset, unset_flags, save/load); `[fire]`, `[fire_fuel]`, `[field]`,
`[flat_fields]`, `[item]`, `[flag]` pass; `[determinism]` digest identical
with the switch on and off; `perf_fields_city` 10×10 digest
`cc069ec652c41074` unchanged.

A/B, same process, blocks of 10 turns switch off / on, `process_fields()`
in the 10×10 burning city, CPU ms, **unprofiled**, 3 reps (40 turns per
side each):

| | p50 | p95 | p99 / max |
|---|---:|---:|---:|
| off | 21.76 / 22.00 / 21.55 | 26.9 / 24.8 / 22.7 | 31.2 / 24.9 / 23.2 |
| on | **19.47 / 19.56 / 19.51** | 22.6 / 23.2 / 20.5 | 22.9 / 24.9 / 20.6 |

−2.0 to −2.4 ms at p50 (0.89–0.905), outside the spread between reps.

`CATA_PERF_SWITCH_ALTERNATE=hot_unbreakable CATA_PERF_CITY_SIZES=10 CATA_PERF_CITY_TURNS=80 ./tests/cata_test "perf_fields_city"`
