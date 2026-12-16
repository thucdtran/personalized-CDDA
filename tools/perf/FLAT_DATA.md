# Flat (data-oriented) fields and items: what they would buy, and the 20 ms question

Branch `claude/perf-flat-data`. Investigation with a prototype; nothing in the
game changed. Prototype: `tests/perf_flat_data_test.cpp` (hidden,
`[.][perf][flat]`).

## Short answer

- **Fields, flat and EXACT: 3.6–3.8× faster for gas, bit-identical.** The
  prototype runs the game's gas rules on per-level arrays, drawing the same
  world-RNG numbers in the same order. In the 10×10 burning city (gas only,
  ~42.5k entries) it takes **1.39–1.43 ms per turn against 5.0–5.4 ms** for
  `map::process_fields()`. Every entry (type, intensity, alive, age, decay
  timer), the scent map and the next world roll are identical after every
  one of 40 turns, in 3 of 3 runs, and with wind. The earlier finding that
  "exact work is nearly used up" was about reshaping storage *per tile*;
  removing the per-tile indirection altogether is what pays.
- **Fields, RELAXED (counter RNG, Jacobi, threads): little on top.** Wall
  1.06–1.16 ms on 4 threads (4.5–5.0× vs today) against 1.39 ms for EXACT on
  one thread. Results are identical for 1, 2 and 4 threads and statistically
  close to today (mass and tile count per gas type within ~1%). Once the
  data is flat the work is too small to be worth a rule change.
- **Fire: a per-tile fuel summary is exact and removes most of the item
  walk.** With ~79k items on 8k burning tiles (the save has ~75k on 7.2k),
  touching every item costs **5.0–7.5 ms per turn**; walking only the items
  that can burn or explode costs **1.0–1.8 ms**. Inert items (metal, stone)
  draw no random numbers and are left untouched, so skipping them changes
  nothing.
- **Items: no full rewrite.** Derived per-tile summaries with generation
  counters for the hot read-only questions (burn candidates, type counts,
  active flags), objects stay the truth.
- **20 ms on this VM: not reachable, not even with relaxed rules.** Best
  EXACT plan ≈ 64 ms (0.69× today), ≈ 52 ms if reachability's visit order is
  shown not to matter. Best RELAXED plan ≈ 45–48 ms (≈ 0.5×). About 30 ms is
  work flat data does not touch: monsters 9.2, lighting ~10, draw 3–6, other
  and EOCs 6.5, item processing 2.5. On a Mac with cores ~2× faster than this
  VM (an assumption, not measured), today's turn would be ~46 ms, the EXACT
  plan ~26–32 ms and the RELAXED plan ~23–24 ms. 20 ms there would need the
  relaxed plan *and* new work on monsters, lighting and draw.
- **Recommended:** (1) fuel summary for fire, exact, about −5 ms; (2) flat
  field store with the EXACT kernel, about −15 to −20 ms across gas, hot air,
  fire lookups and the transparency cache; (3) skip RELAXED fields. The next
  big levers after that are outside fields (reachability ordering decision,
  monsters).


## 1. Scene, method, and what "today" means

The turn-time numbers are the user's burning-city save on this 4-core VM
(~7,200 burning tiles holding ~75k items, ~29k hot-air tiles, 137 monsters):
110 ms per turn originally, **92.8 ms** on `claude/kind-maxwell-wrs7lx`.

| bucket | ms/turn today |
|---|---:|
| fire, including burning items | 21 (burning items ~9, other fire logic ~9, hot-air creation ~3.5) |
| gas and other fields | 18 (spread_gas ~7) |
| light and sight | 13–16 (lightmap 4.9, sunlight 2.6, visibility vars 2.5, transparency 2.3) |
| reachability flood fill | 12.6 |
| monsters | 9.2 |
| draw | 6.3 |
| item processing | 3.2 |
| EOCs | 1.5 |
| other | ~5 |

The prototype runs on the synthetic burning city from
`tests/perf_fields_city_test.cpp` (10×10 brick houses, every interior tile
burning over two 2x4s, burning debris and dust in the streets), whose field
mix is close to the save's (FIELDS_STRATEGY.md §1).

## 2. Prototype numbers

`tests/perf_flat_data_test.cpp`, two hidden tests. The flat code lives in the
test; the game's storage is untouched. Private members (`decay_time`,
`get_cache`, `support_dirty`) are reached through the explicit-instantiation
access trick, which is only acceptable in a prototype.

```
./tests/cata_test "perf_flat_fields"        # CATA_PERF_FLAT_HOUSES, _WARMUP, _TURNS, _WIND, _THREADS, _REPS
./tests/cata_test "perf_flat_fuel_summary"  # CATA_PERF_FLAT_INERT (inert items per burning tile, default 8)
```

### 2.1 Gas kernels (`perf_flat_fields`)

Method: build the 10×10 city, run 40 turns with fire (the "with fire"
column), put every fire out, move the avatar out of the way, and keep that
state S (fields, RNG engine, turn). From S, run (ii) EXACT, (iii) RELAXED on
1, 2 and 4 threads, then (i) the game's `process_fields()`, 40 turns each.
Each flat variant builds its own copy from the game's objects. The game's
objects are untouched until (i) runs, so all variants start from the same
state. Gas only: fire's processor isn't modelled (§3.4), so the fires go out
first. What remains is 42.5k entries of hot air 1–3, smoke, dust and
splinters on 3 levels.

Per-turn time, median of 40 turns (ms; CPU time of the thread for (i) and
(ii), wall for the threaded runs):

| run | with fire: `process_fields` | (i) `process_fields`, gas only | (ii) flat EXACT | (iii) RELAXED 1 thr | 2 thr (wall) | 4 thr (wall) |
|---|---:|---:|---:|---:|---:|---:|
| rep 0 | 24.05 | 5.14 | **1.39** (3.70×) | 1.90 | 1.52 | 1.16 (4.45×) |
| rep 1 | 25.83 | 5.00 | **1.40** (3.58×) | 1.90 | 1.43 | 1.06 (4.71×) |
| rep 2 | 25.07 | 5.42 | **1.43** (3.80×) | 1.98 | 1.49 | 1.10 (4.97×) |
| 6×6, wind 30 | 7.08 | 1.85 | **0.52** (3.55×) | 0.71 | — | 0.49 (3.78×) |
| 3×3, calm | 1.75–1.99 | 0.52 | **0.14–0.18** (2.9–3.6×) | 0.20 | 0.21 | 0.27 (slower: too little work) |

Equivalence (every run above): **EXACT identical to (i) after every turn**
(type, intensity, alive, age and decay timer of every entry on every level),
scent map identical, next world roll identical, no gas added on the avatar's
tile. **RELAXED identical for 1, 2 and 4 threads.**

The flat copy: 5.6 MB for the city (terrain facts for 21 levels, field
planes for 3), built in ~88 ms. The build is dominated by `valid_move()` for
every tile on every level; a game would build it per submap at load and on
terrain changes, not all at once.

RELAXED phases (1 thread, wall ms per turn): list building 0.02–0.04, decide
1.04–1.10, resolve (serial) 0.05, apply 0.61–0.64. Decide reads the
neighbours of every live gas entry and is the bulk; on 4 threads it and apply
scale ~2.5×. A first version of resolve that gathered over every tile of
every neighbouring submap took 0.5–2.3 ms and made RELAXED slower than EXACT;
resolving the short list of moves (≈1 in 10 entries moves) serially, in scan
order of the source, fixed that.

RELAXED against today (after 40 turns from the same state, alive entries,
rep 0; the other reps look the same):

| type | mass EXACT | mass RELAXED | tiles EXACT | tiles RELAXED |
|---|---:|---:|---:|---:|
| hot air 1 | 22,240 | 22,178 | 9,243 | 9,265 |
| hot air 2 | 25,062 | 25,137 | 9,761 | 9,805 |
| hot air 3 | 24,530 | 24,584 | 9,427 | 9,484 |
| smoke | 7,067 | 7,094 | 4,353 | 4,406 |
| dust | 4,193 | 4,193 | 3,938 | 3,943 |
| splinters | 1,060 | 1,060 | 1,060 | 1,060 |

Within ~1% everywhere (smoke tiles +1.2%). This is one seed per rep; a
proper statistical test would average several seeds and also compare spread
distances (FIELDS_THREADED.md did that for its variant and found the same).

Why EXACT gains this much when FIELDS_STRATEGY's per-tile reshaping did not:
the cost was the first touch of each tile's out-of-line `std::map` (or
block), plus the `maptile` → submap → `ter_t`/`furn_t` chain for every
neighbour test. The flat kernel touches a 2-byte mask and 1-byte intensity
per neighbour in planes that stay in cache (a level's gas state is ~1 MB),
asks terrain questions from byte arrays, allocates nothing, and batches
`on_field_modified()`. The RNG draws are the same and still cost what they
did; they are now a large share of what is left.

What the scene leaves out: the save's "gas and other fields" bucket also pays
for the driver walking fire entries, and gas processing there runs with
fire's items and terrain competing for the caches. The ratio is the
transferable number, not the absolute ms.


## 3. Fields as flat arrays (design)

### 3.1 Layout

Today every submap holds a 12×12 array of `field` objects; each is a
`lazy<std::map<field_type_id, field_entry>>` plus a displayed type, and each
`field_entry` is 64 bytes (type, intensity, age, causer, decay time, alive),
allocated as a tree node. FIELDS_STRATEGY.md found that the dominant cost is
the *first touch of each tile's out-of-line storage*, and that reshaping the
storage tile by tile (blocks of 4 instead of map nodes) did not help: the
miss just moved.

The flat layout removes the per-tile indirection altogether. Per z-level that
has any field:

| array | type | per tile | notes |
|---|---|---|---|
| `mask` | `uint16_t` | 2 B | bit s set when an entry of slot s exists (alive or dead). Slots are the field types present, sorted by type id, so walking the bits from the low end is the `std::map` order |
| `inten[s]` | `uint8_t` | 1 B per slot | |
| `alive[s]` | `uint8_t` (a bit would do) | 1 B per slot | a dead entry keeps intensity 1, as `set_field_intensity` leaves it |
| `age[s]` | `int32_t` turns | 4 B per slot | |
| `decay[s]` | `int32_t` turn | 4 B per slot | 0 = not drawn yet (`time_point()`, the sentinel the game uses) |
| `smcount` | `int` per submap | | replaces `field_count` and `field_cache` |
| causer | side table keyed by (tile, slot) | | almost always empty; only fire and a few attack fields set it |

Tiles are indexed in the game's scan order (submap x, submap y, local x,
local y), so a linear walk visits tiles exactly as `process_fields()` does,
and a submap is a contiguous run of 144 tiles. Planes for one slot are
contiguous, so a gas entry's 8 neighbours are mostly in the same 144-tile run
of the same plane.

Terrain facts the gas rules ask for every entry every turn become per-tile
byte arrays derived from the map, not looked up through submap, `ter_t` and
`furn_t`: passable to gas, outside, sheltered, can fall to the level below,
can rise, and local wind power (for the current weather; recomputed when the
wind changes). In a game they are rebuilt per submap on load, on terrain or
furniture change (the same places that dirty `outside_cache` and
`transparency_cache` today), on vehicle movement for `sheltered`, and when
the wind changes. In the prototype they are computed once (static scene).

Memory: 2 + 10 × slots bytes per tile per level with fields, plus 6 bytes of
terrain facts. The bubble level is 17,424 tiles; a burning city level with 7
gas types and fire is ~1.4 MB, versus about 3.3 entries × (64 B entry + 48 B
map node) ≈ 370 B per field tile today (15k field tiles ≈ 5.5 MB). Levels
without fields cost nothing (planes allocated on first use). Slot planes
could be sparse (allocate a plane only for slots present on that level).

`field` and `field_entry` would stay as the public API for the rest of the
game (~35 files use `field_entry`, ~15 spell out the map's pair type): a
`field` becomes a view (level, tile index), `field_entry` a proxy (level,
tile, slot). Saves don't change: the flat data is built from the save's
per-tile lists at load and written back to the same format at save.

### 3.2 EXACT variant (same scan order, same world-RNG draws)

Same rules, same order, same random numbers. What changes is only where the
state lives:

- the driver walks `mask` linearly instead of `field_cache` → submap →
  12×12 → `std::map`;
- `find_field(type)` on a neighbour is one byte test and one byte read in the
  type's plane instead of a tree search behind a pointer;
- terrain questions are byte reads instead of `maptile` → submap → `ter_t` /
  `furn_t` flag tests;
- `add_field` for a gas is a bit set and four stores (no node allocation);
- `on_field_modified()` is batched: per-tile dirty bits during the walk, and
  once per level after it, the cache revision counter, lightmap dirty flag,
  max-populated-level; per marked tile, the transparency / pathfinding /
  support dirty calls. The revision counter then advances once per level per
  turn instead of once per modification; nothing reads intermediate values
  within `process_fields()`.

Scent neutralisation uses the same rule (smoke at intensity ≥ 2 sets scent to
0 in its 3×3) recorded in a per-level bitmap and committed after the walk,
which is what `scent_block` already does per submap.

Exactness argument and test: the prototype compares every entry's type,
intensity, alive flag, age **and decay timer** after every turn with the
game's own `process_fields()` from the same start state and RNG state, plus
the scent map and the next world roll (§2).

Not in the prototype: fire (below), creature_in_field() when gas is added on
the avatar's tile (the test moves the avatar away and counts would-be hits),
and the non-gas processors (acid, electricity, vents, spawns, slime,
radiation, wandering fields). Those are rare per turn and can keep running
through the proxy API inside the flat walk.

### 3.3 RELAXED variant (counter RNG, Jacobi, parallel)

Three phases, each writing only data its own tile owns, so the result is the
same for any thread count and any partition:

1. **decide** (parallel over active submaps, read-only on the start-of-turn
   state): every live, not-newborn gas entry above intensity 1 makes the same
   choice as `spread_gas` (spread roll, fall, neighbour scan with a random
   start, `one_in(candidates)`, wind filter, else rise) using a counter RNG
   keyed by (turn key, z, tile, slot, draw number). It records a direction
   0–9 and its age fraction.
2. **resolve** (parallel over target tiles): each tile collects the moves
   aimed at it from its 10 neighbours in a fixed order (above, below, then the
   8 directions) and accepts them while it is weaker than the source and below
   maximum, using start-of-turn intensities. It writes the accept bit into the
   source's slot (each source has exactly one target, so one writer) and the
   accepted count and age into its own slot. The scent rule is a gather here
   too.
3. **apply** (parallel over tiles): outdoor ageing, minus one for an accepted
   outgoing move, plus the incoming count and age, then decay (the exponential
   decay draw also from the counter RNG), removal of dead entries, creation of
   new ones, dirty bits.

Then a short serial step: per-level totals, dirty-bit commit.

Behaviour that changes against today, all in the direction of "more
physical" but different:

- Gas moves at most one tile per turn (today gas that arrived earlier in the
  scan can move on in the same turn, mostly towards +x/+y).
- Two sources can no longer both see the same weak target and both succeed
  beyond what the target accepts; the target's fixed order decides.
- New entries created this turn wait a turn (today a new entry later in the
  scan is processed as newborn in the same turn).
- Field rolls no longer come from the world stream, so the world stream is
  not shifted by how much gas there is. That helps DETERMINISM.md: a monster's
  roll no longer depends on smoke three blocks away. It also means every roll
  after the first field turn differs from today; old `--record` replays
  diverge.

Statistical equivalence is checked by bulk measures per gas type (mass, tile
count after N turns, several seeds; §2), as FIELDS_THREADED.md did for its
threaded variant. A stricter check would compare the distribution of
per-entry outcomes (spread rate, fall/rise rate, decay lifetimes) between the
two kernels on the same states, which the flat layout makes cheap to log.

SIMD and GPU: phase 2 and 3 are branchy but regular (fixed 10-neighbour
gather, per-slot planes of bytes); phase 3's decay test is a compare per
entry. With planes of bytes, 16–32 tiles per SIMD lane group is natural.
Phase 1's variable-length neighbour scan is the least SIMD-friendly part.
A GPU port would need the whole field state resident and the dirty-bit
commit read back each turn; at these sizes (≤ 1 ms of CPU work after
flattening, §2) the transfer would cost more than it saves. Not worth it.

### 3.4 Fire

Fire is about 60% of `process_fields` in the city and does not fit the
gas pattern. Per burning tile per turn, `field_processor_fd_fire`:

- reads terrain and furniture flags (sealed, fire container, flammable
  kinds, swimmable, no floor, pit, tree);
- **walks every item on the tile**: `will_explode_in_fire()`, then
  `burn_item_in_fire()` (`burn_amount` → per-type cached burn result, then
  `apply_burn` with dice when the item takes burn), up to `2 × intensity`
  items destroyed; spills contents, creates burn products (ash), adds
  `smoke_produced` / `fuel_produced`;
- damages a vehicle part on the tile;
- runs 1–3 neighbour scans (supporting adjacent fires, growing, spreading
  with `flammable_items_at()` on neighbours: another item walk, behind a
  `one_in(5)`);
- may bash terrain (`one_in(200 - 50 × intensity)`), add fire above, add
  smoke, and create hot air (10 rolls + 5 adds).

What it needs from items is narrow: per tile, "is there anything that
explodes", "the items that take burn, in colony order" (their per-type burn
amount, fuel and smoke are already cached per type and intensity by the fire
sessions), and for neighbours "is anything flammable at threshold t". Items
that take no burn are left exactly as they are and draw no random numbers, so
**skipping them is exact**.

A **per-tile fuel summary** (kept next to the tile's item colony):

```
struct tile_fuel {
    uint32_t items_gen;      // the colony's generation when built
    uint16_t n_items;
    uint16_t n_candidates;   // not inert: takes burn or may explode, or not cacheable
    std::vector<item *> candidates;  // in colony order (colony iterators are stable)
    int8_t max_flammability_class;   // answers flammable_items_at( p, t ) for the usual t
};
```

- `items_gen` is bumped by every insert/erase/clear on the tile's colony
  (`submap::get_items` is the only accessor; the bump goes into `map::add_item`,
  `i_rem`, `i_clear`, `spawn_items`, the `map_stack` erase/insert paths).
  The summary is rebuilt lazily when the generation differs.
- "Inert" is a per-(type) property: no burn, fuel or smoke at intensities 1–3
  in the per-type burn cache, not a corpse / craft / count-by-charges /
  liquid (those aren't cached), not `will_explode_in_fire`, not UNBREAKABLE
  dependent. It changes only if the item's type changes in place
  (`item::convert`), which must bump the tile's generation too: that is the
  main invalidation risk.
- Fire then walks `candidates` (same order, same calls) and skips the walk
  entirely when `n_candidates == 0`; `flammable_items_at` on a neighbour reads
  `max_flammability_class`.

Measured (`perf_flat_fuel_summary`, 10×10 city after 30 turns of burning,
2 runs; K inert items of 8 metal/stone types added to every burning tile,
each checked to burn to nothing at intensities 1–3 and not to explode; the
two glass types tried first do take burn and were replaced):

| | K = 0 | K = 8 |
|---|---:|---:|
| burning tiles / items on them / not inert | 8,005 / 18,898 / 18,881 | 8,005 / 78,874 / 18,881 |
| `process_fields` with fire (ms, CPU median of 20) | 25.4 / 27.8 | 45.4 / 30.1 (noisy) |
| walk every item: `will_explode_in_fire` + `burn_amount` (today) | 1.35 / 1.74 | **7.45 / 5.02** |
| walk only the summary's items | 0.90 / 1.05 | **1.80 / 1.01** |
| build the summary for all burning tiles | 1.66 / 2.21 | 7.25 / 9.37 |
| check "summary empty" for all tiles | 0.008 | 0.009 |

So each inert item on a burning tile costs 60–100 ns per turn, all of it
the first touch of the item and its type. The summary removes that: −4 to
−6 ms per turn at the save's item count, if most items there are inert (a
long-burning stockpile is mostly metal, glass, stone after a few hours; the
share in the save is not measured). Building a tile's summary costs about
1 µs, so it must be rebuilt only for tiles whose colony changed, not every
turn. On a tile still burning wood, every turn destroys or spawns items (ash,
spilled contents), so those tiles rebuild every turn; colony insertion can
reuse an erased slot, so an incremental append would not keep colony order,
and rebuilding is the exact choice.


## 4. Items as flat data

### 4.1 Why not a full rewrite

`item` is ~488 (measured, this build) bytes with nested pockets (`item_contents` →
`std::list<item_pocket>` → `std::list<item>`), string-keyed vars, flags,
`craft_data`, relic data, faults, components, safe-reference anchors, and
item_location pointers into it from inventories, activities, NPC plans and
the active-item cache. About 700 source files touch items through that API,
and the save format serialises it field by field. A struct-of-arrays item
store would mean replacing pointer identity (item_location, safe_reference,
`item *` in hundreds of call sites) with handles, rewriting every pocket
algorithm, and migrating saves. That is a rewrite of most of the game, not an
optimisation, and its exactness could not be shown incrementally. Out of
scope.

### 4.2 What is realistic: derived per-tile summaries

Keep `item` objects as the truth and add small, derived, per-tile (and
per-container) indices for the hot read-only questions, each with a
generation counter:

| summary | per | holds | readers |
|---|---|---|---|
| fuel | tile | candidates for burning (pointers, colony order), counts, max flammability | fire (`field_processor_fd_fire`, `flammable_items_at`) |
| type histogram | tile | (itype id, count, total charges) sorted | crafting inventory (`temp_crafting_inventory`, `fill_requirement_inventory`), zone sorting (what is on this tile, by category), pickup / AIM list build, NPC fetch planning |
| active flags | tile | count of items needing processing (temperature, rot, active tools) | `process_items` / `active_item_cache` (already a separate index; the summary would answer "nothing on this tile needs processing" without touching items) |
| weight / volume | tile, container | totals | pickup limits, vehicle cargo, `weight_carried` (LOOKUPS.md option H) |

Invalidation design:

- one `uint32_t generation` per tile colony (submap `itm`), bumped on every
  structural change of that colony;
- a per-item "contents generation" for containers would be needed for
  anything that looks inside pockets (weights, crafting components inside
  bags). Items have no parent pointer (LOOKUPS.md option H), so a change deep
  in a backpack cannot bump the tile. Summaries that need nested contents
  should therefore be built only inside a scope (RAII memo, valid for one
  read-only loop), not kept across turns;
- in-place mutation that changes a summary's answer without a structural
  change (`charges` written directly from hundreds of sites, `convert`,
  `set_flag`) is the main risk. Each summary must list exactly which item
  fields it reads, and only summaries whose inputs change through few,
  greppable paths should persist across turns. The fuel summary reads the
  type (changes only by `convert`), corpse-ness and count-by-charges (type),
  and craft-ness: good candidate. A weight summary reads charges: bad
  candidate (scope it instead).
- every summary has a debug cross-check: rebuild from scratch and compare on
  every Nth read (or always in tests), like `field_cache` consistency checks.

## 5. Migration path

| step | what | switch | equivalence evidence | save impact | risk |
|---|---|---|---|---|---|
| 1 | terrain-fact arrays for gas (passable, outside, sheltered, can-fall/rise, wind) built per submap, invalidated where outside/transparency caches are | `FIELDS_FLAT=0/1` debug option, reference path kept | per-turn digest of every entry incl. decay timer vs reference on the burning city (this prototype's check), existing `[field]` digests | none | low: caches already have the same invalidation points |
| 2 | flat field planes behind the `field` / `field_entry` API (proxies) | same switch, both stores kept in sync in a debug mode | same digests; a debug mode that runs both stores and compares after every turn | none (built at load, written at save in today's format) | medium: ~35 files use field_entry, pointer-stability assumptions (`find_field` result held across `add_field`) must be audited (LOOKUPS.md G) |
| 3 | EXACT flat gas kernel + batched on_field_modified | same switch | per-turn digests identical, next roll identical | none | low once 2 is in |
| 4 | fuel summary for fire | `FIRE_FUEL_SUMMARY=0/1` | `[fire]` suites, the field digests (fire burns the same items in the same order), plus a cross-check that rebuilds the summary every turn in tests | none | medium: every colony mutation path must bump the generation; `convert` in place |
| 5 | RELAXED kernel (counter RNG, Jacobi, threads) | `FIELDS_RELAXED=0/1`, off by default | identical for 1..N threads; statistical tests vs EXACT; determinism test | none (field state format unchanged) | medium: changes gameplay dynamics and the world stream; user's decision |
| 6 | per-tile item type histogram for crafting / zones | per-reader switch | per-call-site old vs new | none | medium |

Each step can land alone; 1–4 change no behaviour. The flat data is derived,
so no save changes and no migration.

## 6. The 20 ms question: turn budget

The user's burning-city save on this 4-core VM, ms per turn. "EXACT" means no
change in behaviour or random stream. "RELAXED" allows the changes in §3.3
(counter RNG, Jacobi gas) and the reachability ordering decision. Measured
means measured in this session or a sibling's; the rest are estimates with
the reasoning given.

| bucket | today | best EXACT | best RELAXED | evidence |
|---|---:|---:|---:|---|
| fire: burning items | 9 | 3–4 | 3–4 | **measured** walk cost 5.0–7.5 ms → 1.0–1.8 ms with a fuel summary at the save's item count (§3.4), plus ~0.5–1 ms of summary rebuilds on tiles whose items changed. Burning itself stays serial (per-item dice, item mutation) in both variants |
| fire: other logic | 9 | 6–7 | 4–5 | estimate. EXACT: neighbour `find_field` and terrain flag tests become byte reads (FIELDS_STRATEGY's profile: field lookups ~13% of `process_fields`, about half from fire). RELAXED: fire's spread / support / smoke decisions in a parallel decide phase, mutations (bash, items, vehicles) serial |
| fire: hot-air creation | 3.5 | 1–1.5 | ~0.3 | estimate. EXACT: 5 adds per fire become bit sets, the 10 draws remain. RELAXED: counter RNG, done inside the parallel phases (or FIELDS_STRATEGY option 1, a heat grid) |
| gas and other fields | 18 | **~5** | **~4** | **measured** ratio on the gas kernel: EXACT 3.6–3.8×, RELAXED 4 threads 4.5–5.0× (§2.1) |
| light and sight | 13–16 | 9–12 | 9–12 | sibling `claude/perf-lighting-parallel` (LIGHTING_PARALLEL.md): exact parallel casts and visibility pass save 2.5–3.5 ms (measured there). Flat fields make `build_transparency_cache` (2.3 ms) a plain per-tile map over the field planes: estimate −1.5 to −2 ms. No relaxed lever |
| reachability flood fill | 12.6 | 12.6 (≈1 if every consumer proves order-free) | ~1 | sibling analysis (LIGHTING_PARALLEL.md §3b): labelling gives the same membership in well under 1 ms (estimate), but `find_reachable` depends on the flood's visit order, so the exact swap needs either the old flood (no saving) or a proof per consumer. A canonical order changes which target is picked |
| monsters | 9.2 | 9.2 | ~9 | untouched by flat data; AI is serial with world-RNG draws interleaved |
| draw | 6.3 | 6.3 (3–4 with display work off-thread, sibling) | same | sibling `claude/perf-parallel-neutral`, not yet published |
| item processing | 3.2 | ~2.5 | ~2.5 | estimate: an "anything to process here" count per tile skips touching items (ITEM_PROCESSING_RESULTS.md: the rest is memory-bound bookkeeping) |
| EOCs | 1.5 | 1.5 | 1.5 | untouched |
| other | ~5 | ~5 | ~5 | untouched |
| **total** | **92.8** | **≈ 64** (0.69×); **≈ 52** with order-free reachability; **≈ 49** with draw off-thread too | **≈ 45–48** (≈ 0.5×) | |

What is left in the RELAXED column is the floor of this approach, about
45 ms: monsters 9.2, lighting ~10, draw 3–6, other and EOCs 6.5, item
processing 2.5, fire's item burning and serial mutations ~7, gas ~4. About
30 ms of it is work flat data does not touch.

**On this VM, ~20 ms is not reachable**, exact or relaxed, without new work
on monsters, lighting and draw on top of everything here. Even at zero cost
for fields, fire and reachability, the remaining buckets add up to ~30 ms.

**On the user's Mac:** Apple Silicon cores typically run this kind of
single-threaded, cache-bound code 1.7–2.2× faster than a shared cloud vCPU.
That is an assumption, not measured here: the user's own profile window
numbers would settle it. Using ~2×:

| plan | ratio vs today | this VM | Mac at ~2× per core |
|---|---:|---:|---:|
| today | 1.00 | 92.8 | ~46 |
| EXACT: fuel summary + flat fields + sibling lighting | 0.69 | ~64 | ~32 |
| + reachability order decision + draw off-thread | 0.53 | ~49 | ~25 |
| RELAXED on top (counter RNG, Jacobi gas, parallel fire decisions) | 0.49–0.52 | ~45–48 | ~23–24 |

The Mac's extra cores (8–12) help the parallel parts (lighting casts, relaxed
gas), but after flattening those are a few ms, so the ratio barely moves.
~20 ms on the Mac would need the full plan *plus* roughly a halving of
monster turns and lighting, which are outside this study.

## 7. Recommendation, effort and risk

| order | step | gain (save, this VM) | effort | risk | behaviour |
|---|---|---:|---|---|---|
| 1 | fire fuel summary (per-tile candidates + generation counter on the colony) | −4 to −6 ms | medium: `submap` colony wrappers, `map` add/remove paths, fire processor, `flammable_items_at`; 4–6 files plus tests | medium: a missed generation bump leaves a stale list (a debug mode rebuilds and compares every turn) | none |
| 2 | flat field store behind the `field` / `field_entry` API, EXACT kernel, batched `on_field_modified` | −13 ms gas, −2 to −3 ms fire lookups, −2 ms hot air, −1.5 to −2 ms transparency cache: about −18 to −20 ms | large: field.h/.cpp, map_field.cpp, submap, savegame (build/write-back), ~35 users of `field_entry` audited for held pointers | medium: header change (full rebuild), pointer-stability audit; the per-turn digest test here is the safety net | none |
| 3 | the user's reachability ordering decision (sibling area) | up to −11 ms | small once decided | behaviour change if the canonical order is chosen | decision |
| 4 | RELAXED fields | −1 to −2 ms beyond step 2 | medium | changes gas dynamics and the world stream | yes |

Step 4 is not worth it on 4 cores. FIELDS_THREADED.md (branch `claude/perf-fields-threaded`) found threading
didn't pay because scanning the pointer-based storage twice cost as much as
the work moved to other threads. Flattening removes that cost, and with it
most of the work that threads would have taken.

## 8. Files

- `tests/perf_flat_data_test.cpp`: the prototype (both hidden tests).
- `tools/perf/FLAT_DATA.md`: this study.
- No game code changed.

