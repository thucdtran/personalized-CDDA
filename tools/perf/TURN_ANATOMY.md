# Anatomy of a turn: what a turn and a command actually do

Branch `claude/perf-turn-anatomy`. This page answers three questions:

- What happens in one game turn, in order? See [the turn tree](#1-the-turn-in-order).
- How much work does each part do, per turn, per monster and per player command? See [the census](#3-what-the-census-counted).
- Where is work repeated or wasted, and which speedups would pay off most? See [findings](#5-findings-ranked).

The numbers come from a new tool, the **operation census**. It puts named
counters at the key operations of a turn (`sees()`, A\* nodes, flood-fill
tiles, map cache rebuilds, light casts, field entries, special attacks, EOCs,
RNG draws, heap allocations and more). It reports them per turn stage, per
monster and per command, along with the time each stage took. Callgrind was
run on the same scenes as an exact cross-check.

Line numbers (`file.cpp:123`) refer to commit 93347141, the base of this branch. The census hooks shift a few lines in the instrumented files: `do_turn.cpp` by up to ~50.

Machine-readable output for every scene (JSON plus CSV) is in
[`census/`](census/). [§6](#6-running-the-census) says how to run it, on
Linux and on the Mac, in tests or in a real game.

----

## 0. The tool in one paragraph

`make OP_CENSUS=1` (plus your usual flags) builds a census build. A plain
`make` builds a normal one. The switch lives in a generated header,
`src/op_census_config.h`, so flipping it rebuilds only the ~35 files that
include `op_census.h`.

In a normal build, every hook (`CATA_OP_COUNT`, `CATA_OP_STAGE`, ...) expands
to nothing. I compiled ten instrumented files from this branch and from the
commit before it (93347141) with the same flags. Each pair has the same
`.text` size, the same symbols and the same instructions. The only difference
is `__LINE__` constants in debug messages: 0–4 immediates per file. Normal
builds therefore pay nothing, and no A/B timing was needed.

In a census build:

- Counting draws no random numbers and changes no game state.
- `[op_census]` checks that the same seed gives the same world after every
  turn with counting on and off: next random number, fields, items, monsters,
  avatar, and the scent map around the avatar.
- It also checks that two runs from the same seed give identical counts. This
  covers every op except heap allocations, per stage and per turn.

----

## 1. The turn, in order

`game::do_turn()` (`src/do_turn.cpp:537`) runs once per game turn (one second).

- **Census stage** names the row in the census tables.
- **Runs** is how often the stage does real work.
- **Loops over** is what its cost scales with.
- **Fast paths / switches** are the fork's exact fast paths that touch the
  stage. Each is listed in [SWITCHES.md](SWITCHES.md) and can be changed on
  Debug menu → Info → Performance switches.

The reality bubble is 11×11 submaps of 12×12 tiles, on 21 z-levels: 132×132
tiles per level, 365,904 tiles in all.

| # | stage (census name) | what it does | runs | loops over | file:line | fast paths / switches |
|---|---|---|---|---|---|---|
| 0 | `turn_other` | game over check, `calendar::turn += 1`, music, clear the temperature cache, `load_npcs` if dirty | every turn | – | do_turn.cpp:539-567 | |
| 1 | `world_misc` | `timed_events.process()` | every turn | queued timed events | timed_event.cpp:399 | |
| | | item wakeups (lazy item work scheduled for this turn) | every turn | due wakeups only (heap) | item_wakeup.cpp:444 | |
| | | craft reservations sweep | 1/hour | records | do_turn.cpp:573 | |
| | | `mission::process_all()` | every turn | all missions | mission.cpp:190 | skips FIND_ITEM missions whose item is known absent |
| | | vehicle theft, stagger out of walls, mount spook | every turn | – | do_turn.cpp:579-595 | |
| | | `overmap_buffer.process_mongroups()` | 1/day | nearby overmaps | overmapbuffer.cpp:737 | |
| | | `overmap_buffer.move_hordes()` (+ nemesis every 2.5 min) | every turn, self rate-limited | nearby overmaps × horde entities | overmapbuffer.cpp:747 → overmap.cpp:1575 | |
| 2 | `avatar_update_body` | `Character::update_body`: stamina, oxygen, stomach, enchantment cache; mana (3 min); needs, regen, mend (5 min); health (30 min); vitamins every turn | every turn | vitamins, body parts | character_body.cpp:221/236, character_health.cpp:1422 | nutrient memo (`CATA_NO_NUTRIENT_MEMO`) |
| 3 | `autosave` | quicksave | option AUTOSAVE + `AUTOSAVE_TURNS` + wall clock | dirty submaps, overmaps | game_io.cpp:955 | `CATA_SAVE_NO_SKIP`, `CATA_SAVE_NO_PARALLEL`, `CATA_SAVE_THREADS` |
| 4 | `update_weather` | weather generator; on a change, re-queue inactive EOCs; snow depth per minute | every turn (heavy part only when `nextweather` passes) | – | weather.cpp:1050 | |
| 5 | `turn_other` | `reset_light_level`, `mark_turn_light_dirty` (levels whose light changes by the turn), `perhaps_add_random_npc` (1/hour) | every turn | z-levels | map_visibility.cpp:154, game.cpp:10610 | |
| 6 | `avatar_activity` | `u.process_activity()`: the ongoing activity's turn (wait, craft, read, butcher, pulp ...) | every turn with an activity | – | character.cpp:5462 | per activity |
| 7 | `sound_markers` | `sounds::process_sound_markers` for each NPC in view, then for the avatar | every turn | NPCs × last turn's sounds | sounds.cpp:590 | |
| 8 | `player_input` | while the avatar has moves: `process_falling`, `cleanup_dead`, `mon_info_update`, sound markers again, explosions, **redraw**, `handle_action()` (waits for a key; the action itself runs here), then activity turns | when the avatar has moves and is awake | one pass per action | do_turn.cpp:657-734, handle_action.cpp:3183 | |
| | (`draw`) | `ui_manager::redraw` → `game::draw`: `build_map_cache(view z)` including **sunlight and the lightmap** (the per-turn build skips them), `update_visibility_cache`, `draw_ter` | per redraw | lights, tiles in view | game.cpp:3465/3489, map_cache.cpp:99, lightmap.cpp:686/937 | `CATA_LIGHT_THREADS`, sunlight incremental, tint overlay |
| 9 | `scent` | set the avatar's scent; `scent_map::update`: diffusion in the bounding box of non-zero scent (radius 40) | every turn (stops after 1000 turns standing still) | ≤ 81×81 tiles | scent_map.cpp:177/212 | `CATA_SCENT_REFERENCE`, `CATA_NO_VEH_SCENT_WALK` |
| 10 | `floor_cache` | `build_floor_caches` | every turn, dirty levels only | dirty z-levels × submaps | map_architectural.cpp:1048/981 | `CATA_SCENE_UNIFORM_OFF` |
| 11 | `falling` | `process_falling` | every turn | support-dirty tiles | map_architectural.cpp:516 | |
| 12 | `vehmove` | give vehicles moves, autopilot, `vehproceed` (one step per call, ≤100 calls), part cleanup, `vehicle::idle`, grids | every turn | vehicles on all levels | map_vehicle.cpp:452/556 | `CATA_NO_VEH_STABLE_ORDER`, `CATA_NO_VEH_LAZY_CONTROLS`, `CATA_NO_VEH_FLAG_BITS` |
| 13 | `fields` | `process_fields`: per submap with fields, per tile, per field entry: gas kernel or the type's processors (fire, fire vent, acid, spread gas ...), decay | every turn | submaps with fields × tiles × entries | map_field.cpp:197 → 845; fire :1551 | `CATA_NO_FLAT_FIELDS`, field/fire fast paths, `CATA_NO_FIRE_FUEL_SUMMARY`, `CATA_NO_HOT_UNBREAKABLE` |
| 14 | `items` | `process_items`: items in vehicles (tanks, recharge, active cargo), then each submap's active items (rot, temperature, tools) | every turn | active items | map_items.cpp:1248/1294/888 | `CATA_NO_ITEM_FASTPATH`, `CATA_NO_HEAT_TER_MEMO`, `CATA_NO_LAZY_WATERTIGHT`, `CATA_NO_VEH_RECHARGE_SKIP` |
| 15 | `explosions` | queued explosions | when queued | explosions | explosion.cpp:1001 | |
| 16 | `turn_other` | `creature_in_field(u)` | every turn | avatar's tile | map_field.cpp:2506 | |
| 17 | `process_sounds` | cluster last turn's sounds; per cluster × **every monster**: `hear_sound` (wander target, anger); sound-triggered traps; horde signals | every turn | sound clusters × monsters | sounds.cpp:486, monster.cpp:4181 | `CATA_SOUND_FIRE_MEMO` |
| 18 | `map_cache` | `build_map_cache(z, skip_lightmap=true)`: outside, floor, vehicle and transparency caches (dirty submaps only), vision transparency, the avatar's **FOV recast** only when something changed, moncams, light-source diff | every turn | dirty submaps; FOV: tiles in view | map_cache.cpp:313/228, lightmap.cpp:225/402/1782 | `CATA_NO_FLAT_TRANSPARENCY`, `CATA_SHIFT_TRANSPARENCY_REBUILD`, `CATA_VERIFY_CACHES` |
| 19 | `mon_*`, `npc_turn` | `monmove()`: every monster's turn, then despawns, then every NPC's turn ([§2](#2-one-monster-turn), [§2b](#2b-one-npc-turn)) | every turn | monsters × steps; NPCs × moves | do_turn.cpp:332 | see §2 |
| 20 | `overmap_npc` | travelling NPCs off the map move on the overmap | every 5 min | NPCs within 600 OMT | do_turn.cpp:430 | |
| 21 | `emit_fields` | furniture and terrain that emit fields | work every 10 s | emitter locations | map_field.cpp:659 | |
| 22 | `mon_info` | `mon_info_update`: safe mode, danger, visible monster list | every turn | creatures × `sees` | game.cpp:3937 | |
| 23 | `avatar_turn` | `Character::process_turn`: bionics, mutations, effects, worn and carried active items, relics, `suffer()`, speed, **queued and recurring EOCs** (personal queue, plus the global queue for the avatar) | every turn | effects, items carried, bionics, mutations, due EOCs | character.cpp:2223, character_inventory.cpp:2883, suffer.cpp:1717, effect_on_condition.cpp:256/318 | `CATA_NO_EOC_NEAR_OM`, `CATA_NO_EOC_CONST_IDS`, `CATA_NO_EOC_EVENT_CTX`, `CATA_NO_EOC_MATH_ARGS` |
| 24 | `draw` | FORCE_REDRAW option only | when moves < 0 | | do_turn.cpp:815 | |
| 25 | `weather_effects` | rain: fill water collectors, `decay_fields_and_scent` (all outside tiles); wet; glare; every creature `maybe_apply_field_effect` | every turn above ground | creatures; outside tiles when raining | weather.cpp:474, map_contextual.cpp:403 | `CATA_RAIN_DECAY_SKIP` |
| 26 | `turn_other` | `handle_progress_ui` | every turn | | do_turn.cpp:479 | |
| 27 | `bodytemp` | `update_bodytemp`, body wetness, wetness morale | every turn | body parts | character_body.cpp:418/126 | |
| 28 | `morale` | morale for the avatar and NPCs (1/min), recover (9 turns), trauma (1/day) | periodic | NPCs | character_morale.cpp:57 | |
| 29 | `sfx` | hearing loss, danger music, engine sounds | every turn | vehicles | do_turn.cpp:859 | |
| 30 | `turn_other` | reset noise, bionic power balance | every turn | | do_turn.cpp:871 | |

**When the avatar moves** across a submap edge, `game::update_map`
(`game.cpp:10414`) shifts the bubble. That stage is `map_shift`; it runs inside
`player_input` or an activity. The steps:

- `map::shift` (`map.cpp:1003`) unloads the edge row/column on every z.
- It moves the transparency, sight and outside caches in place (`CATA_SHIFT_TRANSPARENCY_REBUILD`).
- It shifts traps, vehicle lists and field caches.
- It loads the new edge with `map::loadn` (`map.cpp:1247`). Mapgen runs if the submaps were never generated.
- It catches up items with `actualize` and `reconcile_loaded_items`.
- Then it shifts monsters, NPCs and scent, builds the map cache with lights, and spawns monsters.

----

## 2. One monster turn

The body of the loop in `monmove()` (`do_turn.cpp:339`) runs once per monster
in the bubble, every turn. The census splits it into four stages:
`mon_process_turn`, `mon_plan`, `mon_move` and `mon_field`.

1. **Stuck check** (`do_turn.cpp:346`). If the tile is impassable for it, the
   monster searches 49 tiles for a free one or dies. This is rare.
2. **`monster::process_turn`** (`monster.cpp:3047`), stage `mon_process_turn`:
   - emitted fields;
   - **special-attack cooldowns**: a loop over the type's attacks, with a string-keyed `find` in the monster's own map for each (:3071);
   - grabs (3×3 scan) and electric field (3×3 × items);
   - `Creature::process_turn` (`creature.cpp:496`). This calls effects → `monster::process_effects` (`monster.cpp:3688`): regeneration modifiers, sunlight and light checks, CORNERED_FIGHTER (25 tiles × 2 lookups), and a `veh_at` cramped check on every turn. Then damage over time. Then `moves += speed`.
3. **`map::creature_in_field`** (`map_field.cpp:2506`), stage `mon_field`: `veh_at` plus the fields on its tile, twice.
4. **Daily** (1/day): udders, biosignature, reproduction.
5. **While the monster has moves** (one pass per step; a speed-100 monster takes about one step per turn):
   - **`monster::plan`** (`monmove.cpp:798`), stage `mon_plan`:
     - `sees(avatar)`. For the avatar the answer comes from the O(1) seen cache; the second `sees` inside `rate_target` is skipped by a fast path (:619).
     - anger, morale and fear triggers;
     - **cub threatened**: a loop over *all monsters*. A fast path (:751) skips it for types without a baby type.
     - **friendly monsters**: all monsters × `attitude_to` + `rate_target` → `sees` (:840);
     - **all NPCs** (:861): `rate_target` → `sees`, `is_fleeing`, `attitude` ×3;
     - **hostile scan** (:924): `creature_tracker::for_each_reachable`. It first ensures the **reachability zone** (`flood_fill_zone`, `creature_tracker.cpp:758`), a 10-connected flood over the whole bubble. The flood runs for the first monster of a zone after any terrain change. Then every reachable creature of another faction is rated with `rate_target` → `sees`. The scan is throttled by `turns_since_target`. Fast paths: occupied-tile bitset, `fast_flood_predicate` (`CATA_NO_FAST_REACHABILITY`), O(1) `is_present`, optional sky shortcut;
     - **swarm / group morale** (:1002): a second `for_each_reachable` over its own faction, `rate_target` → `sees` for each one;
     - OPERATE, dragging, patrol, leash, pet follow.
   - **`monster::move`** (`monmove.cpp:1216`), stage `mon_move`:
     - rebuilds a **behaviour tree** and ticks it (:1239);
     - the **special-attack loop** (:1263): every attack of the type in name order. Each one whose cooldown is 0 is *called*; its actor decides whether it applies (target, range, conditions). A successful attack resets its cooldown (`reset_special`, `monster.cpp:3003`), which builds a `dialogue` and evaluates the cooldown expression;
     - `move_effects`, harness, NPC list scan (:1365);
     - `try_to_move` (26 neighbours × `can_move_to`);
     - scent following (`scent_move`, :1898);
     - **pathfinding** when the path is stale (`monster_route` :248 → `map::route` `pathfinding.cpp:554`, A\* with `get_path_avoid`). Fast path: a per-search avoid memo (`CATA_NO_FAST_MONSTER_TURNS`);
     - step choice over ~5 candidates with `can_move_to` (fast paths `tile_flags`, `field_facts`), `shove_vehicle` on every candidate, bash estimates;
     - finally act: `attack_at` (→ `sees(player)`, `melee_attack` `monster.cpp:2272`), open a door, bash, push, or `move_to` (:2460: move cost, `setpos`, **footsteps → `sounds::sound`**, traps, trail fields).
   - **`process_triggers`** (`monster.cpp:1956`): FIRE triggers scan 49 tiles, evaluated up to 3 times.
   - `creature_in_field` again.
6. **Motion alarm** check against the avatar.

After the loop: `cleanup_dead`, `despawn_nonlocal_monsters` (stage `mon_despawn`).

**What a monster turn costs** depends on the operations above, multiplied by:
- the creatures it can see or reach (plan scans);
- its special attacks (each called every step while off cooldown);
- whether it is the first monster after a terrain change (the flood);
- whether it needs a new path.

[§3](#3-what-the-census-counted) has the measured distributions.

## 2b. One NPC turn

`process_npc_turn` (`do_turn.cpp:278`), stage `npc_turn`, runs once per active NPC.

1. `creature_in_field`, then **`npc::process_turn`** → `Character::process_turn` (`character.cpp:2223`): bionics, mutations, effects, the whole inventory's active items, relics, `suffer()`.
2. **Up to 10 `npc::move()` passes** while it has moves (`npcmove.cpp:1596`). A pass that spends no moves counts toward the 10-pass "faints" guard. Each pass:
   - **`regen_ai_cache`** (:1444):
     - sound alerts × `sees`;
     - `evaluate_weapon`;
     - `find_dangerous_explosives` (active items within view);
     - **`assess_danger`** (:902): `sees(player)`; a 169-tile fire scan; all NPCs × `has_potential_los`; **all monsters** × `has_potential_los` + `attitude_to`. Hostile monsters also get `sees` + `evaluate_monster` + `clear_shot_reach`, then hostiles × friends `too_close`. After that, character evaluations and an 8-direction threat map.
   - `act_on_danger_assessment` (`in_harms_way` → all creatures × `sees`).
   - If hostile and seen, **`regen_ai_cache` again** (:1695).
   - The action cascade: explosives, vehicle danger, flee, `method_of_attack` (:2554, every weapon / spell / item), or the **behaviour tree** (:1782, rebuilt every call), then needs, jobs, `find_item` (169 tiles × zone check × items).
   - `execute_action` → movement through **`update_path`** (:3577) → `map::route` with the NPC's `path_avoids` (`npc.cpp:3836`), wrapped in the route avoid memo (`CATA_NO_NPC_ROUTE_MEMO`).
3. `npc_update_body` (every 10 s) and `review_rest` (memoised once per turn).


## 2c. Why each stage exists, what it touches, and what forces the order

This section is for learning the engine: the game rule behind each stage,
what it reads and writes, and what has to happen before it.

There are two kinds of ordering constraint:

- **Data order.** A stage reads something an earlier stage wrote this turn.
- **RNG order.** Every stage that draws random numbers takes them from one
  world engine. Moving a drawing stage past another drawing stage changes
  every later draw, and with it the game.

The census shows which stages draw. These stages draw in every scene:
`sound_markers`, `fields`, `process_sounds`, `mon_process_turn`, `mon_move`,
`mon_field`, `npc_turn` and `avatar_turn` (2 per turn: `item::process`, the
effect rolls). `update_weather`, `items` and `mon_despawn` draw occasionally.

These stages draw **nothing** in any scene: `scent`, `floor_cache`,
`falling`, `vehmove` (parked cars), `map_cache`, `mon_info`, `bodytemp`,
`morale`, `sfx`. They are constrained only by data order.

| stage | the game rule it implements | reads | writes | must come after | order forced by |
|---|---|---|---|---|---|
| world_misc | scheduled world events (timed events, missions, hordes moving on the overmap) | calendar, overmap | overmap hordes, missions, event queue | calendar += 1 | RNG (horde moves) |
| avatar_update_body | your body over time: stomach, thirst, stamina, vitamins | avatar | avatar needs, effects | calendar | data: later stages read needs. EOC hooks may draw |
| update_weather | weather changes on a schedule; wind steers fire and smoke | calendar, weather generator | weather, wind, temperature | calendar | data: fields read wind and temperature this turn |
| avatar_activity | your ongoing activity advances one turn (wait, craft, read ...) | avatar, items, map | moves, items, activity | update_body | RNG and data: it can create sounds, items, fields |
| sound_markers | NPCs and you register last turn's sounds *before* NPCs move ("or they hear themselves talking", do_turn.cpp:636) | last turn's sound list | NPC sound alerts, markers to draw | — | rule: the comment above; RNG (speech) |
| player_input | your action (the only stage waiting for you) | everything | anything | sound markers, so you see the sounds | rule: you act before the world advances |
| scent | your scent diffuses; monsters track it | scent grid, blockers | scent grid | your action (you moved) | data: monsters read scent this turn. No RNG, so it could run anywhere between player_input and monmove |
| floor_cache | which tiles have floors (falling, vision through z) | terrain | floor cache | player_input (bashing, digging) | data: falling and map_cache read it ("we need floor cache before checking falling", do_turn.cpp:758) |
| falling | items and creatures without support fall | floor and support caches | items, creatures | floor_cache | data |
| vehmove | vehicles move with their momentum | vehicles | vehicle positions, map | falling | RNG when driving (collisions); data: fields and monsters see moved vehicles |
| fields | fire spreads and burns, gas drifts, fields decay | fields, terrain, items (fuel), wind | fields, terrain, items, sounds | weather (wind), vehmove | **RNG** (~37 draws per fire entry); data: monsters and FOV read fields |
| items | rot, temperature, battery drain, active tools | active items, temperature | items | fields (fire heats and destroys items) | data |
| explosions | queued explosions go off | explosion queue | map, creatures, fields | fields, items (both can queue explosions) | data, RNG |
| process_sounds | last turn's sounds reach monsters: wander targets, anger | sound list, monster positions | monster wander targets, morale; then clears the list | everything that makes sounds this turn | **RNG** (hearing rolls). The *previous* turn's sounds are used: sounds made later in this turn wait for next turn's pass |
| map_cache | rebuild what changed: transparency, outside, floors, vehicles, your FOV | terrain, fields, vehicles, your position | caches | fields, vehmove, items, explosions (they change transparency) | data: monsters' sight and reachability read these caches ("update vision caches for monsters", do_turn.cpp:787) |
| monmove (mon_*) | each monster plans and acts in turn; then NPCs | caches, scent, sounds, creature positions | creature positions, attacks, fields, sounds, items | map_cache, scent, process_sounds | **RNG, and creature order** (`all_monsters()` order; the reachability flood's creature order, see [REACHABILITY_ORDER.md](REACHABILITY_ORDER.md)) |
| overmap_npc | NPCs off the map travel | overmap | NPC positions | monmove | RNG |
| emit_fields | furniture and terrain emit fields (vents, fire pits) | emitter lists | fields | monmove ("required after monsters move and fields emit", do_turn.cpp:806) | data |
| mon_info | the danger list, safe mode | creatures, your sight | UI state, safe-mode stop | monmove, emit_fields | data only (no RNG): must see this turn's monster positions |
| avatar_turn | your effects tick, carried items process, mutations and bionics, **queued and recurring EOCs**, your moves are refilled | avatar, EOC queue | avatar, global EOC state | monmove (monsters attacked you this turn) | RNG (effects, EOCs); rule: you get your moves back at the end |
| weather_effects | rain fills containers, wets you, decays outdoor fields and scent | weather, outside cache | fields, scent, you | avatar_turn | data. Draws only in rain |
| bodytemp | body temperature and wetness | fire nearby, clothes, weather | effects (hot/cold), morale | weather_effects | data. Its effect events run EOCs (no RNG drawn in these scenes) |
| morale, sfx | morale per minute, sounds and music | avatar | morale, audio | — | none: historical position |

**Dependency graph** (an arrow means "must come before"; ⟲ marks stages that draw random numbers):

```
calendar+1 → world_misc⟲ → avatar_update_body → update_weather → avatar_activity⟲
  → sound_markers⟲ → player_input⟲ ─┬→ scent ──────────────────────────────┐
                                    ├→ floor_cache → falling → vehmove⟲ ─┐ │
                                    │      fields⟲ ← update_weather (wind) │ │
                                    │   vehmove → fields⟲ → items → explosions⟲
                                    │                          ↓            │
                                    │   (sounds of this turn) process_sounds⟲
                                    │                          ↓            │
                                    └────────────→ map_cache ←─┘            │
                                                      ↓                     │
                                        monmove⟲ (monsters, then NPCs) ←────┘
                                                      ↓
                    overmap_npc⟲ → emit_fields → mon_info → avatar_turn⟲
                                   → weather_effects → bodytemp → morale → sfx
```

**Where the order is only historical.** These moves would keep the game exactly the same:

- `scent` could run anywhere after `player_input` and before `monmove`.
- `floor_cache` could merge into `map_cache` (it rebuilds the same dirty levels again).
- `bodytemp`, `morale` and `sfx` could run anywhere after `avatar_turn`.
- `mon_info` is pinned only to "after monsters and emitted fields".

**Where it is forced.**

- The RNG chain forces this order: world_misc → avatar_activity → sound markers → your action → vehicles → fields → explosions → process_sounds → monsters → NPCs → overmap NPCs → avatar_turn.
- Inside `monmove`, the order of monsters is forced, both the order of `all_monsters()` and the reachability flood's creature order.
- `map_cache` before `monmove` is forced by data, not by RNG.

----

## 3. What the census counted

**How these numbers were taken.**

- Machine: Linux, a 4-vCPU VM, gcc 13, `RELEASE=1 TILES=0`, census build (`OP_CENSUS=1`).
- Scenes: the bench scenes from `tests/perf_bench_test.cpp`, seed 1, 60 timed turns. The 8-hour wait has 28,801 turns and the pulp scene runs until done.
- Each scene ran twice: once with vanilla data, and once with the mods from your list that are in this repo (magiclysm, xedra_evolved, mindovermatter, no_npc_food, personal_portal_storms, package_bionic_professions, bombastic_perks, perk_melee_system, MMA, Tamable_Wildlife, translate_dialogue). `stk_eoc` and Arcana are only on the Mac.
- Raw data is in [`census/dda/`](census/dda/) and [`census/mods/`](census/mods/). [`census/all_scenes.csv`](census/all_scenes.csv) has one row per scene × scope × stage × op.

**Two caveats on time.**

- *Times are census-build times.* Census builds allocate with the C library instead of snmalloc (see [§7](#7-limits-and-caveats)), and the counters cost a little. Measured over 3 interleaved runs (medians of ms per turn), a census build is slower than a normal build: fight 6.93 → 7.30 ms (+5%), burning town 12.9 → 14.7 ms (+14%), quiet town 2.34 → 2.86 ms (+22%). The shares between stages are what matter. Use `tools/perf/bench.sh` on normal builds for speed.
- *No instruction counts on this VM.* It has no hardware performance counters, so the `instructions` fields are 0 here. Callgrind supplied the instruction shares ([§3.4](#34-cross-check-with-callgrind)). On the Mac the census reads retired instructions through `proc_pid_rusage`; check `"instructions_available": true` in the JSON.

### 3.1 Per scene: where a turn goes

The scene files in `census/dda/` were later rerun with the redundancy counters of [§5b](#5b-condensing-the-theoretical-minimum-next-to-what-we-do). The counts are the same; times differ by run-to-run noise (quiet town 2.64 → 2.78 ms). The tables below are from the first run.

**Vanilla.** `ms` is per turn. *RNG*, *allocs* and *EOCs* are per turn. *mon* is monsters given a turn, per game turn.

| scene | turns | ms | top stages (share of time) | RNG | allocs | EOCs | mon |
|---|---:|---:|---|---:|---:|---:|---:|
| quiet town, 150 monsters | 60 | 2.64 | mon_move 48%, mon_plan 18%, mon_process_turn 8%, process_sounds 3% | 10,228 | 3,817 | 19 | 128 |
| fight: 8 zombies adjacent, 60 more | 60 | 7.45 | **mon_plan 71%**, mon_move 12%, map_cache 3% | 3,197 | 3,273 | 26 | 64 |
| burning town, 8×8 houses | 60 | 15.91 | **fields 87%**, map_cache 6%, bodytemp 3% | 186,160 | 13,884 | 85 | 0 |
| burning town + 200 monsters | 60 | 27.72 | fields 52%, mon_plan 25%, mon_move 10%, map_cache 3% | 215,384 | 20,545 | 108 | 173 |
| pulp 200 corpses | 802 | 0.11 | bodytemp 26%, avatar_turn 18%, turn_other 12%, avatar_update_body 12% | 5 | 222 | 0 | 0 |
| 6 armed NPC followers vs 40 zombies | 303 | 5.39 | **npc_turn 58%**, mon_move 25% | 1,523 | 9,128 | 46 | 34 |
| 8 h wait in the quiet town | 28,801 | 1.26 | mon_move 48%, fields 8%, mon_field 7%, mon_process_turn 5% | 7,420 | 869 | 0 | 92 |

**With mods:**

| scene | ms | top stages | RNG | allocs | EOCs |
|---|---:|---|---:|---:|---:|
| quiet town | 3.60 | mon_move 52%, mon_plan 16%, mon_process_turn 8%, avatar_update_body 3% | 9,782 | 10,690 | 228 |
| fight | 8.95 | mon_plan 64%, mon_move 16%, map_cache 5% | 3,219 | 11,488 | 312 |
| burning town | 16.84 | fields 81%, **bodytemp 8%**, map_cache 6% | 185,915 | 28,714 | 642 |
| burning town + 200 monsters | 31.16 | fields 48%, mon_plan 28%, mon_move 10%, bodytemp 4% | 214,910 | 40,678 | 879 |
| pulp 200 | 0.12 | bodytemp 25%, avatar_turn 19% | 5 | 256 | 1 |
| NPC followers fight | 6.12 | npc_turn 54%, mon_move 28% | 1,468 | 26,640 | 644 |
| 8 h wait | 1.37 | mon_move 48%, mon_field 10%, fields 6% | 8,322 | 1,035 | 5 |

The mods add 10× the EOC activations (20 → 230 per turn in the quiet town,
85 → 640 in the burning town) and 2–3× the heap allocations. Thanks to the EOC
fast paths ([EOC.md](EOC.md)) that costs only 0.3–1 ms per turn. They do not
change where monster and field time goes.

**What the busiest stages do, per turn:**

- **fields** (burning town): 31,578 field entries in 162 submaps. That is 10,097 processor calls, 5,048 fire entries and 2,078 gas spread steps. It draws **186,096 random numbers** (37 per fire entry) and makes 10,560 allocations.
- **mon_plan** (fight): **174,232 reachability flood tiles** (one full flood of the bubble per turn), 1,464 targets rated, 185 `sees()`, 1,754 line-of-sight tiles. In the bench the flood is triggered by a far door that toggles every turn. In a real game, any door, bash, fire or construction that changes a tile's passability does the same.
- **mon_move** (quiet town): 9,015 RNG draws, 2,187 A\* edges, 279 A\* nodes, 1,196 `can_move_to`, 381 special-attack slots (280 called), 2,512 allocations.
- **npc_turn** (6 followers fighting): 20,261 A\* edges and 2,620 nodes (≈3,400 edges per NPC per turn), 1,221 line-of-sight tiles, 159 `sees()`, 5,670 allocations.
- **bodytemp** (burning town): 80 EOC activations per turn in vanilla and **599 with mods**, plus 2.7k / 16.7k allocations. Next to a fire, `update_bodytemp` re-adds 1-turn *hot* effects on every body part every turn (`character_body.cpp:300-326`). Each add fires "gains effect" events, which run every EOC listening for them.

### 3.2 Per monster turn

These are distributions over every monster turn in the scene: one row = one
monster's turn, from `process_turn` through its last step. *Work ops* is the
sum of all counted operations except RNG and allocations.

**Quiet town** (7,650 monster turns, 128 per game turn):

| per monster turn | p50 | p95 | p99 | max |
|---|---:|---:|---:|---:|
| time | 11.8 µs | 43 µs | 78 µs | 618 µs |
| work ops | 72 | 304 | 544 | 10,093 |
| `sees()` | 4 | 17 | 34 | 123 |
| targets rated (`rate_target`) | 13 | 136 | 216 | 296 |
| line-of-sight tiles | 4 | 92 | 224 | 764 |
| `can_move_to` | 0 | 18 | 32 | 1,132 |
| A\* edges | 0 | 0 | 8 | 7,632 |
| special attacks looked at / called | 5 / 3 | 5 / 4 | 10 / 6 | 10 / 10 |
| RNG draws | 64 | 152 | 248 | 328 |
| heap allocations | 14 | 144 | 192 | 2,734 |

**8-hour wait** (2.64 M monster turns, 92 per game turn): p50 7.2 µs, p99
31 µs, max 8.7 ms. The typical idle monster turn is 11 `can_move_to`, 4
special attacks called, 1 `sees()`, **88 RNG draws** (p50) and 2 allocations.

**Fight** (3,854 monster turns): p50 14 µs, p95 86 µs, but **p99 4.7 ms and
max 6.0 ms**. The top 10 are all the first monster after the door changed: it
pays the 174k-tile flood for everyone (`reach_tile 174k` in each top entry).

**Top monsters and why**, from the `top` arrays in the JSON:

| scene | species | µs | state | what it did |
|---|---|---:|---|---|
| fight | mon_zombie | 5,230 | hostile, anger 100, has dest, 5 special attacks | flood 174k tiles, 931 LOS tiles, 318 allocs |
| fight | mon_dog | 4,986 | neutral, anger 100, morale 11, 2 specials | flood 174k tiles, 128 targets rated |
| quiet town | mon_dog (all top 10) | 390–560 | neutral, dest set, speed 150 | **A\* 6,000–7,600 edges, ~900 nodes, ~1,100 `can_move_to`**, every turn |
| burning town + monsters | mon_zombie | 5,600–7,700 | hostile, 5 specials | flood 172k tiles, 200 RNG, 400 allocs |

**Per species**, sorted by work:

| scene | species | turns | µs per turn | work ops | `sees` | A\* nodes | specials |
|---|---|---:|---:|---:|---:|---:|---:|
| quiet town | mon_dog | 1,120 | 38.9 | 420 | 15.6 | 15.0 | 2 |
| quiet town | mon_zombie | 4,310 | 13.1 | 75 | 4.3 | 0 | 5 |
| quiet town | mon_zombie_fat | 2,220 | 8.4 | 53 | 3.1 | 0 | 5 |
| 8 h wait | mon_zombie | 1.53 M | 8.6 | 35 | 1.3 | 0 | 5 |
| 8 h wait | mon_zombie_fat | 1.07 M | 7.8 | 31 | 1.1 | 0 | 5 |
| 8 h wait | mon_dog | 2,266 | 36.4 | 324 | 13.3 | 7.8 | 2 |

The **dogs** are the expensive monsters in a quiet town. They head for the
avatar, who is walled into a room, so the path fails and they search ~900 A\*
nodes again on every turn.

The **zombies** are cheap per turn but numerous, and each draws ~90 random
numbers per turn. Callgrind ([§3.4](#34-cross-check-with-callgrind)) traced
the draws to one special attack, `PARROT_AT_DANGER`:
`mattack::parrot_at_danger` (`monattack.cpp:3425`) walks *every creature in
the monster's reachability zone* and draws `one_in( 20 )` for each before
looking at it.

### 3.3 NPC turns

In the follower fight, 6 NPCs cost 3.1 ms per turn: 0.5 ms each, ~10× a
monster. Almost all of it is pathfinding: 3,400 A\* edges and 437 nodes per
NPC per turn, with `path_avoids` behind the route memo. Next come the danger
assessment's line-of-sight checks (200 LOS tiles, 27 `sees()` per NPC).

### 3.4 Cross-check with callgrind

`tools/perf/census-callgrind.sh` runs a census build under callgrind,
collecting only inside `game::do_turn()`, and compares each counter with
callgrind's exact call count of the function it sits in. Results are in
[`census/callgrind/`](census/callgrind/).

**`[op_census]` scene** (3 runs × 30 turns,
[op_census_test_exact.md](census/callgrind/op_census_test_exact.md)): every
function-level counter matches exactly. That covers `monster::plan`, `move`,
`move_to`, `process_turn`, `can_move_to`, `flood_fill_zone`, `sees(point)`,
`map::sees`, `creature_in_field`, `process_fields_in_submap`,
`scent_map::update`, `sounds::sound`, `update_body`, `item::process`,
`mon_info_update` and timed events. Three counters are off by a little:

- `monster::attitude_to` is +77. Those are the census's own calls when it records a top-10 monster's state; they are not counted, on purpose.
- `Creature::sees` is +6, from the same source.
- `map::build_seen_cache` is +10, not explained yet.

**Quiet town** (45 turns including warm-up,
[quiet_town_turn.md](census/callgrind/quiet_town_turn.md)): the same
counters match exactly, including `map::route` (619) and
`monster::melee_attack` (472).

Two ops are *not* function calls and don't match by design:

- `rng_draw` counts world-engine accesses on the main thread *while a census scene is open*. Callgrind counts every `rng_get_engine` call inside `do_turn`, including the first turn of a fresh scene, where mapgen runs (1.2 M item-seed draws in one turn).
- `rng_item_seed` differs for the same reason.

**Instruction shares, quiet town** (callgrind, inclusive):

| function | share of the turn |
|---|---:|
| `monmove()` | 77.8% |
| `monster::move()` | 43.8% |
| `monster::plan()` | 19.3% |
| `map::route` (A\*), mostly `std::function` avoid callbacks (6.6%) | 11.6% |
| **`mattack::parrot_at_danger`** | **11.5%** |
| `Creature::sees( Creature )` | 10.8% |
| `monster::can_move_to` | 10.2% |
| `rng(int,int)` | 6.8% |
| `map::build_map_cache` (transparency cache 5.4%) | 6.8% |
| `creature_tracker::flood_fill_zone` | 5.2% |
| `Creature::has_effect( string_id )` | 4.4% |
| `operator new` | 3.4% |
| `sounds::process_sounds` | 3.2% |
| `op_census::monster_end` (the census's own bookkeeping, census builds only) | 4.4% |


----

## 4. Player commands, end to end

`census_commands` (`tests/perf_bench_test.cpp`) runs each command inside a
census *command scope*:

1. Setup (spawn the zombie, lay the pile) happens before the scope and is not counted.
2. The command's own work (the action, the menu) is the `command` stage.
3. The game then runs turns until the avatar would be asked for input again. Those turns count to the command.

There are two backdrops:

- **plain:** an empty field, so the command alone.
- **town:** the quiet town with 150 monsters roaming, the avatar walled into a 3×3 room, so the command plus a living world.

The player answers "ignore" to every distraction.

In the table, *turns* is game turns simulated before the next input, and *ms*
is wall time in the census build.

| command | turns | plain ms | plain: where the time goes | plain: main ops | town ms | town: main ops | plain + mods ms | EOCs with mods |
|---|---:|---:|---|---|---:|---|---:|---:|
| walk 1 step | 1 | 2.5 | map_cache 79% (FOV recast after moving) | 698 allocs, 81 scent tiles, 13 EOCs | 5.6 | 14k RNG, 7.7k targets rated, 6.6k allocs | 2.4 | 124 |
| wait 1 turn | 1 | 0.4 | update_body 24%, scent 20% | 411 allocs, 10 EOCs | 4.8 | 14k RNG, 7.7k targets rated | 0.3 | 80 |
| wait 1 hour | 3,600 | 390 | bodytemp 28%, avatar_turn 19% | 836k allocs, 434k scent tiles, 7.2k item processes | 4,734 | 27.6 M RNG, 4.0 M `can_move_to`, 3.8 M allocs | 429 | 14,746 |
| wait 8 hours | 28,800 | 4,479 | bodytemp 31%, avatar_turn 30% | 8.7 M allocs, 352k effect ticks | 35,628 | 239 M RNG, 37 M `can_move_to`, 30 M allocs | 5,046 | 127,824 |
| pulp 1 corpse | 51 | 31 | map_cache 46%, avatar_turn 19% | 2,541 transparency submaps rebuilt, 24k allocs | 243 | **2.2 M flood tiles (13 floods)**, 584k RNG | 25 | 1,072 |
| melee attack | 1 | 9.2 | **mon_plan 84%** | **174k flood tiles** (the new zombie's first plan), 4.5k allocs | 2.2 | 12k RNG | 10.9 | 1,023 |
| fire a gun | 0 | 0.2 | command 98% | 251 allocs, 16 RNG, 8 LOS tiles | 8.7 | 579 allocs | 0.2 | 0 |
| open a door | 1 | 3.9 | map_cache 67% | 3.7k allocs, 130 EOCs | 15.1 | **172k flood tiles** (the door changed passability) | 7.3 | 989 |
| close a door | 1 | 1.6 | player_input 92% | 364 allocs | 1.3 | 128 `sees()` | 1.5 | 68 |
| pick up 1 item from a 4,000-item pile | 4 | 10.2 | command 70% (pickup menu over 4k items) | 39k allocs | 53.4 | 517k flood tiles, 49k RNG | 10.6 | 1,024 |
| open AIM on a 4,000-item pile | 0 | 16.5 | command 100% | 34k allocs | 9.4 | 36k allocs | 9.9 | 0 |
| open the crafting menu | 0 | 8.0 | command 100% | **47k allocs, 3,882 temporary items** (autolearn recipe set rebuilt after a skill change) | 6.8 | 44k allocs, 3,738 items | 11.2 | 0 |
| craft a cudgel | 6,763 | 1,416 | bodytemp 27%, avatar_turn 25% | 2.3 M allocs, 49k RNG, 47k field entries | – ¹ | | 1,047 | 9,661 |
| read a novel | 122 | 16 | bodytemp 28%, avatar_turn 22% | 31k allocs | – ¹ | | 16.7 | 632 |
| butcher a deer (quick) | 7,258 | 966 | bodytemp 30%, avatar_turn 22% | 1.8 M allocs, 58k item processes | 12,494 | 110 M RNG, 14 M `can_move_to` | 804 | 7,543 |
| sleep 8 h | 11,093 ² | 1,146 | bodytemp 32%, avatar_turn 28% | 2.3 M allocs, 174k flood tiles | 52,725 ³ | 442 M RNG, 58 M `can_move_to` | 1,157 | 12,283 |

¹ In the walled town room, crafting and reading stopped after 4 turns and 1
turn even with a headlamp and every distraction ignored. I didn't find the
reason in time; use the plain numbers.

² Until rested. ³ In the town the avatar slept the full 8 hours (28,800 turns).

**What the per-command numbers say.**

- **On an empty map, a turn of waiting costs 0.13–0.16 ms.** About 60% of that is the avatar itself: `update_bodytemp` (≈60 allocations per turn), `Character::process_turn` (effects, carried items, `suffer`), `update_body`.
- **In the quiet town a turn costs ~1.2 ms**, of which the monsters are ~85%. Every long action (wait, craft, butcher, read, sleep) scales with its turn count times that. An 8-hour wait is 4.5 s on an empty map and 36 s in town. Butchering a deer is 1 s on an empty map and 12.5 s in town.
- **One-turn actions cost 0.2–10 ms**, and the outliers are side effects:
  - **Melee and doors** cost 7–15 ms when they trigger a reachability flood (a newly placed monster's first plan, or a door changing passability).
  - **Walking** costs a FOV recast (`map_cache` 79%).
- **The menus** (AIM on 4,000 items, pickup on 4,000 items, crafting) cost 8–17 ms each to open, mostly allocations (34–47k). The crafting menu's cost is mostly a one-off: the first open after a skill change rebuilds the autolearn recipe set, about 3.9k temporary items.

----

## 5. Findings, ranked

The ranking is by expected gain on the scenes above.

- **D** = within one turn: an exact, call-local fast path in the style of batch D. No state survives the turn.
- **E** = needs memory across turns: an experimental cache in the style of batch E. Three E threads are already working on save/load, map caches and monster turns, so overlaps are named.
- **≠** = changes behaviour (RNG order, results). Listed for completeness, not proposed.

| # | finding (from the counts) | where | gain if fixed | kind |
|---|---|---|---|---|
| 1 | **One reachability flood of the whole bubble per terrain change.** 172–174k tiles, 5–6 ms each. Triggered by any change in passability: a door, a bash, fire, construction, a vehicle door. A newly placed monster also triggers one on its first plan. That is 71% of a fight turn and 25% of a burning-town-with-monsters turn. The flood visits all 21 levels; most of the tiles are open air above ground. | `creature_tracker::flood_fill_zone` `creature_tracker.cpp:758`, invalidation `lightmap.cpp:376`, `map_ter_furn.cpp:195/211/472` | up to 5 ms per invalidating turn. Fight 7.4 → ~2.5 ms; burning town + monsters −5 ms | **E** (keep zone labels across turns, re-flood only the components a change can split; [REACHABILITY_ORDER.md](REACHABILITY_ORDER.md) shows the creature order must come out exactly as the full flood's). **D**: the existing sky shortcut (`REACHABILITY_SKY_SHORTCUT`, off by default) skips the open-air levels; measure it on these scenes. Overlaps the monster-turns E thread. |
| 2 | **`PARROT_AT_DANGER` scans every reachable creature with an RNG draw each.** Zombies, feral humans, civilians and more carry it (34 monster definitions in `data/json/monsters`). Each idle zombie step walks its whole zone, drawing `one_in( 20 )` per creature: ~90 draws per monster turn, O(monsters²) per turn. 11.5% of the quiet town's instructions, and most of the 239 M draws of an 8-hour wait in town. | `mattack::parrot_at_danger` `monattack.cpp:3425` | ~10% of every turn with many zombies | **D**: same draws, cheaper visits (no `shared_ptr` copy or `is_present` per creature, as `find_reachable` does now). The draws are ~half the cost and must stay. **≠**: one geometric draw to pick which creature gets checked would keep the odds and change the RNG stream. |
| 3 | **Fire draws 37 random numbers per fire entry**, 186k per turn in the burning town. Each fire tile rolls spread, smoke and fuel for its neighbours. The draws alone are ~1 ms of the 13.8 ms fields stage. The rest is per-entry processor dispatch (10k processor calls, 10.5k allocations per turn). | `field_processor_fd_fire` `map_field.cpp:1551` | the 10.5k allocations per turn are the cheapest target (−0.5–1 ms) | **D** (reuse buffers per submap) |
| 4 | **Dogs re-run a failing A\* every turn.** ~900 nodes, 7k edges and 1,100 `can_move_to` per dog turn in the quiet town (avatar walled in: unreachable). Dogs are 15% of the monster turns and about half of the monster work there. | `monster_route` `monmove.cpp:248`, `map::route` `pathfinding.cpp:554` | ~0.3 ms per turn in the quiet town, more with more dogs | **E** (remember "unreachable from here" per monster until the map or target changes). Overlaps the monster-turns E thread. |
| 5 | **NPC pathfinding is 0.5 ms per NPC per turn in a fight**: 3,400 A\* edges per NPC, every turn, behind `std::function` avoid callbacks. In the quiet town, monsters' avoid callbacks alone are 6.6% of the whole turn. | `npc::update_path` `npcmove.cpp:3577` | ~50% of `npc_turn` | **E** (path reuse while target and map are unchanged). **D**: a non-`std::function` avoid. |
| 6 | **Hot and cold effects are re-added every turn per body part**, firing "gains effect" EOC events each time: 80 EOCs per turn vanilla, **599 with mods**, next to a fire. That is 8% of a modded burning-town turn. | `Character::update_bodytemp` `character_body.cpp:300-326` | ~1 ms per turn with mods near heat | **≠** (EOCs that listen must keep firing). **D** only if the event dispatch itself can be made cheaper. |
| 7 | **The avatar costs ~0.1 ms every turn, whatever it does.** `update_bodytemp` (60 allocations per turn), `Character::process_turn`, `update_body`. That is the floor of every long action: 60% of an empty-map wait. | `character_body.cpp:418`, `character.cpp:2223` | up to 30–50% of empty-map waits, if halved | **D** (allocation-free bodytemp: per-body-part arrays instead of maps) |
| 8 | **Special attacks are called every step while off cooldown** (4 calls per idle zombie turn), each finding a target from scratch (`attack_target` → `sees`). `melee_actor::call` is 4.3% of the quiet town. | `monster::move` `monmove.cpp:1263`, `melee_actor::call` `mattack_actors.cpp:861` | ~3% | **D** (one target lookup per step shared by all attacks; reach-1 is already short-cut) |
| 9 | **`Creature::has_effect( string_id )`** is 4.4% of the quiet town: string-id lookups in a map of maps, called from flags, plans and effects. | `creature.cpp` | ~3% | **D** (int ids, or a per-turn bitset of effect types present) |
| 10 | **Heap allocations: 3–20k per turn vanilla, 10–40k with mods.** `operator new` is 3.4% of instructions. The biggest sources are fields (10.5k per turn burning), monster moves (~20 per monster turn), menus (34–47k per open) and EOCs (mods ×2–3). | various | 3–5% | **D**, case by case |
| 11 | **The transparency cache is rebuilt for 41–77 submaps per turn** in a burning town. Pulping one corpse rebuilds 2,541 submaps over 51 turns. | `map::build_transparency_cache` `lightmap.cpp:225` | 0.5–0.8 ms per turn burning | **E** (finer dirty tracking). Overlaps the map-caches E thread. |
| 12 | **The first crafting-menu open after a skill change rebuilds the autolearn recipe set**, constructing ~3.9k temporary items (each draws an item seed). | `Character::get_learned_recipes` `character_crafting.cpp` | 5 ms once per skill change | **≠** if the item construction is dropped (item seeds); otherwise not worth it |

**Not worth chasing (measured small):**

- scent: 0.07 ms per turn, ≤81×81 tiles;
- vehicles: 0.01 ms per turn;
- items on the map: 0.4 ms per turn with 17 active items (burning town);
- sounds: 0.1 ms per turn, ~1,300 hear checks with 170 monsters;
- weather;
- EOCs outside bodytemp: 1–5 per turn vanilla.


----

## 5b. Condensing: the theoretical minimum next to what we do

For each stage this section asks: what would a perfect implementation, with
the same rules and the same random numbers, have to do? It then compares
that with what the game does.

- The **condensation ratio** is actual ÷ minimum.
- The evidence is the census counts. Three counters were added for this: `sees_distinct` / `sees_repeat_last_turn`, `map_sees_distinct`, and `path_len` / `path_found` / `path_failed` / `path_distinct`. They are in the rerun scene files in `census/dda/` and in `wait_1h_redundancy.json`.
- Where a minimum can't be counted, it is an estimate, marked ≈ with the reasoning given.

Each opportunity is labelled by how far it is from something we could ship:

- **D**: exact, within one turn.
- **E**: exact, with memory across turns (an experimental cache).
- **R**: needs a restructure but stays exact (fused passes, data layout, incremental algorithms).
- **≠**: changes behaviour. Theory only; ruled out for shipping.

### Per stage

| stage / operation | actual (per turn) | minimum (per turn) | ratio | why the gap | label |
|---|---|---|---:|---|---|
| **Reachability flood** (fight, burning town + monsters) | 174k tiles, 1 flood per turn | the tiles whose connectivity the change can affect. For a door toggled 30+ tiles away: the door tile and its neighbours, ≈10–100 tiles, *if* the zone labels survive the turn | ≈ 2,000–17,000× | the whole bubble (21 levels) is re-flooded because the zone cache has a single dirty bit | **E** (keep labels, update locally). **R** (incremental connectivity: merge is a union; a split is a local BFS bounded by the component). Creature order must come out as the full flood's ([REACHABILITY_ORDER.md](REACHABILITY_ORDER.md)), so the order has to be re-derived, not the flood skipped |
| Reachability queries | 100–270 `flood_fill_zone` calls (1 flood) | 1 per zone per change | — | all but one are O(1) checks already | — |
| **A\* (monsters, quiet town)** | 279 nodes, 2,187 edges, 8.3 searches (5.6 straight-line) | the tiles on the returned paths: 3.4. For a search that gives up, 0 if we knew it would | **82×** nodes ÷ path tiles | dogs search toward an unreachable avatar every turn; each gives up at `max_length` after ~900 nodes | **E** (remember "unreachable from here" until the map or the target changes). **D**: none |
| **A\* (NPCs, follower fight)** | 1,017 nodes, 7,912 edges, 2.0 searches | 2.6 path tiles | **390×** | NPCs re-plan every turn; 0.4 of 2 searches fail outright | **E** (path reuse while target and map are unchanged). **R** (hierarchical / jump-point A\*: same shortest path, fewer nodes; ties must break the same way) |
| A\* edges per node | 7.8 | 8 (the neighbours) | 1× | — | — |
| **`sees( Creature )`** (quiet town) | 971 calls | 774 distinct (observer, target, positions) tuples this turn. Of the calls, 423 repeat a tuple asked last turn with both creatures in the same place | 1.25× within a turn; ≈ 1.8× across turns (if light and transparency didn't change) | the same pair is asked by plan, then by move, attacks, `mon_info` | **D** (per-turn memo of (observer, target) answers, invalidated when either moves or the caches change). **E** across turns |
| `sees` (8-hour wait) | 323 calls | 196 distinct; **284 calls (88%) repeat last turn's question with both at the same positions** | 1.65× within; ≈ 8× across | idle monsters re-ask the same question every turn | **E** |
| `sees` (fight / NPC fight) | 527 / 456 | 342 / 256 distinct | 1.5× / 1.8× | | **D** |
| `map::sees` lines | 578 calls, 538 distinct (quiet town); 2,840 tiles walked | distinct lines, each walked once: 538 | 1.07× within a turn | the LRU (`map_sees_cached`) already catches most repeats (296 of 578) | — |
| **`can_move_to`** (8-hour wait) | 1,199 per turn, 12 per monster turn | ≈ 1–2 per monster turn that actually moves (35 steps per turn) | ≈ 10–30× | `try_to_move` asks all 26 neighbours, the step choice asks ~5 candidates again, A\* asks again; nothing is reused within a monster's turn | **D** (memo of the 26 neighbours per monster step) |
| **`PARROT_AT_DANGER` draws** (8-hour wait) | ~90 draws per zombie turn, O(monsters²) per turn | the same draws (they are game semantics) | 1× on draws | the draws are the floor; the work around each one (zone visit, `shared_ptr` copy, `is_present`) is ~as costly again | **D** (cheaper visits, ≈2× on that 11%). **≠**: one geometric draw per call keeps the odds and changes the stream: 90 → 1 draw |
| **Fields: random numbers** (burning town) | 186,096 draws | the same | 1× | fire rules roll per neighbour | **≠** only (batch the rolls) |
| **Fields: everything else** (burning town) | 31,578 entries, 10,097 processor calls, 10,560 allocations, 12.3 ms | entries × a few hundred instructions + the draws ≈ 3–4 ms | ≈ 3–4× | allocations per entry, a type dispatch per processor, per-entry neighbour lookups through `get_field` | **D** (no allocations). **R** (struct-of-arrays fire kernel like the gas kernel, [FLAT_FIELDS_RESULTS.md](FLAT_FIELDS_RESULTS.md)) |
| **Transparency cache** (burning town) | 77 submaps rebuilt (11,000 tiles) | tiles whose transparency inputs changed: the fire and smoke tiles that changed opacity, ≈ a few hundred | ≈ 20–50× | dirty tracking is per submap (144 tiles) | **R** (dirty tiles). Overlaps the map-caches E thread |
| FOV recast (walking) | 1 full shadowcast per step (`map_cache` 79% of a step on an empty map) | a step changes the view only at its edges, but shadowcasting has no exact incremental form | ≈ 1–2× | — | — |
| **Heap allocations** | 3.3k (fight) – 20.5k (burning town + monsters) per turn; 870 per turn idle | ≈ 0 (pooled or stack scratch) | ∞ | `std::vector` / `std::string` temporaries in hot loops (fields, monster moves, bodytemp 60 per turn, EOC dialogues) | **D** |
| **EOC activations from re-added effects** (modded burning town) | 599 per turn from `bodytemp` | 0 if "hot" stayed on instead of expiring and being re-added each turn | ∞ | `add_effect( hot, 1_turns )` every turn per body part → "gains effect" events | **≠** (mods listen to those events) |
| Scent | ≤ 81×81 tiles per turn | the same (diffusion changes every cell every turn until it settles) | 1× | — | — |
| Sounds | 1,343 hear checks (170 monsters × ~8 clusters) | the same, minus monsters out of range | ≈ 1× | the distance prune is already there | — |
| Avatar per turn (`update_body`, `bodytemp`, `process_turn`) | ≈ 0.1 ms, 60+ allocations | ≈ 0.02 ms | ≈ 5× | allocations, string-id effect lookups (`has_effect` 4.4% of the quiet town), per-body-part maps | **D** |

### Passes over the reality bubble per turn

The bubble is 365,904 tiles. In a normal turn the game makes very few passes
over all of it. Nearly everything is dirty-limited already.

| pass | how many tiles | when |
|---|---|---|
| reachability flood | 172–174k (all levels, half the bubble) | on any passability change; every turn in the bench's fight and burning scenes |
| `decay_fields_and_scent` (rain) | all outside tiles on all levels | every turn while it rains |
| `mark_turn_light_dirty`, vision transparency | per level, cheap | every turn |
| transparency / outside / floor caches | dirty submaps only (0–77 submaps) | every turn |
| fields | submaps with fields only (37–174 submaps) | every turn |
| items | the active-item list only | every turn |
| scent | ≤ 6,561 tiles | every turn |
| FOV | tiles in view, shadowcast | when you or the scene changed |
| lightmap, sunlight | full levels | **at draw time**, when dirty |

So **fusing passes** buys little; there are only one or two real full sweeps.
The candidates:

- `floor_cache` into `map_cache`: the same dirty levels are walked twice.
- The rain decay into the field pass, which already visits field submaps: **R**, small.

The big ratios are in *repeated questions* (A\*, `sees`, `can_move_to`) and
in *one over-wide recomputation* (the flood).

### Data touched (estimates from the counts)

Sizes are from the data structures; not measured.

| work | bytes touched | note |
|---|---|---|
| one reachability flood | ≈ 174k tiles × (terrain + furniture ids, flag lookups, the occupied bitset) ≈ **3–6 MB** | larger than L2, so the flood is memory-bound |
| one turn of fire | ≈ 31.6k entries × ~64 B, plus neighbours ≈ **2–4 MB** | |
| one idle monster turn | 12 `can_move_to` × (tile + fields + vehicle lookup), 1 `sees`, 4 special-attack slots ≈ **2–5 kB** | ~100 monsters: under 0.5 MB, fits in cache |
| one A\* search that gives up (dog) | 900 nodes × the pathfinding layer arrays ≈ **0.2–0.5 MB** | |

### Theoretical floors for whole turns

Floors use the same rules and the same random numbers. Each is the work that
can't be avoided, at the per-operation costs measured above. One RNG draw
costs ≈ 37 instructions (callgrind: 114 M Ir / 3.07 M draws) ≈ 10–15 ns.

| scene | actual (census build) | floor (exact: D + E + R) | ratio | what's left at the floor |
|---|---:|---:|---:|---|
| quiet town, 150 monsters | 2.78 ms | ≈ 0.6–0.8 ms | ≈ 4× | 10k draws (≈ 0.15 ms), one decision per monster (≈ 0.15 ms), `sees` for changed tuples (≈ 0.1–0.2 ms), avatar (≈ 0.05 ms), sounds (0.05 ms) |
| fight (68 monsters, a door toggling) | 7.51 ms | ≈ 0.8–1.2 ms | ≈ 7× | without the 5.2 ms flood, the plans and moves of 64 monsters, sight, melee |
| burning town | 14.25 ms | ≈ 3.5–4.5 ms | ≈ 3.5× | 186k draws (≈ 2–3 ms), 31.6k field entries of minimal work (≈ 0.6–1 ms), transparency for changed tiles (≈ 0.1 ms) |
| burning town + 200 monsters | 27.13 ms | ≈ 5–6.5 ms | ≈ 4.5× | the two above, plus 173 monsters |
| 6 NPCs fighting | 4.76 ms | ≈ 1.2–1.8 ms | ≈ 3× | NPC decisions (danger assessment over 40 monsters), paths only on change |
| 8-hour wait, quiet town | 1.26 ms × 28,800 = 36 s | ≈ 0.25–0.4 ms × 28,800 ≈ 7–12 s | ≈ 3–5× | 7.7k draws per turn (mostly `PARROT_AT_DANGER`), idle monster decisions |

**If behaviour changes were allowed (theory only, ≠):**

- Batching fire's rolls and drawing once per `PARROT_AT_DANGER` call would remove most of the draws: the burning town ≈ 1.5–2 ms, the 8-hour wait ≈ 0.15 ms per turn.
- Simulating far monsters at a coarser grain would take the quiet town's floor below 0.3 ms.

None of this is proposed for shipping.

### What to build first (by gain ÷ distance from shipping)

1. **E: the reachability flood kept across turns, updated locally.**
   - Gain: the largest single ratio (≥ 2,000×) and 5 ms per triggering turn.
   - The hard part is keeping the exact creature order.
   - Coordinate with the monster-turns E thread.
2. **D: a per-monster-step memo for `can_move_to` and target lookups (`attack_target`, special attacks).**
   - Gain: roughly 10–30× on those calls, 5–10% of every monster-heavy turn.
   - Purely within one turn.
3. **E: "unreachable" and "path unchanged" memos for A\*.**
   - Gain: 82× (monsters) and 390× (NPCs) node ratios. NPC turns would roughly halve.
4. **D: allocation-free fire, monster moves and bodytemp.**
   - Gain: 10–20k allocations per turn removed, 0.5–1.5 ms in burning scenes.
5. **D: a `sees` memo within the turn** (1.25–1.8×), then **E** across turns (≈ 8× when idle).
6. **D: cheaper `PARROT_AT_DANGER` visits** with the same draws (≈ 5% of quiet turns).

----

## 6. Running the census

### Linux (this VM)

```bash
# census build (only the ~35 files that include op_census.h recompile)
CXXFLAGS="-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer" make -j4 RELEASE=1 TILES=0 \
  SOUND=0 LOCALIZE=0 BACKTRACE=1 CCACHE=1 TESTS=1 RUNTESTS=0 OP_CENSUS=1
./tests/cata_test "[op_census]"                       # on/off equivalence + determinism
mkdir -p ~/census
CATA_CENSUS_OUT=~/census CATA_BENCH_ONLY=quiet_town_turn,fight_turn,burning_city_turn,city_turn,pulp_200_wall,npc_fight_turn,wait_8h_wall \
  ./tests/cata_test --rng-seed 1 bench_turns           # scenes: <scene>.json + .csv
CATA_CENSUS_OUT=~/census ./tests/cata_test --rng-seed 1 census_commands   # commands_plain/_town
python3 tools/perf/census_report.py ~/census           # markdown tables
python3 tools/perf/census_report.py --csv all.csv ~/census
tools/perf/census-callgrind.sh /tmp/cg "op_census_counts_are_deterministic"   # exact cross-check
# back to a normal build: the same make line without OP_CENSUS=1
```

Census knobs:

- `CATA_CENSUS_COMMANDS=walk_1_step,melee_attack` runs only those commands.
- `CATA_CENSUS_SKIP_8H=1` leaves out the 8-hour wait and sleep.
- `CATA_CENSUS_PLAIN_ONLY=1` / `CATA_CENSUS_TOWN_ONLY=1` pick one backdrop.
- `CATA_BENCH_CENSUS_WARMUP=1` counts the bench's warm-up turns too.
- `CATA_OP_CENSUS=0` turns counting off in a census build.
- `CATA_OP_CENSUS_NO_INSTR=1` skips the instruction counter.

If you use ccache and once compiled this branch *before*
`src/op_census_config.h` existed, ccache's direct mode can hand back a
non-census object when you flip to `OP_CENSUS=1`. That happened here and only
here. Build once with `CCACHE_NODIRECT=1`, or check that
`nm obj/monmove.o | grep op_census` is not empty.

### Output format (for tools and pages)

**`<scene>.json`** has these top-level keys:

- `scene`, `turns`, `platform`, `instructions_available`.
- `time_ns`, `instructions`: everything counted. `turn_time_ns`, `turn_instructions`: inside `do_turn` only.
- `op_descriptions`, `stage_descriptions`: one line per name.
- `totals`: op → count over the scene.
- `stages`: a list of `{stage, entries, time_ns, instructions, ops: {op: count}}`. Stages are exclusive: nested stages are not included in their parent.
- `per_turn`:
  - `columns`: `turn`, `time_ns`, `instructions`, then `t:<stage>` (time per stage), then one column per op.
  - `rows`: one per turn. Long scenes merge `turns_per_row` turns per row, at most 2,000 rows.
- `monsters`:
  - `monster_turns`;
  - `per_monster_turn`: `{metric: {p50, p95, p99, max, mean}}` for `time_ns`, `instructions`, `work_ops` and every op;
  - `top`: the 10 most expensive monster turns, each with species, turn, time, instructions, state and ops;
  - `species`: per species, turns, time, instructions, ops and number of special attacks.
- `commands`: a list of `{command, turns, time_ns, instructions, totals, stages}`, one per command scope.

**`<scene>.csv`** has the columns
`scope,stage,operation,count,time_ns,instructions`. `scope` is `scene` or
`command:<name>`. A `(stage)` row carries the stage's entries, time and
instructions.

[`census/all_scenes.csv`](census/all_scenes.csv) holds every scene in one
file, with `scene` and `turns` columns added.

### Mac (arm64, clang, tiles)

1. Build your usual tiles game and tests with `OP_CENSUS=1` added:

   ```bash
   make -j10 RELEASE=1 TILES=1 SOUND=1 LOCALIZE=0 TESTS=1 RUNTESTS=0 OP_CENSUS=1   # plus your usual flags
   ```

   Only files including `op_census.h` rebuild. Census builds use the system allocator instead of snmalloc, and `SDL_SetMemoryFunctions` is skipped.
2. Run the same test commands as on Linux, with your full mod list (`--mods=...,stk_eoc,...` and Arcana if loaded). On macOS the census reads retired instructions with `proc_pid_rusage(RUSAGE_INFO_V4).ri_instructions`. Check `"instructions_available": true` in a JSON file; if it is false, the times still work.
3. **In a real game**, run the census build of `cataclysm-tiles`:
   - Debug menu → Info → *Profiling hooks* → *Start profile window* (or `kill -USR1 <pid>`).
   - Play: walk, fight, wait.
   - Stop the window the same way.
   - Besides `profile-<time>.txt`, the game writes `<config dir>/perf/census-<time>.json` with the same stages, ops, per-monster distributions and top-10 monsters for exactly the turns you played.
   - `python3 tools/perf/census_report.py <that file>` turns it into tables.

   The census build is 5–22% slower than a normal build (§3). Use it for counts and shares, not for absolute speed.
4. Back to normal: the same make line without `OP_CENSUS=1`.

----

## 7. Limits and caveats

- **Main thread only.** Work on the light threads (`CATA_LIGHT_THREADS`, parallel light casts) and on the background data load is not counted. `castlight` and the light ops show only the serial part.
- **Allocator.** Census builds use the C library's `malloc` instead of snmalloc for every `operator new`. snmalloc's replacements can't be wrapped from the allocator file, and snmalloc can't start under valgrind. So stage *times* in a census build reflect glibc's (or macOS's) allocator.
- **Census overhead.**
  - Each stage switch reads the clock (and the instruction counter where present).
  - Each monster turn does a snapshot and histogram update (`op_census::monster_end`, 4.4% of instructions under callgrind). That time is excluded from the monster and stage times (`skip()`), but its instructions show up in callgrind runs of census builds.
- **What a counter counts** is in `src/op_census_ops.h`, one line per op.
  - `sees_*` split `Creature::sees( Creature )` by outcome path: `sees_adjacent`, `sees_los`, `sees_los_false`. The remainder answered early on range, z, flags or effects.
  - `map_sees_cached` are LRU hits.
  - `reach_query` is every zone lookup; `reach_flood` / `reach_tile` are floods actually run.
- **Wall-clock-dependent work** (the 100 ms key-polling during activities, redraw throttling) doesn't happen in tests. In a real game it adds `draw` time that varies run to run, but not game results.
- **Equivalence tag set** (normal build): all 299 test cases pass with `[op_census]` included. The run still reports "error logged during tests", from four `cache_verify` / overmap messages. The base commit 93347141 logs the same four messages. In one run, the base also failed `eoc_fastpath_equivalence_test.cpp:537/546` (fast ≠ original), which this branch passed. That test looks flaky.
- **Crash seen once:** the modded census run of `census_commands` (C library allocator) aborted with "corrupted double-linked list" at process exit, after all output was written. It looks like a use-after-free on teardown that snmalloc tolerates. Not investigated.
