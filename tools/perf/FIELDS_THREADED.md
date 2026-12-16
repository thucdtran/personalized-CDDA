# Threaded, deterministic gas spreading (`FIELDS_THREADS`)

Branch `claude/perf-fields-threaded` only. This is option 3 of
[FIELDS_STRATEGY.md](FIELDS_STRATEGY.md#option-3-deterministic-parallel-gas-random-stream-and-dynamics-change).

**Bottom line: on this 4-vCPU VM it does not pay.** At 4 threads
`process_fields` and whole turns are about even with the serial code (−5% to
+2%). At 1–2 threads they are slower. The snapshot pass has to scan every
field entry a second time, and that costs about as much as the gas work it
moves to other threads. The code, tests and numbers are here in case a
machine with more real cores changes the picture.

## Switch

Debug option **`FIELDS_THREADS`** (Options → Debug, 0–8, default **0**).
It is cached in `options_manager::update_options_cache()` as the global
`fields_threads` (`map_field.cpp`).

- `0`: the original serial code, unchanged. It is the reference, and it
  still matches the digests recorded before this work.
- `N ≥ 1`: the threaded mode on N threads (the main thread plus N−1
  `std::thread`s per `process_fields()` call, all joined before the call
  returns; no detached threads, no pool). Results are identical for every
  N ≥ 1 and differ from 0.

`process_fields()` is not called during save or load, so no threads run
then.

## Design

All of it is in `src/map_field.cpp`. No header changed.

1. **Turn key.** One draw from the world RNG (`rng_bits()` × 2) per
   `process_fields()` call when N ≥ 1.
2. **Phase A (parallel, read only).** The main thread lists every submap with
   `field_cache` set and looks up its overmap terrain. Workers then take
   submaps from an atomic counter. For each gas entry (`gas_can_spread()`,
   alive, not newborn, intensity > 1), a worker repeats the choices of
   `map::spread_gas()` against the start-of-turn state:
   - shelter, local wind and the spread roll;
   - falling down;
   - the neighbour scan with its random start;
   - `one_in(candidates)`, the wind filter, else rising up.

   The dice come from `tile_rng`, a SplitMix64 counter generator keyed by
   (turn key, absolute position, field type, draw number). Each submap writes
   only its own decision vector, holding (tile, type, move) records with move
   0–7 for a neighbour, 8 for down and 9 for up. A per-submap tile bitset
   marks the tiles that have a decision.
3. **Phase B (serial, the normal loop).** Fire, decay, scent, caches and every
   other processor run exactly as before, in the same order, on the world
   RNG. `field_processor_spread_gas` does three things:
   - the scent neutralisation and outdoor ageing, as before;
   - for an entry still above intensity 1, it looks up its decision;
   - it applies the decision with `gas_spread_to()`, but only if
     `gas_can_spread_to()` still holds for the target at that moment.

   Entries created during the turn have no decision, so they don't spread
   until the next turn.

Phase A reads only through calls that write nothing. I checked them for
lazy caches:

- `maptile_at`, `find_field` (const), `valid_move`, `is_outside`, `veh_at`
  and `get_local_windpower` / `has_flag`;
- id comparisons are interned ints, and function statics are const tables;
- level caches are allocated on the main thread first (`get_cache( z )` for
  every z).

Only `fields_threads > 0` reaches any of this.

## Determinism evidence

`tests/field_threads_test.cpp` (regular, not hidden):

| test | tags | checks | result |
|---|---|---|---|
| `field_threads_result_does_not_depend_on_thread_count` | `[field][fire][determinism]` | 3 cities (3×3 calm and wind 30 for 40 turns, 5×5 wind 10 for 25 turns), threads 1, 2, 4 and 4 again: every field entry on every z (type, intensity, age), scent map, `field_cache` and the next world roll are identical; the result differs from serial | pass |
| `field_threads_whole_turns_do_not_depend_on_thread_count` | `[field][fire][determinism]` | 20 `game::do_turn()` turns in a 3×3 city: digest of all fields plus next roll is identical for 1, 2, 4 and 4 threads; serial replays itself and differs from threaded | pass |
| `field_threads_off_is_the_original_code` | `[field][fire]` | after a threaded run in the same process, `FIELDS_THREADS=0` reproduces the digest recorded on the original code (0x9ed97859d839218f) | pass |
| `field_threads_gas_is_statistically_close_to_serial` | `[field][fire]` | 4×4 city, 40 turns, 4 seeds averaged, wind 0 and 30: per gas type, total intensity and tile count within 10% of serial, mean distance within 5%, fire count within 5% | pass |

- Whole set: `./tests/cata_test "[field],[determinism]"` has 26 test cases,
  all passing, two runs in a row.
- The assertion count varies between runs (542 / 596 / 690). That comes from
  existing randomised field tests (e.g. `fire_spreading`). My four tests give
  74 assertions every time.
- The existing equivalence tests also pass:
  - `field_process_fast_path_is_equivalent_burning_city`;
  - `field_process_burning_city_matches_recorded_digest`;
  - `field_gas_spread_fast_path_is_equivalent`;
  - the original `same_seed_runs_are_identical` (`[determinism]`, serial).
- The perf scene (10×10 city) gives digest `7014910a751dbbd2` for 1, 2 and 4
  threads in separate processes.

Bulk statistics (4 seeds, mean; serial / threaded):

| wind 0 | mass | tiles | mean dist |
|---|---|---|---|
| hot air 1 | 5160 / 5223 | 2045 / 2057 | 19.49 / 19.49 |
| hot air 2 | 5469 / 5457 | 1977 / 1970 | 19.02 / 19.02 |
| hot air 3 | 4459 / 4461 | 1524 / 1524 | 18.47 / 18.46 |
| smoke | 1390 / 1346 | 649 / 631 | 18.91 / 18.76 |
| dust | 711 / 696 | 613 / 602 | 20.99 / 20.99 |
| fires | 1297 / 1298 | | |

Wind 30 is the same within 3%, except smoke +2% / +3% and splinters −6%
(small counts).

## Measurements

Machine:

- 4 vCPUs (`hardware_concurrency` 4), shared VM;
- during these runs it ran about 2.5× slower than in the FIELDS_STRATEGY
  session (serial `process_fields` 80–90 ms here, 35.6 ms there);
- separate runs swing ±20%.

So every number below comes from **cycling the setting turn by turn in one
process** (`CATA_PERF_FIELDS_CYCLE=0,1,2,4`, 240 turns, 60 per setting).
1, 2 and 4 produce the same state, and 0 is statistically the same scene.
Values are the wall-clock median per setting.

```
CATA_PERF_CITY_SIZES=10 CATA_PERF_CITY_TURNS=240 CATA_PERF_FIELDS_CYCLE=0,1,2,4 ./tests/cata_test perf_fields_city
CATA_PERF_CITY_DO_TURN=1 ... (whole turns, game::do_turn)
```

`process_fields`, ms (3 processes):

| threads | rep 1 | rep 2 | rep 3 | vs serial | of which phase A |
|---|---:|---:|---:|---:|---:|
| 0 (serial) | 90.0 | 91.1 | 79.6 | — | — |
| 1 | 103.5 | 103.6 | 93.6 | +14% | 21.7 / 22.1 / 19.6 |
| 2 | 91.7 | 93.6 | 86.9 | +4% | 11.7 / 11.7 / 11.8 |
| 4 | 86.2 | 92.6 | 80.7 | −1% (−4% … +2%) | 6.3 / 6.4 / 6.3 |

Whole turn (`do_turn`), ms:

| threads | rep 1 | rep 2 | rep 3 | vs serial |
|---|---:|---:|---:|---:|
| 0 (serial) | 108.4 | 96.3 | 100.7 | — |
| 1 | 121.3 | 108.8 | 117.2 | +13% |
| 2 | 114.4 | 101.1 | 109.4 | +6% |
| 4 | 109.3 | 95.7 | 102.5 | +1% |

Phase A scales well: 3.4× on 4 threads. Its single-thread cost is the
problem.

The profile (perf, 10×10 city, shares of `process_fields`):

| path | phase A | phase B gas | total gas work |
|---|---:|---:|---:|
| serial | — | — | 15.8% (`spread_gas`) |
| threaded, 1 thread | 18.1% | 6.7% | about 1.6× serial |

Phase A pays the field scan again: map iteration, `is_field_alive`, type
lookups, and the first touch of each tile's out-of-line storage, which
FIELDS_STRATEGY found is the dominant cost. Neighbour `find_field` is about
22% of phase A.

Break-even works out at about 2.5 real cores; 4 shared vCPUs land right
there. On 8 free cores the model predicts about 0.6× of serial gas cost, a
saving of roughly 3–4 ms in the 35.6 ms scene (about 10% of
`process_fields`). That is unmeasured.

## How the dynamics differ from serial (N ≥ 1)

- **Jacobi instead of Gauss–Seidel.** Every move is decided from the
  start-of-turn state. Gas moves at most one tile per turn per entry. In
  serial, gas that arrived earlier in the scan could move on again in the
  same turn, mostly in the +x/+y scan direction. Gas that reached a new tile
  this turn waits a turn.
- **Stale decisions are dropped.** A move is applied only if the target can
  still take the gas when phase B reaches the entry, i.e. it is weaker or
  empty and passable. Otherwise the entry stays put. A source that dropped
  to intensity 1 doesn't move.
- **Different random numbers.** Gas dice no longer come from the world
  stream. The world stream sees one extra draw (two `rng_bits`) per
  `process_fields` call and none for gas spreading. Every other roll after
  that differs from serial: fire, monsters, everything. The same seed still
  replays exactly.
- **Unchanged:** fire, hot-air creation, decay and its exponential draw,
  scent neutralisation, outdoor ageing, the shelter and wind rules, and the
  candidate and wind-filter logic. Bulk numbers stay within a few percent,
  as shown above.
- **Known quirks left as they are:**
  - outdoor gas re-draws its decay each turn (outdoor ageing still runs in
    phase B);
  - the wind-blocker comparison uses submap-local positions, as in
    `spread_gas`;
  - fire's wind branch `flammable_items_at` index.

## Risks

- **Data races if phase A's reads change.** If a function it calls later
  gains a lazy cache (for example in `veh_at`, `valid_move` or
  `get_local_windpower`), that becomes a race. No ThreadSanitizer run was
  done: the build here has no TSan configuration and a full instrumented
  build takes more than an hour on this VM.
- `debugmsg` from a worker would be unsafe. It is reachable only for an
  unloaded submap inside the bubble, which the main thread already filters
  out.
- `std::thread` creation failure throws (`std::system_error`) from
  `process_fields`.
- Mods with gas at `percent_spread` ≥ 100 behave as before: the roll always
  passes.
- Type ids above 65535 would collide in the decision key. There are about
  100 field types.
- Saves are unaffected: decisions live for one call only.

## Files touched

- `src/map_field.cpp`: threaded mode (option global, counter RNG, phase A,
  phase B in `field_processor_spread_gas`, phase-A timer for the perf test).
- `src/options.cpp`: the `FIELDS_THREADS` debug option and its cache.
- `tests/field_threads_test.cpp`: new, the four tests above.
- `tests/perf_fields_city_test.cpp`: `CATA_PERF_FIELDS_THREADS`,
  `CATA_PERF_FIELDS_CYCLE`, `CATA_PERF_CITY_DO_TURN`, wall medians, and the
  phase-A time.
- `tools/perf/FIELDS_THREADED.md`, plus one line in `tools/perf/README.md`.
