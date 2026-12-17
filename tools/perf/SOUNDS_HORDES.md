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
