# Upstream performance hotspots this fork hasn't covered yet

Survey date: 2026-12-17. Sources: the public CleverRaven/Cataclysm-DDA issue pages
(search by the label **`Code: Performance`**, which is upstream's real perf label;
`<Bug> Performance` doesn't exist), plus title searches for lag, slow, freeze, hang,
stutter, fps, memory and performance, and topic searches (driving, vehicles, overmap,
autosave, save size, camps, tiles, hordes, z-levels). About 160 issues from 2020–2026
were read; about 50 were opened and read in full. Read-only: nothing was posted upstream.

This extends [UPSTREAM_PERF_TIMELINE.md](UPSTREAM_PERF_TIMELINE.md), which covers the
2026 item-count series (de-charge, crafting menu, loot sorting, unattended crafting,
pickup, NPC weapon evaluation). Those aren't repeated here.

The fork's `master` is upstream as of 2026-12-15, so every upstream fix listed below
is already in the fork.

**Caveats.** Only the first one to three pages of each search were read. Upstream has
250 closed `Code: Performance` issues, and pages 4–10 weren't read. Reporter counts are
taken from the threads and are rough. Upstream closes most unfixed performance reports
as stale after 30 days, so "closed" often means "not fixed".

## Ranked: uncovered hotspots

Score = reach (how many players hit it) × severity (how bad the stall is), each 1–3.
**Bench** is the scene that would reproduce it. ✅ means the scene was added to
`tests/perf_bench_test.cpp` in this round, with first numbers in §B.

| # | hotspot | upstream issues | reach × sev | state upstream | fork coverage | bench |
|---|---|---|---|---|---|---|
| 1 | **NPC AI churn: catch-up moves when NPCs load, followers asleep, assisting or fighting** | #77406 (open, S2, profiled: `npc::move` → `regen_ai_cache` thousands of times), #78989 (open, S2), #67505 (open, S2), #85342, #88869, #85552 | 3 × 3 | open; #77406 "won't fix for 0.H, risky" | NPC crafting and zone jobs only | ✅ `npc_fight_turn`, `npc_catchup_load`, `npc_sleep_turn`; route memo −39% fight turn ([NPC_AI.md](NPC_AI.md)) |
| 3 | **Electronic files: devices with many photos or e-books** | #86566 (open, S2), #89211 (open), #87780 | 2 × 3 | open | [EFILES.md](EFILES.md): file menu redraw 2.7–5.6 s → 0.5 ms, turn with a wielded 5k-e-book laptop 4.3 → 2.0 ms (exact) | ✅ `efile_*` scenes, `perf_efiles_menu` |
| 2 | **Time-compressed activities with switched-on UPS items / heavy crafts near piles** | #47264 (open, S2), #63586 (open, S2: 2 min 40 s against 13 s) | 2 × 3 | open | stockpile waiting and the crafting menu are covered; the craft *activity* with UPS or lifting help is not | ✅ `craft_ups_20k_turn`, `craft_lift_20k_turn`, `wait_ups_20k_turn`: craft and UPS cheap here (4 s per 4 h craft); the cost is hungry assisting NPCs rescanning the pile, see [ACTIVITIES_UPS.md](ACTIVITIES_UPS.md) |
| 4 | **EOC-heavy mods and EOC spam** | #78723 (open, S2: 3–4 s per tile), #75705, #72781, #74142, #76670 | 2 × 2 | open or stale | now ✅ `bench_eoc` (run with `--mods`) | **measured and fixed exactly in the fork: modded 8-hour wait −34%, one Xedra EOC was 35% of it** ([EOC.md](EOC.md)) |
| 5 | **Overmap zoomed out: memory leak, slow drawing** | #88328 (open, S2, 6 reactions), #70540, #77341 | 2 × 2 | open | partly: −20% explored frames ([OVERMAP_UI.md](OVERMAP_UI.md)) | `perf_overmap_zoomed_out` |
| 6 | **Aiming cursor lag (`get_limb_score`, gcc)** | #64765 (open, S2) | 2 × 1 | open | none | proposed |
| 7 | **Nested containers in bulk (MREs, packaged food) in the bubble** | #50932 (open: 5–10 s on entry, minutes for half a day of crafting) | 1 × 3 | open | now: 2,000 sealed MREs cost 1.06 s on entry, +0.06 ms per waiting turn; crafting next to them 8 s | ✅ `bench_mre` (`mre_load`, `mre_items`, `mre_wait_8h_wall`, `mre_craft_turn`); **load −9% exact (MRE share −11%)** ([NESTED_CONTAINERS.md](NESTED_CONTAINERS.md)) |
| 8 | **Achievement tracker on save load** | #46782 (open: 40% of load), #62591, #63903 | 1 × 2 | open | **fixed exactly in the fork: building the watchers on a 10k-event save 112 → 23 ms (−79%), whole tracker load 125 → 35 ms** ([ACHIEVEMENTS_LOAD.md](ACHIEVEMENTS_LOAD.md)) | ✅ `achievements_load` (in `bench_load`) |
| 9 | **Auto-pickup on every step past big piles** | #38340 (open since 2020, S2), #84569, #78922, #88296 measurement | 3 × 1 *(measured)* | still open upstream | now ✅ `autopickup_step` and `autopickup_step_bags` | **measured cheap in the fork: 0.9–1.0 ms per step, 1.5–1.7 ms with 4k backpacks.** The scenes stay as regression guards |
| 10 | **Unknown minute-long stalls in a megacity save** | #88167 (open, S2) | 1 × 3 | open, cause unknown | none; needs the attached save | can't bench without the save |
| 11 | **Pathological monsters: shadow lieutenant pathing, slime splitting** | #73244 (open, S2), #69669 | 1 × 3 | open | monster turns are covered in general | low priority |

### Already covered by a fork thread (for reference)

| upstream | what | fork doc or scene |
|---|---|---|
| #75166, #87502, #71419 | stutter on new map tiles, loading, map shift | TRAVEL.md, MAPGEN.md (`perf_travel_walk`, `perf_overmap_generate`) |
| #73552, #77026 (fixed by #77193), #77312, #71419, #72147 | slow sleep or activities near trees, furniture, smoke; 3D FOV | FOV.md, MAP_CACHES.md, LIGHTING_PARALLEL.md |
| #68982, #55133 | engine on or power grid makes waiting slow | VEHICLES.md |
| #51832 | `parrot_at_danger` O(monsters²) | MONSTER_TURNS.md, PERF_WAIT.md (needs a behaviour decision) |
| #64799, #67505, #83745/#83746, #85827 | zone jobs and loot sorting with NPCs | ZONE_ACTIVITIES.md |
| #72495, #70530, #72896, #70636, #89027 | NPC crafting near trash piles | `perf_npc_craft_*`, `npc_hungry_20k_turn` |
| #62057 | `mission::process_all` (`has_flag` 43%) | mitigated: `process_all` now skips FIND_ITEM checks when no target item is near (in the fork's tree) |
| #76367, #77131 | AIM repopulation, repair kit charge display | `perf_aim_scaling`, INTERACTIVE.md, #88995 |
| #73228, #70016, #67505 | slow autosave | `perf_save_cost`, `perf_save_cycle` (no threading: upstream rejected it) |
| hordes, sounds (#87206, #84174 were divide-by-zero hangs, fixed) | | SOUNDS_HORDES.md |
| startup, #89605 (SDL3 on Windows 7, out of scope) | | STARTUP.md |

## A. Details

### 1. NPC AI churn

- **#77406** (Oct 2024, open, S2, `[C++]`, `NPC / Factions`): the game hangs "a minute or two"
  walking toward a bandit camp. RenechCDDA profiled it: "the entirety of the issue is
  thousands of calls to `npc::move` calling `regen_ai_cache()`". The map was generated
  earlier, and after many days the NPCs get many catch-up moves. "Won't be fixed for 0.H",
  because a fix would be "pretty dangerous". IdleSol: about 2 s at a refugee center after a long wait.
- **#78989** (Jan 2025, open, S2): irrecoverable freeze in a survivor camp. The reporter
  bisected it to the "deconstruct vehicle" camp job.
- **#85552** (Feb 2026, stale): "major slowdown" with an armed follower in combat. Every NPC
  step and attack takes "a while".
- **#85342** (Feb 2026, stale): sleeping near many busy NPCs hangs, or takes about 20 s even
  with "take it easy". Followers path to beds or pillows; a 170 MB `.map` file.
- **#88869** (Sep 2026, stale): followers helping with construction cause a "MAJOR slowdown".
  Telling them to guard first avoids it.
- **#67505** (Aug 2023, open, S2): after an autosave at base the game runs at a "snail's pace".
  It was fixed by deleting the construction, disassembly, unload and loot zones (#64799 family).
- **Fork coverage:** NPC crafting (`perf_npc_craft_*`), hungry NPCs crafting
  (`npc_hungry_20k_turn`) and zone jobs. Nothing times NPCs fighting, catching up on load,
  going to sleep, or assisting the player.
- **Bench:** `npc_fight_turn` (added): 6 armed follower NPCs (crowbar wielded, knife and
  sledge carried) and 40 zombies closing in.
  `npc_catchup_load` and `npc_sleep_turn` are now in the bench (adapted: see
  [NPC_AI.md](NPC_AI.md) §1 for what they do and why the catch-up uses 12 hours).
  **Originally proposed `npc_catchup_load`:** 6 NPCs a few submaps away. Save, unload the bubble,
  advance `calendar::turn` by 5 days, walk back, and time the first turns after they
  load (`npc::on_load` → `update_body` in 30-minute steps; then the stored moves).
  **Proposed `npc_sleep_turn`:** 6 busy followers when the avatar starts sleeping.

### 2. Time-compressed activities with UPS items, or heavy crafts near piles

- **#47264** (Feb 2021, open, S2): crafting, disassembly and reading run slower while
  switched-on UPS tools are carried or worn. Aivean: UPS charges go through a crafting
  inventory rebuilt every turn from copied items. Suggested: `temp_crafting_inventory`
  in `Character::use_charges`, or a cache of nearby UPS items.
- **#63586** (Feb 2023, open, S2): crafting with many items in sight. esotericist's save:
  2 min 40 s against 10–13 s with the piles hidden. A power-converter craft took 15–18 s with
  items in containers and 230–250 s with them on the floor. BrettDong: the bottleneck is
  the lookup of nearby **lifting assists**. Qrox: cache the last tool location.
- **Bench, proposed `craft_ups_20k_turn`:** the avatar crafts a long recipe (several game
  hours) next to the 20k stockpile, wearing a switched-on UPS headlamp and carrying a UPS.
  A second variant uses a heavy recipe that needs lifting help. Report ms per activity turn.

### 3. Electronic files

- **#86566** (Apr 2026, open, S2): copying a phone's photo gallery repeatedly makes one huge
  file. The game lags, and deleting it took "a day in game". GuardianDll: the sidebar
  widget rebuilds item names every move, and the name counts the photo files.
- **#89211** (Oct 2026, open): scrolling the file manager takes 30–60 s with a 1 TB laptop as
  the source. **#87780** (closed): file movement.
- **Bench, proposed:** the avatar carries a laptop with 5,000 e-files. Time `tname()` of the
  laptop and one sidebar draw per turn, and the file-copy menu's list build.

### 4. EOC-heavy mods

- **#78723** (Dec 2024, open, S2): 3–4 s per tile near Hub 01. harakka: the
  `weapon_talk_hallucination` EOC repeats, and one file grew to about 500 MB.
  **#76670**: Dino Dave voices, lag, and save growth.
- **#75705**: concern about global EOCs. GuardianDll measured about 15 ms per evaluation
  batch on an old laptop. **#72781** (MoM Metabolic Hyperefficiency), **#74142** (Xedra
  Tool Maker), **#73186**: per-mod lag spikes, fixed one at a time.
- UPSTREAM_PERF_TIMELINE.md: with rendering off, EOCs are about 10% of a sleep turn.
- **Done:** `bench_eoc` (quiet town, 8-hour wait, walking) run with
  `--mods=magiclysm,mindovermatter,xedra_evolved` and without. Causes, fixes and A/B: [EOC.md](EOC.md).

### 5. Overmap zoomed out

- **#88328** (Aug 2026, open, S2, 6 reactions): after zooming the overmap out to the
  maximum, memory climbs while walking until the game, or the whole system, freezes. It
  happens with ASCII overmap tiles, not with an overmap tileset, so it's in the SDL tiles path.
- **#70540**: reading a map makes the overmap view slow. **#77341**: placing an OMT
  with the overmap editor lags.
- **Done:** see [OVERMAP_UI.md](OVERMAP_UI.md). Bench `perf_overmap_zoomed_out` (text
  overmap in every build, tiles `draw_om` with ASCIITiles at zoom 4 in TILES builds). There is no
  per-frame memory growth in the fork, only a one-time high-water mark of 64–80 MB. An exact
  tileset-only tile graphic cache gives −20% per explored frame (`CATA_NO_OM_TILE_CACHE=1`). Half the frame
  is one SDL call per tile; reducing that would change the view, which is left for you to decide.

### 6. Aiming cursor (`get_limb_score`)

- **#64765** (Apr 2023, open, S2): on gcc, "almost all time" goes to `get_limb_score`, through
  `calculate_ranged_chances` → `predict_recoil` / `gun_engagement_moves` →
  `aim_per_move` → `effective_dispersion`. The firing cursor lags. clang is fine.
  The fork builds with gcc on Linux.
- **Bench, proposed:** wield a rifle, place 30 visible monsters, time
  `calculate_ranged_chances` (or the aim UI's per-target refresh) for each target.

### 7. Nested containers in bulk

- **#50932** (Aug 2021, open): MRE shelves cause a 5–10 s freeze on entering the chunk, and
  half a day of crafting goes from about 10 s to minutes. Burning the shelves fixes it.
- **Bench, proposed:** the stockpile scene with 2,000 sealed MREs (three levels of nesting)
  on shelves. Time the bubble load, `process_items` per turn, and an 8-hour wait.

### 8. Achievement tracker on load

- **#46782** (Jan 2021, open): `achievements_tracker::deserialize` was 40% of a 13 s load.
  jbytheway: statistics computed twice, and `value_constraint::permits` recomputes an
  expensive statistic per comparison. All the slowness came from
  `achievement_return_to_first_omt`, which still exists in
  `data/json/achievements.json`. **#62591** (`stats_tracker` bloat, closed), **#63903**.
- **Done:** `achievements_load` (in `bench_load`) times the stats log and the tracker's
  deserialize on a simulated 10k-event save. Every statistic copied its source event set
  and recomputed every transformation it used; both now happen once per `init_watchers`
  call. Tracker 112 → 23 ms, exact, switch `CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1`
  ([ACHIEVEMENTS_LOAD.md](ACHIEVEMENTS_LOAD.md)).

### 9. Auto-pickup on every step past big piles (measured: cheap now)

- **#38340** (Feb 2020, open, S2, `Code: Performance`): "about 2 s per move" walking past
  piles of 41 AIM pages. Auto-pickup was on with only a couple of rules. kevingranade:
  "Leave it open, it needs optimization."
- **#84569** (Jan 2026, closed May 2026 with no PR shown): delay walking past a stack of 2,000
  chitin powder. Turning auto-pickup off fixes it.
- **#78922** (closed Jan 2025): auto-pickup near large item groups slows the game.
- **#88296** (rejected PR, numbers in UPSTREAM_PERF_TIMELINE.md): 24k items in 12 piles,
  auto-pickup rule matching about 33.6 ms per step. Partly redone as #88315, which is in the fork.
- **Where:** `game::walk_move` → `Pickup::autopickup(pos)`, which with `AUTO_PICKUP_ADJACENT`
  recurses into all 8 neighbours. `auto_pickup::select_items` checks each item:
  `is_owned_by`, `made_of(LIQUID)`, `craft_reservation::contains_reserved`, then
  `get_autopickup_rule`. Containers and battery tools are always opened
  (`get_autopickup_items`). It skips the rest of a run of one type only when the previous
  item of that type was *not* picked up, so a mixed pile is checked item by item.
- **Who hits it:** anyone with a stockpile and auto-pickup on (it's on by default with
  safe-mode rules). In 2026 every stockpile went from hundreds of items to tens of thousands.
- **Bench:** `autopickup_step` (added). The avatar walks the middle row of a 20k mixed
  stockpile (13×13 tiles, about 118 items a tile), adjacent pickup on, one rule that
  matches nothing in the pile. It times `Pickup::autopickup()` per step.
- **Measured (§B): about 1 µs per item checked; 0.9–1.0 ms per step for about 1,000
  items in reach; 1.5–1.7 ms when the items are packed into backpacks.** The rule-matching
  fix (#88315) and the same-type run skip are in the fork. That's no longer a stall a
  player would notice, so this drops to rank 9. Upstream's "2 s per move" reports predate
  those fixes.
- **Idea if it ever matters, exact:** remember each tile's verdict keyed by the tile's
  item-list revision and the rule-set revision. With adjacent pickup, 6 of the 9 tiles
  were already checked one step earlier.

### 10–11. Unbenchable or niche

- **#88167**: a megacity save with minute-long stalls on some moves. RenechCDDA: not
  megacity-related. It needs the attached save; profile it with `attach-profile.sh` if
  anyone has it.
- **#73244** (shadow lieutenant pathing hang), **#69669** (slime splitting).

### Closed upstream with a fix that's in the fork (no work needed)

#88903 → #88925 (smooth lighting on mobile), #83313 → #83468, #87206 → #87209 and #84174
(volume-0 sounds divide by zero, then an infinite loop), #72147 → #72542 (auto-travel
weather and map cache), #68982 → #70676, #70530 (NPC crafting speed 0), #88889 → #88900
(camp bulletin board).

## B. First numbers for the new scenes

`tests/perf_bench_test.cpp`, `bench_turns`. Release build (`RELEASE=1 TILES=0`, gcc,
frame pointers), 4-vCPU VM, no profiler. Two runs each, both shown.

```bash
CATA_BENCH_ONLY=npc_fight_turn,npc_fight_zombies_left,npc_fight_npcs_left,autopickup_step,autopickup_step_bags \
  ./tests/cata_test --rng-seed 1 bench_turns
```

| id | what | median | p95 | p99 | max |
|---|---|---|---|---|---|
| `npc_fight_turn` | 6 armed follower NPCs (crowbar, knife, sledge) and 40 zombies closing in; 300 turns timed | 6.9 / 6.7 ms | 15.6 / 14.3 | 17.0 / 15.5 | 21.6 / 33.5 |
| `autopickup_step` | `Pickup::autopickup()` per step through a 20k mixed stockpile, adjacent pickup on, one rule matching nothing | 1.03 / 0.87 ms | 1.40 / 1.08 | 1.54 / 1.25 | 5.4 / 4.5 |
| `autopickup_step_bags` | the same 20k items packed five to a backpack (4k backpacks, each opened) | 1.74 / 1.51 ms | 2.88 / 1.73 | 3.12 / 1.78 | 5.1 / 3.6 |

Sanity lines: `npc_fight_zombies_left` = 28 of 40 and `npc_fight_npcs_left` = 5 of 6
after 300 turns, so the melee did happen. HP and stamina are reset every turn, but one
NPC still died inside a turn; the scene copes with that. Over the first 60 turns the
median is only 3.2 ms, because the zombies are still walking in. That's why the scene
times at least 300 turns.

**Reading.** Neither scene reproduces a player-visible stall. Auto-pickup is solved in
the fork for practical purposes. A melee between armed followers and zombies costs about
7 ms per turn, with about 15% of turns over twice the median. The bad NPC reports
(#77406, #85342, #78989, #67505) are about **catch-up**, **sleep** and **jobs**, not
combat itself, so the next NPC scene should be `npc_catchup_load`.

## C. Suggested next scenes, cheapest first

1. `npc_catchup_load`: NPCs a few submaps away, unload, advance 5 days, walk back. Time
   the first 20 turns after they load (#77406).
2. `craft_ups_20k_turn`: a long craft beside the 20k stockpile, wearing a switched-on
   UPS headlamp. A second variant uses a heavy recipe that needs lifting help (#47264, #63586).
3. `efile_sidebar_turn`: a laptop with 5k e-files in the inventory. Time `tname()` and one
   sidebar draw per turn (#86566, #89211).
4. Mods variant of `quiet_town_turn` and `wait_8h_wall` with
   `--mods=magiclysm,mindovermatter,xedra_evolved` (#78723, #75705).
5. `aim_targets`: `calculate_ranged_chances` for 30 visible targets (#64765).
6. MRE shelves in the stockpile scene (#50932); the achievement tracker split out of
   `bench_load` (#46782).
7. Overmap at maximum zoom, RSS before and after N draws (#88328): needs `TILES=1`.
