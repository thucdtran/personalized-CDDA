# Latest bench run

```
tools/perf/bench.sh --base 825a9cf7 --head f9ebf895 --reps 3 --set turns,menus,load
```

Notes:
- The bench scenes come from `tests/perf_bench_test.cpp`; both commits ran the same file. Per-turn
  scenes time 60 turns (8 hours of waiting: 28,800; pulping: until done).
- Pulping takes 802 turns on both sides: one hit per turn is unchanged.
- **Examine and pickup menu, identical items** (REGRESSION, +33–50%): the display stack key is
  computed for every item. Most of it goes away with the key switched off; see the identical-items
  note in [BENCHMARK_RESULTS.md](BENCHMARK_RESULTS.md). It costs 3–10 ms at 16k items, against
  57 ms instead of 66 s for distinct items.
- **8 hours of waiting, worst turn:** two of three head runs had one turn of ~100 ms, where every
  base run stayed at 13–14 ms. Head also has more turns over twice the median (84–121 against
  53–83, out of 28,800). It isn't flagged because the third head run (7.8 ms max) makes the spread
  huge. Not investigated.
- **World reload** was +8% in the previous run and +4% here, now inside the noise.
- 4-vCPU cloud VM; spreads are from 3 runs per side.

base: `825a9cf7` (825a9cf7 Perf scenarios: real zombie corpses, composite base scene, save cost)  
head: `f9ebf895` (f9ebf895 Drop REACHABILITY_PARALLEL: slower than the fast serial tile test now o)  
3 reps per side, interleaved base, head, base, head; Linux x86_64, 4 cpus

| scene | unit | base | head | change | spread |
|---|---|---:|---:|---:|---:|
| burning town, 8x8 houses, no monsters | ms per turn | 16.5 | 13.1 | -20.6% | ±3.71 (23%) |
| burning town + 200 monsters | ms per turn | 35.5 | 24.1 | -32.2% | ±5.14 (14%) |
| avatar surrounded by 8 zombies, 60 more around | ms per turn | 12.9 | 5.98 | -53.8% (2.2x faster) | ±0.524 (4%) |
| quiet town, 150 monsters | ms per turn | 2.92 | 2.57 | -12.0% | ±0.142 (5%) |
| 8 hours of waiting in the quiet town (wall time) | s | 25.6 | 20.0 | -21.8% | ±3.36 (13%) |
| 8 hours of waiting: mean per turn | ms per turn | 0.890 | 0.696 | -21.8% | ±0.117 (13%) |
| pulp a pile of 200 killed zombies, start to finish | s | 0.079 | 0.061 | -22.9% | ±0.004 (5%) |
| pulp 200 corpses: game turns taken | turns | 802 | 802 | +0.0% | ±0.000 (0%) |
| 8 hungry NPCs crafting next to a 20k stockpile (mean) | ms per turn | 25.5 | 12.3 | -51.6% (2.1x faster) | ±3.88 (15%) |
| crafting menu open (FOOD tab), 16k salt nearby | ms | 162 | 58.7 | -63.7% (2.8x faster) | ±14.6 (9%) |
| crafting menu tab switch, 16k salt nearby | ms | 12.5 | 11.0 | -12.3% | ±2.53 (20%) |
| crafting menu filter, one keypress, 16k salt nearby | ms | 33.2 | 25.5 | -23.3% | ±6.65 (20%) |
| AIM open one tile, 16k items of 10 kinds | ms | 181 | 16.7 | -90.8% (10.8x faster) | ±12.5 (7%) |
| AIM 's' sort by name, 16k items of 10 kinds | ms | 183 | 16.4 | -91.0% (11.1x faster) | ±9.21 (5%) |
| AIM open all 9 tiles, 16k items of 10 kinds | ms | 40.8 | 24.0 | -41.0% (1.7x faster) | ±4.66 (11%) |
| examine a container holding 16k identical items | ms | 19.1 | 28.8 | +50.6% **REGRESSION** | ±3.71 (19%) |
| pickup menu, 16k identical items on one tile | ms | 8.94 | 11.9 | +33.2% **REGRESSION** | ±1.21 (14%) |
| pickup menu, 16k distinct items on one tile | ms | 65603 | 57.5 | -99.9% (1140.7x faster) | ±3549 (5%) |
| game data load (whole cata_test start-up, no tests run) | s | 20.3 | 15.9 | -21.5% | ±1.15 (6%) |
| reload the bubble's submaps from a saved world (town, 20k items) | ms | 268 | 278 | +4.0% | ±6.56 (2%) |

spread = larger half-range of the base and head runs; REGRESSION = head slower by more than 2x the spread and by more than 3%.

### Turn-time tails (ms per turn; spikes = turns over 2x the median)

| scene | p50 base / head | p95 base / head | p99 base / head | max base / head | spikes base / head | flag |
|---|---:|---:|---:|---:|---:|---|
| burning town | 16.5 / 13.1 | 18.1 / 15.1 | 18.7 / 15.5 (±24%) | 18.8 / 17.3 (±24%) | 0 / 0 |  |
| burning town + monsters | 35.5 / 24.1 | 39.9 / 26.9 | 41.0 / 28.0 (±16%) | 41.6 / 29.0 (±18%) | 0 / 0 |  |
| fight | 12.9 / 5.98 | 14.9 / 7.58 | 15.5 / 7.81 (±5%) | 15.7 / 8.57 (±5%) | 0 / 0 |  |
| quiet town | 2.92 / 2.57 | 4.66 / 4.20 | 5.24 / 4.44 (±6%) | 6.04 / 4.90 (±33%) | 1 / 0 |  |
| 8 hours of waiting | 0.883 / 0.677 | 1.12 / 0.908 | 1.28 / 1.06 (±14%) | 13.0 / 99.5 (±357%) | 71 / 107 |  |
| pulp 200 corpses | 0.087 / 0.068 | 0.121 / 0.097 | 0.152 / 0.115 (±9%) | 3.28 / 3.08 (±15%) | 5 / 3 |  |
| 8 hungry NPCs at 20k | 25.7 / 11.6 | 53.5 / 25.2 | 57.1 / 27.4 (±12%) | 60.5 / 53.7 (±14%) | 5 / 6 |  |

TAIL REGRESSION = head p99 or max worse than base by more than 2x its run-to-run spread and by more than 5%.
