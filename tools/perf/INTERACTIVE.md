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
| `CATA_NO_RECIPE_SORT_KEYS=1` | sort calls `result_name()` per comparison; context built per list |
| `CATA_NO_INCREMENTAL_RECIPE_FILTER=1` | every keypress runs `filter_recipes()` |
| `CATA_NO_LAZY_RECIPE_INDEX=1` | eager index, linear `contains()` |
| `CATA_NO_LAZY_AVAILABILITY=1` | display fields computed in the constructor |
| `CATA_NO_BUTCHER_STACK_INDEX=1` | butcher rows grouped by linear scan |
