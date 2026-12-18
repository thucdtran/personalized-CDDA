# Overmap screen zoomed out (personal fork)

Hotspot #5 in [UPSTREAM_HOTSPOTS.md](UPSTREAM_HOTSPOTS.md). Upstream reports:

- **#88328** (open, S2): zoom the overmap out to the maximum with the **ASCII overmap
  tileset**, close it, walk around. Memory climbs until the game, then the whole
  system, freezes or crashes. Not reproduced with an overmap tileset that has its own
  sprites (neodays). A second reporter (Linux) saw it right after zooming out: the
  game hung, then the system, then it crashed to the login screen.
- **#70540** (closed upstream by #70574): reading map items made the overmap slow.
- **#77341** (closed upstream by #78663): the overmap editor's placement preview read
  submap files every frame (`is_generated_omt`, now cached and cleared on close).

Overmap *generation* is covered in [MAPGEN.md](MAPGEN.md) and [TRAVEL.md](TRAVEL.md).
This note covers drawing the overmap.

## Why the ASCII overmap tileset is the bad case

`game::zoom_out_overmap()` halves `uistate.overmap_tileset_zoom` down to 4 (16 is
1:1), so the last step draws a tile at a quarter of its size. `gfx/ASCIITileset` has
10 px tiles, so that's **2 px per overmap tile** (10 × 4 / 16, rounded down): a 1920×1080 view shows about
960×540 ≈ 520k overmap tiles, and 2560×1440 shows ≈ 920k. A 32 px tileset at the same
zoom gives 8 px tiles, about 1/10 as many. That explains "ASCII lets you zoom out
further".

ASCIITiles also has only 79 sprites. Almost every overmap tile misses its id, walks
its `looks_like` chain, and falls back to an ASCII glyph tile (`ASCII_<sym>_<fg>_-1`)
built from the terrain's symbol and colour. That means string building and hash
lookups for every tile on every frame.

## Bench

`tests/perf_overmap_ui_test.cpp`, hidden:

```bash
./tests/cata_test --rng-seed 1 "perf_overmap_zoomed_out"
# a fully explored view (reveal radius 480 OMTs, ~34 overmaps), nearly still:
CATA_PERF_OM_REVEAL=480 CATA_PERF_OM_STEP=2 CATA_PERF_OM_FRAMES=20 \
  ./tests/cata_test --rng-seed 1 "perf_overmap_zoomed_out"
```

It draws the overmap's map area frame after frame while the view scrolls east, as
holding a direction key does. It reports per-frame ms (p50/p95/p99/max), overmaps held
in memory (`overmapbuffer::loaded_overmap_count()`), coordinates known to have no
overmap file, and RSS.

- **ascii** (every build): `draw_ascii` into a 960×540 window, the text overmap at
  that size. Text overmaps can't zoom; this times the data gathering for that many
  tiles.
- **tiles** (TILES builds): `cata_tiles::draw_om` with `ASCIITiles` at zoom 4
  (`CATA_PERF_OM_ZOOM`). It runs on the SDL software renderer fixture
  (`SDL_VIDEODRIVER=dummy`, set by the fixture), through
  `renderer_recovery_test_support::make_loaded_tiles` / `draw_test_overmap_frames`.
  `CATA_PERF_OM_DIGEST=1` hashes the id of every sprite drawn, in order, to compare
  builds and kill switches.

Env: `CATA_PERF_OM_W` / `_H` (view in OMTs, default 960×540), `_FRAMES` (40), `_STEP`
(OMTs scrolled per frame, 30), `_REVEAL` (radius revealed around the avatar first,
200).

### Building TILES=1 in this container

This container has no SDL3 ≥ 3.4 package. SDL 3.4.2, SDL3_ttf 3.2.2 and SDL3_image
3.2.2 were built from source into a scratch prefix (SDL with
`-DSDL_UNIX_CONSOLE_BUILD=ON`: dummy video only). `glslang-tools` comes from apt.
The game itself was then built with `PKG_CONFIG_PATH` pointing at that prefix, in a
separate worktree (TILES and curses builds share `tests/obj`).

## Findings

### 1. Memory: no per-frame growth in the fork

Tiles, 960×540 at zoom 4, RSS before → after the frames:

- 10 frames, scrolling 30 OMTs/frame: 1341 → 1405 MB
- 40 frames, scrolling: 1327 → 1391 MB
- 40 frames, standing still: 1325 → 1389 MB
- 20 frames, fully explored view: 1679–1684 → 1760–1765 MB

RSS goes up 64–80 MB once, the same for 10 or 40 frames and with or without
scrolling, then stays flat. That's the renderer's command and vertex buffers for
~520k sprites, a high-water mark that is reused every frame. Overmaps in memory don't
change while drawing (12 → 12; 34 → 34 explored), and the "no file" set grows only
with new coordinates scrolled past (one `point_abs_om` per overmap position).

What can grow, and whether it is freed:

- **Overmaps are never unloaded during play** (`overmapbuffer::overmaps` is only
  cleared on quit or world switch). One draw path *creates* overmaps:
  `cata_tiles::get_omt_id_rotation_and_subtile` reads the 4 neighbours of every seen
  tile with `overmap_buffer.ter()`, which generates a missing overmap. That only
  happens for a seen tile on the edge of an overmap whose neighbour was never
  generated (a map read near the edge of the generated world), once per overmap.
  Each is 1–2 s and some MB, kept until quit. Reading the neighbour with
  `ter_existing()` would change what connected roads and rivers look like on that
  edge, so it's left alone. In the bench it never fired.
- `overmap_ui::generated_omts` (editor preview) is cleared on close.
- `known_non_existing` gains one entry per overmap coordinate looked at with no file:
  tens of bytes each.
- The tile graphic cache below is bounded by the game data: one entry per
  (overmap terrain or vision id, rotation) drawn. It's dropped when the tileset or
  season changes.

So the "memory climbs until the system freezes" of #88328 doesn't reproduce in this
fork's draw path on the software renderer. Upstream draws with SDL2 and a GPU backend.
If frames there are queued faster than they are presented, or a backend allocates
per-frame vertex buffers sized to ~1M quads, the 64–80 MB here becomes hundreds of MB
per frame. That's the most likely cause, and it lives in the renderer, not in
overmap data. On the Mac (SDL3 GPU / Metal) it needs measuring; steps below.

### 2. Time: ~0.3–0.8 s per zoomed-out frame

Profile (gdb stack samples, 40 samples, standing still, 960×540): about **half** the
frame is inside SDL itself. `SDL_RenderTexture` validates its texture through
`SDL_FindObject` (a hash lookup) on every call, and there is one call per overmap
tile. Most of the rest is the tile id resolution for the ASCII fallback described
above.

## Change: overmap tile graphic cache (exact, tileset-only)

`cata_tiles::om_resolve_cache_` (cata_tiles.h / cata_tiles.cpp, used by `draw_om` in
sdltiles.cpp). For an overmap terrain or vision-level id it remembers which tile
graphic the id draws with: the tile `find_tile_looks_like` found, or the ASCII fallback
id and rotation, or "nothing, use unknown". The next tile with the same key skips the
lookups and fallback and lands where they would.

- **What it depends on:** only the loaded tileset. The key is (id, category, rotation,
  season), and the answer is a function of the key and the tileset's tables. No game
  state (map, overmap, player, turn) is remembered. Season is part of the key, so a
  season change looks up a different entry; nothing is invalidated by game time.
- **Reset:** `cata_tiles::load_tileset` empties it whenever it publishes a tileset
  (startup, reload, switching the overmap tileset in options, renderer recovery).
  `draw_om` also checks the bound tileset (`weak_ptr`) every frame and empties the
  cache on any mismatch. Its size is bounded by the game data: one entry per
  (overmap id, rotation, season) drawn.
- Ids with an intensity level or variant, other categories, and the "_transparent"
  occlusion lookup take the old path.
- Batch: **D** (you confirmed via the main session: "Allow tileset cache in D").

### Switches

| switch | read | flipping it mid-game |
|---|---|---|
| `CATA_NO_OM_TILE_CACHE=1` (kill switch) | once, at the first `draw_om` (`om_resolve_switches()` in cata_tiles.cpp) | safe at any frame boundary: with it off, nothing reads the cache; turning it back on is safe because entries are tileset-only. A registry setter can call `cata_tiles::set_om_resolve_cache_enabled()`, which also empties it |
| `CATA_OM_TILE_CACHE_VERIFY=1` (verify) | same place, same time | safe at any time: every hit is resolved the slow way too and compared; a difference is a `debugmsg` and counted (`om_resolve_verify_failures()`). Tests use `set_om_resolve_verify()` |

### Tests

- `draw_om_tile_cache_draws_what_the_lookups_draw` (`[tiles][overmap]`): ASCIITiles at
  zoom 4, a revealed area, 3 frames (one scrolled, one repeat). Every sprite id, light
  policy and anchor, in order, is compared across uncached, cached cold, cached warm
  and verify mode. The cache stops growing once a view has been drawn, and verify
  mode finds no difference.
- `draw_om_tile_cache_follows_a_tileset_switch` (`[tiles][overmap]`): ASCIITiles →
  Larwick Overmap → ASCIITiles on the same context, as the options menu does. After
  each load the cache is empty, and each tileset draws exactly what its own uncached
  lookups draw (Larwick's frames differ from ASCII's, so the switch took effect).
- Bench digest (`CATA_PERF_OM_DIGEST=1`), cache on vs off: `a5b57ce74b5d8acb` both
  (default scene, 8 frames), `e88eb4aa073e96c9` both (explored scene, 5 frames).

### Numbers (TILES, software renderer, 4-core Linux container, interleaved off/on, 3 reps)

Fully explored view (`REVEAL=480 STEP=2 FRAMES=20`), ms per frame:

| rep | off p50 | on p50 | off p95 | on p95 | off p99 / max | on p99 / max |
|---|---|---|---|---|---|---|
| 1 | 775 | 681 | 788 | 697 | 833 | 762 |
| 2 | 832 | 657 | 849 | 695 | 892 | 713 |
| 3 | 824 | 660 | 842 | 675 | 877 | 719 |
| **median** | **824** | **660** | **842** | **695** | **877** | **719** |

Repeated on the final code (season in the key, verify mode, reset on load), same scene:
off p50 807 / 799 / 801, on 674 / 690 / 654 (median 801 → 674, **−16%**); p95 off
824 / 814 / 807, on 685 / 699 / 687; max off 847 / 852 / 850, on 729 / 757 / 714.

First run: **−20% p50 (−164 ms/frame).** The ranges don't overlap (off 775–832, on 657–681).
The text overmap in the same runs, which this change doesn't touch, spread 65–93 ms;
that's the container's run-to-run noise.

Default scene (radius-200 reveal, scrolling 30 OMTs/frame into unexplored land,
40 frames): off p50 404 / 405 / 408, on 406 / 409 / 400. **No measurable change**:
unseen tiles draw `unknown_terrain`, which ASCIITiles has, so there was nothing slow
to skip. The gain grows with how much of the view is explored.

## Change: farthest zoom capped per tileset (visible, your decision)

You chose "Cap max zoom". `src/overmap_zoom.h`: the overmap only zooms out while a
tile stays at least **4 px** wide and high on screen
(`overmap_zoom::min_tile_px`).

| overmap tileset | tile | farthest step before | farthest step now |
|---|---|---|---|
| ASCIITiles | 10 px | zoom 4 (2 px; 960×540 tiles on 1920×1080) | **zoom 8 (5 px; 384×216)** |
| Larwick Overmap (yours) | 16 px | zoom 4 (4 px) | zoom 4, unchanged |
| 32 px tilesets | 32 px | zoom 4 (8 px) | zoom 4, unchanged |

- The floor is 4 px, not the 5 px I first suggested. At 5 px, Larwick would also lose
  its last step, and the decision was about the ASCII case. `min_tile_px` is one
  constant if you want it stricter.
- The steps are otherwise the same: zooming out past the farthest step wraps to the
  nearest (64), and zooming in from the nearest lands on the farthest step (now 8 for
  ASCII instead of 4).
- **Saved zoom:** `game::set_overmap_zoom` (save load) clamps a saved zoom the
  tileset can't reach, so an ASCII save at 4 opens at 8. Switching overmap tilesets
  in options clamps the same way.
- Opt-out: **`CATA_NO_OM_ZOOM_CAP=1`** gives every tileset zoom 4 again. It's read
  once, at the first zoom change or save load (`overmap_farthest_zoom()` in
  game.cpp), so it is startup-only. Flipping it later would only take effect after a
  restart; nothing breaks either way.
- Tests: `overmap_zoom_steps_stop_at_the_tilesets_farthest` (`[overmap]`, every
  build: the steps, the wrap, clamping, uncapped) and
  `overmap_farthest_zoom_of_the_installed_tilesets` (`[tiles][overmap]`: ASCIITiles →
  8 at 5 px, Larwick Overmap → 4).

Effect at the farthest step with ASCIITiles, same 1920×1080 overmap area, fully
explored view (`REVEAL=480 STEP=2 FRAMES=20`), interleaved, 3 reps, cache on:

| farthest step | tiles drawn | p50 ms | p95 ms | p99 / max ms | RSS jump |
|---|---|---|---|---|---|
| zoom 4 (before) | 960×540 | 964 / 988 / 1056 | 1015 / 1025 / 1207 | 1039 / 1057 / 1261 | +81 MB |
| zoom 8 (now) | 384×216 | 171 / 179 / 171 | 179 / 193 / 182 | 187 / 217 / 190 | +12 MB |

That's about **5.7× faster per frame**, with a renderer high-water mark about 1/7
the size. (The container was slower during this run than during the cache A/B above:
zoom 4 measured 660–690 ms then. Only compare numbers within one table.)

Bench: `CATA_PERF_OM_ZOOM=8 CATA_PERF_OM_W=384 CATA_PERF_OM_H=216` vs
`CATA_PERF_OM_ZOOM=4 CATA_PERF_OM_W=960 CATA_PERF_OM_H=540`.

### Still open (would change the picture further)

1. **Draw the farthest zoom as coloured cells** (one filled rect per tile in the
   terrain's colour, or one texture per overmap updated when it changes).
2. **Cap redraws while zoomed out** (redraw on input only, not on blink timeouts, at
   zoom < 8): blinking overlays would freeze at that zoom.

## Measuring on the Mac (Apple Silicon)

Build: `make -j10 RELEASE=1 TILES=1 SOUND=0 LOCALIZE=0` (add `TESTS=1 RUNTESTS=0` for
the bench).

1. **Bench (software renderer, comparable to the numbers above):**
   ```bash
   for i in 1 2 3; do
     CATA_NO_OM_TILE_CACHE=1 CATA_PERF_OM_REVEAL=480 CATA_PERF_OM_STEP=2 CATA_PERF_OM_FRAMES=20 \
       ./tests/cata_test --rng-seed 1 perf_overmap_zoomed_out | grep -E '^(tiles|ascii)'
     CATA_PERF_OM_REVEAL=480 CATA_PERF_OM_STEP=2 CATA_PERF_OM_FRAMES=20 \
       ./tests/cata_test --rng-seed 1 perf_overmap_zoomed_out | grep -E '^(tiles|ascii)'
   done
   ```
   Tiles digests must match with `CATA_PERF_OM_DIGEST=1` added.
2. **The real game and the leak report (GPU/Metal).** Options → Graphics: overmap
   tileset ASCIITiles, "use tiles for overmap" on. Load a world, open the overmap,
   zoom out to the last step (now 5 px; start with `CATA_NO_OM_ZOOM_CAP=1` to get the
   old 2 px step that #88328 is about) and leave it open 30 s, close it, walk ~50 tiles. In a
   second terminal:
   ```bash
   while sleep 2; do ps -o rss=,command= -p $(pgrep -n cataclysm-tiles); done
   ```
   Note RSS before opening, at max zoom, after closing and after walking. Then repeat
   with `CATA_NO_OM_TILE_CACHE=1`. Growth that continues while the map is open and
   *still* means the GPU path leaks per frame (report the numbers). A step up that
   then stays flat is the high-water mark described above. Growth only while walking
   after closing means something outside the overmap draw, so record it with the
   profile window (README §1) and `--record`.
3. **Frame time:** with the overmap open at max zoom, toggle the stall logger
   (`CATA_PERF_STALL_MS=100`) or run `tools/perf/stack-sample.sh -n 30 -i 0.3` while
   holding a direction key.
