# Interactive actions: per-keypress cost with 16k items

Branch `claude/perf-interactive`. The goal: every keypress in a menu should finish in about
16–30 ms with 16k items around. Results must not change: same rows, order, colours and text,
and the same RNG draws.

**How it was measured.** `RELEASE=1 TILES=0`, gcc 13, 4-vCPU VM. Times are best-of-3 per
keypress, taken from one modelled menu session.
- Crafting probe: `perf_crafting_menu_ops` with `CATA_PERF_MENU_N=16000`. It now prints
  `per keypress` and `open parts` lines.
- Other menus: `perf_interactive_menus` (new).
- **Before** is the same binary with every kill switch on (see the table at the end). It
  matches the old code. Its aggregate numbers agree with `BENCHMARK_RESULTS.md` "after":
  open 69 vs 75, tab 29 vs 28, 4-key filter 214 vs 217.
- This VM is noisy (±15%). The ranges below cover two alternating runs.

## Every recipe known: the "~8 s first open"

The parent session asked for this. It is not reproducible in the real menu path. The 8 s
figure came from `perf_names_crafting_search`'s "cold" line, which runs availability and
the sort over all 6432 recipes **without** a `temp_crafting_inventory::query_cache_scope`.
Without that scope, every inventory question walks every item. The real menu
(`select_crafter_and_crafting_recipe`) always holds one.

`perf_crafting_all_known_cold_list` lists every known recipe: all known, skills 10, 400
rods and 2x4s nearby, the same scene as that probe.

| | ms |
|---|---:|
| without a scope (what the probe measured) | 6330 |
| inside a scope (what the menu does) | 42 |

`perf_crafting_all_known` runs the menu itself with every recipe known. The scene:
- `CATA_PERF_KIT_SKILL=10` sets every skill to 10;
- a realistic kit nearby: the 80 tools recipes name most, plus one item for each
  required quality at its highest level asked (127 tool items in all), charged where
  integral;
- 750 component items: the 150 component types recipes use most, 5 each.

| action | ms | rows |
|---|---:|---:|
| first open after acting (WEAPON tab) | 4.9 | 396 |
| reopen, nothing changed | 4.3 | 396 |
| tab switch (first visit) | 0.5–24 (ARMOR 24, FOOD 11) | 87–976 |
| filter, first key `s` | 31 | 4570 |
| `a` | 1.6 | 208 |
| `c:s` | 12.5 | 4573 |
| info panels of the selected row, first call in the process | 15 (`recipe_result_info`; 3.4 after) | |

Of the remaining time, 72% is availability, almost all of it component amount checks
(`has_comps<item_comp>`) against the indexed inventory. What I considered:
- **Shared requirement memo:** rejected. The checks take a per-recipe component filter
  (a closure, not comparable), and they set display state as they go
  (`quality_requirement::available`). An exact memo would need changes to shared crafting
  code, and craft start uses the same code.
- **Early skip on cheap checks:** already there. `gate_recipe` checks skills,
  proficiencies and character requirements before any inventory query.
- **Per-turn type→count index:** already there. It is the query-cache type index inside
  the scope.
- **Availability only for drawn rows:** the sort needs craftability for every row. The
  display-only fields are already lazy (see below).

## After merging main (with perf-names), commit 6653726c

`claude/perf-names` (now in main) caches `recipe::result_name()`. After the first call
it no longer builds a temporary item, so it makes no draws. Its sort also looks up each
recipe's name once. That made this branch's sort keys and name-draw replay (item 1
under "What changed" below) redundant, so they were dropped in the merge.

What this branch still adds on top of main:
- **Incremental filter:** now makes the same `result_name()` calls as `filter_recipes()`;
  it only skips `lcmatch()`.
- **Lazy recipe-subset index:** including the fast `contains()` and the one-component
  `of_component()`.
- **Lazy availability display fields.**
- **Per-session sort context:** `CATA_NO_SORT_CONTEXT_CACHE`.
- **Butcher rows:** grouped with a hash map.

### Crafting menu, 16k items (ms per keypress, two alternating runs)

"main" is this binary with all of this branch's switches set:
`CATA_NO_INCREMENTAL_RECIPE_FILTER`, `CATA_NO_LAZY_RECIPE_INDEX`,
`CATA_NO_LAZY_AVAILABILITY`, `CATA_NO_SORT_CONTEXT_CACHE`.

| action | salt carried: main | salt carried: this branch | rods boxed: main | rods boxed: this branch |
|---|---:|---:|---:|---:|
| open (first after the player acted) | 60–70 | 29 | 45–46 | 16–17 |
| … recipe set alone | 30–39 | 3–3.5 | 30–50 | 3.4–4 |
| reopen with nothing changed | 52–56 | 20 | 44–68 | 14–16 |
| first open after adding an item | 60–66 | 27–28 | 44–69 | 14–16 |
| tab FOOD→ARMOR | 16–19 | 12 | 13–16 | 11 |
| filter: first key `s` | 37–43 | 23–24 | 34–44 | 20–22 |
| `a` | 15–17 | 11 | 10–18 | 8–9 |
| `l`, `t`, backspace, clear | 4–7 | 2–3 | 1–4 | 0.5–1 |
| `c:s` | 30–31 | 13–14 | 24–32 | 11–12 |
| `c:sa` | 13–14 | 7 | 7–11 | 5 |

All of these are now under 30 ms.

About the reopen rows:
- A reopen in the same turn reuses the crafting inventory.
- The recipe set is rebuilt in these rows because test mode skips its per-turn cache; the
  game would reuse it too (about 3 ms less).
- Most of the rest is availability for the first tab.

Availability is not kept across menu opens. That would need a key proven to change
whenever anything availability reads changes, and toggling a favourite takes no game
time, so no turn-based key covers it.

Equivalence and test runs:
- `crafting_menu_session_test` clears the name caches before each run, so both runs start
  alike.
- `[crafting]`, `[recipe]`, `[inventory]` and `[item]` pass.
- Every changed `.cpp` passes `clang++-18 -fsyntax-only -Werror -Wall -Wextra`.

The sections below describe the branch before the merge, measured against the old code.

## Crafting menu, 16k seasoning salt carried (ms per keypress)

| keypress | before | after |
|---|---:|---:|
| open (inventory + recipe set + FOOD tab) | 69–76 | 31–35 |
| … of which recipe set (`get_group_available_recipes`) | 30–34 | 3.5–5 |
| tab FOOD→ARMOR | 25–29 | 13–14 |
| tab back to FOOD | 13–14 | 4.4 |
| filter: first key `s` | 112–136 | 40–43 |
| `a` (`sa`) | 22–29 | 14 |
| `l`, `t` | 13–16 | 3–4 |
| backspace (`sal`) | 14–15 | 2–3 |
| clear filter | 12 | 3–4 |
| `c:` | 10–12 | 2.6 |
| `c:s` (component search) | 86–102 | 27–29 |
| `c:sa` | 25–27 | 18 |
| 4-key filter "salt", total | 173–214 | 69–75 |

Salt nearby and rods in boxes look the same. Open drops to 19–25 ms for those. Key `s`
stays at 38–47 ms in every layout.

Issue probes (`perf_issue_87034_salt`, `perf_issue_89633_boxes`, baseline binary vs this
branch, 16k items). These rebuild the inventory and recipe set on every switch:
- crafting tab switch: 62–71 → 21–28 ms.
- `item::info()` of one carried item: 62 → 30 ms.

## What changed (all exact; each has a kill switch)

1. **Sort keys** (`recipe_sort_keys`, `CATA_NO_RECIPE_SORT_KEYS`).
   - The list sort called `result_name()` twice per comparison. Names are now computed
     once per recipe per session, with both RNG engines saved and restored around the call.
   - Each comparison replays the draws those two calls would have made.
   - Only item-seed draws are replayed; their number is fixed by the item types built.
   - World-engine draws can depend on each other: the variant picked decides which
     snippet category is drawn next. So the ~2% of recipes whose name draws from the world
     engine still get the real call.
   - `rng_draw_log` (in `rng_snapshot.h`) records rng()/rng_bits()/rng_item_seed() calls,
     and checks that every world-engine access was one of them.
   - The sort's `book_bonuses_nearby()` is now computed only when a craft-time tie needs it,
     and kept per crafter for the session.
2. **Incremental name filter** (`recipe_filter_memo`, `CATA_NO_INCREMENTAL_RECIPE_FILTER`).
   - A query that extends an earlier one is matched only against that one's result.
   - A query seen before, such as after backspace, is answered from memory.
   - Only plain name queries qualify: one term, no `x:` prefix, no `-`, ASCII, pinyin off.
     The match is a lowercase substring test, so a longer query can only shrink the result.
   - The name search's `result_name()` draws and its 250 ms input poll are kept. Prefix
     searches (`c:`, `s:`, `q:` …) and comma lists still go through `filter_recipes()`.
3. **Recipe subset** (`CATA_NO_LAZY_RECIPE_INDEX`).
   - `contains()` was a linear scan comparing ids. It runs once per child of every nested
     recipe listed and inside `get_available_nested()`. It is now a set lookup, plus an id
     set built when needed.
   - The category and component indexes are built on first use, separately, and copies
     share them. Most subsets are filter results that are only iterated.
   - `of_component()` answers one component without indexing them all. That is what
     `item::info()` asks.
   - These changes are what took the recipe set from 30–34 to 3.5–5 ms.
4. **Lazy display fields of availability** (`CATA_NO_LAZY_AVAILABILITY`).
   - `would_use_rotten`, `would_use_favorite` and `apparently_craftable` are now worked out
     on first use, with the RNG engines left as they were.
   - Their checks drew only through `get_component_filter()`'s temporary items. The
     constructor replays those draws.
   - Craftability itself is still computed for every listed recipe, because the sort needs
     it.
5. **Butcher menu rows** (`CATA_NO_BUTCHER_STACK_INDEX`).
   - Rows were grouped by comparing each name with every earlier row, which is quadratic.
     They are now grouped with a hash map.

**Equivalence tests:**
- `tests/crafting_menu_session_test.cpp` (`[crafting][recipe]`) runs whole menu sessions
  with the caches off and on, from the same seeds, and compares every view:
  - rows, order, indent, availability fields, colours, decorated names and hidden count;
  - both RNG engines after every keypress.
  - The sessions cover all tabs, favourite/recent/hidden, unread-first, filters with
    backspace, prefixes and commas, books gained and lost, and items used up between
    sessions.
- Plus result_name draw replay for every recipe, and the lazy index against the eager one
  over include/remove/copy/clear/intersection/difference.
- `tests/butcher_stack_display_test.cpp` (`[item]`) covers the butcher rows.
- `[crafting]`, `[recipe]`, `[inventory]` and `[item]` all pass.

## Item 1: reusing the recipe set across turns

The recipe set depends on:
- each group member's learned recipes, and their skill levels (autolearn);
- book recipes, which need the book type identified and depend on knowledge levels;
- recipes saved on items (item vars);
- e-readers: battery charge, broken-on-active state, and the e-books inside;
- the crafting group (followers in range);
- the crafting inventory: position, radius, turn, moves, reservations.

It is already cached for the current turn (`cached_recipe_turn`). It now builds in 3.5–5 ms
at 16k, so a cross-turn cache would save little and would need all of those inputs as
keys. Not done.

## Item 2: availability between keystrokes

Availability was already cached per session (`guy_availability_cache`). Nothing in the menu
invalidates it except switching crafter, which uses a separate cache per crafter. Reusing
it across sessions is unsafe:
- a favourite toggled in the inventory takes no game time but changes `would_use_favorite`;
- the inventory cache is keyed on turn and moves only.

So it was not done.

## Other menus, 16k items on the avatar's tile (`perf_interactive_menus`, ms)

| action | identical salt | 10 kinds | 16k distinct |
|---|---:|---:|---:|
| butcher menu open (B), before | 1.1 | 23 | 164 |
| butcher menu open (B), after | 1.1 | 23 | 48 |
| … rows only, before → after | 14 → 14 | 16 → 16 | 144 → 23 |
| disassemble menu: `can_disassemble` of every item | 1.1 | 13 | 22 |
| look around, cursor on the pile (tname + group) | 14 | 16 | 20 |
| construction menu, filter cycle (`player_can_build` ×all) | 0.1 | 4.4 | 0.1 |

## Still over ~30 ms per keypress

| action, 16k items | ms | where it goes |
|---|---:|---|
| crafting, first filter key (`s`) | 38–47 | ~50%: availability of the ~3000 newly listed recipes (requirement checks, needed for the sort's craftable-first key). ~25%: first-time `result_name()` (perf-names). The rest: sort and filter. |
| crafting, `c:s` | 25–31 | component search plus availability of newly listed recipes |
| crafting, open | 19–35 | FOOD tab availability. Inventory 0.1–9, recipe set 4. |
| butcher menu, 16k distinct | 48 | `can_disassemble` ×16k (22), `tname` ×16k (23, perf-names) |
| inventory menu build, 16k distinct carried (#87034) | 56 | `add_character_items` (not changed here) |
| `item::info()`, first in a turn | 30 | crafting inventory and recipe set build (cached for the rest of the turn, then ~6) |
| AIM / examine / pickup menu, 16k distinct | 60–90 | from `BENCHMARK_RESULTS.md`, code not touched here; mostly naming and stacking (perf-names) |
| V list, 16k distinct on 9 tiles | 77 | as above |

Not measured, because they don't scale with item count: wield/wear menus. Their presets
filter on armor or wieldability and add nothing per item beyond the inventory selector
build.

## Kill switches

| env var | off means |
|---|---|
| `CATA_NO_RECIPE_SORT_KEYS=1` | (removed in the merge with main; see above) |
| `CATA_NO_SORT_CONTEXT_CACHE=1` | the sort's book bonuses are rebuilt for every list |
| `CATA_NO_INCREMENTAL_RECIPE_FILTER=1` | every keypress runs `filter_recipes()` |
| `CATA_NO_LAZY_RECIPE_INDEX=1` | eager index, linear `contains()` |
| `CATA_NO_LAZY_AVAILABILITY=1` | display fields computed in the constructor |
| `CATA_NO_BUTCHER_STACK_INDEX=1` | butcher rows grouped by linear scan |
| `CATA_NO_KEEP_RECIPE_IDS=1` | `recipe_subset::include()` drops the id set `contains()` uses |
| `CATA_NO_CRAFT_ESTIMATE_CACHE=1` | the info panel asks the character for the time estimate and success chance on every frame |
| `CATA_NO_SAVED_RECIPES_FASTPATH=1` | `item::get_saved_recipes()` parses the `EIPC_RECIPES` variable even when the item has none |

## Random NPC spawn: recipe ids kept across include()

The hourly random-NPC spawn (`game::perhaps_add_random_npc` → `npc::randomize`) learns
recipes one at a time and asks `knows_recipe()` about every recipe. `include()` used to
drop the id set that `contains()` uses, so each question after a learn rebuilt it. Now
`include()` adds the new id. When a copy shares the set, it copies the set first.
`remove()` still drops it. Kill switch: `CATA_NO_KEEP_RECIPE_IDS=1`.

`perf_npc_randomize` makes `npc::randomize()` calls, alternating blocks of 10 between the
two variants (which one goes first alternates too), same seeds:

| `npc::randomize()` | p50 | p95 | max |
|---|---:|---:|---:|
| ids dropped (before), 5 blocks | 40.5 | 148 | 185 |
| ids kept, 5 blocks | 11.7 | 37.3 | 38.2 |
| ids dropped (before), 10 blocks | 35.1 | 87.6 | 185 |
| ids kept, 10 blocks | 11.4 | 36.0 | 38.0 |

Equivalence: `recipe_subset_ids_kept_across_include` includes recipes one at a time.
In between, it asks `contains()` with copies of recipe objects (same id, other address,
so only the id set can answer them). It compares the answers with a scan of every recipe,
for the growing subset and for an older copy that shares its set, with `remove()` mixed
in. `recipe_subset_lazy_index_answers_as_eager` still passes.

## Batch C: `bench_menus` crafting scenes (main 285303dd, Linux)

The scenes are `craft_menu_open`, `craft_menu_tab` and `craft_menu_filter_key`: 16k salt
on the 3×3 around the avatar, every recipe known, skills 10.

**Profile at main.**
- **Filter key:** the largest share (34%) was the info panel's time estimate for the
  selected recipe, `Character::expected_time_to_craft()`. Through
  `crafting_cost_context::for_recipe()` → `compute_tool_speeds()` →
  `inventory::has_quality()`, it walks every item for tool speeds.
  - The real menu asks for it on every frame. It redraws about every 10 ms
    (`ctxt.set_timeout( 10 )`), so this ran even while the player only looks.
- **Open:**
  - availability of the FOOD tab: 52%, of which the per-session type index is 20%;
  - the recipe set: 32% (crafting inventory build 9%, books scan 10%, e-books scan 5%);
  - the sort's book bonuses: 5%.

**Changes, all exact:**
- **Estimate cache** (`CATA_NO_CRAFT_ESTIMATE_CACHE`):
  - `crafting_session_caches` keeps `expected_time_to_craft()` (per crafter, recipe and
    batch size) and `recipe_success_chance()` (per crafter and recipe).
  - Nothing they read changes while the menu is open: no game time passes, and the
    crafting inventory is fixed for the session.
  - The GUI's info panel uses them.
  - The session equivalence test now draws two info-panel frames per view, through the
    cache and directly, and compares the values and both RNG engines. They match: the
    calls draw nothing.
- **Saved-recipes fast path** (`CATA_NO_SAVED_RECIPES_FASTPATH`): `item::get_saved_recipes()`
  returns at once when an item has no `EIPC_RECIPES` variable, which is what the parse of
  `""` gave. Every item in reach is asked this whenever the recipe set is built.
- **The benchmark's menu model** now holds the `crafting_session_caches` the real menu
  holds:
  - the filter memo;
  - the sort context;
  - the estimates.

  With the three switches set (`CATA_NO_CRAFT_ESTIMATE_CACHE`,
  `CATA_NO_INCREMENTAL_RECIPE_FILTER`, `CATA_NO_SORT_CONTEXT_CACHE`) it runs exactly the
  old model.

**Numbers** (ms, the bench's per-run median; p50/p95 over 5 alternating runs, old model vs
new):

| scene | old p50 | old p95 | new p50 | new p95 |
|---|---:|---:|---:|---:|
| craft_menu_filter_key | 8.93 | 11.35 | 1.63 | 2.09 |
| craft_menu_tab | 2.64 | 3.02 | 1.16 | 1.53 |
| craft_menu_open | 26.9 | 38.1 | 27.2 | 35.3 |

Only `CATA_NO_CRAFT_ESTIMATE_CACHE=1` off vs on (3 runs each):
- filter key: 6.2–7.8 vs 1.5–2.6 ms;
- tab switch: 1.7–2.0 vs 1.2–1.6 ms.

The saved-recipes fast path, open, 5 alternating runs: p50 27.4 → 23.6 ms (noisy; about
1–3 ms).

**Not done:**
- **Availability (52% of open):** it needs every requirement check.
- **Type index (20% of open):** built once per menu session.
- **Merging the book and e-book scans (~2 ms):** two visits of every item. A refactor of
  `Character::get_available_recipes` for a small gain.
- **Book bonuses:** `book_bonuses_nearby()` walks the map. It is reachable-item based,
  not crafting-inventory based, so swapping it is not obviously exact.
