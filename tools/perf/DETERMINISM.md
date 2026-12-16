# Same-seed determinism

Goal: two runs from the same seed and the same starting state give the same
world turn for turn. Replays (`--record` / `replay.sh`) depend on it, and so
does checking that a performance change leaves the simulation unchanged.

## Checking it

```bash
./tests/cata_test "[determinism]"
```

```bash
CATA_DET_TURNS=300 CATA_DET_RNG_TRACE=/tmp/rt ./tests/cata_test "[determinism]"
tools/perf/rng-trace-diff.sh /tmp/rt.1 /tmp/rt.2
```

```bash
for i in 1 2; do CATA_DET_OUT=/tmp/d$i.txt ./tests/cata_test --rng-seed 7 "[determinism]"; done
cmp /tmp/d1.txt /tmp/d2.txt
```

The first is the check. The second traces every draw from the world RNG and,
on a difference, prints the first draw where the two runs differ in engine
state or in the caller, with both callers' stacks symbolised. The third
compares two separate processes; give both the same `--rng-seed`, because the
test world's overmap is generated from it. Don't run several `cata_test`
processes at once: they share the test world on disk.

`tests/determinism_test.cpp` builds a fixed scene: a 12×12 block of item
tiles, a third of them burning, smoke, eight animals and three parked cars (one
inside the fire). It runs N turns through `game::do_turn()` and digests, per
turn, the next RNG value, all fields, items (type, charges, burnt, damage,
contents), monsters (position, HP, moves, effects) and the avatar on z −2..+2.
It runs the scene three times in one process: a warm-up, then two compared runs.
The second compared run also builds UI-style temporaries every turn (a null
`item`, a `2x4`, `calc_encumbrance()`), which must change nothing. Monster
order is sorted before hashing, so the digest only reflects the world.

Current result: 300 turns, about 1.44 M draws, identical in both compared
runs, and identical between two processes with the same `--rng-seed`. A
different seed diverges at turn 2, so the digest does catch differences.
Without the `item::seed` fix below, the check fails at turn 1.

Env vars: `CATA_DET_TURNS` (default 60), `CATA_DET_OUT`,
`CATA_DET_RNG_TRACE`, and `CATA_DET_DUMP` + `CATA_DET_DUMP_AT` (full state
behind a digest, for diffing).

## Causes found and fixed

None of these change game rules. Each changes which numbers the random stream
produces from a given seed: old seeds and old recordings give different (still
valid) outcomes.

1. **Every item construction drew from the world RNG.** `item.h` had
   `int seed = rng( 0, INT_MAX );` as a member initializer. Every item made,
   including default-constructed temporaries in UI and cache code (e.g.
   `Character::calc_encumbrance()` builds `item()`), advanced the world
   stream. A menu opened or a redraw then changed later fire, monster and
   combat rolls. Fix: `rng_item_seed()` draws from its own engine, which is
   re-seeded together with the world engine (`rng.cpp`). The seed's meaning
   (random per item: tile layering variety, weather noise in temperature
   catch-up) is unchanged.
2. **`weighted_list::pick()` drew even when the list was empty.** That is why a
   null item (no variants) still consumed a draw in `select_itype_variant()`.
   Fix: return `nullptr` without drawing when the total weight is 0
   (`weighted_list.h`).
3. **Presentation code drew from the world RNG.** These were weather/portrait
   sprite variants in tiles (every redraw, at a wall-clock rate while
   waiting), scrolling combat text direction (only with that display option
   on), NPC colours on the overmap view, and SDL sound playback: pitch, plus
   two `rng()` calls in `sfx::sound_thread`. The sound thread runs on its own
   thread during melee, pulping included, so it was also a data race on the
   world engine. Fix: `rng_cosmetic*()`, a separate engine per thread
   (`cata_tiles.cpp`, `output.cpp`, `overmap_ui.cpp`, `sounds.cpp`,
   `sdlsound.cpp`). The TILES and SDL_SOUND sites are not compiled in the
   curses build used for this check.
4. **Vehicles were processed in heap-address order.** `map::vehmove()` walked
   `level_cache::vehicle_list` (`std::set<vehicle *>`) for `gain_moves`,
   `thrust`, leaks and the `vehproceed()` tie-break, and walked a
   `std::map<vehicle *, bool>` for `idle()`. Fix: sort by position, name and
   facing first (`map_vehicle.cpp`). This one came from reading the code; the
   test scene's parked cars pass either way.

Test suite: the full default suite fails the same three cases on this branch
as on the commit before it (`memorials`, `available_reloadables`,
`monster_speed_description`). Run alone, `available_reloadables` is
seed-sensitive on both: the avatar isn't reset, so for some seeds its
expected cost of 322 comes out as 289 or 354.

### Test-process carry-over (harness only, not game bugs)

The earlier report of "not reproducible even single-threaded, diverges at
turn 2–5 in hot air/fields" was mostly state that one test scene leaves for
the next:

* weather: wind steers fire spread, smoke and hot air, and only updates on the minute;
* sound markers and scent;
* `game::new_game`: the first `do_turn()` of a process doesn't advance the turn;
* z = +1/+2 not cleared, so hot air and smoke from the previous scene remain;
* timed effects queued at absolute turns while the calendar is moved back.

The determinism test resets the first four and absorbs the rest with its
warm-up run. `perf_fire_over_items`' "fields digest" has the same weather
carry-over between its full-turn and fields-only phases.

### Seen but not changed

* `item::seed` also seeds the weather noise in item temperature catch-up
  (`item_degrade.cpp`), so each item sees its own weather rather than the
  world's. That looks like a bug, but fixing it changes the rules.
* `handle_key_blocking_activity()` redraws at 10 Hz of wall-clock time during
  activities. With fixes 1–3 it no longer touches the world RNG. Any future
  `rng()` call in draw code will reintroduce the problem; the trace tool
  finds it.

## Threading: the one concrete candidate

The candidate is **lightmap light-source casting** (`map::generate_lightmap` →
`apply_light_source` for each buffered source). It's pure: no RNG and no world
writes. In a burning city every fire tile is a source. Luminance merges with
`max` (`lm`, `sm`), which is exact in any order. Each of K worker threads
would cast a fixed strip of sources into its own `lm`/`sm` scratch buffers
(about 280 KB per thread), and the strips would then be merged with
`elementwise_max`. The result is bit-identical to serial for any thread count.
Light colour accumulates additively in floats, so it would be merged in strip
order. It differs from serial in the last bits, which affects tint only.

Size: about 200 lines (a fixed 4-thread pool, scratch buffers, the merge, and
a test comparing caches across thread counts on several scenes).

Gain: the lightmap is about 4.5% of a 90 ms burning-city turn. With 4 cores,
expect about 3 ms per turn (≈3%), more in scenes with many more fires.

Fire field processing (24%) is the bigger prize. It consumes RNG and updates
in place, so it needs a new, accepted random stream and snapshot semantics.
That's a larger decision.
