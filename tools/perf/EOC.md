# Effect-on-condition (EOC) cost in EOC-heavy mods

Upstream hotspot #4 in [UPSTREAM_HOTSPOTS.md](UPSTREAM_HOTSPOTS.md): #78723 (3–4 s per tile),
#75705 (global EOCs), #72781, #74142, #76670. Mod *loading* is covered by [STARTUP.md](STARTUP.md);
this is the per-turn cost.

**Short version.** With Magiclysm, Mind Over Matter and Xedra Evolved loaded, EOCs took about
40% of a waiting turn, and one EOC, Xedra's `EOC_ANATHEMA_WITHDRAWS_FOR_NOW`, took 35% of an
8-hour wait on its own. Every second it checks 48 `u_near_om_location` conditions, each over 49
to 121 overmap tiles. Four exact fast paths, each with a kill switch, cut that EOC from
~650 µs to ~7 µs per second. They cut all EOCs in the modded wait from ~690 µs to ~47 µs per
turn. The modded 8-hour wait went from 41.7 s to 27.4 s (−34%), the quiet turn from 2.70 to
2.22 ms, and the walking step from 2.95 to 2.40 ms. Without mods nothing changes beyond the
run-to-run spread. Same results, same random numbers: the equivalence tests compare whole
runs with the mods loaded.

## 1. Bench scenes (`bench_eoc`, tests/perf_bench_test.cpp)

```bash
./tests/cata_test --rng-seed 1 bench_eoc
./tests/cata_test --rng-seed 1 --mods=magiclysm,mindovermatter,xedra_evolved bench_eoc
CATA_EOC_PROFILE=1 ./tests/cata_test --rng-seed 1 --mods=... bench_eoc     # per-EOC table
tools/perf/eoc-ab.sh --reps 5 --mods magiclysm,mindovermatter,xedra_evolved  # A/B, see 4.
```

The test harness never queues the avatar's recurring EOCs (a new game does, in
`game::start_game`). So every scene first calls `effect_on_conditions::load_new_character`;
without that, recurring EOCs cost nothing in any bench.

| scene | what it times |
|---|---|
| `eoc_quiet_turn` | the quiet town of `quiet_town_turn` (8×8 houses, 150 monsters, avatar walled in), 60 turns |
| `eoc_wait_8h_wall` / `eoc_wait_8h_turn` | 8 hours of waiting there (`CATA_BENCH_WAIT_HOURS`), wall time and per turn |
| `eoc_walk_step` / `eoc_walk_shift_step` | 600 steps east over open fields (`CATA_BENCH_WALK_STEPS`): steps without and with a map shift. The overmap along the route is set to fields and the next tile is cleared, so the walk never stops at water or a tree |

`CATA_EOC_PROFILE=1` (`src/eoc_profile.h`) times every `effect_on_condition::activate` by id
(inclusive of the EOCs it runs). `bench_eoc` prints the table after each scene. With the
variable unset, `activate()` tests one static bool.

## 2. Which mods, which EOC kinds

EOC definitions in the tree (`"recurrence"` marks recurring ones; `global` ones run on the
avatar's turn, `run_for_npcs` also for every NPC in the bubble):

| data | EOCs | recurring | global | run_for_npcs | EVENT EOCs (top events) |
|---|---|---|---|---|---|
| core (`data/json`) | 1130 | 137 | 118 | 5 | 78 (`avatar_enters_omt` 27) |
| Magiclysm | 315 | 17 | 3 | 3 | 80 (`opens_spellbook` 36, `avatar_moves` 6) |
| Mind Over Matter | 1508 | 171 | 15 | 5 | 141 (`spellcasting_finish` 43, `avatar_moves` 8) |
| Xedra Evolved | 1549 | 102 | 23 | 3 | 293 (`character_wakes_up` 35, `avatar_moves` 23, `avatar_enters_omt` 14) |
| Aftershock | 292 | 9 | 7 | 2 | 44 |
| Innawood | 16 | 2 | 2 | 0 | 1 |

The scenes use Magiclysm + Mind Over Matter + Xedra Evolved together (279 queued recurring
EOCs, against 138 for core alone). Innawood adds no EOC cost: its 2-hour per-EOC table lists
only core EOCs. Aftershock can't run these scenes, because it has no `mon_zombie`.

Before the changes (one run each, modded, fast paths off):

| scene | core only | + Magiclysm, MoM, Xedra |
|---|---|---|
| quiet turn, median | 1.77 ms | 2.79 ms |
| 8-hour wait, mean per turn | 1.06 ms (2 h) | 1.78 ms |
| walking step, median | 3.07 ms | 4.45 ms |

What the time goes to (perf, `--call-graph fp`, the modded 4-hour wait): `game::do_turn` 66.8%
of samples, of which `process_effect_on_conditions` 26.9% (40% of the turn), and inside it
`f_near_om_location` 23.0%. Per-EOC table, 8-hour modded wait, before:

| EOC | calls | µs per call | total |
|---|---|---|---|
| `EOC_ANATHEMA_WITHDRAWS_FOR_NOW` (Xedra, every second, global) | 28800 | 615 | 17.7 s of 51.2 s |
| `EOC_MAGICLYSM_GAME_START_HUMANS_ARE_HUMAN` (every turn) | 28800 | 13.0 | 0.38 s |
| `EOC_RECLAIMER_WITHDRAWS_FOR_NOW` (core, every second) | 28800 | 9.9 | 0.28 s |
| `EOC_RandEnc_RC_Shoppers_add` (core, radius-30 `u_near_om_location`) | 9 | 519 | 4.7 ms |
| the rest (≈60 recurring EOCs, mostly 1–7 µs) | | | ≈1.5 s |

So the kinds, in order:
1. **Condition evaluation, one condition kind**: `u_near_om_location` loops over every overmap
   tile in a square. Per tile it asks the overmap buffer for the terrain, copies the location
   string, calls `overmap_buffer.mapgen_args` (a hash lookup, read only for
   `FACTION_CAMP_START`), and strips the terrain id of up to ~20 suffixes before comparing.
   `EOC_ANATHEMA_WITHDRAWS_FOR_NOW`'s condition is an `or` of 48 of these (churches,
   cathedrals, synagogues at range 5; rivers, lakes, oceans at range 3), about 4,800 tiles every
   second, evaluated before the cheap `u_monsters_nearby` test that nearly always fails.
2. **Recurring global EOCs that run every second** (about 12 in these mods). Each is cheap, but
   together they cost 35–80 µs per turn. Their conditions are mostly `math` with
   `u_monsters_nearby` (a pass over every creature) and trait or effect tests.
3. **String→id lookups at evaluation time**: `u_has_trait`/`u_has_any_trait` intern each trait
   name on every call (`universal_string_id_intern`, 13% of what was left after 1.).
4. **Event EOCs** (`avatar_moves` on every step): 11% of a walking step with the mods, of which
   ~40% was `eoc_events::notify` rebuilding the event's context map (variant → `diag_value`,
   string-keyed inserts) and the alpha-key list once per EOC.
5. **Math evaluation**: per function call, every argument (`thingie`) and every keyword pair
   (with its key string) was copied into a lambda capture.
6. Per-activation overhead (dialogue copies, the callstack string): a few % of EOC time; left
   alone.

Not found here: no math parsing at run time (expressions are parsed at load), and no
per-monster or per-tile EOC storm in these scenes. The `PSI_NO_COMBAT_POWER_MONSTER_*` event
EOCs run about 16 times per turn when monsters fight, at 4–7 µs each.

## 3. What changed (exact, with kill switches)

`src/eoc_fastpath.h`: one switch per fast path. Every switch starts on unless its environment
variable is `1`. Tests flip them with `eoc_fastpath::set_enabled` / `set_all`.

| switch | env (off) | what |
|---|---|---|
| `near_om` | `CATA_NO_EOC_NEAR_OM=1` | `u_near_om_location` / `npc_near_om_location` with a constant location (not the two `FACTION_CAMP_*` keywords): (a) the string is resolved once; whether a terrain type matches is remembered per type (it depends on the type's id alone); `mapgen_args` is called once, where the original first called it. (b) A **snapshot** of the square's terrain, recorded during a normal scan (same `ter()` calls in the same order), is kept if the scan read every tile and no overmap terrain changed meanwhile. Later checks around the same tile at the same or a smaller range read it. (c) Each condition remembers its **last answer** for (place, range). Both (b) and (c) are only used while `overmap_terrain_epoch` is unchanged |
| `const_ids` | `CATA_NO_EOC_CONST_IDS=1` | `u_has_trait` / `u_has_any_trait` with constant names: `trait_id`s built at load, not interned per evaluation |
| `event_ctx` | `CATA_NO_EOC_EVENT_CTX=1` | `eoc_events::notify`: the event's context map is built once per event (on the first EOC, as before) and each EOC's dialogue copies it; the alpha-key list is static |
| `math_args` | `CATA_NO_EOC_MATH_ARGS=1` | `func_diag::_update_diag_args/_kwargs`: the visitors read arguments by reference instead of copying them |

**Why the snapshot and the memo are exact.** `src/overmap_terrain_epoch.h` is a counter that
changes on every `overmap::ter_set`, on every overmap constructed or destroyed, and around
`populate`, `generate`, `unserialize` and `unserialize_omap`. Those are all the places that
write `layer[].terrain`. The original's only side effects are in `overmap_buffer.ter()` (it can
create, load or generate an overmap, with random numbers). A recorded square or answer is used
only if the epoch did not change while it was computed and has not changed since. All its
overmaps therefore existed when it was computed and still exist, so the `ter()` calls it skips
would have had no side effects, and every tile still has the recorded terrain. The scan that
records it makes the original's calls in the original's order, so overmaps it touches first
are generated the same way. A scan that stops early at a match is not recorded as a snapshot
(it did not read every tile), but its answer is remembered: the same scan would stop at the
same tile again after touching the same, existing overmaps.

Files: `src/condition.cpp` (near_om, const_ids), `src/effect_on_condition.cpp` (event_ctx,
`CATA_EOC_PROFILE`), `src/math_parser.cpp` (math_args), `src/overmap.cpp` and
`src/savegame.cpp` (epoch bumps), `src/eoc_fastpath.{h,cpp}`, `src/eoc_profile.h`,
`src/overmap_terrain_epoch.h`.

Equivalence (`tests/eoc_fastpath_equivalence_test.cpp`, tags `[eoc][eoc_fastpath]`, run with and
without `--mods=magiclysm,mindovermatter,xedra_evolved`, all pass; also
`./tests/cata_test eoc_near_om_location_first_touch_matches_original` on its own):

| test | checks |
|---|---|
| `eoc_near_om_location_matches_original` | 56 condition shapes (10 locations × ranges 0, 1, 3, 5, 12, the default range, both `FACTION_CAMP_*` keywords, a variable location that changes, the npc side, an `or` of three) at 11 places (other z levels, 25–40 tiles away), switch off/on/on/off/on: identical answers. Then a church appears 3 tiles away under a recorded square, a forest next to it, both go again: identical, and the church is seen |
| `eoc_near_om_location_first_touch_matches_original` (hidden: run it on its own, it resets the overmap buffer) | drops every overmap, seeds the RNG, evaluates at the corner of four overmaps no one has touched: same answers, same generated terrain, same next random number, off and on |
| `eoc_has_trait_matches_original` | constant and variable names, avatar and NPC side, traits added, the variable changed |
| `eoc_fastpaths_whole_run_matches_original` | 1,800 turns from the same start with the avatar's recurring EOCs queued, 6 monsters, a step east or west every 10 turns, and a church appearing and disappearing next to the avatar. Every 450 turns it compares globals, avatar variables, effects, traits, the queued and inactive EOCs with their times, monsters, the last 200 messages and the next random number. Runs: off, on, off again; all identical. A discarded warm-up run of the same length comes first: the first long run in a process sets one-time state (sleep state, hunger display effects) that would differ otherwise |

The whole-run harness resets what outlives the map clearing, as `tests/determinism_test.cpp` does:
scent, sounds and sound markers, and the weather's next-change time. It also puts the avatar at the
bubble centre before teleporting, keeps the walk inside the central submap (no map shift), and
checks that `do_turn` never asked for input and that the map never shifted. Without these, the run
depended on what earlier tests left behind. libc++ (macOS) showed it: off-vs-off differed there,
because a monster's random pick among scent-chosen tiles takes a range-dependent number of
engine steps. Checked with a clang++-18 `USE_LIBCXX=1` build: all `[eoc_fastpath]` tests pass, with
and without the mods, alone and after other test sets. The same holds on libstdc++.

The existing `[eoc]`, `[math_parser]` and `[condition]` tests (60 cases) pass with the fast paths on.

**Switch timing.** Each `CATA_NO_EOC_*` variable is read once, at first use
(`src/eoc_fastpath.cpp`, the only place they are read), into a flag that is tested on every
call. Flipping a flag mid-game is safe for all four. Each call takes either the fast or the
original path. The near_om memo and snapshot stay valid while off: they are guarded by the epoch,
not by the switch. Nothing needs a cache flush, and nothing is startup-only.

**Verify mode for the near_om memo and snapshot: `CATA_EOC_NEAR_OM_VERIFY=1`** (read once at first
use, safe to flip mid-game; `eoc_fastpath::set_near_om_verify`). Every answer taken from the memo
or the snapshot is recomputed the original way (the original per-tile loop for a plain terrain
name). A mismatch is counted (`eoc_fastpath::near_om_mismatch_count`), the recomputed answer is
used, and the first mismatch is reported with `debugmsg`. The recomputation has no side effects:
the epoch is unchanged, so every overmap it reads exists. Test `eoc_near_om_verify_mode`:
- verify on through conditions at three places while a church appears and goes, plus a 600-turn
  whole run (with the mods: Xedra's anathema EOC). It recomputes, finds no mismatch.
- a terrain write hidden from the epoch: it reports the stale answer and returns the right one.

With verify on, the modded `bench_eoc` and the `[eoc]`/`[condition]` tests log no mismatch.

**Safety conditions for the across-turn near_om memo and snapshot:**
- (a) **Done; not funnelled through one function.** Every terrain writer bumps the epoch:
  `overmap::ter_set` (also the path for `mapgen_update`'s overmap changes, special placement and
  debug edits), the overmap constructor and destructor (creation, loading from disk, unloading,
  `overmapbuffer::clear`), `init_layers`, `populate`, `generate`, `unserialize`, `unserialize_omap`.
  Those are all the places that write `layer[].terrain` (`grep 'terrain\['` in `src/`).
- (b) **Done:** plain terrain names only; `FACTION_CAMP_ANY/START` and variable locations take the
  original code.
- (c) **Done:** the verify mode above.
- (d) **Partly done.** Terrain changing mid-run through `ter_set` is tested, in conditions and in
  the whole run, and so is first-touch overmap generation (hidden test). Not yet tested:
  an EOC `mapgen_update`, creating a faction camp, walking off the overmap edge into new
  generation, save and reload.
- (e) **Done:** `CATA_NO_EOC_NEAR_OM=1`.

How long each fast path remembers state: `near_om` keeps the per-terrain-type match table for the
life of the loaded data, and the memo and snapshot until the next epoch change (across turns).
`const_ids` keeps ids built at load for the life of the data (fixed, nothing to invalidate).
`event_ctx` keeps its state for one event; `math_args` keeps none.

Known flaky bench check: `eoc_walk_step`'s "walked far enough" check failed once in four
modded full-scene runs, when the walk ran after the wait in the same process; it is a bench check,
not a test, unrelated to the verify mode.

## 4. A/B (interleaved, same binary, fast paths off vs on)

`tools/perf/eoc-ab.sh` runs `bench_eoc` alternately with every switch off and on, and reports
the median over reps and each side's spread (min..max). 8-hour wait, quiet town, 600-step walk.

**Magiclysm + Mind Over Matter + Xedra Evolved, 5 reps each side:**

| metric | off: median (spread) | on: median (spread) | change |
|---|---|---|---|
| 8-hour wait, wall | 41.73 s (41.48..42.05) | **27.40 s** (26.23..28.41) | **−34.3%** |
| wait turn, mean | 1.449 ms (1.440..1.460) | **0.951 ms** (0.911..0.987) | −34.3% |
| wait turn, p50 | 1.423 (1.416..1.429) | **0.920** (0.887..0.922) | −35.3% |
| wait turn, p95 | 1.726 (1.702..1.737) | **1.245** (1.185..1.522) | −27.9% |
| wait turn, p99 | 1.942 (1.835..2.137) | **1.529** (1.307..1.786) | −21.2% |
| wait turn, max | 9.22 (9.20..13.91) | 8.93 (8.77..14.13) | within spread |
| quiet turn, p50 | 2.701 ms (2.644..2.771) | **2.215 ms** (1.968..2.313) | −18.0% |
| quiet turn, p95 | 4.178 (3.985..4.516) | **3.513** (3.409..3.953) | −15.9% |
| quiet turn, p99 | 4.638 (4.463..5.168) | 4.075 (3.929..4.554) | −12.1% (spreads touch) |
| quiet turn, max | 5.046 (4.943..5.742) | **4.579** (4.446..4.838) | −9.3% |
| walking step, p50 | 2.947 ms (2.700..3.912) | **2.401 ms** (2.214..2.497) | −18.5% |
| walking step, p95 | 3.418 (3.266..6.297) | 2.949 (2.740..3.072) | −13.7% (spreads overlap) |
| walking step, p99 | 6.764 (5.672..9.107) | **5.478** (5.114..5.979) | −19.0% (spreads touch) |
| walking step, max | 7.284 (7.004..9.534) | **6.660** (6.437..6.930) | −8.6% |
| step with a map shift, p50 | 23.99 ms (23.05..29.52) | 23.44 (22.48..25.07) | within spread: no gain claimed |

(The "turns over 2× median" counts go up only because the median went down.)

**Core only (no mods), 3 reps each side:** everything within the spread. Wait 23.44 s
(23.00..27.92) → 23.75 s (23.42..24.32); quiet turn p50 1.744 → 1.740 ms; walking step p50
2.484 → 2.493 ms; map-shift step 23.33 → 22.97 ms. Nothing to gain without the mods, and no
regression.

Per-EOC table after (8-hour modded wait): `EOC_ANATHEMA_WITHDRAWS_FOR_NOW` 615 → 7.3 µs per call.
`EOC_MAGICLYSM_GAME_START_HUMANS_ARE_HUMAN` 13.0 → 4.6 µs. `EOC_RECLAIMER_WITHDRAWS_FOR_NOW` 9.9
→ 7.7 µs. All EOCs together ≈47 µs per waiting turn, from ≈690. With the mods a waiting turn
still costs 0.95 ms against 0.82 ms for core. EOCs are about a third of that difference.

## 5. Not done: options that change behaviour or the RNG stream (for you to decide)

| option | estimated gain | what changes |
|---|---|---|
| Fix `EOC_MAGICLYSM_GAME_START_HUMANS_ARE_HUMAN` (Magiclysm data): its condition never excludes `HUMAN_BUILD`, so it re-adds the trait every second forever and never deactivates. Add `HUMAN_BUILD` to the `not u_has_any_trait` list | 4.6 µs per turn (~0.5% of a modded waiting turn) | the EOC deactivates after the first grant instead of re-running; the save's queued/inactive EOC lists differ. Same trait |
| Run the per-second global EOCs less often (anathema, reclaimer, the three shadow-lieutenant EOCs, `social_reset_drugs`, `isherwood_mission_large_damage_retreat`, `VAMPIRE_SUN_CANCELS_MIST`, `XE_NETHER_SORCERY_REQUIRES_UNLOCK_SETUP`, `CHANGELING_GLOBAL_SET_SEASON_FOR_JMATH`, ...), e.g. every 5 s | ~28 of the ~35 µs those cost per turn now (~3% of a modded waiting turn) | up to 5 s later reactions (a hunter withdrawing, a season variable). `EOC_RECLAIMER_WITHDRAWS_FOR_NOW` draws `rng(50, 70)` in its condition every second, so the RNG stream changes. Before the fast paths this would have saved ~650 µs per turn; now it is small |
| Reorder `EOC_ANATHEMA_WITHDRAWS_FOR_NOW`'s `and` so `u_monsters_nearby('mon_vampire_anathema', 60) > 0` comes first | ~5 µs per turn now (it was ~600 before the fast paths) | the near-om checks then never run when no anathema is around, so overmaps they would have generated first get generated later or by something else (a different RNG order in rare cases) |
| `u_monsters_nearby` counts with a plain loop instead of building a vector through `get_creatures_if` | maybe 2–3 µs per call; 1–2% of a modded turn | nothing (exact). Below the A/B spread, so not done |

Also noticed, not changed: `f_near_om_location` passes the avatar's own tile to
`mapgen_args` for every tile when checking `FACTION_CAMP_START` (probably meant `curr_pos`).
That is upstream behaviour, and the fast path leaves the keyword cases on the original code.

The upstream reports this hotspot came from: #78723 (Hub 01, 3–4 s per tile) is
`weapon_talk_hallucination` repeating and a 500 MB file (save growth). That needs the save and
is a data bug, not EOC evaluation cost. #75705's "15 ms per evaluation batch" matches the
anathema-type pattern above: a few conditions that scan the overmap, run every second.

## 6. Full test suite

`./tests/cata_test --rng-seed 1`: 2406 test cases, 2405 pass. The one failure is `available_reloadables`
(known, upstream). The run is still marked failed because two errors are logged mid-suite: "Labrador
mutt can't move to its location (46:87:0), brick wall" and "Globally unique overmap special placed
more than once: evac_center". Both also appear with the new tests excluded and every EOC fast path off
(`CATA_NO_EOC_*=1 ./tests/cata_test --rng-seed 1 "~[eoc_fastpath]~[.]"`: 2403 cases, the same one
failure, the same two errors). They come from test interactions that were there before this change.
