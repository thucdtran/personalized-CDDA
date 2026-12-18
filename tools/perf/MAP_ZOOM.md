# Moving around the map view zoomed out (personal fork)

You noticed that walking around gets slower the further out the map view is zoomed.
This note measures where the time goes per zoom level and what was changed. Nothing
here changes what is drawn.

## Bench

`tests/perf_map_zoom_test.cpp`, hidden, TILES builds only:

```bash
./tests/cata_test --rng-seed 1 "perf_map_zoom_walk"
# in-process A/B of a switch, with draw fingerprints:
CATA_PERF_MZ_AB=sdlchecks CATA_PERF_MZ_DIGEST=1 ./tests/cata_test --rng-seed 1 "perf_map_zoom_walk"
```

The avatar starts in the nearest town at ground level. The bench scatters 2000
items, 300 fields (blood and smoke) and 30 zombies within 40 tiles, at 23:00 by
default (`CATA_PERF_MZ_DAY=1` for noon). It then walks 20 steps, 10 east and
10 back. Each step:

1. **Simulation:** `g->update_map` and one `g->do_turn()` (the avatar has no moves,
   so the turn runs the world and asks for no input).
2. **Draw caches:** `build_map_cache` and `update_visibility_cache`, as `game::draw`
   does once per frame at any zoom.
3. **Map view:** `cata_tiles::draw` of a 1920×1080 px view at each zoom (default 16, 8
   and 4: default, half and farthest), from the same world state, with the order
   rotating each step.

Reported: p50/p95/p99/max per row and the squares on screen per zoom.
`CATA_PERF_MZ_DIGEST=1` hashes every sprite id drawn, in order, per zoom.
`CATA_PERF_MZ_AB=<name>` draws each zoom twice per step, with a switch off ("old")
and on ("new"), alternating which goes first. It reports both and checks that the
digests match.

Env: `CATA_PERF_MZ_TILESET` (default `UltimateCataclysm`), `_ZOOMS` (`16,8,4`),
`_PX` (`1920x1080`), `_STEPS` (20), `_ITEMS` / `_MONSTERS` / `_FIELDS`
(2000 / 30 / 300).

The draw runs on the SDL software renderer fixture (`SDL_VIDEODRIVER=dummy`), so it
times the CPU side of drawing, plus software rasterization into a small target. On the
Mac, the GPU does the rasterization. Steps for measuring there are below.

**Tileset:** this repo ships no 32 px tileset. UltimateCataclysm (32 px) was built from
the public CDDA-Tilesets repo with `tools/gfx_tools/compose.py` (needs pyvips) into
the scratch build's `gfx/`. It is not committed.

## Where the time goes

Night, UltimateCataclysm, 1920×1080, SDL's default checks:

| row | squares on screen | p50 ms | p95 ms |
|---|---|---|---|
| simulation (update_map + turn) | — | 20.0 | 33.5 |
| draw caches | — | 4.0 | 8.1 |
| draw, zoom 16 (32 px) | 60×33 = 1,980 | 4.3 | 4.6 |
| draw, zoom 8 (16 px) | 120×67 = 8,040 | 11.6 | 13.2 |
| draw, zoom 4 (8 px) | 240×135, clipped to the 132×132 reality bubble | 38.5 | 40.2 |

Drawing grows with the squares on screen: about 2,260 sprites per frame at zoom 16,
8,570 at 8 and 33,400 at 4. At the farthest zoom, the frame costs more than the turn
it shows.

Profile of the zoom-4 draw (gdb stack samples; 66 samples inside `cata_tiles::draw`):

- **28 (42%):** `SDL_RenderTexture` → `SDL_FindObject` → `SDL_FindInHashTable` (and a
  read lock). That's SDL's object check, explained below.
- **16 (24%):** the software renderer rasterizing (`SW_RunCommandQueue`). The Mac's
  GPU renderer does this on the GPU instead.
- **The rest:** our per-square work (`draw_from_id_string`, `apply_vision_effects` for
  dark squares at night, tile lookups). Tile id lookups themselves are small
  (`find_tile_with_season` 2 of 66).

## Change 1: SDL's quick parameter checks (exact)

At its default level, SDL 3.4 looks up every texture passed to `SDL_RenderTexture` in
a global table of live objects, under a read lock, to confirm it's a live texture.
That's one lookup per sprite drawn. This fork registers every tileset texture with
SDL: about **112,000** for UltimateCataclysm (`atlas upload: … textures=111960`). And
SDL hashes object pointers with a multiply that keeps their low 4 alignment bits at
zero, so only one bucket in 16 starts a probe chain.

SDL 3.4's hint `SDL_INVALID_PARAM_CHECKS` = `"1"` keeps the quick checks (null
pointers) and skips the table lookup. For valid calls SDL does exactly the same
thing, so the picture is identical. What changes is SDL's safety net: with full
checks, a texture used after it was destroyed is rejected with an error. With quick
checks it is used anyway, which can crash. The renderer recovery code is built not to
do that (quarantine, `abandon_pre_lost_renderer`), but the safety net is gone.

- Set at each renderer creation (`create_game_renderer`, sdltiles.cpp), from the
  switch.
- Kill switch: **`CATA_NO_SDL_FAST_PARAM_CHECKS=1`** keeps SDL's full checks. It's in
  the perf switch menu and applies **now**: SDL reads the hint on every call. An
  `SDL_INVALID_PARAM_CHECKS` you set in the environment yourself overrides both.
- Test: `sdl_fast_param_checks_draw_the_same_map` (`[tiles]`). It draws a map frame
  with each setting, compares every sprite and light policy in order, and checks
  SDL's hint.

In-process A/B (`CATA_PERF_MZ_AB=sdlchecks`, 20 steps, 3 night runs plus 1 noon), draw
p50 in ms, full → quick checks. Digests are identical in every pair:

| run | zoom 16 | zoom 8 | zoom 4 |
|---|---|---|---|
| night 1 | 3.06 → 2.15 | 8.46 → 5.63 | 27.47 → 16.95 |
| night 2 | 2.10 → 1.66 | 6.82 → 5.21 | 21.60 → 15.29 |
| night 3 | 2.34 → 1.69 | 7.32 → 5.29 | 23.17 → 15.56 |
| noon | 7.82 → 6.09 | 15.41 → 11.28 | 33.30 → 22.57 |

That's **−21% to −38%**, growing with zoom-out. p95 at zoom 4: 30.6 / 23.8 / 26.4 →
20.2 / 17.1 / 18.7 (night), 36.7 → 24.9 (noon). max at zoom 4: 34.9 / 28.2 / 27.6 →
21.0 / 17.4 / 19.4.

(The first night run is in a different town from runs 2 and 3. Runs 2 and 3 each had
one 6.4–6.9 s simulation turn, unrelated to drawing.)

## What's left at the farthest zoom (quick checks on)

Profile of the zoom-4 draw again (73 samples):

- **31 (42%): software rasterization** (`SW_RunCommandQueue` at the end of the frame).
  This is bench-only: the Mac's renderer does it on the GPU.
- **25 (34%): `apply_vision_effects`**, one darkness sprite per dark or unseen square
  at night (the picture needs it). Of those: 10 are the sprite draw, 6 the tile lookup
  by id string, 5 the draw function itself, 4 `point::distance` for the wall
  occlusion fade.
- **The rest:** the draw loop, the per-row `std::map` of draw points
  (`map::draw_points_cache`, 5), string-keyed tile lookups, and allocations.

Candidates not done: each is a few percent of the CPU side, at or below this bench's
run-to-run spread, so under your rules they don't count yet.

1. The darkness ids built as a `std::string` per square (`"lighting_lowlight_dark"`
   is too long for the small-string buffer, so it's a heap allocation each time):
   static strings, or a per-tileset handle for the 5 lighting tiles.
2. The occlusion fade's distance for every sprite: it decides wall retraction and the
   "_transparent" lookup, so skipping it exactly needs per-tile checks.
3. `map::draw_points_cache` as a vector per row instead of a `std::map<int, …>`: about
   7%, but it changes `map.h` (a rebuild of most of the game).

Nothing found needs a visible change. Drawing more squares when zoomed out is
inherent: about 4× the squares per zoom step.

## Measuring on the Mac

Build: `make -j10 RELEASE=1 TILES=1 SOUND=0 LOCALIZE=0` (plus `TESTS=1 RUNTESTS=0` for
the bench).

1. **Bench (software renderer):** copy your 32 px tileset into `gfx/` (or set
   `CATA_PERF_MZ_TILESET` to the tileset you use, by its `NAME:` in `tileset.txt`),
   then:
   ```bash
   for i in 1 2 3; do
     CATA_PERF_MZ_AB=sdlchecks CATA_PERF_MZ_DIGEST=1 ./tests/cata_test --rng-seed 1 perf_map_zoom_walk \
       | grep -E 'simulation|draw|digest'
   done
   ```
2. **The real game (Metal):** load a save in a town, zoom the map out to the farthest
   step, and walk 30–50 steps, once normally and once started with
   `CATA_NO_SDL_FAST_PARAM_CHECKS=1`. Use the profile window (debug menu → Info →
   Profiling hooks → Start profile window, README §1) around the walk and compare
   `draw` / the frame time. You can also flip "Full SDL parameter checks" in the perf
   switch menu mid-game: it applies at once.
