# macOS release builds: -O3 instead of -Os

Upstream's Makefile builds macOS releases (`NATIVE=osx`, `RELEASE=1`) with
`-Os` (optimise for size); Linux release builds use `-O2`. This fork uses
`-O3` on macOS. Pass `OPTLEVEL=-Os` (or `-O2`) on the make command line to
build the old way.

## Measurement

Same commit (main 0f739c14) built three times on an Apple silicon MacBook Pro
(10 cores, Apple clang 21, tiles build), differing only in `OPTLEVEL`. The
bench scenes (`tests/perf_bench_test.cpp`, `bench_turns`, `bench_menus`,
`bench_noop` for data load) were run in rotation -Os, -O2, -O3, three rounds.
Median of the three rounds; ± is half the range.

| scene | -Os | -O2 | -O3 | -O3 vs -Os |
|---|---:|---:|---:|---:|
| burning town, no monsters (ms/turn) | 11.72 ±0.54 | 9.83 ±0.28 | 10.09 ±0.63 | -13.9% |
| burning town + 200 monsters (ms/turn) | 19.74 ±0.33 | 17.06 ±0.23 | 17.47 ±1.1 | -11.5% |
| burning town + monsters p99 | 21.94 | 18.91 | 19.12 | -12.9% |
| surrounded by 8 zombies (ms/turn) | 5.40 ±0.16 | 4.81 ±0.36 | 4.16 ±0.15 | -23.0% |
| quiet town, 150 monsters (ms/turn) | 1.511 | 1.283 | 1.233 | -18.4% |
| 8 h wait, wall (s) | 19.55 | 16.55 | 17.09 | -12.6% |
| 8 h wait, max turn (ms) | 6.24 | 11.32 | 4.81 | -22.9% |
| pulp 200 corpses (s; 802 turns in all three) | 0.0560 | 0.0462 | 0.0455 | -18.8% |
| 8 NPCs crafting at a 20k stockpile (ms/turn) | 10.03 | 8.75 ±1.8 | 8.19 ±0.55 | -18.3% |
| 8 NPCs, max turn (ms) | 42.1 | 39.3 | 34.6 | -17.8% |
| crafting menu open, 16k salt (ms) | 23.4 | 20.2 | 19.5 | -16.9% |
| crafting tab switch (ms) | 3.60 | 3.67 | 3.71 | +3.1% |
| AIM sort 16k items (ms) | 14.7 | 13.7 | 13.0 | -11.3% |
| pickup menu, 16k distinct items (ms) | 40.6 | 30.0 | 30.1 | -25.8% |
| game data load (s) | 8.19 | 7.46 | 7.36 | -10.1% |

-O2 and -O3 are close on average; -O3 was chosen for its tails (the -O2
build had larger p99/max spikes in the 8 h wait, NPC and pulp scenes) and
the fight scene (-23% vs -11%). Build time is the same (~5 min from scratch
on this machine); the game binary is 19% larger (31 → 37 MB).

The game itself is unchanged: same code, same random draws (pulping takes
802 turns in all three builds).
