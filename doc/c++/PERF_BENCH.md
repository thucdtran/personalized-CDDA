# Frame time benchmark

A scripted scene that times simulation, `cata_tiles::draw` and presentation
separately. It is off unless `CATA_PERF_BENCH` is set.

```sh
tools/perf/run_bench.sh /tmp/cdda_perf.csv
tools/perf/analyze_bench.py /tmp/cdda_perf.csv
```

Use an optimized build (`RELEASE=1 OPTLEVEL=-O3 RELEASE_FLAGS=-march=native`)
and an installed UltimateCataclysm tileset, or pass `OPT_TILES=<id>`.

| Variable | Default | Meaning |
|---|---|---|
| `CATA_BENCH_TURNS` / `CATA_BENCH_WARMUP` | 100 / 10 | recorded / unrecorded turns |
| `CATA_BENCH_SCENE` | `day` | `day` or `night` |
| `CATA_BENCH_SEED` | 12345 | world and scene seed |
| `CATA_BENCH_REPS` | 2 | extra draws of each turn per variant |
| `CATA_BENCH_VARIANTS` | 0 | comma separated rendering variants, drawn alternately |
| `CATA_BENCH_PARITY` | 0 | 1 compares the variants pixel by pixel |
| `CATA_BENCH_DUMP` | | directory for screenshots, needs parity |

`TIMEOUT` (300) is the limit for one run in seconds.

`tools/perf/compare_builds.py <old> <new>` runs two executables in turn and
fails if any turn differs in the simulated world or in the drawn frame. Matching
runs only cover this scene. Sections that a change cannot affect, such as
`present_us`, show how much the machine drifted.

When editing headers, build with `PCH=0`: headers in the precompiled header are
missing from the recorded dependencies, so their users are not rebuilt.

Row kinds: `turn` is the frame drawn by `do_turn`; `rebuild` redraws the same
world with draw points rebuilt; `idle` redraws it with nothing changed.
`sim_us` is `do_turn` without UI drawing and presentation. `world_hash` is equal
between runs that simulated the same thing.

`gpu_wait_us` is the time to drain submitted GPU work after a frame. It is
outside every other section.

The `sdl_*` columns stay 0 with stock SDL. For draw call, flush and render target
switch counts, build SDL 3.4.10 with `tools/perf/sdl3_counters.patch` applied and
put it first in `LD_LIBRARY_PATH`. Do not take timings with that build.
