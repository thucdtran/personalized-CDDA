# Parallel and GPU work that cannot change the game (personal fork)

Question: where can spare CPU cores (or the GPU, when there is one) do work
without changing game behaviour, so that same-seed runs stay identical
([DETERMINISM.md](DETERMINISM.md))? Two kinds count:

- **(A) presentation and I/O**: work whose output is only drawn, or only
  speeds up reading and writing files.
- **(B) exact parallel simulation**: the result is bit-identical whatever
  the thread count.

Lighting is covered by the `claude/perf-lighting-parallel` session and is not
repeated here.

Short version:

- **Prototyped: reachability masks (B), debug option `REACHABILITY_PARALLEL`,
  off by default.** When the zones are rebuilt every turn (a burning town), the
  flood took 7.9 ms of a 22 ms turn. With the option it takes 5.2–5.7 ms on 2–4
  threads, and the turn drops to 19.5–20.5 ms. The flood itself is unchanged,
  so creatures are found in the same order. Equivalence: six randomised scenes
  on 1, 2 and 4 threads, a check of every mask bit against the original tile
  test, and a 30-turn same-seed determinism run with the option on vs off.
  - The gain is modest on this 4-core VM, where the mask build scales poorly
    (4.6 ms → 1.9 ms on 4 threads). It should do better on Apple Silicon
    performance cores.
- **The curses hit flash is not worth changing.**
  - A whole curses frame costs 0.5–1.0 ms here, of which the sidebar panels are
    0.33–0.39 ms.
  - A fight turn spends about 10 ms per hit flash and 70 ms per melee-attack
    animation waiting on purpose (`ANIMATION_DELAY` = 10 ms, times 7 for the
    attack animation).
  - So a map-only redraw would save under 2% of a fight turn's wall time.
    Not prototyped.
- **Drawing is not purely presentation.**
  - Both draw paths write map memory, which is saved: curses `map::draw` with
    `memorize( true )`, and the tiles `memorize_*` calls.
  - `game::draw` rebuilds the map caches mid-turn (`build_map_cache` /
    `update_visibility_cache`). The latter also writes the overmap "seen" state,
    which is saved.
  - Any draw-time change must keep those calls, in the same order and at the
    same moments.
- **GPU (deferred): nothing worth doing now.**
  - Draw-time effects are already fragment shaders.
  - The simulation candidates either need serial order (reachability, field
    of view) or need per-tile game data that would have to be uploaded each
    turn, which costs about as much as the work itself.
  - See [GPU](#gpu).

## 1. Measurements

All numbers are from a curses `RELEASE=1` build on a shared 4-core Linux VM,
using `CATA_PARALLEL_THREADS` and the scenes in
`tests/perf_parallel_neutral_test.cpp`. Medians are wall time and swing about
±10% between runs.

| scene | turn | of which | notes |
|---|---:|---|---|
| burning city 8×8 houses, 200 monsters, zones rebuilt every turn (`perf_parallel_city_turn`) | 21.9–22.7 ms | reachability flood 7.9 ms (1 flood/turn) | The rebuild is forced by a walled-in door that toggles every turn, standing in for burning walls. Brick houses don't change terrain otherwise. |
| same, `CATA_PERF_PAR_STATIC=1` (zones never rebuilt) | 17.4–18.4 ms | flood 0 | |
| fight: 8 zombies adjacent, 60 around (`perf_parallel_fight_turn`) | 9.6 ms | flood 7.8 ms; 2.7 animation frames requested per turn | Animation waits are not included (test mode). |
| one curses frame, open field, 60 monsters (`perf_curses_hit_frame`) | 1.04 ms | caches 0.01, map + creatures 0.57, panels 0.39, `doupdate` 0.07 | 200×60 terminal writing to /dev/null |
| one curses frame, burning city | 0.51 ms | caches 0.02, map + creatures 0.10, panels 0.33, `doupdate` 0.06 | most of the city is out of sight |
| one full flood of an open map (`flood_fill_zone_parallel_perf`) | 7.8 ms | | the original reference flood is 12.1 ms |

The fight turn contains the same full-map flood as the city: one terrain change
anywhere re-floods the whole open area. In the user's burning-city profile, the
flood was ~12.6 ms of a 93 ms turn.

## 2. Candidates, ranked

Columns:

- **map**: the independent pieces of work.
- **reduce**: how the pieces are combined.
- **state?**: whether the output can reach game state, and who reads it.
- **CPU gain**: measured or estimated per turn or frame.
- **GPU**: whether a GPU version is worth it.

| # | candidate | map | reduce | state? | CPU gain | GPU | effort |
|---|---|---|---|---|---|---|---|
| 1 | **Reachability tile test as per-level bit masks** (B, prototyped) | Per level (built when the flood first reaches it), 8-column chunks: the flood's tile test for 3 directions | None. Each chunk owns its bits, and the flood reads the masks. | Masks equal the original test bit for bit (verified). The flood is unchanged, so creatures are found in the same order. | **−2.2 to −2.7 ms per turn** whenever zones are rebuilt (flood 7.9 → 5.2–5.7 ms, 4 or 2 threads) | No. The test reads terrain, furniture, field and vehicle data per tile, which would have to be uploaded every flood. | done |
| 2 | Tiles: per-tile prepass in `cata_tiles::draw` (draw-points rebuild, tint prepass) | Rows of the view | Ordered render lists | Writes only render caches (`draw_points_cache`, `overlay_strings_cache`, `color_blocks_cache`, `p.com.*`). Map memory is written by the layer functions (`memorize_*`) and the memory sweep; those stay on the main thread. | Not measured (no tiles build here). Probably 1–5 ms per frame on a large view with a dirty draw-points cache; zero when the cache is clean. | No; sprite tint and smooth lighting already run in shaders | medium–high |
| 3 | Tiles: `pixel_minimap::build_batches` | Rows | Batches | Reads `visibility_cache`, `sees()`, attitudes; no memo was found in `sees()`. Writes only its own batches. | Not measured. It is rebuilt every frame with no frame cache, so caching it would beat threading it. | No | low (cache) / medium (threads) |
| 4 | Save load: decompress quads and overmaps ahead on workers | Per file: zstd decompress | Main thread parses in the original order | None: the bytes are identical, and parsing stays serial | Depends on save size. Mirrors the existing parallel save (README §6). | No | medium |
| 5 | Startup: parallel *Verifying* (3.4 s here) | Per factory | Messages in the original order | Verification runs mapgen on scratch maps (global state) and calls `debugmsg`. Not thread-safe as is. Two known cases also change data ([STARTUP.md](STARTUP.md)). | Up to ~2 s per world load | No | high |
| 6 | `update_visibility_cache` (apparent light per tile) | Rows | None | The per-tile light value is pure. The same pass writes the overmap seen state (saved), which must stay serial. | Small: 0.01–0.02 ms when nothing changed (measured inside the frame) | No | low, little value |
| 7 | Curses hit flash: redraw the map only | — | — | Panels have no RNG calls (`panels.cpp`, `widget.cpp`, `display.cpp`), but the sidebar overmap can create overmaps. | ≤ 0.4 ms per frame against 10–70 ms of deliberate delay | No | low, **not worth it** |
| 8 | Light colour 3×3 blur | Rows | None | Display only (cata_tiles tint, smooth lighting) | Small; part of lighting (sibling session) | No | — |

Why the tiles items (2, 3) are not measured: this VM has no display, and a
`TILES=1` build was not made in this session. Both are read-only apart from the
memory writes named above. A tiles profile from the Mac (`attach-profile.sh`
does not exist there; use Instruments) should come first.

## 3. The prototype: `REACHABILITY_PARALLEL`

Where: `creature_tracker::flood_fill_zone` (`src/creature_tracker.cpp`) and a
small worker pool (`src/parallel_neutral.*`).

- **When it switches on.** A flood that has asked its tile test more than
  `CATA_REACH_PARALLEL_MIN` times (default 8,000) switches to masks. Small
  indoor zones never pay for it.
- **What is built.** On the first question about a level, the whole level is
  answered at once: 132 columns in chunks of 8 on the pool.
  - Each answer comes from the level's `transparent_cache_wo_fields` row and one
    `maptile_at` per tile and per tile above, read against per-type flag tables
    for terrain (null, floor gap, movecost) and furniture (movecost ≥ 0).
  - `passable()` is only asked about opaque tiles whose terrain can be crossed.
  - Such a tile with a vehicle part is left to the main thread, because vehicle
    code was not audited for thread safety.
  - Each chunk builds its columns locally and stores them once. Without that,
    neighbouring columns share cache lines across threads, and 2 threads were
    no faster than 1.
- **What stays the same.** The span fill, the visitor and the zone
  bookkeeping are unchanged. Nothing changes while the flood runs, so the
  answers equal what the original test would return when asked.
- **Thread-safety preconditions.**
  - Level caches are fetched on the main thread before any work is handed out,
    because fetching a missing cache allocates it. Every `build_map_cache()`
    allocates all 21 levels, so in a running game none is new.
  - Workers only read: level caches, submaps, and the `ter_t` / `furn_t`
    tables.
- **Threads.** `CATA_PARALLEL_THREADS=N` sets the count (default: hardware
  threads, at most 8). With 1 thread the masks are built inline.

### Equivalence evidence

| test | checks |
|---|---|
| `flood_fill_zone_parallel_matches_reference` (`[parallel]`, normal runs) | 6 random scenes: extra rooms, walls, windows, doors, holes, stairs, a car, moved creatures. Forced mask path on 1, 2 and 4 threads. The zone lists of every creature (members, order, faction grouping) must equal the serial tracker's and the frozen reference flood's. Every mask bit must equal the original tile test (`reachability_parallel_verify`). 11k assertions. |
| `same_seed_runs_identical_with_parallel_reachability` (`[determinism][parallel]`) | The determinism scene for 30 turns from seed 4242. Zones are rebuilt every turn; option off vs on (forced, 4 threads, verify on). Per-turn digests of the RNG, fields, items, monsters and avatar must be identical. |
| `flood_fill_zone_matches_reference`, `flood_fill_zone_sky_shortcut_same_members`, `same_seed_runs_are_identical` | still pass |

Not a valid check: rebuilding the burning-city scene twice in one process
gives different digests even with the option off both times, so
`perf_parallel_city_turn` is for timing only.

### Found on the way (behaviour of the existing code, unchanged)

A creature standing where no flood can enter (for example inside a wall that
was built on it) keeps a zone number from two rebuilds back. Zone numbers only
flip sign per rebuild, so that stale number reads as current, and
`for_each_reachable` from that creature returns whichever zone now has that
number. The answer then depends on how many rebuilds came before.

- It is deterministic for a given history, so same-seed runs are unaffected.
- The equivalence tests avoid the state: they don't build on creatures, and
  they reset zones before each pass.
- A fix (clearing zones that were not reached) would change behaviour in that
  corner case, so it was left alone.

## 4. GPU (deferred)

Deferred by the owner: GPU work is postponed unless a case clearly pays off
(several ms per turn that CPU threads cannot recover, exact, cheap to
dispatch). None was found; the notes below are left as written.

SDL3's GPU API exposes compute pipelines. The device the tiles renderer uses
can be reached with `SDL_GetGPURendererDevice` (`src/sdl_wrappers.cpp`), and
results come back through `SDL_DownloadFromGPUBuffer` plus a fence. There is
no compute code in the tree today, and the only readback is
`SDL_RenderReadPixels`.

- **Cost of one round trip (estimate, not measured here).** Even on Apple
  Silicon's unified memory, SDL3 goes through transfer buffers. A per-turn
  upload, dispatch, fence wait and download is about 0.1–0.5 ms. The
  candidates above save 1–3 ms each, so the GPU would have to do most of a
  job's work to pay off.
- **Simulation (B).** The work that is cheap per tile needs game data per tile:
  terrain flags, furniture, vehicles, fields.
  - Packing that into buffers each turn is the same order of work as the
    test itself.
  - The parts that would use a GPU well depend on serial order: the flood's
    visit order, and shadowcasting's spans.
  - Lighting is the one case with a lot of independent per-source work
    (sibling session).
- **Drawing (A).** Tint, smooth lighting and the memory looks are already
  fragment shaders (`data/shaders`). What stays on the CPU is sprite
  selection and memory bookkeeping, which is branchy and writes saved state.

Verdict: revisit only if lighting moves to the GPU. Its output (per-tile
light) could then feed the existing shaders directly, with no readback for
drawing.

## 5. How to run

```bash
./tests/cata_test "flood_fill_zone_parallel_matches_reference"
```

```bash
./tests/cata_test "same_seed_runs_identical_with_parallel_reachability"
```

```bash
./tests/cata_test "flood_fill_zone_parallel_perf"
```

```bash
./tests/cata_test "perf_parallel_city_turn"
```

```bash
./tests/cata_test "perf_parallel_fight_turn"
```

```bash
TERM=xterm-256color ./tests/cata_test "perf_curses_hit_frame" < /dev/null
```

The first two are the equivalence checks (normal test runs; the second is the
determinism check). `flood_fill_zone_parallel_perf` times one full flood: serial,
and masks on 1, 2 and 4 threads. The city and fight scenes take
`CATA_PERF_PAR_HOUSES`, `CATA_PERF_PAR_MONSTERS`, `CATA_PERF_PAR_TURNS` and
`CATA_PERF_PAR_STATIC=1`. The last needs a terminfo entry and stdin that is not
a terminal; it is curses builds only.

In the game: Options → Debug → *Parallel monster reachability*.
`CATA_PARALLEL_THREADS=N` sets the threads and `CATA_REACH_PARALLEL_MIN=N` the
size threshold.

Build note: `src/parallel_neutral.h` is included by
`src/creature_tracker.cpp`, `src/parallel_neutral.cpp` and three tests. obj/*.d
only lists the PCH, so after editing the header, touch those files.
