# Names: item names, recipe names and name filters

Branch `claude/perf-names`. The goal was faster name generation in menus and turns,
with every string the player sees unchanged.

Kill switch: `CATA_NO_NAME_FASTPATH=1` runs the original code paths. The "original"
columns below come from the same binary with the switch on. Equivalence tests:
`tests/names_equivalence_test.cpp`, tag `[names]`.

## Probes

`tests/perf_names_test.cpp` (hidden, run with `./tests/cata_test "perf_names_*"`):

- **`perf_names_tname`**: `tname`, `display_name`, the sort key and the filter key on a
  mixed corpus of 4000 items: containers with contents, food at 3 rot levels, armour
  at 4 damage levels, a filthy fitted pair of jeans, a noted shirt, a gun with
  suppressor, sight and loaded magazine, loose magazines and ammo, battery cells,
  labelled rods, and corpses (named and unnamed). It also prints each segment's cost.
- **`perf_names_item_filter`**: item filter strings compiled once and applied to the
  4000 items (`rod`, `c:food`, `-rod`, `rod,-steel`, `m:`, `q:`, `b:`).
- **`perf_names_crafting_search`**: all 6431 recipes known, skill 10, 400 items nearby.
  It types each query one character at a time: `filter_recipes` plus
  `build_recipe_list`, with the availability cache warm, as in an open menu. It also
  times the full sort and drawing 40 rows.

`CATA_PERF_NAMES_N` sets the corpus size and `CATA_PERF_NAMES_CRAFT_ITEMS` the number of
nearby items. Times are the fastest of several passes, in ms.

The existing `perf_aim_scaling` probe (`CATA_PERF_AIM_NS=4000,16000`) covers AIM,
examine, the V list and pickup.

Machine: 4-core cloud VM, `RELEASE=1 LOCALIZE=0`. It is noisy: repeated runs of an
unchanged probe vary by ±15–20%. Each figure below is the fastest of 3 interleaved runs
per mode. Changes under 20% are not distinguishable from noise.

## Where the time went (before)

Share of each probe's samples by category, from `perf record -e cpu-clock -g`. A stack
counts toward every category it touches. Frames inlined by the compiler are
invisible, so these shares are lower bounds.

| Menu / probe | names (`tname`, `result_name`, `nname`, tool names) | of which contents colour | translation | filter compile | substring match (`lcmatch`) | string building |
|---|---:|---:|---:|---:|---:|---:|
| Item filter strings | 47% | 15% | 0.2% | 3% | 28% | 6% |
| Crafting search, per keystroke | 54% | – | 0.9% | – | 8% | 2% |
| AIM (all AIM probes, N=16000) | 40% | – | 0% | 0% | ≥0% (inlined) | 7% |
| V list (N=16000) | 45% | – | 0.4% | – | 0% | 6% |
| Pickup menu (N=16000) | 28% | – | 0% | – | – | 9% |
| Examine container (N=16000) | 23% | – | 0% | – | – | 3% |

- **Translation** is close to zero because this build has `LOCALIZE=0`.
  `translation::translated()` already keeps one translated string per object and
  language. With a language loaded, a name asked for alternately in singular and plural
  form is retranslated each time. This build cannot measure that cost, so I added no
  cache for it.
- **Regex**: `std::regex` is used only when test data loads (plural checks) and in
  debug backtraces. Neither is a hot path. `wildcard_match` runs only for auto-pickup
  rules, which already keep a cache keyed by name.
- **Filter compilation** was small per filter, but exclusions (`-rod`) and `b:` filters
  were compiled again **for every item** tested.
- Inside `tname`, the expensive part on mixed piles was the **CONTENTS** segment. It
  colours the contained item with `color_in_inventory()`, which for food runs
  `Character::will_eat()` and a full nutrient computation. That was 35% of `tname` on
  the corpus.
- In the crafting search, every keystroke built a **temporary item for every tool name**
  (`t:` search) and for **every `result_name()`** call. The sort called `result_name()`
  twice per comparison, plus two `std::map` lookups. On top of that came a copy of the
  whole known-recipe subset, and `recipe_subset::contains()` scanned all 6431 recipes for
  each nested category's children.

## What changed

All of these are exact. Each one has a test that builds the same strings or answers
both ways.

| Change | Where | Test |
|---|---|---|
| `lcmatch()` on pure-ASCII text and query: case-insensitive byte search, no UTF-32 conversion. Lowercasing maps only A–Z on ASCII, no ASCII character has an accent, and pinyin leaves non-CJK characters alone, so the answer is the same. | `cata_utility.cpp` | `lcmatch_ascii_fastpath_same_answers`: all item names × 37 queries (accents, Cyrillic, CJK, broken UTF-8, NUL), plus 20k random ASCII pairs |
| Exclusion (`-x`) and `b:` item filters compiled once, not once (or twice) per item | `item_search.h/.cpp` | `item_filter_compiled_once_same_answers`: 27 filter strings |
| `recipe::result_name()` remembered per recipe. The entry keeps its inputs (result, variant, name, language) and is used only if they match. Cleared in `recipe_dictionary::reset()`. | `recipe.cpp` | `recipe_result_name_memo_same_names`: every recipe, blueprint and uncraft, decorated and plain, after time moves on |
| Static `item::tname( itype_id, qty, segments )` remembered for segments within `base_item_name` (tool names in requirements and the `t:` search). Cleared on language change and in `Item_factory::clear()`. | `item.cpp` | `type_tname_memo_same_names`: every item type × 3 quantities × 3 segment sets, after time moves on |
| Crafting list sort: name, availability and read state looked up once per recipe instead of per comparison. The comparison code is shared, not duplicated. | `crafting_gui_helpers.cpp` | `crafting_list_sort_same_order`: 20 queries × unread-first on/off; ids, indents, names and craftability in order |
| `filter_recipes()` starts from the available subset instead of copying it. `build_recipe_list()` answers `contains()` from a set of idents. | `crafting_gui_helpers.cpp` | same test |
| `tname` segments: CONTENTS returns nothing at once when no container pocket holds anything. BURN returns nothing when `burnt <= 0`. DURABILITY reads the `ITEM_HEALTH` option only when it can change the answer. | `item_tname.cpp` | `tname_segment_fastpaths_same_names`: every item type (fresh, damaged, degraded, burnt, filled) under all 3 `ITEM_HEALTH` values |
| Name filters and the inventory menus' sort-name cache strip colour tags from `tname()`. Under `tname_colors_stripped`, the contents part gets a fixed colour tag instead of calling `color_in_inventory()`. `remove_color_tags(colorize(t, A)) == remove_color_tags(colorize(t, B))`, because colour names contain no `<` or `>`. | `item_search.cpp`, `inventory_ui.cpp`, `item_tname.cpp` | same test (stripped names), `item_filter_compiled_once_same_answers`, `item_menus_same_with_and_without_name_fastpaths` |
| `auto_pickup::player_settings::has_rule()` (asked for every AIM row) skips building `tname(1)` when the character has no rules | `auto_pickup.cpp` | `autopickup_has_rule_same_answers`: 0, 1 and 2 rules |

`item_menus_same_with_and_without_name_fastpaths` builds the pickup menu, the nearby
inventory menu, the AIM pane (sorted by name, filtered) and the V list both ways, with
6 filters, and compares every row.

## Results

### Crafting menu search (per query, all keystrokes summed)

| Probe | original | now | speed-up |
|---|---:|---:|---:|
| type "rod" one char at a time | 122 ms | 15.5 ms | 7.9× |
| type "steel" | 238 ms | 25.8 ms | 9.2× |
| type "-rod" | 267 ms | 35.2 ms | 7.6× |
| type "c:plank" | 249 ms | 48.7 ms | 5.1× |
| type "t:hammer" | 361 ms | 47.0 ms | 7.7× |
| type "q:cut" | 21.6 ms | 5.0 ms | 4.4× |
| sort every known recipe (availability cached) | 91.8 ms | 7.8 ms | 11.8× |
| `result_name()` of every known recipe | 3.4 ms | 0.28 ms | 12× |
| draw 40 rows (`result_name(true)`) | 0.014 ms | 0.001 ms | ~14× |

A single keystroke on 6431 known recipes went from ~40–70 ms to ~5–10 ms.

### Item names and filters (4000 mixed items)

| Probe | original | now | speed-up |
|---|---:|---:|---:|
| `tname()` | 8.28 ms | 6.23 ms | 1.33× |
| `display_name()` | 9.77 ms | 7.48 ms | 1.31× |
| `tname(1, false)` (sort key) | 7.41 ms | 5.67 ms | 1.31× |
| filter `"rod"` | 8.18 ms | 4.57 ms | 1.8× |
| filter `"-rod"` | 8.40 ms | 4.56 ms | 1.8× |
| filter `"rod,-steel"` | 16.4 ms | 8.68 ms | 1.9× |
| filter `"b:rod;steel"` | 10.8 ms | 4.66 ms | 2.3× |
| filter `"c:food"` | 0.46 ms | 0.07 ms | 6× |
| filter `"m:steel"` | 1.02 ms | 0.12 ms | 8.5× |
| filter `"-c:food,-m:cotton"` | 1.92 ms | 0.19 ms | 10× |

The `tname()` gain on this corpus comes from the CONTENTS early-out and is close to the
noise level. Run on its own, it was not measurable. The filter gains are well above
noise.

### AIM, V list, pickup, examine (fastest of 3 interleaved runs)

Gains show where rows have distinct names. Lists of identical items are dominated by
stacking, and there the effect is within noise.

| Probe | N | original | now | speed-up |
|---|---:|---:|---:|---:|
| AIM open tile, distinct (labelled) rods | 4000 | 12.1 ms | 6.6 ms | 1.8× |
| | 16000 | 40.6 ms | 28.4 ms | 1.4× |
| AIM filter "rod", distinct rods | 4000 | 16.1 ms | 8.9 ms | 1.8× |
| | 16000 | 54.3 ms | 38.1 ms | 1.4× |
| AIM move 1 item + refresh, distinct rods | 16000 | 51.4 ms | 28.6 ms | 1.8× |
| AIM re-sort by name, distinct rods | 4000 | 15.5 ms | 9.3 ms | 1.7× |
| AIM open container, distinct rods | 16000 | 53.8 ms | 28.2 ms | 1.9× |
| AIM open vehicle cargo, distinct rods | 4000 | 12.2 ms | 6.4 ms | 1.9× |
| AIM open/sort/filter, 10 kinds | 16000 | 14–16 ms | 11–12 ms | 1.2–1.4× |
| AIM, identical rods or 2 variants (all probes) | 4000–16000 | | | within noise |
| examine container, V list, pickup menu (no filter) | 4000–16000 | | | unchanged (4 extra interleaved runs: medians within ±5%) |

Most of the AIM gain is the auto-pickup early-out: a third `tname` per row is gone.

## What remains, and why

- **Coloured display names** (`tname` / `display_name`) for each row in AIM, the V list
  and the inventory menus are 20–45% of those menus. The text depends on item state
  (damage, rot, temperature, contents, faults, the player's knowledge and size), so it
  is rebuilt each time. A per-item name cache would need invalidation on every item
  mutation. I skipped it because those hooks can't be proven complete.
- **Contents colour** in displayed (not stripped) names still calls
  `color_in_inventory()` → `Character::will_eat()` for food in containers. It depends on
  the player's state, so it isn't cached.
- **Crafting search, per keystroke** (now ~5–10 ms): mostly building `recipe_subset`
  objects (`std::set` / `std::map` inserts and the component index) in `reduce()`. The
  rest is the `t:` / `c:` matching over requirement lists. Making this cheaper means
  changing `recipe_subset`, which this branch does not do.
- **Crafting menu, everything known**: the "~8 s" once reported here came from
  `perf_names_crafting_search` running without the `query_cache_scope` the menu
  always holds. With the scope, listing all 6432 recipes with 400 items nearby takes
  ~60 ms, and a first open lists one tab in ~5 ms (see `INTERACTIVE.md`). What remains
  is `availability` (can I craft this?), not names.
- **V list**: about a third of `item_tab_data::init` is `Character::sees()` for every
  tile in range. It is not related to names.
- **Translation** with a language loaded is not measured here (`LOCALIZE=0`). Caches
  added on this branch are keyed by language version, so a language change rebuilds
  them.

## Notes and risks

- **RNG**: making a temporary item for a recipe name used to draw from the world RNG
  (variant pick, nanofab template, trait groups). Remembering names removes those draws
  after the first call for each recipe. As with the other fixes in `DETERMINISM.md`,
  this changes which numbers a seed produces after the crafting menu is used. Old
  `--record` files that open the crafting menu won't replay identically. The game rules
  are not changed.
- **Remembered names** rely on this: a freshly made item's base name depends only on its
  type definitions and the language. The tests check this for every type and recipe,
  including after the clock moves. Both caches are cleared when data reloads.
  Runtime-added item types are added once and never changed.
- **`tname_colors_stripped`** must only wrap callers that strip colour tags from the
  whole result. It is used in exactly two places.
- The caches lock a mutex, and the colour scope is thread-local.
