# Sounds and per-turn overmap work

Scenes: `tests/perf_sounds_hordes_test.cpp` (hidden `[perf]` tests). Timing is wall clock per
`game::do_turn()` plus the in-game `cata_timer` phases, with no profiler attached.

```bash
./tests/cata_test "perf_sounds_fight"     # 30 monsters, gunfire twice a turn + 12 other sounds
./tests/cata_test "perf_sounds_city"      # burning 8x8-house city, monsters (fires make noise)
./tests/cata_test "perf_hordes_wait"      # 3000 horde entities, 200 horde groups, 40 travelling
                                          # overmap NPCs, 8 h wait, a loud noise every 30 min
```

Env: `CATA_PERF_SH_TURNS`, `CATA_PERF_SH_HOURS`, `CATA_PERF_SH_HORDES`, `CATA_PERF_SH_GROUPS`,
`CATA_PERF_SH_NPCS`, `CATA_PERF_SH_MONSTERS`, `CATA_PERF_SH_SPREAD` (horde distance, tiles),
`CATA_PERF_SH_NOISE` (volume of the half-hourly noise; 2000 reaches the 180-submap signal cap),
`CATA_PERF_MIN_PCT` (breakdown cutoff).

## Where the time goes (before)

| scene | ms/turn | process_sounds | sound markers (avatar) | move hordes | overmap_npc_move |
|---|---|---|---|---|---|
| fight, 30 monsters + gunfire | 1.13 | 0.083 (7.4%) | 0.023 | – | – |
| burning city (56 monsters fit between the fires) | 18.4 | 0.178 (1.0%) | 0.112 | – | – |
| hordes, 2 h wait, hordes walking in | 2.05 | 0.093 (4.5%) | 0.012 | ~0.001 | 0.68 ms every 5 min |
| hordes, 8 h wait, hordes too far to hear | 0.16 | 0.001 | – | 0.001 | 0.68 ms every 5 min (~2 µs/turn) |

The rest of those turns is monster turns (`monmove`, another session's area) and fields in the
city (`process_fields`, another session's area).

Inside `process_sounds`, about 95% of the time (perf, hordes scene) was in
`monster::hear_sound`. Most of that was its "probably a fire" check: for every monster and
every sound cluster it scans the 9 tiles around the source for an `fd_fire` field of
intensity > 1 outside a fire container. Each scan resolves the `fd_fire` string id per tile.

## Change: share the fire check across listeners (exact)

`src/sound_fire_memo.h`. While `process_sounds` hands one sound cluster to every monster, the
source tile is fixed and nothing in `hear_sound` changes fields, terrain or furniture (it
changes the listener's wander target, anger and morale). So the answer is the same for every
listener of that cluster. `process_sounds` now sets a memo per cluster. The first listener that
reaches the check computes it, and the rest reuse it. The check has no RNG draws, so where it is
computed doesn't move any draw. Outside `process_sounds` (no memo) `hear_sound` scans as before.

Kill switch: `CATA_SOUND_FIRE_MEMO=0` (or `sounds::fire_memo_enabled = false`).

Results, same binary, kill switch on vs off:

| scene | process_sounds before | after |
|---|---|---|
| fight | 83.2 µs/turn | 22.4 µs/turn |
| burning city | 177.8 µs/turn | 52.5 µs/turn |
| hordes 2 h | 92.7 µs/turn | 12.8 µs/turn |

Whole-turn means move by less than run-to-run noise (monster turns dominate).

### Equivalence

`tests/sound_fire_memo_test.cpp`, tag `[sounds][monster]`:

- `sound_fire_memo_process_sounds_matches`: a scene with ~200 monsters of five kinds
  (including GOODHEARING, fearful and angry ones), fires of intensity 1, 2 and 3, one in a
  brazier (fire container). Six rounds of nine sounds each (on and next to the fires, far, quiet,
  loud, provocative or not) go through `process_sounds` with the memo on and off. Every
  monster's full serialized state and the next four RNG draws must match, for 4 seeds. It also
  checks that monsters reacted and that a different seed gives a different result.
- `sound_fire_memo_same_seed_turns_match`: 25 whole `do_turn()`s of the same scene with noise
  every turn, memo on vs off, compared the same way. It uses the reset recipe from
  `tests/determinism_test.cpp` and a warm-up run, plus a control (two runs with the same setting
  must match), for 2 seeds.
- Mutation check: a memo shared across clusters without the source check, and a memo that
  stores the negated answer, each fail both tests.

## What dominates horde turns

Two horde scenes, with the fire memo on:

- Hordes within ~300 tiles, noise 150, 2 h (`CATA_PERF_SH_HOURS=2`): 2.05 ms/turn. Per
  perf, 55% is `monmove`, which is almost all `monster::move`. Of that, 46% is
  `melee_actor::call` and 19% `monster::melee_attack`: the hordes that arrive keep attacking the
  test's invincible avatar. Then `Character::process_turn` 13%, `game::mon_info_update` 12%,
  sound processing 0.6%. Horde movement, horde signalling and sound emission together are
  under 0.2%.
- 6000 entities within 2400 tiles, noise 2000 (`CATA_PERF_SH_SPREAD=2400 CATA_PERF_SH_NOISE=2000
  CATA_PERF_SH_HORDES=6000 CATA_PERF_SH_HOURS=1`), so thousands walk across the overmap the whole
  time: 12.0 ms/turn. `monmove` is 69%, `mon_info_update` 16%, `move hordes` 0.55 ms (4.6%),
  `process_sounds` 0.23–0.25 ms (2%), `process_turn` 3%.

So monster hearing, horde movement and sound together are under 7% even in the heavy scene.
Horde turns are monster turns (claude/perf-monster-turns).

Inside `move hordes` (heavy scene): 41% `overmapbuffer::passable` → `horde_map::entity_at`
(up to four outer and inner `unordered_map` finds per candidate square), 16% loop itself, 10%
building the `squares_closer_to` vector, 6% horde iteration, 5–6% insert/extract on moves.

Tried and dropped: check passability only until the first passable candidate (only
`front()` is used), keeping every `get_existing` call for its side effects. It was exact and
passed an order-sensitive equivalence test, but it saved under 1% of `move hordes` (549 → 544
µs). Horde streams converge on a line, so the square ahead is usually taken by the entity in
front, and most candidates get checked anyway. A real gain would need a single position index
for `entity_at`, maintained on every horde insert, erase and extract. That touches every
`horde_map` mutation for at most ~0.2 ms/turn in an extreme scene, so it isn't done.

## Looked at and left alone

- **move_hordes** (`overmap::move_hordes`): about 1 µs/turn even with 3000 entities, because
  only active entities that track a target move. Half of what's left is
  `overmapbuffer::move_hordes` formatting a timer name per overmap per turn (diagnostic only).
- **signal_hordes** (from loud sounds): it iterates `zg` and the horde map in `unordered_map`
  order and draws RNG per group. Any restructuring would have to keep that order exactly. It
  didn't show up in any scene.
- **overmap_npc_move**: runs every 5 minutes, 0.68 ms with 40 travelling NPCs. It is mostly
  `overmapbuffer::get_travel_path` (overlaps claude/perf-travel) and `g->reload_npcs()` when an
  NPC moved.
- **process_sound_markers** (avatar): 12–112 µs/turn, mostly `Character::sees` per sound. Its
  RNG draws depend on `sees`, and it allocates a vector per marker. It's a candidate, but small.
- **cluster_sounds**: negligible at these sound counts.

## Overlap with other sessions

- `monster::hear_sound` lives in `src/monster.cpp` (claude/perf-monster-turns works in monster
  code). Only the fire check inside `hear_sound` changed, nothing in decisions, sight or paths.
- `overmap_npc_move` → `get_travel_path`: claude/perf-travel.
- The burning-city scene reuses `build_burning_city` from `tests/perf_fields_city_test.cpp`
  (fields session).

## Reading in a noisy world

Scene: `tests/perf_reading_noise_test.cpp` (hidden `perf_reading_noise`). The avatar reads SICP
(real `ACT_READ`, continuous, restarted when a session ends, as a player would) in a closed,
roofless 7x7 concrete room in daylight while the whole simulation runs. Noise sources combine:
thunderstorm (`rain`), a car with its engine running next to the room (`engine`), a burning
wooden house 30 tiles away (`fire`), 20/60/100 monsters outside (`monstersN`), 1500 overmap horde
entities with a car alarm every 2 minutes (`horde`), NPCs talking (`npcsN`), and all of them at
once.

```bash
CATA_PERF_RN_CASES=quiet,rain,engine,fire,monsters100,npcs6,rain+engine+fire+monsters60+horde+npcs6 \
CATA_PERF_RN_TURNS=1200 CATA_PERF_RN_AB=1 CATA_PERF_MIN_PCT=0 ./tests/cata_test "perf_reading_noise"
```

`CATA_PERF_RN_AB=1` runs every case twice in one process: this branch's kill switches all off,
then all on.

Where a reading turn goes (all switches off, 1200 turns):

| case | ms/turn | biggest phases |
|---|---|---|
| quiet | 0.11 | body temperature, process_turn, scent |
| rain | 0.21 | weather effects 6 µs, body temperature / wetness |
| engine | 0.16 | vehicle idle ~15 µs |
| fire | 0.47 | fields 251 µs |
| 100 monsters | 0.57 | monster turns 278 µs, monster-seen update 26 µs, sounds 12 + 6 µs |
| 6 NPCs talking | 0.86 | NPC turns (in monmove) 583 µs |
| everything | 3.35 | monster/NPC turns 2.2 ms, fields 400 µs, weather effects 75 µs, sounds 26 + 17 µs |

Per perf (everything): `monmove` 59%, `process_fields` 15%, `Character::process_turn` 3.8%,
`handle_weather_effects` 2.9%, `build_map_cache` 2.4%, `update_bodytemp` 2.1%, `vehmove` 2.1%,
`mon_info_update` 1.9% (of which 92% is `Character::get_visible_creatures`),
`process_sound_markers` 1.1%, `process_sounds` 0.4%. The activity distraction checks
(`get_distractions`) and `cancel_activity_or_ignore_query` are under 0.2%. With the room closed,
nothing is seen, so they're cheap. Cluster building and horde signalling don't show.

### Change: skip rain's no-op field walk (exact)

`map::decay_fields_and_scent` runs every turn while it rains. For every outdoor field entry it
does `field_entry cur = fp.second;` and ages `cur`, a copy that is then thrown away. So the walk
only counts entries. With `CATA_RAIN_DECAY_SKIP` on (default), the per-entry walk is replaced by
`to_proc -= fields.field_count()` (the same count: `field_count()` is the size of the map the
loop walks). Control flow, the per-submap counter, its error check, the field-cache reset and
scent decay are unchanged. `src/weather_decay_switch.h`, `src/map_contextual.cpp` (overlaps the
fields session's file, but only inside this weather-driven function).

Same-process A/B, `handle_weather_effects` per turn: everything 74.8 → 32.1 µs, 100 monsters
1.4 → 1.2 µs, rain alone (few fields) 6.1 → 5.8 µs. The shared fire check (above) in the same
runs: `process_sounds` 100 monsters 12.1 → 2.6 µs, everything 25.7 → 15.8 µs.

**Behaviour question (not changed):** because the loop ages a copy, rain never ages fields:
fire, smoke and so on outside don't burn out faster in the rain as the code clearly intends. Fixing
it (`field_entry &cur`) changes the simulation.

**Decision (user, 2026-12-17):** rain field ageing stays as upstream has it. The bug is left
unfixed and behaviour doesn't change. The exact skip above is kept.

### Equivalence

`tests/reading_noise_equivalence_test.cpp`, `reading_noise_kill_switches_match`
(`[sounds][reading][weather]`): for each kill switch (`CATA_RAIN_DECAY_SKIP`,
`CATA_SOUND_FIRE_MEMO`) and five scenes (rain+fire, engine+fire, fire+40 monsters, fire+4 NPCs,
40 monsters+horde): a warm-up run, two runs with the switch off (a control that must match), one
with it on. A per-turn digest must match turn for turn over 120 turns. It contains:

- the next RNG value (from a copy of the engine);
- the avatar's activity and moves left, and the turn reading stopped;
- the message log (count and last 5);
- every monster's type, position, wander target, urge, HP, anger, morale and moves;
- NPC positions, attitudes and activities;
- active overmap horde entities in iteration order;
- every field on z −1..1 with intensity and age;
- the scent grid.

3324 assertions pass. All runs share one call site, so `CATA_RN_RNG_TRACE=<prefix>` traces are
comparable with `tools/perf/rng-trace-diff.sh`.

The full combination (everything at once) is **not** compared in-process: it carries state
between scenes that the harness can't reset. The hidden `reading_noise_determinism_by_source`
shows which combinations replay. `tools/perf/reading-noise-ab.sh <SWITCH>` compares it across
two processes instead. Both switches are identical over 300 turns (below).

### Resolved: the "garbage wander target" was a bug in the test harness, not the game

In the full combination, sometimes every monster in earshot got the same absurd wander target,
e.g. `(32589,1655479424,32589)` (pointer bits: 0x7F.. is the top half of a user-space address),
and an urge near INT_MAX. A position check in `sounds::sound` caught the source: the scene's own
per-turn hook made talking NPCs speak through raw `npc *` pointers kept from scene build. The
game unloads and reloads NPC objects (e.g. `g->reload_npcs()` from overmap NPC movement), so
those pointers dangled and the hook emitted a sound at a garbage position. Its distance to each
monster overflowed negative, so `vol - dist` was huge and every monster "heard" it. The harness
now keeps character ids and looks the NPCs up each turn (`g->find_npc`).

- **Not in main, not in game code.** Only `tests/perf_reading_noise_test.cpp` held the pointers.
- With the fix, the hidden `reading_noise_garbage_probe` (the everything scene, 2 × 300 turns,
  checking every monster every turn) is clean in 5 of 5 processes. Before, it hit in 3 of 3,
  between turns 77 and 139.
- With the fix, `tools/perf/reading-noise-ab.sh` gives identical per-turn digests across
  processes for 300 turns of the everything scene: `CATA_RAIN_DECAY_SKIP` 0 vs 1 and
  `CATA_SOUND_FIRE_MEMO` 0 vs 1, 275,676 digest lines each.
- The game does accept sounds at any position. A caller that passes garbage gets every monster
  to wander for ~2^31 turns. A cheap guard (ignore sounds outside the map) would be a behaviour
  change for out-of-bounds sounds, so it isn't added.

In-process replays: see the next section for what leaked between scenes (fixed) and what's
left.

### In-process replay: what leaked between scenes, and what is left

`reading_noise_kill_switches_match` failed its own control in a full-suite run on main (two
switch-off runs of fire+40 monsters differed at turn 52 in a z=1 hot-air field). Hunting
with `reading_noise_determinism_by_source` (hidden; `CATA_RN_VERBOSE=1`,
`CATA_RN_DIFF_DIR=<dir>` dumps the first differing turn's two digests, `CATA_RN_RNG_TRACE`
traces draws), four leaks in the scene reset were found and fixed in
`tests/perf_reading_noise_test.cpp`:

- **Light level from the previous scene's weather.** `game::natural_light_level` is memoised
  until `reset_light_level()`. The reset changed the weather and then built the map caches, so
  turn 1 had clear daylight (106.8) under a thunderstorm (66.8) or the reverse, and monsters saw
  differently (first divergence: a dog's `parrot_at_danger` → `sees()`). The reset now calls
  `g->reset_light_level()` after the weather update. The game does that every turn, so this was
  harness-only.
- **Horde iteration order.** `clear_mongroups()` empties the horde maps, but
  `unordered_map::clear()` keeps the bucket arrays, so `move_hordes`' walk order (who moves
  first) depended on earlier scenes. The reset now swaps in fresh `horde_map`s.
- **Cached reachability and map caches.** The avatar outlives scenes, and so does its
  reachable zone. The tracker treats a zone as current from the sign of a tick that flips on
  every invalidation (upstream code), so a zone from two invalidations ago looks current. The
  reset zeroes the avatar's zone, invalidates the tracker, marks every cache on z −2..2 dirty and
  builds them with the lightmap. (In play, a creature whose zone wasn't touched for exactly two
  invalidations could be treated as in a stale zone. That's upstream behaviour, so it's only
  noted.)

- **Fields on other levels.** The reset cleared fields only on z −2..2. Hot air from the
  burning house rises past z 2, and earlier tests leave fields on any level, so leftovers kept
  being processed and changed from run to run. In full-suite order this made the control of
  fire+40 monsters differ at turn 52 (an extra z=1 hot-air field) on every attempt; in
  isolation those levels start empty, so the test passed there. The reset now clears fields on
  every level. Full suite (`--rng-seed 1`, main 79a665bf): this test passes. The suite's only
  failures are `map_helpers_tests.cpp:52` and `reloadables_test.cpp:20`, which also fail
  without this branch's changes.

After these, every combination (all six sources, and all six with one removed) replays
identically in-process, including the first run after a different scene, in most processes.
**What's left:** in some processes, busy scenes with fire and monsters part after ~100 turns.
Monsters choose different moves (positions and move costs differ) with identical RNG state up
to that point, so the difference comes from non-RNG state in monster turns. It varies from
process to process (address randomisation), which suggests something address-dependent in
monster movement. That's for claude/perf-monster-turns. Reproduce with:
`CATA_RN_TURNS=150 CATA_RN_DIFF_DIR=/tmp/dd ./tests/cata_test "reading_noise_determinism_by_source"`
(repeat until /tmp/dd has files).

The equivalence test is therefore built to stay exact under that flakiness. An attempt is
two switch-off runs (the control) and one switch-on run. It counts only if the control matches.
A differing control is retried, up to three attempts, and the switch passes only when an attempt
has all three runs identical turn for turn. Mutation check: a switch that decays scent twice
fails all three attempts ("SWITCH differs").

### Also found

- `horde_map`'s iterator assumes no empty per-submap maps (`horde_map.cpp`, `insure_valid`).
  `signal_sm` extracts idle entities with `unordered_map::extract` and leaves empty maps
  behind, so walking the idle view after a horde signal reads past the end. The game only walks
  the active view (`move_hordes`), so play doesn't hit it. A test or debug view that walks all
  flavours crashes.

### Left alone

- `mon_info_update` (twice per turn, either side of monster turns, so not redundant). Its cost
  is the avatar's per-creature sight checks: claude/perf-monster-turns.
- `process_sound_markers`: per sound, `has_flag(HEARING_PROTECTION)` and (for deafening sounds)
  `is_immune_effect` are looked up again. Hoisting them is exact only if nothing in the loop
  can change the character's flags (deafness effects, `handle_sound` for NPCs, activity
  cancellation). Worth ~1% in the full scene, not done yet.
- Monster and NPC turns and fields dominate every noisy reading scene (other sessions).
