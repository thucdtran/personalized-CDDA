# Play-testing the perf branch

Branch: `claude/perf-slim` (the same game code as `claude/kind-maxwell-wrs7lx`, without its test-only reference paths). Mac build steps: `tools/playtest/README-mac.md`
(if present). On Linux:
`make -j$(nproc) RELEASE=1 TILES=1 LOCALIZE=0 BACKTRACE=1`.

## 1. Play on a copy of your world

Launch with your own folder so nothing touches your real saves:

```bash
./cataclysm-tiles --userdir ~/cdda-playtest/
```

Copy a world into `~/cdda-playtest/save/<World>/`, plus `config/` and `mods/` if
you use them. Saves made by this build load in the official build. The game
data and save format are unchanged.

## 2. What changed (all exact: the same game, just faster)

Each change was checked against the original code by equivalence tests (kept
on `claude/kind-maxwell-wrs7lx`).

| Area | Change |
|---|---|
| Fire | Skip items that can't burn; cache per-type burn results; cheaper per-tile work and hot air |
| Gas / fields | Cheaper add_field, spread_gas, create_hot_air |
| Reachability (monster zones) | Flood fill skips empty tiles. Optional open-sky shortcut (debug option, off) |
| Light / sight | Sunlight redone only where inputs changed; shadowcasting shortcuts |
| Monsters | Skip turn work that can't change the result |
| Items | Faster item weight and effect lookups; pickup no longer re-searches the inventory per item; spawning/dropping remembers tile volume |
| Item lists (AIM, pickup, V list) | Stacking key skips comparisons that can't match; V-list name set |
| Crafting menu | Tool qualities indexed per query |
| Zone sorting | Cheaper zone queries and sort scans |
| Item processing | Cheaper heat-radiation scan |
| Scent | Diffuse only around non-zero scent |
| Saving | Parallel compression; unchanged files skipped |
| Startup | Several data checks done in one pass |

**One deliberate behaviour change:** random rolls in the world no longer depend
on UI actions or memory layout (`README.md` §5). Same seed, same world;
old `--record` replays don't match any more.

**New debug options (off by default):**
- `REACHABILITY_SKY_SHORTCUT`: ~2% of a busy turn.
- `FOOD_NO_MATERIAL_DEFAULT_HEAT`: gameplay tweak, compare as you like.

## 3. Before vs after on the same machine

Build the baseline (original game code plus the same profiling tools) in a
second clone:

```bash
git clone https://github.com/thucdtran/personalized-CDDA cdda-baseline
```

```bash
cd cdda-baseline && git checkout 825a9cf7
```

Then build it the same way. Play the same world copy in each.

## 4. Measuring

- **Stall logger:** `CATA_PERF_STALL_MS=100 ./cataclysm-tiles ...` writes every turn
  slower than 100 ms to `<userdir>/config/perf/stall-*.txt`, with a per-phase
  breakdown.
- **Profile window:** Debug menu → Info → Profiling hooks → Start profile window.
  Do the slow thing, then stop. Writes `config/perf/profile-*.txt` (mean, p50 and
  max per turn, per phase). `kill -USR1 <pid>` toggles it from a terminal.
- **Recording:** `--record` records a session that can be replayed exactly
  (`README.md` §2). Send one if something is slow.

## 5. Things worth trying

1. **Burning:** wait (`.` or `5`) next to a big fire or burning town; pulp corpses
   near it.
2. **Lots of items:** open AIM / pickup / `V` on big piles; sort loot with zones;
   wait or pulp near a stockpile.
3. **Crafting:** open the crafting menu next to a big stockpile; filter; start a
   batch craft.
4. **NPC crafting:** followers crafting or sorting near a stockpile.

The current numbers for each are in `BENCHMARK_RESULTS.md` (when present) and
the summary page linked from the chat.
