# Waiting 8 hours in a quiet town: where the turn goes

The scene is the bench scene `wait_8h_wall` (`tests/perf_bench_test.cpp`): an 8×8-house town,
150 monsters (zombies, fat zombies, dogs), and the avatar waiting in a closed room. It runs
28,800 turns.

Profile: `perf record -g --call-graph fp`, main `285303dd`, Linux, 4 vCPUs. Shares are of
`game::do_turn`, and each sample goes to the first bucket that matches.

| where | share of a waiting turn |
|---|---:|
| monster turns, other (move bookkeeping, effects, triggers, attacks) | 22.5% |
| monster special attack `PARROT_AT_DANGER` | 14.8% |
| monster movement (`move_to`, `will_move_to`, `stumble`, `push_to`, move cost) | 11.8% |
| monster planning (`plan`, `can_reach_to`, reachability flood fill) | 10.3% |
| monsters standing in fields (`map::creature_in_field`) | 5.6% |
| avatar body and needs (`process_turn`, `update_body`, `update_bodytemp`, effects) | 11.8% |
| field processing (`map::process_fields`; blood from dog/zombie fights) | 8.0% |
| player's visible-monster check (`game::mon_info_update`) | 7.1% |
| item processing | 2.5% |
| weather | 1.3% |
| map caches, sounds, scent, NPCs/overmap, the wait activity, autosave | < 1.5% together |
| other | 2.8% |

Monster turns are about 64% of the turn.

**`PARROT_AT_DANGER`** is the largest single item.
- All three monster types have it with cooldown 0.
- Every turn, each monster scans every creature it can reach and draws `one_in(20)` for each.
  That is O(monsters²) random draws per turn: about 22,000 with 150 monsters.
- The draws are part of the RNG stream, so an exact change can't remove them.
- Drawing once per monster instead of once per candidate would save most of this 15%, but it
  changes behaviour and the RNG stream. That needs a decision, so it isn't done here.

**RNG overhead.** Each draw also pays in `rng_get_engine()`: the background-load watch (an
atomic in a function-local static), the recording and tracing checks, and the engine's static
guard. That is about 3% of the turn together. Exact, but small.

**`Character::has_flag(json_flag)`** walks mutations, bionics, effects, body parts and martial
arts buffs. It is hot wherever it is asked per creature or per body part.

## Change: invisibility check in `Creature::sees` (exact)

`Creature::sees( map, Creature )` used to ask the observer's `has_flag( json_flag_TRUE_SEEING )`
before checking whether the critter is invisible or camouflaged at all. `game::mon_info_update`
asks the avatar about every monster every turn, so that flag walk ran 150 times per turn. That
was 38% of `mon_info_update`.

The critter-side checks now come first. Every operand is a pure `const` query, so only the cost
changes, not the result.

Equivalence:
- `bench_wait_digest` hashes every monster's type, position, hp and moves, the avatar's needs,
  the turn and the next random number after N hours of waiting with a fixed seed.
- With `--rng-seed 7` (2 h) and `--rng-seed 99` (8 h), the digest is the same before and after
  the change and between repeated runs, so both builds simulate the same world with the same
  RNG use.
- The new test `true_seeing_reveals_invisible_monsters` pins down invisibility with and without
  true seeing, in both directions.

Timing (`CATA_BENCH_ONLY=wait_8h_wall ./tests/cata_test --rng-seed 7 bench_turns`, 3 runs each,
interleaved, same simulated world):

| | before (285303dd) | after | change |
|---|---:|---:|---:|
| wall time, 8 h of waiting (s) | 30.16 (30.14–30.44) | 28.70 (28.32–29.55) | −4.8% |
| p50 ms per turn | 0.990 | 0.944 | −4.6% |
| p95 | 1.52 | 1.37 | −10% (noisy) |
| p99 | 2.10 | 2.04 | −3% |
| max | 34.99 | 35.77 | unchanged; a few 34–42 ms turns on both sides |

## Further exact candidates, not done here

- **Field-type comparisons in `map::monster_in_field` and `monster::is_immune_field`.** They
  compare against `field_type_str_id` constants, which resolve `string_id → int_id` on every
  comparison: about 3% of the turn.
  - Fix: resolve each constant to a `field_type_id` once per data load.
  - Owner: field code (`map_field.cpp`).
- **The avatar's `Character::has_flag` in `update_bodytemp` and `update_body`.** It runs once per
  body part or per need, every turn: about 1% of the turn.
  - Fix: hoist each call out of the per-part loop where the flag is the same for every part.
- **Max-turn spikes (34–42 ms) on both builds.** Not attributed in this run. Earlier
  measurement showed a random-NPC spawn costing 32–120 ms; see the bench notes in
  [BENCH_LATEST.md](BENCH_LATEST.md).
