# Lighting and sight as data-parallel work (personal fork)

The question: can light and sight be vectorised, run on several cores or run
on the GPU (thought of as CUDA-style map-reduce; on a Mac that means Metal
compute), without changing the game? Light and sight feed the simulation
(monster and NPC vision, stealth, what the player sees). Any change to a value
changes the game, and same-seed runs must stay deterministic
([DETERMINISM.md](DETERMINISM.md)). So the bar for anything on the main path is
**bit-identical output, independent of thread timing**.

Short answer:

- **Several cores: yes, exactly.** Each light source's cast is independent and
  every write it makes is a `max`, so sources can be cast on any thread in any
  order and merged exactly. There is one exception, which is easy to handle (see
  below). The per-tile passes are independent per tile. Two prototypes
  implement this behind `CATA_LIGHT_THREADS` (off by default) and are
  bit-identical for 1–4 threads.
- **SIMD: exactness is possible, but the speed-up isn't there.** Fire and smoke
  break shadowcasting rows into spans 1–2 tiles wide, so there is nothing to
  fill the vector lanes with. The per-tile passes are dominated by gathers
  (submap field lists, several caches), not arithmetic.
- **GPU (Metal compute on a Mac, CUDA-style map-reduce): possible in
  principle, not worth it.** The map step (one work item per source × octant)
  and the reduce (an atomic `max` on the bit patterns of positive floats) are
  exact and order-free. Bit-identity with the CPU would need Metal's safe math
  mode, no FMA contraction and a check on each GPU and OS version. Unified
  memory makes the readback cheap. But about 3–5 ms of work is only 3–4× the
  cost of a dispatch plus wait, and the 4-thread CPU path already takes it to
  about 2.9 ms. Curses builds and other platforms would keep the CPU path, so
  there would be two implementations to keep bit-identical.

Machine for all numbers below: 4 hardware threads (Intel Xeon @ 2.30 GHz VM),
`RELEASE=1`, curses build.

## 1. Map-reduce view

For each part: the **map** (independent work items), the **reduce** (how their
outputs combine, and whether that is exact and order-free), and what
**blocks** a wide (many-core or GPU) version: path-dependent state, RNG order,
pointer-heavy data versus flat arrays, and problem size versus dispatch and
sync overhead.

| part (cost in the user's burning save) | map | reduce | exact, order-free? | blockers |
|---|---|---|---|---|
| lightmap: buffered source casts, `castLight` (3.2 ms of `generate_lightmap` 4.9) | one item per buffered source (8k), or per source × octant (≤64k) | `max` into `lm`, `sm` and colour, plus one colour `+=` per coloured source tile | `max`: yes. `+=`: exact if each write is split into before/after the source's index (below) | **path-dependent state inside a cast** (rows depend on earlier rows; a running mean per span), so an item is a whole cast, irregular in size (0 to ~6k tiles). Inputs are flat arrays (`transparency_cache`, source buffer). No RNG. **Prototype 1.** |
| lightmap: per-tile setup (~1.7 ms) | tiles | source buffer: `max` for luminance, **`+=` for colour** | the colour `+=` order is fixed by the scan order (float addition is not associative) | **pointer-heavy**: submap item stacks, field maps, the vehicle list. No RNG. |
| `build_transparency_cache` (2.3 ms) | tiles (per dirty submap) | none per tile; flags are ORed (`changed`, `seen_cache_dirty`) | yes | **pointer-heavy**: each tile's field list, and the product must keep the list's order. A flat per-tile translucency kept by the field code would make it a trivial map. |
| `update_visibility_cache` / `apparent_light_at` (~2.5 ms, with draw-time calls) | tiles | per-submap count of lit tiles (integer sum) | yes | reads the avatar and a field lookup per tile; a lazily built aim cache. **Prototype 2.** |
| `build_sunlight_cache` (2.6 ms, already incremental) | tiles of one level | none; level *z* reads level *z+1* | yes per level | sequential **across levels** (top-down dependency); only 21 steps of 17k tiles, already incremental |
| `cast_zlight`, avatar FOV (0.2 ms here; 27% of a quiet 6 ms turn) | 24 segments | `max` into 21 seen caches | yes | path-dependent inside a segment; **problem size**: 24 items; outputs overlap, so each worker needs private buffers (not prototyped) |
| monster and NPC FOV | one item per creature | none (each has its own result) | yes | goes through `map::sees` and caches; RNG-free, but the calls are interleaved with AI that does use RNG, so it would need batching before the AI runs |
| reachability flood fill (12.6 ms of the burning turn, §3b) | tiles, as labels | union of neighbouring tiles (`min` label) | membership yes; **visit order no** | the consumers depend on visit order (§3b) |

**Sequential inside one cast.** Recursive shadowcasting walks rows outward.
Row *r+1*'s spans are the parts of row *r*'s spans that were not blocked, so
rows depend on earlier rows. The cumulative transparency of a span is the
running mean `((d-1)·cum + cur)/d` along the chain of spans that led to it.
That is path dependent, and in floating point it is not associative, so one
cast cannot be reformulated as a per-tile "max over rays" without changing the
values. The independent units are therefore whole casts (sources) and whole
octants and segments, not tiles.

**The one non-`max` write.** A coloured source adds its own colour to its own
tile: `light_color_cache[p] += colour·L`. Every other write in the buffered
loop is a `max`. `max` is exact, commutative and associative (no NaN occurs,
and the values written are never -0). `+=` does not commute with `max`. The
serial result at such a tile *t* is

    max( max(level value, writes from sources before t's own) + add_t,
         writes from sources after t's own )

where "before" and "after" refer to the serial scan order. Every source has a
known index in that order. If each worker sends a write to *t* to a "before"
or "after" buffer by comparing indices, the reduction reproduces exactly that
expression, however the sources were split among workers and in whatever order
they ran. A cast never writes its own origin tile (rows start at 1). Each tile
holds at most one buffered source, so there is at most one `+=` per tile.

## 2. SIMD

**`castLight`'s inner loop.** For each tile of a row: a bounds check, two
slope divisions, a distance from the lookup table, then `light_calc`, which is
`fastexp` (an int and float bit trick, two multiply-adds, two int↔float
conversions and a division) followed by another division. After that come the
`check` and a strided store into `lm[x][y]`, one quadrant of a 16-byte cell.
Within a span the cumulative transparency is constant and the distance comes
from a table, so a run of tiles could be computed 4 or 8 at a time. The result
would be bit-identical, provided the compiler doesn't contract into FMA
(`-ffp-contract=off`, or no `-mfma`) and division and conversion stay IEEE,
which SSE and AVX guarantee.

It doesn't pay, for three reasons:

- The runs are short. [MAP_CACHES.md](MAP_CACHES.md) counted 1.7M cell writes
  for 3,600 fires, over 0.2–0.3M wedge rows. Fire and smoke change
  transparency from tile to tile, so spans are 1–2 tiles wide. A light-only
  copy of the cast with the slopes from a table and the light computed once
  per distance per row was bit-identical but 0.95–1.02× the speed. Per-row
  overhead and memory dominate.
- The stores are scattered. Four of the eight octants step along `x` in a row,
  with a stride of `MAPSIZE_Y × 16` bytes in the `[x][y]` mdarray. The other
  four step along `y`, which is contiguous, but each store writes one float of
  a 16-byte `four_quadrants`. Neither gives vector stores without a layout
  change (struct-of-arrays per quadrant), and that change touches every reader
  of `lm`.
- In open areas, where spans are long, the cast is already cheap.

**Per-tile passes.** `build_transparency_cache` spends its time walking each
tile's field list in the submap, a pointer chase. The product must keep the
list's order to stay bit-identical. Vectorising it needs the field data laid
out per tile (for example a translucency product kept up to date by the field
code), which is a data-structure change, not SIMD. `apparent_light_at` is
branchy and reads six caches plus a field lookup per tile. The common branch
(`vis · max(lm)`, then threshold compares) would vectorise, but the gathers
and the opaque-tile branch would stay. Spreading it over threads is simpler
and exact (prototype 2).

**Layout notes for any future SIMD work.** All grids are `[x][y]`,
contiguous along `y`. For castLight, the cheap octants are the four whose rows
step along `y`. A per-quadrant struct-of-arrays `lm` (4 × `float[x][y]`)
would make those stores contiguous.

## 3. GPU: Metal compute on Apple Silicon

**The kernel would be the CPU prototype, made wider.** The map step is one
thread per (source, octant): up to 64k threads, each running the recursive
cast with an explicit stack instead of recursion. The reduce: `lm`, `sm` and
colour are positive floats, and a positive float's bit pattern orders the
same way as a `uint`, so `atomic_fetch_max_explicit` on `atomic_uint` is an
exact, order-free `max`. That removes the per-worker buffers. Colour writes to
the tiles that have a `+=` still go to before/after slots by source index, and
a second tiny kernel (or the CPU) applies the `+=`. Nothing here depends on
thread order.

**Could it be bit-identical to the CPU?** Possibly, under conditions that
would have to be checked on every device:

- **Fast math is on by default in Metal.** It has to be off: the safe math
  mode, either through `MTLCompileOptions.mathMode` or the older
  `fastMathEnabled = NO`. Otherwise `x / y` and the conversions are
  approximate. With fast math off, I believe division is correctly rounded,
  and the `metal::precise::` functions are available, but this is from memory
  and must be confirmed by a test run on the device.
- **FMA contraction.** `fastexp` computes `6051102 * x + 1056478197`, and
  `light_calc` computes `transparency * distance`. Our x86 `-O2` build does not
  contract these into FMA, but the Metal compiler may. It has to be forbidden
  (an `fp contract(off)` pragma where available, or splitting the multiply and
  add with an intermediate the compiler can't fuse), and checked in the
  generated code.
- **Float-to-int conversion** (`static_cast<long long>` in `fastexp`)
  truncates toward zero on both. The values stay well within range.
- **Denormals.** Apple GPUs may flush them to zero. The intensities here are
  far above the denormal range; the cutoff is `LIGHT_AMBIENT_LOW`.
- **Every macOS update can change the shader compiler,** so a bit-identity
  test against the CPU would have to run at start-up, or at least in CI on
  the target machines. A mismatch must fall back to the CPU, never silently
  diverge, because same-seed determinism and replays depend on it.

**Dispatch versus work.** On Apple Silicon memory is unified, so
`transparency_cache` and the source buffer need no copy (`MTLStorageModeShared`),
and the readback is free. But the turn can't go on until the kernel has
finished, because monster AI reads `lm` in the same turn. Encode, commit and
`waitUntilCompleted` for a small compute pass typically costs on the order of
0.1–0.3 ms; I haven't measured it on this code. The work to replace is 3–5 ms
of single-thread casting per lightmap build (6.9 ms for the synthetic city).
A GPU might bring that to about 0.3–1 ms, given the divergence between
threads. The 4-thread CPU prototype already gets 2.9 ms. So the extra gain
over the CPU prototype is about 1.5–2.5 ms per build, under 3% of a 93 ms
turn. The costs: a second implementation, a GPU context on the simulation
thread, and a bit-identity check per OS update.

**Verdict:** not worth it for the lightmap. It becomes interesting only if the
lightmap is rebuilt several times a turn (several levels, or NPC-specific
light), or if the model changes to one that suits a GPU, below.

**What a GPU-native model would change.** The natural GPU formulations are:

- Per-tile ray marching to each source. That is about 8,000 sources × ~6,600
  tiles in reach × ~30 steps, roughly 1.6 G steps per level. Too much even
  for a GPU, unless sources are clustered.
- Propagation, in the style of jump flooding or light-propagation volumes. Each
  tile repeatedly takes the max over its neighbours of (neighbour light ×
  attenuation), about reach × 17k tile updates (≈0.8 M), well under 0.1 ms on
  a GPU and cheap even on CPU SIMD.

Both give different values from the current model. Propagation bends light
around corners (no hard shadow lines), loses the four-quadrant "lit from which
side" information that `apparent_light_helper` uses for walls, and replaces
the per-span running mean with a per-step product. Stealth, monster vision and
the seen area would all change. That is a game-design decision, not an
optimisation.

**Display-only work, which could move to the GPU:**

- **`light_color_cache`** (coloured light propagation) and its 3×3 blur. Only
  `cata_tiles` and `smooth_lighting` read it. Measured cost: turning colour
  off in the casts takes the burning city's buffered casts from 6.80 to
  6.41 ms and the 60×60 block from 17.2 to 16.0 ms, about 6–7%. The blur is
  one pass over 17k tiles. A GPU version could tint from the scalar `lm`
  that's already uploaded for smooth lighting, plus a jump-flooded "nearest
  coloured source" map. Gain: about 0.4–1.2 ms of CPU per lightmap build in
  burning scenes. The colour footprint would then only approximately follow
  the scalar shadows; it already only approximately does, which is why the
  blur exists.
- **Smooth lighting** already runs as shaders (`data/shaders/lit*.frag`).
- **Free and exact:** curses builds compute `light_color_cache` and nobody
  reads it. Skipping the colour casts and the blur there (`#if !defined(TILES)`)
  saves the same ~6–7% with no change to any simulation value. Not done, since
  the user plays tiles.

### 3b. Same pattern elsewhere: the reachability flood fill (analysis only)

`creature_tracker::flood_fill_zone` costs about 12.6 ms of the burning turn.
It assigns every creature a reachability zone: one 10-connected scanline flood
per zone over all levels, using a passability predicate (`transparent_cache_wo_fields`
or `passable`, and floor checks between levels).

That is **connected-components labelling**, the same map-reduce shape:

- **Map:** compute a flat passability bitmap per level and the vertical links,
  each a pure per-tile function. Today the predicate reads `maptile`s through
  the map (pointer-heavy). Flat bitmaps are the precondition for anything
  wide.
- **Reduce:** union the labels of neighbouring passable tiles, either with
  parallel union-find (link, then compress) or by label propagation where
  each tile takes the `min` of its neighbours' labels until nothing changes.
  Using the minimum tile index as the label is **canonical**: it doesn't
  depend on which thread linked what first, so it is deterministic. Run-based
  labelling over the bitsets (366k tiles) should take well under 1 ms on one
  core (an estimate, not measured); a GPU is not needed.

**What blocks an exact swap is order, not membership.** Zone membership
would come out identical, and zone numbers can still be handed out in
first-query order. But `creatures_by_zone_and_faction_` lists the creatures in
the flood's visit order from the first creature that asked. That order follows
the span stack and the levels, top-down. `find_reachable` returns the first
match in that list, so which monster is picked as a target depends on it.
Labelling doesn't produce that order. Options:

- run the old flood only to order the creatures (no saving);
- prove that every consumer is independent of order (for example,
  `for_each_reachable` callers that only collect);
- adopt a canonical order such as tile index, which is deterministic but
  changes which target is found first, and so changes the game.

Whichever is chosen, it is a decision about behaviour, not an optimisation.

## 4. The prototypes

Both are behind `CATA_LIGHT_THREADS=N` (default 0, the original code).
`light_parallel_threads()` in `src/light_parallel.h` is the switch that tests
flip. The pool is persistent, with N−1 helper threads; the main thread is
worker 0 and waits until all workers have finished. Nothing else runs while
it waits, so all shared state is read-only during the parallel part.

**Prototype 1: parallel buffered light sources** (`generate_lightmap`, in
`src/lightmap.cpp`).

1. Serially, list the buffered sources in the original scan order. Mark each
   tile where a source will add its own colour with that source's index.
2. Workers claim blocks of 8 sources through an atomic counter. Each worker
   casts into its own `lm`, `sm`, colour-before and colour-after buffers,
   which start at −∞, the identity of `max`. It uses the same function body as
   `map::apply_light_source` (`cast_light_source`, a template over the colour
   sink), so the two paths cannot drift apart.
3. Workers then reduce stripes of columns: `max` over the level and every
   worker, then the `+=` at marked tiles, then `max` with the after buffers.

The result is independent of the thread count and of scheduling. Levels with
fewer than 64 buffered sources take the serial loop. With few sources, filling
and reducing the buffers (about 0.3 ms per worker) costs more than the casts.
Everything before the buffered loop stays serial: characters, monsters,
vehicle arcs and directional light. So does everything after it: the overrides
and the blur.

**Prototype 2: parallel visibility pass** (`update_visibility_cache`, in
`src/map_cache.cpp`). Every tile is a pure function of caches that nothing
writes during the pass. Workers take stripes of columns, each with its own
per-submap lit count, and the counts are summed afterwards (integers, exact).
The avatar's aim cache is rebuilt lazily on its first read, so it is read once
on the main thread before the workers start.

**`cast_zlight` per segment: not prototyped.** The 24 segments write `max`
into the seen caches. They overlap on octant boundaries and on the avatar's
own level, so each worker would need private output buffers for every level
(21 × 70 KB) and its own `calc_cache` and span list, followed by a max-reduce.
Exact, but the lateral segments on the avatar's level do most of the work,
and fill plus reduce costs about 0.3 ms. Estimate: 1.2–1.8 ms down to about
0.7 ms in the quiet pulping scene, roughly 1 ms of a 6 ms turn. This is the
only one of the three that would help a quiet scene.

### Equivalence (`tests/light_parallel_equivalence_test.cpp`, regular tests)

`light_parallel_matches_serial` builds four scenes:

- a burning block with fuel after 8 turns of field processing, so smoke has
  spread, at midnight;
- the same block with a car with its headlights on, one of them a red test
  headlight;
- the coloured lights and the car at noon;
- the burning block with the car at dusk, when tinted sunlight writes colour
  before the buffered loop.

Every scene also has 300 scattered red and blue terrain lamps, fires, smoke and
walls, and a two-storey roofed building with fires on both floors, on levels
−1 to 2. Each step rebuilds every cache from scratch with the serial loop,
then with 1, 2, 3 and 4 workers. The parallel path is forced even for levels
with few sources. On levels −1 to 2 it compares `lm`, `sm` and
`light_color_cache` with `memcmp`, plus `has_colored_lights`; it also compares
`visibility_cache` on the avatar's level. This is done with the avatar on
z=0 and on z=1, and for three more turns of field processing.
`light_parallel_color_add_ordering` lines up coloured lamps next to fires, so
that every lamp tile is lit by sources on both sides of it in scan order.

1479 assertions, all passing. Mutation check: applying the `+=` after both
max-merges (instead of between them) fails the colour comparison. The existing
`[light]`, `[light_color]`, `[vision]`, `[shadowcasting]` and
`[perf_equivalence]` suites (139 cases) pass with `CATA_LIGHT_THREADS=4` as
well as without it.

### Timing (`./tests/cata_test perf_light_parallel`, hidden)

Each round invalidates every cache and rebuilds what `game::draw` builds,
rotating through the thread counts. Medians of 30 rounds. "Buffered" is the
buffered-source loop alone; "full" is `build_map_cache(0)` plus
`update_visibility_cache(0)`, from scratch.

| scene (buffered sources) | threads | buffered ms | visibility ms | full ms |
|---|---|---|---|---|
| burning city, 10×10 houses, noon (8,006) | serial | 6.94 | 2.69 | 27.1 |
| | 1 | 7.74 | 2.74 | 28.2 |
| | 2 | 4.72 | 1.65 | 24.0 |
| | 4 | **2.87** | **1.06** | **21.8** |
| burning city, midnight (8,006) | serial | 6.95 | 2.33 | 24.9 |
| | 4 | **2.74** | **1.02** | **19.8** |
| burning block 60×60, midnight (3,600) | serial | 17.15 | 1.55 | 44.2 |
| | 2 | 9.56 | 0.87 | 36.4 |
| | 4 | **5.27** | **0.70** | **31.7** |
| quiet night, 12 lamps (12, serial fallback) | serial | 0.07 | 0.68 | 20.9 |
| | 4 | 0.09 | **0.52** | 20.6 |

- With 4 threads the buffered casts run 2.4–3.3× faster. That's less than 4×,
  because the serial setup (listing the sources), filling and reducing the
  buffers, and load imbalance take the rest. With 1 worker the path is
  0.7–0.9 ms slower than the serial loop, so 1 is a test setting only.
- The serial path did not get slower from the refactor. In an A/B against the
  original `lightmap.cpp`, the full rebuild took 22.5 and 26.8 ms (new) against
  23.2 and 24.8 ms (original) in the city, and 44.0 and 47.5 against 42.7 and
  45.6 ms in the block. Both are within run-to-run noise.

**Projected for the user's save** (~93 ms per turn, 4 cores). `castLight` at
3.2 ms becomes about 1.3 ms. The `update_visibility_cache` part of the
visibility work drops to about 40%; calls to `apparent_light_at` made while
drawing are not covered. That is roughly **2.5–3.5 ms per lightmap build plus
visibility pass, about 3–4% of the turn**. In the 60×60 block scene it is
about 13 ms of a 44 ms rebuild.

## 5. Risks

- **Thread safety rests on "nothing writes during the parallel part".** The
  pass calls `apparent_light_at`, which reads the avatar, fields and caches.
  Today the only lazy writes on that path are the aim cache (read once before
  the workers start) and `nulfield`, which is touched only for out-of-bounds
  tiles, and the pass never reads out of bounds. A future lazy cache on that
  path would be a data race. The equivalence test would not necessarily catch
  it; a ThreadSanitizer run would.
- **Floating-point state is per thread.** If anything ever sets flush-to-zero
  or denormals-are-zero, or a rounding mode, on the main thread, the workers
  would not inherit it and results could differ. The defaults are the same
  today.
- **`max` needs no NaN and no −0.** Every value written is a positive
  intensity, or a non-negative colour times one. A NaN from `fastexp` would
  need a huge exponent, and transparency × distance stays small.
- **`debugmsg` from a worker.** No code reachable from the workers calls it,
  except `field_at` for an unloaded submap, which the serial transparency
  pass would already have reported.
- **Memory.** Each worker holds about 0.8 MB of buffers, kept between calls.

## 6. Recommendation

- Keep both prototypes behind `CATA_LIGHT_THREADS`, and play-test with
  `CATA_LIGHT_THREADS=4`. They are exact, and in fire-heavy scenes they save
  about 3–4% of a turn on 4 cores and 25–30% of a full light rebuild. They
  don't change quiet scenes.
- Don't pursue SIMD for `castLight` or the per-tile passes without first
  changing the layout (a per-quadrant `lm`, per-tile field translucency). The
  measured ceiling is about 1.0×.
- Don't put simulation light on Metal now. It might be possible bit-exact
  (safe math, no contraction, a per-OS check), but the remaining gain over 4
  CPU threads is about 2 ms per build. If smoother or cheaper coloured light
  is wanted, a display-only GPU colour pass is the place, with about 7% of
  the cast cost to gain. The free version of that saving is skipping colour
  in curses builds.
- For the reachability flood fill (12.6 ms), first decide whether creature
  order within a zone may become canonical. If it may, flat passability
  bitmaps plus run-based labelling could be worth more (by estimate) than everything in this
  document combined.
- If quiet-scene FOV matters more, `cast_zlight` per-segment parallelism is
  the next exact step, worth about 1 ms of a 6 ms pulping turn.
