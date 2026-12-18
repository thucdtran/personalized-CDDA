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
