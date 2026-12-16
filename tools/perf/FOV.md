# Field of view through smoke and fire (personal fork)

## What triggers a recast

The avatar's field of view (`map::build_seen_cache`, a 3D shadowcast by
`cast_zlight`) is recast from `map::build_map_cache` only when `seen_cache_dirty`
is set. These set it:

- a tile whose transparency or sight value changed, where the last cast reached
  it (`build_transparency_cache`, `build_vision_transparency_cache`);
- terrain or furniture changes at a reached tile, and whole-level invalidation;
- the avatar's position, sight range, eye height, vehicle mirrors or cameras;
- crouch or prone cover cells, and monster cameras (these recast cameras too).

Field changes nobody can see, and fields that leave transparency unchanged
(hot air, transparent fire levels), trigger nothing. In a burning town, smoke
changes in view every turn, so there is about one cast per `do_turn()`
(measured: 66 casts in 61 turns of `perf_fire_over_items`). There were no
duplicate casts to remove, so the work went into the cast itself.

## Why the cast gets slow

Every change of transparency along a row splits the cast's spans. Smoke with
mixed intensities splits them into very many spans, and each span walked its
rows from the octant edge and called `exp()` for every tile it lit. Cost grows
faster than the smoky area: a 120x120 smoke field around the avatar took
136 ms per cast.

## What changed (`src/shadowcasting.cpp`)

The results are the same, bit for bit:

- rows and columns before a span's start slope, or off the map, are skipped,
  since the loops only `continue` over them;
- `rl_dist` comes from a table of the same `trig_dist` values;
- `calc()` (the `exp`) is reused by distance and the cumulative value's bit
  pattern, the only things it depends on;
- one span list's memory serves all 24 segments of a cast.

## Equivalence

`src/shadowcasting_reference.cpp` is a frozen copy of the original cast. These
tests compare the two on every tile of every level:

- `fov_cast_matches_reference_through_fields` covers burning town scenes with
  changing smoke and fire, plus sparse random transparency and floor holes. It
  uses 8 origins, up/down/both, offsets 0 and 7, and circular and square
  distances: 576 casts.
- `shrapnel_cast_matches_reference` runs the same template for explosion
  shrapnel.

Both tests are tagged `[perf_equivalence]` and run in normal test runs.

## Benchmarks (hidden)

```bash
./tests/cata_test perf_fov_fields_turn
```

This runs a burning town in which 10% of the tiles' fields change per turn. It
reports build_map_cache, and the reference and optimised casts on the same
inputs. Use `CATA_PERF_FOV_DENSITY`, `CATA_PERF_FOV_ITERS`.

```bash
./tests/cata_test perf_fov_fields_cast_scaling
```

This measures cast cost against the side of a smoke square, with a fitted
exponent. Use `CATA_PERF_FOV_SIDES`.

```bash
./tests/cata_test perf_fov_fields_cast_loop
```

This repeats one cast, for profilers. Use `CATA_PERF_FOV_CASTS`, and
`CATA_PERF_FOV_REF=1` for the reference cast.

Independent random transparency on every tile is a pathological input: the
reference cast takes minutes on a full map. The benchmarks use 3x3 patches.
