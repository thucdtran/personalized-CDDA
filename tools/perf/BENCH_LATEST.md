# Latest bench run

```
tools/perf/bench.sh --base 825a9cf7 --head f9ebf895 --reps 3 --set turns,menus,load
```

Notes:
- The bench scenes come from `tests/perf_bench_test.cpp`; both commits ran the same file.
- Pulping takes 802 turns on both sides: one hit per turn is unchanged.
- **Examine and pickup menu, identical items** (REGRESSION, about +20–35%): the display stack key
  is computed for every item. Most of it goes away with the key switched off; see the
  identical-items note in [BENCHMARK_RESULTS.md](BENCHMARK_RESULTS.md). It costs 2–6 ms at 16k
  items, against 50 ms instead of 64 s for distinct items.
- **World reload** (REGRESSION, +8%): not investigated yet.
- 4-vCPU cloud VM; spreads are from 3 runs per side.

base: `825a9cf7` (825a9cf7 Perf scenarios: real zombie corpses, composite base scene, save cost)  
head: `f9ebf895` (f9ebf895 Drop REACHABILITY_PARALLEL: slower than the fast serial tile test now o)  
3 reps per side, alternating; Linux x86_64, 4 cpus

| scene | unit | base | head | change | spread |
|---|---|---:|---:|---:|---:|
| burning town, 8x8 houses, no monsters | ms per turn | 13.9 | 11.4 | -17.8% | ±0.514 (4%) |
| burning town + 200 monsters | ms per turn | 32.7 | 21.2 | -35.4% (1.5x faster) | ±1.24 (4%) |
| avatar surrounded by 8 zombies, 60 more around | ms per turn | 12.6 | 5.85 | -53.4% (2.1x faster) | ±0.112 (1%) |
| quiet town, 150 monsters | ms per turn | 2.96 | 2.53 | -14.3% | ±0.166 (6%) |
| 8 hours of waiting in the quiet town (wall time) | s | 24.0 | 20.4 | -15.1% | ±3.60 (15%) |
| 8 hours of waiting: mean per turn | ms per turn | 0.834 | 0.708 | -15.1% | ±0.125 (15%) |
| pulp a pile of 200 killed zombies, start to finish | s | 0.066 | 0.058 | -11.1% | ±0.008 (13%) |
| pulp 200 corpses: game turns taken | turns | 802 | 802 | +0.0% | ±0.000 (0%) |
| 8 hungry NPCs crafting next to a 20k stockpile (mean) | ms per turn | 23.3 | 12.4 | -46.7% (1.9x faster) | ±1.96 (8%) |
| crafting menu open (FOOD tab), 16k salt nearby | ms | 117 | 59.7 | -48.9% (2.0x faster) | ±8.61 (7%) |
| crafting menu tab switch, 16k salt nearby | ms | 10.3 | 9.68 | -6.3% | ±0.904 (9%) |
| crafting menu filter, one keypress, 16k salt nearby | ms | 22.2 | 27.5 | +24.0% | ±3.41 (15%) |
| AIM open one tile, 16k items of 10 kinds | ms | 163 | 12.3 | -92.5% (13.3x faster) | ±9.62 (6%) |
| AIM 's' sort by name, 16k items of 10 kinds | ms | 169 | 12.6 | -92.5% (13.4x faster) | ±9.24 (5%) |
| AIM open all 9 tiles, 16k items of 10 kinds | ms | 31.9 | 16.5 | -48.3% (1.9x faster) | ±1.82 (6%) |
| examine a container holding 16k identical items | ms | 17.0 | 22.7 | +33.7% **REGRESSION** | ±1.24 (7%) |
| pickup menu, 16k identical items on one tile | ms | 8.30 | 10.1 | +22.0% **REGRESSION** | ±0.448 (5%) |
| pickup menu, 16k distinct items on one tile | ms | 63772 | 49.9 | -99.9% (1278.1x faster) | ±919 (1%) |
| game data load (whole cata_test start-up, no tests run) | s | 20.0 | 14.5 | -27.5% | ±0.612 (3%) |
| reload the bubble's submaps from a saved world (town, 20k items) | ms | 249 | 269 | +8.3% **REGRESSION** | ±6.81 (3%) |

spread = larger half-range of the base and head runs; REGRESSION = head slower by more than 2x the spread and by more than 3%.
