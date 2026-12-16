# Why performance got worse: upstream timeline, May–Dec 2026

This document frames the performance work in this fork. It was assembled on
2026-12-16 from the upstream CleverRaven/Cataclysm-DDA git history (merged PRs)
and from the public issue and PR pages (open, closed and rejected). The fork's
`master` is upstream as of 2026-12-15, so **every fix listed under "merged" is
already in this fork.**

## The short version

1. **May–June 2026: the "de-charge" series** turned many resources that used to
   be *one item with N charges* into *N separate items*:
   #87000, #87006, #87008, #87180, #87323, #87332 (2026-05-14 → 06-01), then
   fixups #87190, #88294, #89392. Solid comestibles were already not counted by
   charges (documented in #87666); `itype::count_by_charges()` is now
   `stackable_ || ammo || (comestible && phase != SOLID)`.
   Examples of what one spawn entry now creates (from the diffs):

   | item | old charges → now discrete items |
   |---|---|
   | lead | 10,080–14,280 |
   | corpse_ash | 1,905–3,969 |
   | welding rods / wire (steel, alloy) | 1,000–1,600 each |
   | brazing rods | 400–1,500 |
   | sand, soil, gravel, cement, borax | up to 500 |
   | wooden beads | 200–500 |
   | cable | 5–300 (316 spawn entries changed) |
   | scrap, nuts & bolts, graphite, … | dozens to hundreds |

   Each is now a full `item` object: own pockets, vars, flags, uid, and its own
   node in every traversal. Nothing else had to change for every
   "look at the items nearby / carried" loop to get 100–10,000× more input.

2. **Code paths that walk items were never made to scale with item count**, so
   every one surfaced as a separate complaint. They were fixed one at a time,
   mostly in UI menus.

3. **Sept–Oct 2026: the `visitable` → `item_location` refactor** (#88775,
   #88884, #88998) changed item traversal so that every visited item gets a
   heap-allocated `item_location` (`new impl::item_in_container(...)` in
   `item_pocket::visit_contents`, `new impl::item_on_map(...)` per map item).
   That adds a constant-factor cost to *every* traversal, at the same moment
   traversal counts exploded.

4. **Aug 2026: craft reservations / requirement actors** (#88292) made crafting
   availability checks much heavier near large item counts (crafting GUI
   ≈1 s → 9–130 s in #88351), partially fixed by #88781, #89722 and #89753.

5. **What's still open or unfixed** is mostly *per-turn simulation* rather than
   menus: loot sorting, unattended/passive crafts during waiting, NPCs
   scanning surroundings, and pickup/drop of discrete items.

## Earlier groundwork and item-speed fixes already in the fork

- **#60885** (2023-07-31) removed charges from solid comestibles, which is the
  origin of today's `count_by_charges()` rule.
- In **#87000** reviewers warned about performance and the 4096-items-per-tile
  limit. The answer was that performance would be fixed separately, which led
  to #87034 and #87161.
- **#86899** (2026-05-07) added the item wakeup scheduler (`item_wakeup_manager`,
  `find_item_by_uid`), later used by unattended crafting (#88292, #88559, #88656).
- **#89274** (2026-11-06) added the `cata_timer` per-turn metrics report
  (`src/perf.h`) that this fork's profiling hooks build on.
- O(N²) fixes already merged: #87582 (restack on insert; save load 2m50s → 16s),
  #87019 (bulk inventory load), #88527 (`form_from_map`), #88550 (seasoning
  search O(M×N) → O(M+N)), #86708 (`stacks_with` flag bitmask), #87061
  (`item::weight`, `item_vars`).
- **#88775's cost was never addressed.** Per #88900 it made camp, vehicle and
  item-info traversal about **2.5× slower** on a 130k-item save. After #89722
  the crafting menu still makes about **17k `item_location` allocations per
  second while idle**.

## Timeline of reports and fixes

| date | # | what | status |
|---|---|---|---|
| 05-15 | #87034 | "Performance testing related to charges issues": 200k discrete items, ~16 s inventory open. Named: O(n²) parent-pocket lookup in item-menu collapse check; `availability::availability` → `check_can_craft_nested` uncached per recipe; `item::info` hits the same | **OPEN** (S2 confirmed) |
| 06-14 | #87640 | Butchering a turkey yields thousands of feather items; slow to move | volume fixed by #87670; **pickup/drop still slow** per comments |
| 08-16 | #88351 | Crafting menu regression, 4096 sand on a tile; ≈1 s → 9 s (profile), up to 2 min 10 s; `provider_quality_level`; blamed on #88292 | fixed #88781 (09-22) |
| 09-04 | #88525 | "Performance degradation across the board when there are a lot of items around" (dialogs, crafting, eating) | fixed #88527 |
| 09-20 | #88749 | Complete hang auto-sorting loot zones | fixed #88767 |
| 09-29 | #88850 | 5–15 min per turn: `evaluate_best_weapon` over NPCs' discrete pills and welding rods | fixed #88861 |
| 10-04 | #88904 | Construction menu ≈4.5 s near many items | fixed #88995 |
| 10-08 | #88970/#88971 | Repair kit / welder menu freezes for minutes | fixed #88995 |
| 10-12 | #89027 | NPCs crafting near a van with cement bags and 2,000 rebar: 7–8 s per turn | **closed as stale, not fixed** |
| 10-26 | #89306 | Loot sorting stalls several seconds to ~30 s | **OPEN** (S2 confirmed) |
| 10-29 | #89347 | Unfinished broth near a loot pile: stutter every few steps | **OPEN** |
| 11-17 | #88718 | Long game freeze when waiting | **closed as stale** |
| 11-23 | #89725 | Unattended crafting: passing time runs ~1 frame / 30 s | **OPEN** |
| 11-26 | #89765 | Multi-second stall every ~26 steps; perf: `item::is_null` 32%, `collapse_merge_classes` 26%, `item::made_of(phase)` 21% (unattended crafting) | fixed #89777 (12-11) |

Merged perf work in the same window that is already in this fork: #88781
(crafting menu queries), #88861 (NPC weapons), #88900 (camp/vehicle/iteminfo
queries), #88880 (idle render), #88942 / #88925 (vision and light caches),
#88995, #89655 (sleep 25% faster), #89722, #89753, #89773 (engine sfx), #89777.

## Rejected PRs worth reading for the diagnosis

Upstream's CONTRIBUTING.md forbids any LLM-sourced contribution, including
code, analysis and PR text, and maintainers close such PRs on sight. Several
closed PRs nevertheless contain useful measurements:

- **#88296** "fix performance on littered base" (closed 08-12, LLM policy;
  the same fixes were redone by a human and merged as **#88315**, 08-17, so
  they are in this fork). With
  24k items in 12 piles: auto-pickup rule matching ≈33.6 ms per step; per-turn
  `outfit::warmth` / `wind_resistance` / `Character::update_bodytemp` hot
  (update_bodytemp 20% of samples); active-item-cache duplicate references
  after index invalidation (a correctness bug).
- **#88886** "Reduce per-tick work of passive craft reservations" (closed 10-02).
  A profile with about 25k providers: `map::build_map_cache` 37.9%,
  `item_wakeup_manager::process` 12.9%, `monster::plan` 10.1%;
  `collapse_merge_classes` O(n²). The fix itself was wrong (it skipped
  validation).
- **#88455** (closed 08-29): `has_provider_quality` non-virtual, so
  `inventory`'s cache is bypassed; `result_name()` builds a temp item per sort
  comparison.
- **#88456** (closed 08-29): `zone_manager::get_point_set` / `get_vzone_set`
  return sets by value, copied on every loot-sort lookup.
- **#88764** (closed 09-21): the crafting GUI went ≈1.8 s → ≈14 s between
  2026-07-20 and 2026-09-20.

**Implication for this fork:** changes made here with Claude's help are fine
for personal use but cannot be offered upstream as PRs under that policy.

## Pulping specifically

- #79483 (2025-02) made pulping a `pulp_activity_actor`, one punch per turn.
  #79804 added a minimum time of 30 s × volume / 62.5 L. #80535 tuned splatter
  density; every splatter adds fields that `process_fields` then works on.
- In-game time: about 5 min per zombie (≈300 turns), 15 min for 10 zombies
  (#81176).
- **No upstream issue reports pulping's real-time cost.** Each of those turns is
  a full `game::do_turn`.
- #89655 / #89798 added `"render_blocked": true` for activities: it skips
  drawing without changing the simulation. It's used for sleep and two mod
  activities, not pulping, crafting, waiting or reading. Remaining per-turn hot
  spots with rendering off: `Character::update_body` ≈15%, EOCs ≈10%,
  `press_x()` ≈2.5%.

## Item-location / caching hot spots seen in this tree (to be confirmed by profiling)

- `find_item_by_uid` (`src/item_location.cpp`): walks every item on the hinted
  tile (O(items on tile, nested)). On a miss it scans the avatar, all NPCs,
  every vehicle part's cargo, then **every tile with items on the z-level**.
  It's used by `item_wakeup_manager::process` for unattended crafts, which fits
  #89347 / #89725 / #89027.
- `retrieve_by_uid` / `visit_items`: one heap-allocated `item_location` per
  visited item since #88775.
- Per-turn `Character::update_bodytemp` / `outfit::warmth` (per #88296).
- Pickup/drop and stacking of thousands of discrete items on one tile (#87640).
