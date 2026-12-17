# Upstream sync log

`claude/upstream-sync` is a standing tracking branch. It merges (never rebases)
CleverRaven/Cataclysm-DDA `master` and then main (`claude/kind-maxwell-wrs7lx`)
into itself. It is **not** merged into main. Each sync appends a dated entry below.

Test-run hygiene: `ranged_balance_test` rewrites `data/json/hit_range.json`
(restore it with `git checkout -- data/json/hit_range.json`), and
`test_user_dir/achievements` and `test_user_dir/memorial` persist between runs.
Leftover achievements make `achievements_tracker` fail with "Previously completed
by Alpha Avatar", so delete both directories before each full run.

## 2026-12-17: first sync

- Upstream: `d97ed1c0` (Merge PR #90002, fix-lockpick-iexamine). There are 42
  new upstream commits since the merge base `6d6f18f3`, touching 49 files in
  src/ and tests/.
- Main: `46da895e` (Merge perf-travel). The first merge was against `efdc5b25`.
  Main then gained perf-interactive, perf-vehicles and perf-travel, so I merged
  it again.
- Merge commits: `ebd3f1c4` (upstream) and `177a8d19` (main).

### Notable upstream changes
- Liquid handling rewrite (`liquid_wrapper`). `liquid_handler::handle_liquid`
  now takes a wrapper around an `item_location`. `handle_all_or_npc_liquid` and
  `npc_handle_liquid` (item_pocket.cpp) are gone. `item_pocket::handle_liquid_or_spill`,
  `on_pickup` and `spill_open_pockets` now take a parent `item_location`
  instead of an `avoid` pointer. `handle_liquid_or_spill` returns bool.
- New/rewritten activity actors: `fill_liquid_activity_actor`,
  `milk_activity_actor`, plus liquid changes in the heat, consume and unload
  actors. activity_handlers.cpp lost about 220 lines.
- `Character::add_or_drop_with_msg( item_location & )` overload. Unloading
  liquid ammo now goes through `handle_liquid` directly.
- Body parts: `multiples_of` and `n_gettext_bp`. The mouth, eyes and rest-of-head
  code uses `get_only_body_part_of_type`. Shock absorber encumbrance now skips
  every `sensor` part instead of adding 3 to the eyes and then subtracting it.
- Vehicles: `map::displace_water` is removed. It used one RNG draw per wheel
  per step (`one_in(2)`). In its place are speed-dependent wheel splashes (one
  sound per vehicle step and a draw-only animation, with no RNG). This changes
  the RNG stream for vehicles driving through shallow water.
- Lockpick iexamine fix, bleed control kits, Labyrinth foods, Collective Center
  NPCs, Android shader build, and a new trait.

### Upstream changes that touch our perf areas
- **Items / pickup:** `item::on_pickup` now calls `item_location::form_loc_recursive`
  for `contents.on_pickup`. See the adjusted fast path below.
- **Vehicles:** the `move_vehicle` wheel loop is changed (splashes). The fork's
  stable vehicle order, collision order and parked-vehicle paths don't overlap
  with it.
- **Crafting:** results, byproducts and disassembly that are liquid now go
  through `handle_liquid( liquid_wrapper )`. The fork's crafting-menu caches
  are untouched.
- Fields, monsters, map shift and sounds: no overlap. The splash sound volume
  now scales with speed.

### Conflicts
- Upstream merge: none (textual).
- Main merge: `src/map_vehicle.cpp` include list only. Upstream added
  `options.h` and main added `perf.h`. I kept both.

### Fast paths adjusted
- `item::on_pickup( Character &, const item_location &self )` (src/item.cpp).
  The fork already used the caller's `self` instead of searching the inventory
  with `form_loc_recursive` for `on_item_acquire`. Upstream added a second
  `form_loc_recursive` call for `contents.on_pickup`. With `self` set and
  `pickup_fastpath::reference_path` off, both calls now use `self`. The
  reference path keeps upstream's exact two `form_loc_recursive` calls.
  `pickup_fastpath_matches_reference` and `pickup_known_location_matches_search`
  pass.

### Build and checks
- Full build: `RELEASE=1 TILES=0 ... TESTS=1` builds cleanly (gcc, -Werror).
- `clang++-18 -std=c++17 -fsyntax-only -Werror -Wall -Wextra` on all 60 .cpp
  files that the two merges changed: clean.

### Tests (`./tests/cata_test --rng-seed 1`, fresh test_user_dir)
- Merged branch `177a8d19`: 2381/2383 pass. The failures are `memorials` and
  `available_reloadables`. `monster_speed_description` passed in this run.
- Plain upstream `d97ed1c0`: 2276/2279 pass. The failures are `memorials`,
  `available_reloadables` and `monster_speed_description`. All three pass when
  run alone, on upstream and on the merged branch. **They are upstream
  test-order failures**, not fork ones.
- `[determinism]`: pass. All 62 test cases in the 17 `tests/*equivalence*.cpp`
  files: pass (194161 assertions).

### Logged errors in the full run (the run counts as a failure because of them)
Both also happen on main `fa5dcc1f`. Neither is a game bug.

1. `item::put_in tried to put an item (water_clean/bottle_plastic/box_small/rock)
   in a container (box_small/bottle_plastic) that cannot contain it`
   - Test: `pocket_sum_cache_matches_recomputation` (tests/pocket_sum_cache_test.cpp).
     Reproduces alone; not order dependent.
   - Path: action 6 of `run_sequence` ("nest into a carried container") calls
     `c->put_in( make_item( gen ), pocket_type::CONTAINER )` on random pairs.
     `item::put_in` (src/item_container.cpp:273) debugmsgs on failure unless
     `quiet`. The test already handles failure through `.success()`.
   - Introduced by `d3241a76` (Pocket sum cache), merged in `c8c4c529`
     (Merge claude/perf-pickup, batch A).
   - Fix: pass `quiet = true`:
     `c->put_in( item, pocket_type::CONTAINER, false, nullptr, true )`.
2. `generic_factory<material_type>::obj invalid material id ""` (about 2450 per pass)
   - Test: `tname_segment_fastpaths_same_names` (tests/names_equivalence_test.cpp).
     It is order dependent. A bisection of the 1431 tests that run before it
     shows that `multimag_matrix_capacity_mods_scale_integral_pockets`
     followed by it is enough to reproduce.
   - Path: the upstream multimag matrix tests register synthetic itypes with
     `item_controller->add_runtime` (`mm_mx_*`, no materials) and leave them
     registered. The fork's `tname_corpus()` iterates `item_controller->all()`,
     picks them up, and `tname` looks up their empty material. The reference
     and fast passes hit it equally, so there are 0 name differences.
   - The leak is upstream (already in `6d6f18f3`). It only shows because of
     `f1985122` (Names: tname segment early-outs), merged in `74662412`
     (Merge claude/perf-names, batch A).
   - Fix: have `tname_corpus()` skip runtime/synthetic types, for example types
     with no materials or ids not loaded from JSON.
