# E-devices holding many files (photos, e-books)

Personal fork, branch `claude/perf-efiles`. Hotspot #3 of
[UPSTREAM_HOTSPOTS.md](UPSTREAM_HOTSPOTS.md): upstream #86566 (a phone's photo
gallery copied onto itself until it is huge; lag; the sidebar rebuilds item
names every move), #89211 (scrolling the file manager takes 30–60 s with a 1 TB
laptop as the source) and #87780 (file movement). Nothing here was posted upstream.

Every change gives the same game results and the same RNG stream. Each has a
kill switch and an equivalence test that runs both ways.

| kill switch | turns off |
|---|---|
| `CATA_NO_EFILE_FASTPATH=1` | file menu stats cache and per-device memo, activity start memo, item-info recipe lists, e-file listing in menus |
| `CATA_NO_AGGREGATE_FASTPATH=1` | deferred grouping in `item::aggregated_contents()` (container and device names) |

Where each switch is read, and flipping it mid-game (for the perf-switch menu registry):

| switch | read in one place | when | flip mid-game |
|---|---|---|---|
| `CATA_NO_EFILE_FASTPATH` | `efile_fastpath::enabled()` (`src/efile_fastpath.cpp`); tests override with `efile_fastpath::set_override()` | env read once at first use, then the cached value is checked per call | safe: no state outlives one call (the memo lives one `memo_scope`, the menu stats cache one open menu) |
| `CATA_NO_AGGREGATE_FASTPATH` | `stacking_fastpath::deferred` (`src/item_container.cpp`) | env read at startup (static init), the bool checked per call | safe: keeps no state |

Batch split (within-call vs across-turn): everything here is within-call. The memo
lives one `memo_scope` (one header computation or one activity `start()`), the menu
stats cache lives while one menu is open (no turn passes), and the deferred grouping
keeps nothing. Nothing belongs on `claude/perf-efiles-e`. The across-turn idea
(option 1b below: a stored device summary kept until its files change) was not built.

Equivalence tests: `./tests/cata_test --rng-seed 1 "[efiles]"` (`tests/efile_equivalence_test.cpp`, 7 cases, ~14k assertions).

Full suite (`./tests/cata_test --rng-seed 1`, 2410 cases, 36.5M assertions): 1 failure,
the known upstream `available_reloadables`. One more error is logged by
`overmap_safe_scan_matches_full` (`perf_mapgen_test.cpp`: "Globally unique overmap special
placed more than once: evac_center"); it appears with both kill switches set too, so it predates this branch.

## How e-files are stored

An e-device (laptop, smartphone, tablet, USB drive, memory card, camera, AR glasses…) has
one `E_FILE_STORAGE` pocket. Each e-file is an ordinary `item` in that pocket:
e-books are book items, plus software, junk files, recipe catalogs and photo galleries.
A photo gallery is **one** item (`efile_photos`) that holds all its photos as a
JSON string in the var `CAMERA_EXTENDED_PHOTOS`. Its memory size is per photo; the
count is cached in `CAMERA_EXTENDED_PHOTOS_count` (an earlier fork fix), so sizing no
longer re-parses the JSON.

Which paths walk the files:

* **Not** per-turn item processing, weight or volume. `visit_items()` only enters
  `CONTAINER` pockets, item processing skips `E_FILE_STORAGE`, and the pocket weight
  multiplier is 0 (cached anyway).
* **Names** (`tname`): the free-memory segment sums every file's size, and the
  contents segment (`aggregated_contents`, e.g. "laptop computer > books (986.6 GB/1.0 TB free)")
  groups and compares every file. The sidebar names the wielded item on every redraw.
* **Menus**: the read menu and the file-selection menu list every file;
  the e-file selection menu's header sums transfer time and memory over the selection;
  item info lists the recipes of every stored e-book.
* **The file activity** (browse, copy, move, wipe): `start()` sums the time of every file.
* **Crafting**: the crafting inventory copies each carried e-device whole; the
  crafting menu reads the recipes of every e-book.
* **Saving**: each file is serialized like any item; a gallery writes its whole JSON string.

## Scenes and probes

Bench scenes (`tests/perf_bench_test.cpp`; the A/B driver is `tools/perf/efiles-ab.sh`):

| scene | what |
|---|---|
| `efile_turn` | game turn plus the sidebar's "wielding" line. The avatar wields a laptop with 5000 e-books (every book type in turn) and carries a phone (500 e-books, 20000 photos) and a USB drive (2000 e-books) in a backpack |
| `efile_turn_empty` | the same with empty devices |
| `efile_copy_start`, `efile_copy_turn` | start copying the laptop's 5000 e-books to the USB drive; game turns while it runs |
| `efile_inventory_open` | the inventory list build (`i`) |
| `efile_read_list` | the same with e-files listed (read menu) |
| `efile_examine` | examine the laptop (`inventory_examiner`) |
| `efile_info`, `efile_info_known` | the laptop's item info, with no recipes or all recipes known |
| `efile_names` | `tname` and `display_name` of the 3 devices |
| `efile_name_mixed` | `tname` of a laptop with 2500 e-books and 2500 junk files |
| `efile_crafting_inv`, `efile_craft_menu_open` | crafting inventory rebuild; crafting menu open |

Probes (`tests/perf_efiles_test.cpp`, hidden):

* `perf_efiles_menu`: the file-selection menu with every file of a 5000-e-book
  laptop selected: one redraw (the header asks for its stats 3 times), toggling
  one file, and the activity's total time. "fast" is laptop to USB drive
  (compatible ports); "slow" is laptop to laptop with a portable hard drive nearby,
  where every file looks for external storage. Both ways in one process, interleaved.
* `perf_efiles_gallery`: a phone with a 2k, 20k or 200k-photo gallery: its name,
  copying the item, saving it to JSON, merging the gallery (one copy of the file).

## Causes, with numbers (before)

4-core cloud VM, `RELEASE=1`, frame pointers. Profiles from `perf record -g --call-graph fp`.

1. **File menu: quadratic header stats, asked 3 times per redraw** (#89211). For
   each selected file, `efile_processing_time` → `efile_skip_copy` lists every file
   on both devices, and `find_external_transfer_estorage` scans everything carried and
   nearby (`Character::nearby`). That is O(selected × files) per header, and the
   header is rebuilt 3 times per redraw, scrolling included. With 5000 files selected
   a redraw took **2.7 s** (compatible ports) and **5.6 s** (laptop to laptop).
2. **Activity start: the same sum once.** `efile_activity_actor::start()` →
   `total_processing_time`: **0.8–1.3 s** for 5000 files.
3. **Names: every file compared.** In `efile_turn`, 90% of the time was
   `Character::weapname` → `tname` → `aggregated_contents` (52% in `stacks_with`);
   `do_turn` itself does no e-file work (0.42 ms against 0.10 ms empty; nothing
   e-file-related in its profile). `aggregated_contents` groups the files by type and by
   category and compares each file with its groups' first item. Only the group it
   returns needs the comparisons; which group it returns depends only on the counts.
   One book type has the container category (`bag_durasack_cement`).
4. **Read and file lists: quadratic listing.** `add_contained_efiles` and
   `add_contained_ebooks` added each file with a linear duplicate and stacking search
   over the column (42% self time in `inventory_column::add_entry`), and without the
   pocket hint, so each file's pocket was searched later. `add_contained_items` already
   avoids both.
5. **Item info: quadratic recipe lists.** For each recipe of each stored e-book, the
   lists of known, learnable and unlearnable recipes are searched linearly
   (`std::find`), and `knows_recipe` revalidates the learned-recipe cache against every
   skill on every call (31% in `SkillLevelMap::has_same_levels_as`). With all recipes known: **446 ms**.
   (The known list is searched for the bare name but stores it in bold, so known
   recipes repeat and the list keeps growing; kept as it is, see below.)
6. **Photo galleries** (#86566). Names stay cheap with the count cache (0.08 ms at
   200k photos). The cost is the size of the one JSON string: copying the phone item
   takes 6 ms, saving it 71 ms, and **one gallery merge (a copy of the file) 0.6 s** at
   200k photos. Copying a gallery onto a device that has one merges the two lists
   without removing duplicates, so copying back and forth doubles it each time.
7. **Crafting inventory copies e-devices whole.** `fill_crafting_inventory` copies
   every carried item that holds nothing in a `CONTAINER` pocket; e-devices count as
   empty, so each is copied with all its files: 4 ms per rebuild in the scene, crafting menu open 16 ms.

## What changed

| # | change | files | switch |
|---|---|---|---|
| 1 | `efile_select_stats_cache`: the menu computes its header only when the selection changes. Nothing in the game changes while the menu is open. The computation is `game_menus::inv::efile_select_stats`, the old lambda unchanged | `game_inventory.cpp/.h` | `CATA_NO_EFILE_FASTPATH` |
| 1, 2 | `efile_fastpath::memo_scope`: inside it, `efile_skip_copy` uses each device's set of file types (built once) and `find_external_transfer_estorage` uses one list of candidate devices (same `nearby()` order, `remaining_ememory()` asked for the same items) with the per-file size test. Used for the menu header and for `start()`; nothing changes items inside | `efile_fastpath.*`, `activity_actor.cpp` | `CATA_NO_EFILE_FASTPATH` |
| 3 | Deferred grouping in `aggregated_contents`: count the groups first (same groups, headers, counts and choice), then run `stacks_with` only for the members of the returned group, in the same order. Only when no item in the container holds an item, so a skipped `stacks_with` could not have reached a nested item or an e-file's memory (its only side effects are those memo caches). Otherwise the original runs | `item_container.cpp`, `stacking_fastpath.h` | `CATA_NO_AGGREGATE_FASTPATH` |
| 4 | `add_contained_efiles_fast`: the same loop with the direct-pocket map and the column's bulk index, as `add_contained_items` runs | `inventory_ui.cpp/.h` | `CATA_NO_EFILE_FASTPATH` |
| 5 | Item info: a hash set beside each recipe list answers the search (the lists come out identical, repeats included); the learned-recipe set is fetched on first use (where the original's first `knows_recipe` call is) and reused | `item_info.cpp` | `CATA_NO_EFILE_FASTPATH` |

Equivalence (`[efiles]`):

* `efile_select_stats_equivalence`: header stats, total time and the external storage
  chosen for each file, for 6 actions × 4 target sets × 3 selections × 2 skill levels
  (with junk, galleries and shared file types, candidates carried and on the floor).
* `efile_skip_copy_equivalence`, `efile_memo_scope_is_off_without_fastpath`.
* `efile_activity_equivalence`: copy from, move from, copy onto, move onto and wipe,
  run to completion both ways from the same seed: same total time, turns, files on
  every device (gallery JSON included), messages, skill and the next RNG value.
* `efile_item_info_equivalence`: the whole info text with none, half or all recipes known.
* `efile_menu_lists_equivalence`: the read menu, the e-file list, one device's e-books and the character's e-books:
  names, stack sizes, categories, item and pocket of every location, order.
* `aggregated_contents_deferred_equivalence`: aggregate (header, count, segment bits),
  `tname`, plural `tname` and `display_name`, with and without the older shared-stacking
  fast path, for e-devices (0 to 2000 files, galleries, junk, unbrowsed, broken, odd
  files), plain containers (identical, mixed, no majority, food of different ages,
  favourite, filthy, damaged, labelled), nested containers (original runs) and every container type.

## Results (A/B)

Interleaved A/B, same binary: A = fast paths on, B = `CATA_NO_EFILE_FASTPATH=1
CATA_NO_AGGREGATE_FASTPATH=1`. 3 rounds, A then B in each round; value = median
of the 3 round medians. Per-turn scenes: 60 turns after 3 warm-up (copy: 240).
`tools/perf/efiles-ab.sh 3`.

| scene | A (fast) | B (original) | B/A | A runs | B runs |
|---|---:|---:|---:|---|---|
| `efile_turn` p50 (ms/turn) | 2.01 | 4.32 | 2.2× | 2.01 2.09 1.99 | 4.32 4.39 4.20 |
| `efile_turn` p95 | 2.40 | 5.56 | 2.3× | 2.40 2.69 2.21 | 5.71 5.56 4.56 |
| `efile_turn` p99 | 2.82 | 5.86 | 2.1× | 3.03 2.82 2.25 | 5.86 6.15 4.68 |
| `efile_turn` max | 3.00 | 6.59 | 2.2× | 4.26 3.00 2.31 | 6.59 7.14 4.75 |
| `efile_turn_empty` p50 | 0.10 | 0.10 | 1.0 | | |
| `efile_copy_start` (ms) | 1.31 | 1266 | 970× | 1.31 1.62 1.19 | 1085 1266 1319 |
| `efile_copy_turn` p50 | 1.07 | 0.97 | – (runs overlap) | 1.07 1.05 1.07 | 0.94 1.06 0.97 |
| `efile_copy_turn` p95 / p99 / max | 1.33 / 1.58 / 2.17 | 1.23 / 1.56 / 2.43 | – | | |
| `efile_inventory_open` | 4.43 | 11.88 | 2.7× | 4.40 6.44 4.43 | 10.82 11.88 11.88 |
| `efile_read_list` | 13.2 | 28.8 | 2.2× | 13.2 16.7 12.4 | 28.2 29.0 28.8 |
| `efile_examine` | 1.57 | 3.99 | 2.5× | 1.57 1.86 1.51 | 3.99 4.02 3.97 |
| `efile_info` | 31.2 | 46.2 | 1.5× | 31.2 41.1 28.5 | 46.2 50.3 46.2 |
| `efile_info_known` | 41.3 | 446.5 | 10.8× | 41.3 41.9 36.8 | 451.8 401.8 446.5 |
| `efile_names` (3 devices) | 4.84 | 10.25 | 2.1× | 4.65 4.87 4.83 | 10.25 9.84 13.66 |
| `efile_name_mixed` | 0.68 | 3.89 | 5.7× | 0.63 0.75 0.68 | 3.65 4.00 3.89 |

The copy turn isn't touched by these changes (per-turn work is one file); its A and B runs overlap.

The file menu (`perf_efiles_menu`, 5000 files selected, in-process, 3 interleaved
reps; p50 / p95 / max in ms; with n = 3, p95 and p99 are the max):

| | original p50 / p95 / max | fast p50 / p95 / max |
|---|---|---|
| redraw, compatible ports | 2704 / 3406 / 3406 | 0.46 / 0.56 / 0.56 |
| toggle one file, compatible | 2824 / 3213 / 3213 | 3.09 / 4.42 / 4.42 |
| activity start, compatible | 814 / 1044 / 1044 | 1.47 / 1.95 / 1.95 |
| redraw, laptop to laptop | 5575 / 5869 / 5869 | 0.44 / 0.47 / 0.47 |
| toggle one file, laptop to laptop | 5655 / 6477 / 6477 | 4.45 / 4.53 / 4.53 |
| activity start, laptop to laptop | 1289 / 1388 / 1388 | 1.87 / 2.12 / 2.12 |

The deferred grouping alone (`BENV=CATA_NO_AGGREGATE_FASTPATH=1 tools/perf/efiles-ab.sh 3 …`),
including ordinary container scenes to check that the pre-scan costs nothing:

| scene | on | off | runs on | runs off |
|---|---:|---:|---|---|
| `efile_turn` p50 | 1.96 | 4.63 | 2.05 1.96 1.92 | 4.25 4.63 6.19 |
| `efile_names` | 4.90 | 11.62 | 4.77 4.90 5.14 | 11.61 11.62 11.68 |
| `efile_name_mixed` | 0.61 | 4.64 | 0.59 0.74 0.61 | 4.64 3.78 7.03 |
| `efile_inventory_open` | 4.71 | 11.39 | 4.71 4.60 4.81 | 11.39 11.50 11.24 |
| `examine_16k` | 29.5 | 44.6 | 29.5 32.2 28.5 | 49.4 40.0 44.6 |
| `autopickup_step_bags` p50 | 2.25 | 3.10 | 2.25 2.49 2.16 | 2.52 3.10 3.49 |
| `aim_tile_16k`, `aim_9tiles_16k`, `pickup_16k_*` | | | runs overlap: no change counted | |

## Left as they are: options that change behaviour

Not made, per the rules. Estimated on the scenes above.

1. **Device names without per-file comparisons.** With the deferral, a name still
   compares every file of the winning group (usually "books"): `efile_turn` is still
   2.0 ms against 0.1 ms with empty devices, all of it the wielded laptop's name.
   (a) Summarise e-file pockets by counts only (e.g. "> 5000 books"), without the
   segment comparisons that decide which details of the first file are printed: the
   name can differ when files differ (labelled, favourite…). Gain about 1.9 ms per turn
   with a 5000-e-book device wielded and ~1.5 ms per device in every list.
   (b) Cache each device's summary until one of its files changes. Exact in
   principle, but items have no change tracking for vars and flags, so it would need
   every mutation path of an e-file audited first.
2. **Crafting inventory: e-devices as locations, not copies.** Gain ~4 ms per rebuild
   in the scene (crafting menu open 16 ms), more with galleries (6 ms per copy at 200k
   photos). Needs review of what the temporary inventory does with its copies.
3. **Stop galleries doubling** (#86566): skip photos already in the target gallery
   when merging. The gallery no longer grows on repeated copies; a merge stays O(photos)
   (0.6 s at 200k). Changes what players end up with.
4. **Bugs seen, not fixed** (fixing them changes behaviour):
   * Item info lists each known recipe once per e-book that teaches it (see cause 5).
   * `find_external_transfer_estorage` keeps the *last* candidate, not the fastest
     (`fastest_rate` is never updated).
   * An e-file's `item_location` saves as "nowhere": `calc_index` looks only in
     `CONTAINER` pockets. A game saved during a copy loses the file selection.
   * `recipe_subset::include` can raise a difficulty an earlier include lowered.
   * Moving files from one device to several targets crashes (the menu offers only one target).

## Reproduce

```
./tests/cata_test --rng-seed 1 "[efiles]"                        # equivalence
tools/perf/efiles-ab.sh 3                                        # bench A/B, both switches
BENV="CATA_NO_AGGREGATE_FASTPATH=1" tools/perf/efiles-ab.sh 3    # one switch
./tests/cata_test perf_efiles_menu                               # file menu, both ways
./tests/cata_test perf_efiles_gallery                            # gallery sizes
CATA_BENCH_ONLY=efile_turn perf record -g --call-graph fp ./tests/cata_test bench_turns
```
