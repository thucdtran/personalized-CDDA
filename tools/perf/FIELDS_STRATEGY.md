# Fields in a burning city: where the time goes, and what would cut it

Scope: `map::process_fields()` apart from the fire field's own logic, which is
covered by the fire sessions. That means gas spread (smoke, hot air, dust,
splinters, toxic gas), hot air creation, decay and ageing, and the driver
loop (how fields are found, stored and visited).

Short version:

- **Exact (bit-identical) work in this area is nearly used up.** I tried three
  further identical-result changes: block storage instead of `std::map`,
  sharing submap lookups, and prefetching. Each measured between 0.99× and
  1.02×, which is noise, so none is kept. What remains is spread thinly over
  many small steps per field entry, and those steps are paid for every one of
  ~50,000 entries on every turn.
- **The big lever is hot air.** In the synthetic city, hot air is 67% of all
  field entries (33,800 of 50,500), and 77% of those sit indoors at maximum
  intensity, unable to go anywhere. With no hot air at all, `process_fields`
  drops from 35.6 ms to 21.2 ms (**−40%**). Making fewer hot-air puffs per
  fire does not help, because the indoor population saturates either way.
- Ranked options are in [section 4](#4-ranked-options). The only big wins
  change the random stream (2, 3) or the simulation itself (1). The
  bit-identical options are worth about 1–4 ms.

## 1. Scene and method

`tests/perf_fields_city_test.cpp`, test `perf_fields_city` (hidden, `[.][perf][fields]`):
a grid of brick houses (10×10 with flat roofs, empty windows, an open door).
Every interior tile burns over two 2x4s, a quarter of the street tiles carry
burning debris, and a third carry dust. There are 40 warm-up turns, then
`process_fields()` is timed alone.

| | synthetic city (10×10 houses) | user's save (profile) |
|---|---:|---:|
| fire | 8,006 | ~7,200 |
| hot air (1–3) | 33,786 | ~29,000 |
| smoke | 4,134 | 3,900 |
| dust (+ splinters) | 3,544 (+1,060) | ~9,000 |
| field entries / tiles with fields | 50,530 / 15,427 | — |
| `process_fields` per turn | **35.6 ms** (CPU median, 5 runs 34.7–37.2) | ~40 ms (42% of 92–103 ms) |
| fire share of `process_fields` | 57% | ~59% (24.6% of 42%) |

The scene is close enough to the save that its ratios carry over.

Timing: per-call CPU time of the thread, median of 30–120 turns. Wall time on
this shared 4-core VM swings ±10–15% between runs, so:

- small identical-result changes are compared by **alternating turns** in one
  process (`CATA_PERF_FIELD_ALTERNATE`). Both code paths produce the same
  state, so every other turn uses the other path;
- larger effects come from repeated, interleaved runs.

Hardware counters are not available in this VM. Profiles are sampled with
Linux perf, using frame-pointer and DWARF call graphs.

Tools added (see the header of the test file):

- `CATA_PERF_CITY_SIZES=2,4,6,8,10`: N-scaling (fitted k).
- `CATA_PERF_CITY_PROBE=1`: census per type, intensity and indoor/outdoor, plus
  a per-type, per-phase timing breakdown (`src/field_perf_probe.h`; off by
  default, one branch per entry).
- `CATA_PERF_CITY_WHATIF=hot_air|gas|puffsN`: what-if estimates (no hot air;
  gas entries skip their processors; N puffs per fire instead of 5). These
  change the simulation and are for timing only.
- `CATA_PERF_FIELD_REFERENCE=1` / `CATA_PERF_FIELD_ALTERNATE=1`: the existing
  kill switch for the field fast paths.

## 2. Where the time goes (35.6 ms per turn)

### Per phase (DWARF call-graph profile, base build)

| phase | share | ms | notes |
|---|---:|---:|---|
| fire processor, own logic | 56.9% | 20.3 | burn_item_in_fire 14.9%, item flag checks 10.5%, bash 5.6% (fire sessions) |
| gas spread (`spread_gas`) | 16.9% | 6.0 | of which `find_field` on neighbours 6.0% |
| driver: scan + iterate entries | 11.7% | 4.2 | `std::map` iteration (`_Rb_tree_increment`) 5.4% |
| hot air creation (`create_hot_air`) | 9.1% | 3.2 | 10 RNG rolls + 5 adds per fire per turn |
| decay (`do_decay`) | 2.3% | 0.8 | the exponential draw on re-initialisation is half of it |
| scent block, `on_field_modified`, other | ~3% | 1.1 | |

**My area totals ~43%, about 15 ms. The fire's own logic is the other 57%.**

Seen from the leaf functions instead:

- field lookups (`field::find_field`): 13%, about half from the fire
  processor's neighbour checks and half from `gas_can_spread_to`;
- the RNG: about 10% (`uniform_int_distribution` alone is 4.7%);
- allocation: about 2%.

### Per field type (probe; timer overhead inflates totals to 48 ms, so read the ratios)

| type | entries processed per turn | processors ms | decay ms | ns per entry |
|---|---:|---:|---:|---:|
| fire | 7,882 | 28.0 | 0.6 | 3,550 + 80 |
| hot air 1+2+3 | 31,606 | 6.1 | 1.6 | ~195 + ~50 |
| smoke | 6,689 | 1.4 | 0.8 | 212 + 114 |
| dust | 6,743 | 0.7 | 0.3 | 110 + 45 |
| splinters | 3,070 | 0.2 | 0.1 | 59 + 41 |

Per turn the driver also scans 256 submaps (36,900 tiles, of which 15,800 hold
fields), handles about 2,100 newborn entries and removes about 560.

### Census: hot air is a saturated indoor population

| type | indoors, intensity 3 | indoors, intensity 1–2 | outdoors |
|---|---:|---:|---:|
| hot air 1 | 7,149 | 2,063 | 2,929 |
| hot air 2 | 9,576 | 208 | 2,252 |
| hot air 3 | 9,227 | 219 | 163 |

Every hot-air type has 3 intensity levels. Indoors, nearly all of it sits at
the maximum, so its neighbours are equally strong and spreading has no
target.

Each turn, each such entry still:

- does the scent and outdoor checks, the shelter and local-wind lookups, and
  one `rng( 1, 100 - wind )` roll;
- in 10% of turns, draws another roll and checks 8 neighbours plus the tiles
  above and below, finding none it can spread to;
- checks its decay timer.

That costs about 200 ns per entry and changes nothing except the RNG
position.

### Scaling

| houses | entries | ms (CPU median) | µs per entry |
|---|---:|---:|---:|
| 2×2 | 2,184 | 0.85–0.87 | 0.39 |
| 4×4 | 8,274 | 4.2–4.3 | 0.51 |
| 6×6 | 18,420 | 11.4–11.5 | 0.62 |
| 8×8 | 32,324 | 22.0–22.6 | 0.69 |
| 10×10 | 50,530 | 36.5–37.2 | 0.73 |

Fitted **k = 1.20–1.21** (ms ∝ entries^k). Work is linear in entries, but
each entry gets 1.85× dearer from 2k to 50k entries as the working set
outgrows the caches. This matches the profile: the hot instruction in
`find_field` is the first load from the tile's out-of-line storage.

### What-if runs (city 10×10, CPU median of 3 interleaved runs)

| run | entries | ms | vs normal |
|---|---:|---:|---:|
| normal | 50,530 | 34.7 / 35.7 / 36.3 | — |
| no hot air created | 16,676 | 21.4 / 21.5 / 20.6 | **−40%** |
| gas entries skip processors (spread) | 48,764 | 26.3 / 25.7 / 27.4 | −26% |
| 1 / 2 / 3 hot-air puffs per fire instead of 5 | 45.6k / 48.3k / 49.4k | 32.5–36.7 / 34.5–35.6 / 35.7–38.0 | ≈ 0 |

N-scaling without hot air: k = 1.22–1.23.

## 3. Identical-result attempts that did not pay (not kept)

| attempt | result | why |
|---|---|---|
| Per-tile entries in fixed-address blocks of 4 instead of `std::map` nodes. Same iteration order and iterator semantics, checked against a std::map model and recorded digests. Patch: [`patches/field_block_storage.patch`](patches/field_block_storage.patch) | interleaved runs 37.1/34.3/39.5 ms (map) vs 37.6/35.4/38.1 ms (blocks): no difference | `find_field` fell from 14.4% to 11.4% and the tree walk (5.7%) went away, but the block scan took 7.0%. The cost is the first touch of each tile's out-of-line storage, whatever its shape. It also means a full rebuild (field.h). |
| One submap lookup for all 8 neighbours / all 5 hot-air destinations; terrain checked before the field lookup in `gas_can_spread_to` | alternating turns on/off: 1.009, 1.000, 0.986 | Submap lookups are cheap; the misses are on the field data |
| Prefetch the next tile's first field node in the driver loop | alternating turns: 1.015, 1.006, 1.003 | Only the first node per tile, at ~3.3 entries per tile; the hardware already streams the submap arrays |

For reference, the fast paths from the earlier gas session measure 0.89–0.92×
against the original code (alternating turns). They are already in.

**Conclusion for exact work:** identical-result changes have at most ~1–4 ms
left here (options 4–6 below), and the largest of those is a big refactor.
Real gains need fewer entries processed per turn, which means changing at
least the random stream.

## 4. Ranked options

The scene column is process_fields ms in the 10×10 city (35.6 ms). The save
column scales that to the user's ~40 ms process_fields, about 95 ms per turn.

| # | option | est. gain (scene) | est. gain (save turn) | size | field state | random stream |
|---|---|---:|---:|---|---|---|
| 1 | **Hot air as a heat grid** instead of 4 hot-air field types | −13 to −14 ms (−38%) | −14 to −16 ms, **95 → ~80 ms** | 5–7 files, ~300 lines | **changes** (heat spreads by deterministic diffusion, not random walk) | changes (fewer draws) |
| 2 | **Sleeping saturated gas**: skip gas entries that provably cannot change, wake them when a neighbour or terrain changes | −3 to −5 ms (−10 to −14%) | −3 to −5 ms | 4 files, ~150 lines | same rules, same outcome distribution | **changes** (the skipped no-op rolls are not drawn) |
| 3 | **Deterministic parallel gas** (two-phase, per-tile counter RNG) | −6 to −7 ms on 4 cores without 1; −1 to −2 ms after 1 | similar | 4–5 files, ~400 lines | **changes** (spread reads start-of-turn state) | **changes** |
| 4 | Compact field entries (16 bytes, causer out of line, inline slots per tile) | −2 to −4 ms (uncertain) | −2 to −4 ms | field.h/.cpp + ~35 users of field_entry; full rebuild | identical | identical |
| 5 | Batch hot-air adds (merge repeated destinations within one call) | ≤ −1 ms | ≤ −1 ms | 1 file | identical (cache revision counters advance fewer times) | identical |
| 6 | Small exact cuts (`is_sheltered` without `veh_at` indoors; nothing-to-do exit for intensity-1 gas with no half-life, e.g. dust) | ≤ −1 ms | ≤ −1.5 ms (more dust in the save) | 1–2 files | identical | identical |
| 7 | Active-tile lists instead of scanning | < 0.1 ms | — | — | identical | identical |

Options 1 and 2 overlap: 2 mostly saves on hot air. Option 3 after option 1
only has smoke and dust left to speed up. A realistic path:

| path | process_fields (scene) | save turn (≈95 ms today) |
|---|---:|---:|
| today | 35.6 ms | ~95 ms |
| 2 alone (stream change only) | ~31 ms | ~90 ms |
| 1 (simulation change) | ~22 ms | ~80 ms |
| 1 + 4 + 5 + 6 | ~19–20 ms | ~76–78 ms |
| 1 + fire round 2 (other session, fire is 20 ms here) | depends on fire | each ms saved in fire is ~1 ms per turn |

Separately, monmove (23%), draw (17%) and build_map_cache (10%) are other
sessions' areas.

### Option 1: hot air as a heat grid (simulation change)

Today:

- each burning tile drops 5 hot-air puffs at random within ±1 tile (10 rolls);
- the puffs random-walk (10% chance per turn, if there is a weaker neighbour,
  else up), age, decay with a 50-minute half-life, and age 100 minutes per
  turn outdoors;
- the only reader is `get_convection_temperature()` (game.cpp), which adds
  `convection_temperature_mod` for every field on the tile. It is used for
  item temperature (item_degrade.cpp) and creature or local temperature
  (weather.cpp).

Proposal:

- a per-z-level `float` heat grid in `level_cache`;
- each fire adds heat to its tile;
- each turn, one deterministic pass spreads heat to open neighbours (a 3×3
  stencil, blocked by walls in the same way `gas_can_spread_to` decides) and
  lets it decay, faster outdoors;
- `get_convection_temperature()` reads the grid;
- the existing `fd_hot_air*` entries in saves are converted on load, and the
  types are kept for mods that emit them.

Cost: one pass over about 17k cells per z-level that has heat, roughly
0.1–0.3 ms. Saving: measured upper bound 14.4 ms (the no-hot-air run) minus
the grid pass.

Behaviour that changes: where heat ends up and how fast. It would be
calibrated to the same equilibrium (the convection modifiers at intensity 3,
indoors next to a fire), but the patchy random-walk pattern becomes smooth.
Fewer RNG draws also shift every later roll.

Files: map_field.cpp, level_cache.h, game.cpp, map.cpp (grid upkeep on shift
and load), savegame conversion, tests.

### Option 2: sleeping saturated gas (random-stream change only)

The rule: a gas entry whose spread step cannot change anything, whatever the
dice say, skips that step. This holds when all of the following are true:

- intensity is at maximum, or no neighbour is weaker or empty-and-passable;
- the tile below is not open to it, and the tile above is blocked or as
  strong;
- it is indoors (outdoor ageing touches the decay timer);
- it has no scent neutralisation.

Hot air indoors at intensity 3 (25,900 entries here) and dust at intensity 1
fit the rule; smoke mostly does not.

Each entry gets a sleep bit, cleared by `on_field_modified` and terrain
changes within one tile, including above and below. Decay still runs every
turn (a timer compare, no RNG once initialised).

Because every skipped step would have had no effect for any dice value, the
game follows the same rules with the same outcome probabilities: the same
Markov chain. Only which random numbers land where changes, and that shifts
every later roll in the shared stream (monsters included). This is the kind
of change the user accepted once for determinism. It is their decision again.

Files: map_field.cpp, field.h (bit), map_contextual.cpp (wake on change),
map_ter_furn.cpp (wake on terrain change).

Equivalence evidence: a model test that runs both versions on the same scene
with per-decision RNG logging. Each skipped step must have had no effect in
the reference run, which can be checked by replaying it with the roll forced
to pass.

### Option 3: deterministic parallel gas (random-stream and dynamics change)

Bit-identical parallelism is not possible here, for three reasons:

1. All draws come from one global stream, and how many each entry draws
   depends on the state.
2. Updates are in place in scan order (Gauss–Seidel): an entry sees
   neighbours that were already updated this turn.
3. Every change touches shared bookkeeping: `field_revision` from the global
   generation counter, dirty sets, the per-submap scent block, `field_count`.

The design:

- **Counter-based RNG per decision:** `hash(world seed, turn, x, y, z, field
  type, k)`, for example SplitMix64 or Philox. Results no longer depend on
  scan order or thread count. As a side effect, field rolls stop shifting the
  rest of the game's stream, which also helps DETERMINISM.md.
- **Phase A (parallel, read-only):** per submap, or per row stripe of
  submaps, compute each gas entry's decision from the start-of-turn state:
  target tile or none, and the decay outcome. Write the deltas to per-thread
  buffers.
- **Phase B (serial, in today's scan order):** apply the deltas, resolve two
  sources hitting one target with a fixed rule (sum, then clamp, in source
  order), then call `on_field_modified` and do the scent and cache updates
  exactly as now.
- Fire stays serial and runs before or after the gas phases. Its spread,
  item burning and bashing touch too many systems.

Threads: a small fixed pool. The save code already has one
(`src/save_accel.*`). Output is identical for 1 or N threads, which makes it
testable.

Files: map_field.cpp, field.cpp (decay draw from the counter RNG), rng.h/.cpp
(counter RNG), map.h. That is at the user's 4-file bar, plus tests.

Gain: the gas what-if shows 9 ms of spread work in this scene. On 4 cores,
phase A takes about a quarter, phase B is serial and cheaper, so the saving
is 6–7 ms. After option 1, about 2 ms of gas work is left, saving 1–2 ms.

Behaviour that changes: gas spreads off a snapshot (Jacobi) instead of
cascading within a turn. Plumes drift up to one tile per turn in every
direction instead of occasionally several tiles in scan direction. That is
arguably more physical, but different.

### Option 4: compact entries (identical)

`field_entry` is 64 bytes and every tile's entries live out of line. The k =
1.2 scaling suggests a smaller footprint would help, but section 3 shows that
reshaping alone does not. It would need entries of about 16 bytes:

- type as 16 bits, intensity as 8 bits, alive as 1 bit;
- age and decay time as 32-bit turn counts;
- causer as an index into a side table, since it is usually empty;
- the first 2–3 entries inline in the tile.

Then a bubble z-level's fields fit in about 1.5 MB. The gain is uncertain
(estimated 2–4 ms). It is a large API change: `field_entry` is used in about
35 files, and `std::pair<const field_type_id, field_entry>&` is spelled out
in about 15 of them. Identical results, checked with the std::map model test
from the patch and the recorded digests.

## 5. Behaviour questions for the user (not changed)

- **Outdoor gas re-rolls its decay every turn.** `spread_gas` adds
  `outdoor_age_speedup` outdoors even when it is 0 (smoke, dust).
  `set_field_age` then resets the decay timer, and `do_decay` draws a fresh
  exponential each turn. So outdoor smoke decays by a per-turn trial
  (P(decay) = P(X ≤ age), growing with age) instead of one timer. Skipping
  the reset when the speedup is 0 would change smoke lifetimes and the
  stream. The saving is small (~0.3 ms).
- **Hot-air throttling:** "fewer than 5 adjacent fires → `rng( 0, 4 -
  adjacent_fires )`" was meant to cap hot-air load. The census shows it does
  not: the indoor population saturates anyway. If option 1 is not wanted, a
  cap on intensity-3 hot air per room would be a cheaper simulation change.

## 6. Equivalence evidence for what is in the branch

Nothing in the game's behaviour changed in this session. The branch adds
measurement code and tests:

- `src/field_perf_probe.h`, plus hooks in `map_field.cpp`. When no probe is
  set, the only addition is one null-pointer branch per field entry, per
  submap and per `create_hot_air` call.
- `tests/field_process_equivalence_test.cpp` (regular, `[field][fire]`):
  - `field_process_fast_path_is_equivalent_burning_city`: the reference
    field code vs the fast paths on a 3×3-house burning city, calm and windy,
    40 turns. It compares every field on every z-level, the scent map,
    `field_cache` and the next roll.
  - `field_process_burning_city_matches_recorded_digest`: three city runs
    (calm, wind 30, wind 10 on 5×5) against digests recorded on the build
    before this session's experiments. Every later change in this area can
    be checked against the original code this way. The blocks patch and the
    shared-lookup attempt both passed it. The digests are stable within and
    across processes and test orders.
- `./tests/cata_test "[field]"`: 20 test cases, all passing.
