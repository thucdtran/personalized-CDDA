# Long activities with switched-on UPS items, and heavy crafts near piles

Hotspot #2 in [UPSTREAM_HOTSPOTS.md](UPSTREAM_HOTSPOTS.md): upstream #47264 (crafting, disassembly
and reading run slower while UPS-powered tools are on) and #63586 (a craft that takes 10–13 s
takes 2 min 40 s with piles in sight; BrettDong blamed the lifting-assist lookup).

Short version: in this fork the craft activity and the UPS items are cheap, even next to a
20k-item pile. A whole 4-hour craft runs in 2–4 s of wall time. What makes a long craft slow
is **assisting NPCs getting hungry partway through it**: each one rescans the whole pile for
food about every third turn and finds nothing it can eat. One exact fix is in (a food
nutrient memo, −20% for the whole craft, −25% with the user's mods). The large win, skipping repeat scans that found nothing, depends on
invalidation that crosses several systems. It is described below, not done.

## Scenes (`tests/perf_bench_test.cpp`, `bench_turns`)

All of them put the avatar in the middle of the usual 20k mixed stockpile (13×13 tiles;
welding rods, rocks, socks, cans of beans, T-shirts, plastic bottles). The craft is the
vanilla `anvil_scavenged`: 4 h, a 100 kg engine block (crafted on the ground), an angle
grinder with 220 charges, and HAMMER 2, GRIND 2 and WRENCH 2 from a hammer and a wrench at the
far corner of the pile. The craft scenes run it **start to finish** (one `game::do_turn` per
turn, needs kept flat) and report the whole wall time, the turns, the mean, and
p50/p95/p99/max per turn. The work at each 5% step is where the spikes are, so a short
window would miss them.

| scene | what |
|---|---|
| `craft_20k_turn` | the craft, grinder on its own battery, nothing switched on |
| `craft_ups_20k_turn` | UPS carried (heavy plus battery cell); a headlamp worn and a flashlight carried, both on and running from the UPS (UPS conversion mod); the grinder on the UPS |
| `craft_lift_20k_turn` | as `craft_ups`, plus a jack (LIFT) in the pile and 2 follower NPCs with fabrication 5 who assist |
| `wait_ups_20k_turn` | waiting (the reading/sleeping case of #47264) with the UPS items on, 300 turns |

Run: `CATA_BENCH_ONLY=craft_ups_20k_turn ./tests/cata_test --rng-seed 1 bench_turns`.

## Where the time goes

First numbers (one run each, before the change):

| scene | whole craft | turns | mean | p50 | p95 | p99 | max |
|---|---|---|---|---|---|---|---|
| `craft_20k_turn` | 3.5 s | 24 735 | 0.14 ms | 0.12 | 0.22 | 0.30 | 12.4 ms |
| `craft_ups_20k_turn` | 4.0 s | 24 712 | 0.16 ms | 0.14 | 0.26 | 0.39 | 20.1 ms |
| `craft_lift_20k_turn` | 85.8 s | 20 578 | 4.2 ms | 0.41 | 14.0 | 16.0 | 29.0 ms |
| `wait_ups_20k_turn` | | 300 | 0.15 ms | 0.15 | 0.29 | 0.54 | 1.1 ms |

(The lift scene's turn count depends on how fast the NPCs' hunger grows and differs between
builds and seeds; later runs took 37 859 turns. Within one A/B it is identical both ways.)

`perf record -g --call-graph fp`, inclusive share of `game::do_turn`:

**`craft_ups_20k_turn`**: `Character::process_turn` 24% (body temperature 20%, mostly
`Character::has_flag` walks), `craft_activity_actor::do_turn` 10%, `map::process_items` 8%,
the UPS items (`item::process_tool`) 4.8%. Inside the craft: `crafting_speed_multiplier` 47%
(limb scores, morale, light), and `best_nearby_lifting_assist` 28%, which runs only when the
workbench multiplier is refreshed at each 5% step (that refresh is the 12–20 ms turns).
Inside `process_tool`: `available_ups` through `energy_remaining` (41%), `form_loc` building
an `item_location` for the tick (30%), `consume_ups` (16%).

So in this fork the two causes named upstream are already small:
- **UPS charges.** `available_ups` and `consume_ups` go through `cache_visit_items_with(IS_UPS)`
  (carried items only). No crafting inventory is built for them each turn, which was the cause
  in #47264 upstream. Switched-on UPS items add about 0.02 ms per turn, less than the spread
  between runs (craft_ups vs craft: 2.0–2.9 s vs 2.0–2.6 s in the A/B below).
- **Lifting assist (#63586).** `craft_activity_actor` caches the workbench multiplier and
  refreshes it after each 5% of progress, 20 times per craft, not every turn. Each refresh
  scans the pile for LIFT quality (`map_selector::max_quality`) in a few ms.
- **Crafting inventory.** Step tools and the crafting inventory are only checked at 5% buckets
  (`consume_step_tool_targets`); `Character::crafting_inventory` caches per turn and position.

**`craft_lift_20k_turn`**: `npc::address_needs` 91%, `npc::find_nearby_food` 87%,
`Character::will_eat` 53%, `Character::compute_effective_nutrients` 25%,
`compute_effective_food_volume_ratio` 18%, `default_character_compute_effective_nutrients` 15%,
`rate_food` 5%. The craft activity is 0.6%, the UPS items 0.3%.

The helpers start fed but get hungry within the 4–6 hours of craft. A hungry NPC goes
through `address_needs` → the "normal food" branch, gated by `one_in(3)`, and calls
`find_nearby_food`. That runs `will_eat` on every food item within 6 tiles, which here is
about 3 300 cans of beans. It finds them, cannot eat them (sealed, no opener) and has nowhere
to walk, so it scans again a few turns later, for the rest of the craft. The same happens in
`npc_hungry_20k_turn` (NPCs crafting, no avatar craft). This is upstream's "followers
assisting" lag family (#88869, #85342 in UPSTREAM_HOTSPOTS.md §1), not the craft.

## Change: food nutrient memo for one scan

`will_eat` computes the food's default nutrients twice per food: once for the NPC (the stomach
volume check, `compute_effective_food_volume_ratio`) and once for the default character (the
toxin and human-flesh vitamin questions). For food without components that is
`compute_default_effective_nutrients`, which reads only:

- from the character: diet flags, the SAPROPHAGE trait, mutations' vitamin absorption,
  enchantments. Nothing in a food scan changes these.
- from the item: its type (comestible data, materials), its own and inherited flags (COOKED,
  RAW, CARNIVORE_OK), and its relative rot, but only when it is above 1.0. Corpses read the
  corpse's materials, and in-progress crafts read the result's comestible data.

So `npc::find_nearby_food` opens a `npc_craft_cache::nutrient_memo_scope`. While it is alive,
`Character::compute_effective_nutrients` remembers the default nutrients per
(character, type, own flags, inherited flags). It does so only for items with no components
that are not corpses, not crafts and not past their rot limit. Everything else is computed
as before. The scan changes no character and no item, and the memo dies with the scan.
No random numbers are involved.

Files: `src/npc_craft_cache.h` (the scope), `src/consumption.cpp`
(`default_effective_nutrients_memo`), `src/npcmove.cpp` (the scope in `find_nearby_food`),
`src/item.h` (`get_inherited_flags()` accessor).

### Kill switches

| switch | read when | flip mid-game |
|---|---|---|
| `CATA_NO_NUTRIENT_MEMO=1` (`npc_craft_cache::nutrient_memo_enabled`) | once, at startup (static initialiser in `consumption.cpp`); the bool is then read each time a scope opens | safe at any time: a scope opened while it is off remembers nothing, and an open scope lives only for one scan |

It is independent of `CATA_NO_NPC_CRAFT_CACHE` (the other `find_nearby_food` fast paths).

### Equivalence (`./tests/cata_test "[nutrient_memo]"`)

| test | checks |
|---|---|
| `nutrient_memo_matches_original_for_every_comestible` | every comestible type in five forms (fresh, COOKED, FROZEN, relative rot 1.6, made from a meat component), for four characters (plain NPC, carnivore + saprophage, vegan, the avatar), all in one scope and then again from the memo: the NPC's nutrients, the default character's nutrients, the stomach volume ratio and `will_eat` (success, code, message) equal the original for every line. Also checks that the variants matter (cooked differs from fresh for over 10 types) and that a scope does nothing while switched off |
| `nutrient_memo_npc_craft_runs_match_original` | 150 turns of hungry NPCs crafting next to a 600-item pile with 400 mixed food items (apples, bread, beans, cooked and raw meat, some flagged COOKED, some rotten), and of the avatar crafting with hungry helpers: identical NPC states every 25 turns, pile, messages and next random number, memo off vs on |

`nutrient_memo_npc_craft_runs_match_original` uses the determinism harness (seed, reset sounds,
scent and weather, seed again) and a warm-up run first, as `npc_fetch_and_craft_matches_original`
does. Without them it failed in a sharded full suite (every 8th test, the residue holding it):
state left by earlier tests made the two runs differ, and they differed the same way with the
memo off in both (`CATA_NUTRIENT_MEMO_DET=1` runs both without it). That was the test setup,
not the memo. With the harness the shard passes both ways.

Both pass, and the `[npc_craft_cache]` tests still pass. With `--mods=magiclysm,mindovermatter,xedra_evolved`
(the user's mods, with more comestibles, traits and enchantments) both sets pass too
(32 934 assertions). Full suite (`./tests/cata_test --rng-seed 1`): 2404 of 2405 test cases
pass; the one failure is the known upstream `reloadables` test.

### A/B

Interleaved (off, on, off, on, off, on), the same build, `--rng-seed 1`, nothing else
running. Median of 3 [min–max]:

| scene | metric | memo off | memo on | change |
|---|---|---|---|---|
| `craft_lift_20k_turn` | whole craft | 122.3 s [118.5–128.5] | 97.9 s [96.1–111.6] | **−20%** |
| | turns | 37 859 | 37 859 | same |
| | mean | 3.23 ms [3.13–3.39] | 2.59 ms [2.54–2.95] | −20% |
| | p50 | 0.55 [0.53–0.70] | 0.54 [0.52–0.77] | noise |
| | p95 | 12.6 [12.0–13.1] | 9.9 [9.7–10.6] | −22% |
| | p99 | 16.5 [15.7–17.3] | 12.2 [12.0–15.5] | −26% |
| | max | 39.3 [26.2–43.5] | 29.6 [26.4–49.4] | within spread |
| `npc_hungry_20k_turn` | mean | 15.3 ms [12.7–24.1] | 12.2 ms [11.6–13.7] | −20% |
| | p50 | 14.6 [11.7–23.2] | 11.3 [10.8–12.8] | −23% |
| | p95 | 32.0 [28.6–59.5] | 25.8 [25.1–29.8] | −19% |
| | p99 | 51.0 [40.7–67.4] | 40.2 [36.3–46.4] | −21% |
| | max | 64.5 [51.1–78.9] | 68.9 [60.0–76.1] | within spread |
| `craft_ups_20k_turn` (no NPCs: the memo is never used) | whole craft | 2.22 s [1.96–2.62] | 2.53 s [2.23–2.92] | within spread |

With the user's mods (`--mods=magiclysm,mindovermatter,xedra_evolved`), `craft_lift_20k_turn`,
interleaved, median of 3 [min–max]:

| metric | memo off | memo on | change |
|---|---|---|---|
| whole craft | 126.7 s [117.1–130.7] | 94.6 s [90.6–107.7] | **−25%** |
| turns | 24 669 | 24 669 | same |
| mean | 5.14 ms [4.75–5.30] | 3.84 ms [3.68–4.37] | −25% |
| p50 | 0.77 [0.67–0.82] | 0.69 [0.69–0.79] | within spread |
| p95 | 16.9 [16.2–16.9] | 12.7 [12.2–13.4] | −25% |
| p99 | 23.3 [19.0–26.5] | 15.6 [14.5–20.7] | −33% |
| max | 46.8 [45.1–52.5] | 36.3 [28.4–47.6] | within spread |

## Not done: bigger wins that need a decision

### 1. Don't repeat a food scan that found nothing usable (estimated −70…−90% of the lift scene)

**Batch E** (the user's decision: caches that live across turns are deferred to batch E). Not
started; if built, it goes on its own branch `claude/perf-activities-ups-e`.

The helpers spend almost all their time re-deriving the same answer. A remembered result
could skip most scans, to about the 3–4 s of the plain craft. It is only exact if the
remembered answer is dropped whenever anything it depends on may have changed:

- any item within the scan radius changes: added, removed, moved, charges or contents
  changed. This needs a map item epoch that every path bumps, including in-place changes
  through references, which ITEM_WEIGHT_CACHE.md and the NPC craft notes found hard to
  catch completely;
- the NPC's inventory changes (a can opener makes sealed cans usable), it moves, its
  hunger/thirst bucket, traits, effects or diet change;
- time reaches the earliest moment a scanned item changes edibility on its own (thaw, rot,
  cooling);
- a positive answer re-checks that the chosen item still exists before acting on it.

`find_nearby_food` draws no random numbers itself, but the `one_in(3)` gate before it does,
so the gate must still roll every turn. Only the scan may be skipped. It would need a verify
mode (always rescan and compare) and a test where another NPC takes or adds food mid-run.
Coordinate with the NPC thread, which may take this. Not started here.

### 2. Behaviour: an NPC that cannot eat what it found should stop looking for a while

An NPC that keeps finding food it can't eat (sealed cans, no opener) could remember the
failure and back off, as `execute_eat_food` already does for path targets
(`food_failed_targets`). This changes when NPCs eat and which random numbers are drawn, so it
is a behaviour change. The gain is about the same as option 1, without the invalidation work.

### 3. Lifting-assist scan at each 5% step (exact, small)

`best_nearby_lifting_assist` scans every item in reach for LIFT quality (`map_selector::max_quality`)
on each workbench refresh, 20 per craft, a few ms each. These are most of the 12–20 ms turns of
the plain and UPS crafts. An exact skip of empty items whose type has no LIFT quality, as the
fetch planner does (NPC craft notes in README.md), would cut those spikes. That's about 20
spikes per 4-hour craft, under 0.1 s per craft in total, so it was not worth a second code
path now.

### 4. UPS items per turn (exact, tiny)

`item::process_tool` asks `energy_remaining` (summing all carried UPS charge) and then builds
an `item_location` (`form_loc`, a walk over carried items) for the tick action, for each
switched-on UPS item every turn. About 0.01 ms per item per turn. A per-turn UPS total
could serve both items, but it would have to be invalidated on every UPS draw. Not worth it at
this size.
