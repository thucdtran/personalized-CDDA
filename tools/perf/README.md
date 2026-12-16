# Performance tooling (personal fork)

Short version: since the 2026 "de-charge" changes, stockpiles hold tens of
thousands of discrete items, and every code path that walks items nearby or
carried got 100–10,000× more input. These tools find which paths, measure how
they scale, and reproduce your slow moments.

| tool | what it answers | platform |
|---|---|---|
| In-game **profile window** | Which phase of the turn loop is slow while I do X? | all |
| In-game **stall logger** | What made *that* turn take 3 seconds? | all |
| **`--record` / `replay.sh`** | Hand over a session and reproduce it exactly, as often as needed | all (replay script: Linux/macOS) |
| **`attach-profile.sh`** | Which *functions* are slow? Flame graph of the running game | Linux |
| **`stack-sample.sh`** | Where is it stuck right now? (gdb, no perf needed) | Linux/macOS |
| **`[determinism]` test, `rng-trace-diff.sh`** | Does the same seed give the same world, turn for turn? Where does it first differ? (section 5) | all (script: Linux) |

## 0. Build for profiling

Optimized, with symbols and frame pointers so profiles show real function names
(curses build shown; add `TILES=1` for tiles):

```bash
CXXFLAGS="-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer" make -j$(nproc) RELEASE=1 BACKTRACE=1 LOCALIZE=0 CCACHE=1 TESTS=1 RUNTESTS=0
```

`BACKTRACE=1` in a release build keeps `-g1`: line tables and function names,
with no optimization cost. Official release binaries lack the hooks below.

## 1. In-game hooks (`src/perf_hooks.*`)

**Profile window.** Debug menu → Info → *Profiling hooks* → *Start profile
window*. Do the slow thing (e.g. smash a corpse pile), then stop the window the
same way. The report is written to `<config dir>/perf/profile-<time>.txt`:

```
turns: 1800  compute total: 41234.5 ms  mean: 22.908 ms  p50: ...  max: ...
Game Turn                                  41234.5 ms 100.0%  calls 1800  avg 22908 us
  monmove                                  ...
  process_fields                           ...
  build_map_cache                          ...
```

From a terminal (Linux/macOS) `kill -USR1 $(pgrep -n cataclysm)` toggles the
window. The toggle takes effect at your next key press, before that action runs.

**Stall logger.** Debug menu → *Profiling hooks* → set a threshold (e.g. 250 ms),
or start the game with `CATA_PERF_STALL_MS=250`. Every turn slower than that
gets its own breakdown in `<config dir>/perf/stall-<time>.txt`. If you're also
recording, a marker line goes into the recording too.

Time excludes waiting for your input. Granularity is the existing `cata_timer`
phases in `src/do_turn.cpp`; add a `cata_timer t( "name" );` anywhere to split a
phase further.

## 2. Record a session, hand it over, replay it (`src/input_recorder.*`)

1. Start the game with `--record` (or env `CATA_RECORD=1`) and load your save.
   Just before loading, the game copies the world folder and your
   options/keybindings into `<config dir>/perf/recordings/<time>/userdir/`,
   fixes the RNG seed, and starts logging every key press, tagged with the game
   turn and your position, to `input.log` (flushed continuously, so a crash or
   kill keeps it).
2. Play. Turning on the stall logger as well is useful: stalls are marked in the
   log.
3. When something is slow, quit (saving or not doesn't matter). Zip the
   recording folder and pass it over.

Replay:

```bash
tools/perf/replay.sh -P <bundle>
```

```bash
tools/perf/replay.sh -x -s 200 -r <bundle>
```

```bash
tools/perf/replay.sh -f 1234 <bundle>
```

The first plays the session back, profiles all of it, then gives you control.
The second exits at the end, logs stalls, and records a perf profile. The third
starts the profile window at event 1234 (find event numbers on the `M … stall`
lines of `input.log`).

Each key is delivered only when the game reaches the turn it was pressed on, so
wall-clock-gated polling (activity interrupt checks, animations) doesn't
desync the stream. The replay reports how many events ran at a different
position or turn ("desyncs"). It isn't guaranteed bit-exact (some code still uses
wall-clock time), but it reliably puts the game back into the situation that
was slow, which is what profiling needs. See section 5 for how to check
reproducibility.

Bundles contain your world save; they can be large.

## 3. Attach perf to the running game (Linux)

```bash
tools/perf/attach-profile.sh
```

```bash
tools/perf/attach-profile.sh -d 20 -o pulp-profile
```

The first records until Ctrl-C; the second records for 20 seconds. Output:
`top-self.txt` (where CPU time is spent), `top-inclusive.txt` (which callers
own it), `callers.txt`, `folded.txt`, and `flamegraph.svg` when
[FlameGraph](https://github.com/brendangregg/FlameGraph) is available
(`FLAMEGRAPH_DIR=...`). `folded.txt` also loads directly into
<https://www.speedscope.app>.

If attaching is refused: `sudo sysctl kernel.perf_event_paranoid=1`.

**Windows:** use Superluminal, Visual Studio's CPU Usage profiler (*Debug →
Attach to Process*), or `wpr -start CPU` / `wpr -stop out.etl` with Windows
Performance Analyzer. You need a build with PDB symbols. The in-game hooks and
the recorder work on Windows unchanged; only the shell scripts don't.

## 4. Where is it stuck right now? (gdb)

```bash
tools/perf/stack-sample.sh -n 20 -i 1
```

Run it during a long freeze. It prints the most common main-thread stacks.

## 5. Same seed, same world (`tests/determinism_test.cpp`)

World randomness comes from one engine seeded once (`--seed` on the command
line, or the recorder). Item seeds and presentation-only randomness (sprite
variants, popups, sounds) draw from their own engines, so UI and cache code
creating temporary items does not shift the world's random stream.

```bash
./tests/cata_test --rng-seed 1 "[determinism]"
```

```bash
CATA_DET_RNG_TRACE=/tmp/rt ./tests/cata_test --rng-seed 1 "[determinism]"
tools/perf/rng-trace-diff.sh /tmp/rt.1 /tmp/rt.2
```

The first runs a burning block with cars and animals through `do_turn()`
twice from the same seed and compares per-turn digests of the RNG, fields,
items, monsters and the avatar. The second records every draw with its caller
and prints the first draw where two runs differ, symbolised.
`CATA_DET_TURNS`, `CATA_DET_OUT` and `CATA_DET_DUMP` are described at the top of
the test file.

`tests/slim_equivalence_test.cpp` (hidden, `[slim_equivalence]`) runs a few
seeded scenes that exercise the optimised code and writes one digest per scene
to `CATA_SLIM_EQ_OUT`; diffing that file between two builds shows whether they
behave the same.

## 6. Save / autosave cost (`src/save_accel.*`)

A save used to spend about 60% of its time in zstd (level 7) compressing
overmaps and submap quads, one after another, and rewrote every loaded overmap
even when nothing in it had changed. Now:

- **Parallel compression.** Each overmap and quad is serialised on the main
  thread as before; compressing the text (a pure function of text, dictionary
  and level) runs on worker threads while the main thread serialises the next
  one. All file operations then happen on the main thread in the original
  order. Nothing reads game state off the main thread.
- **Skip unchanged.** If an overmap's view or terrain text, or a quad's text,
  hashes (XXH64) the same as what this session last wrote to or read from that
  file, and the stored size still matches, the file is not rewritten. Submaps in
  the reality bubble are rewritten anyway: their `turn_last_touched` changes
  each turn.
- **Cheaper JSON output.** `JsonOut::write( string_view )` writes unescaped
  runs in one call; the item output archive takes member names as
  `string_view`.

`CATA_SAVE_THREADS=N` sets how many threads compress, the main thread included
(default: hardware threads, at most 16).

The skip cache costs one hash map entry per quad file this session wrote or
read and still has in memory (about 150-200 bytes: the path string plus the
node), and two 16-byte values per loaded overmap. It is dropped with
`MAPBUFFER.clear()` (world load/unload) and per quad when the quad leaves
memory at a save; overmap entries live and die with their overmap.

The one byte-level difference: when zstd compresses in place inside the zzip
it can leave scratch bytes in the unused slack between the last entry and the
footer. No reader looks there (the footer is found from the frame at the start
of the file; entries by the offsets in the footer), and compaction drops it.
With skipping on, a skipped file is not appended to again, so the zzip holds
one copy of the entry instead of two; the content is the same.
