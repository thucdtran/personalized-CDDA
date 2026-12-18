# Achievement tracker on save load

Upstream hotspot #8 in [UPSTREAM_HOTSPOTS.md](UPSTREAM_HOTSPOTS.md): **#46782**
(`achievements_tracker::deserialize` was 40% of a 13 s load), **#62591**, **#63903**.

**Short version.** On a save with a 10k-event log, building the achievement
watchers took **112 ms**; it now takes **23 ms** (−79%, 4.9×). The whole tracker
load (stats log plus achievements) went from 125 ms to 35 ms. Same results: an
equivalence test loads the same save both ways and compares everything,
including what happens in 1,500 more events of play after the load. The fix is
call-local (batch D): nothing is remembered past one `init_watchers` call.

## What was slow

Loading a save calls `achievements_tracker::deserialize` → `init_watchers`, which
builds a `requirement_watcher` for every requirement of every pending achievement.
Each one subscribes to a statistic; the first subscriber to a statistic builds its
state, and that state computes the statistic's current value from the whole event
log. jbytheway's 2021 diagnosis still held in part:

1. **Every statistic copied its source event set.** `event_source::get` returns an
   `event_multiset` by value, so a count over `avatar_moves` copied the full hash map
   of distinct moves (keys are `std::map<std::string, cata_variant>`). Each state
   constructor did this two or three times (`value()`, then `count()`/`first()` again).
2. **Every event transformation was recomputed, again and again.** A statistic over a
   transformation called `event_transformation::value`, which rebuilds the whole
   transformed set from its source, recursively through transformations of
   transformations. The transformation's own state then computed it again, with its
   value constraints (`equals_statistic`) computed twice more. Each statistic that
   shares a transformation repeated all of it.
3. `achievement_return_to_first_omt` is the worst case named in #46782: its
   `avatar_enters_first_omt` transformation filters every OMT ever entered against
   `first_omt`, which itself scanned a fresh copy of the OMT log each time. It stays
   pending for any character who never walks back to their first OMT, so its
   watchers are rebuilt on every load.

The other half of the 2021 diagnosis, `value_constraint::permits` recomputing a
statistic per comparison, was already fixed upstream (`updatable_value_constraint`
caches it).

## The fix (`CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1` turns it off)

`src/event_statistics.cpp`, `achievements_load` namespace:

- **`event_source::get_ref`**: statistics read an event type's set in place (a
  reference to the tracker's own set) instead of copying it. A copy of an
  `unordered_map` iterates in the same order, so `first()`/`last()` tie-breaks
  are unchanged.
- **`load_scope`** (opened by `achievements_tracker::init_watchers`): while it is
  open, each transformation's result is computed once per `stats_tracker` and
  reused by every statistic, transformation and transformation state built in that
  call. The memo is dropped when the scope closes, when the tracker records an event
  (`stats_tracker::notify`), and on `clear`, `deserialize` and destruction. No event
  is recorded inside `init_watchers` (building trackers never reports an
  achievement), so nothing can go stale.

With the switch off, every path runs the original code: `get_ref` fills a scratch
set from `get` (a move, no extra copy), and the memo is never used.

Registered in `src/perf_switches.cpp` ("Load: achievement watchers", changeable in
game, applies now) and in [SWITCHES.md](SWITCHES.md).

## Bench: `achievements_load` (in `bench_load`)

```bash
CATA_BENCH_ONLY=achievements_load ./tests/cata_test --rng-seed 1 bench_load
CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1 CATA_BENCH_ONLY=achievements_load ./tests/cata_test --rng-seed 1 bench_load
```

A long-played character's log is simulated: 10,000 events over ~208 days (OMTs
entered across a 160×160 area, moves over 14 terrains walking or running, kills of
20 monster types). The first OMT is never entered again, so "Return to your roots"
is pending, as in #46782. The log is saved, then loaded back 21 times the way
`game::unserialize` does: `stats_tracker::deserialize`, then
`achievements_tracker::deserialize`. Reports the median and the per-load
p50/p95/p99/max.

## Measurements

4-vCPU cloud VM, `RELEASE=1` build with frame pointers, same binary, the switch
flipped by environment variable, runs interleaved (fast, original) × 5:

| ms | original median (range) | fast median (range) | change |
|---|---|---|---|
| whole load | 124.5 (114.4–126.2) | 35.0 (30.8–36.0) | −72% |
| of which `stats_tracker::deserialize` | 11.3 (10.9–11.8) | 11.9 (10.4–12.1) | none (untouched) |
| of which `achievements_tracker::deserialize` | 112.5 (103.5–114.3) | 23.1 (20.3–23.9) | **−79%** |
| per-load p95 | 130.9 (119.0–144.0) | 35.9 (31.9–38.5) | |
| per-load p99 / max | 134.6 (121.7–146.4) | 35.9 (33.0–42.2) | |

Run-to-run spread is about ±10%; the gain is far outside it.

What remains in the 23 ms is computing each transformation once and each watcher
state's own copy of it. Going lower would need the results kept across loads or
turns (a cache that outlives the call), which this branch does not do; no
`-e` branch was made, since the call-local fix already takes the tracker from
~9× to ~2× the cost of parsing the stats log.

## Equivalence

`tests/achievements_load_equivalence_test.cpp` (`[stats]`, runs in the normal
suite): plays ~37 days (1,200 events, the first OMT revisited now and then) into a
save, then loads it with the fast path on and off. For each it records every score
and its description, 13 statistics (including `first_omt` and
`num_avatar_enter_first_omt`), every achievement's completion, hidden flag and UI
text, and the saved tracker JSON. Then it plays 1,500 more events, jumps past 91
days, and records again, plus every achievement reached or failed (in order, with
the turn) and the next random number. All entries must match; the test also checks
that the memo was used on the fast side and never on the original side, and that
achievements were reached after the load.

## Suite

- `./tests/cata_test --rng-seed 1` (with `test_user_dir/achievements` cleared): 2424 of
  2425 test cases pass; the one failure is the known `available_reloadables`. Two errors
  get logged mid-suite, both known upstream ones (the Labrador mutt, the globally unique
  evac_center), so the run still counts as failed.
- `--mods=magiclysm,mindovermatter,xedra_evolved`: 2415 of 2425 pass. The full modded
  suite gives exactly the same 10 failed cases and 59 failed assertions with
  `CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1`, so those failures don't come from this change.
  They are item, mutation and uncraft data checks under these mods, `available_reloadables`,
  and order-dependent mapgen, NPC AI and transparency tests.
