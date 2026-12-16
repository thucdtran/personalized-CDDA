# Per-turn item processing: findings and measurements

Branch `claude/perf-item-processing`. Release build with frame pointers, 4 cores,
noisy shared machine. Medians of 3 alternating runs; "old" is
`CATA_NO_ITEM_FASTPATH=1` (original code), "new" is the default.

| probe (ms per turn unless noted) | old | new | new/old |
|---|---|---|---|
| `get_heat_radiation`, one uncached call, no fire nearby (us) | 2.13 | 0.86 | 0.40 |
| `get_heat_radiation`, one uncached call, next to fires (us) | 2.21 | 0.91 | 0.41 |
| process_items, 20k food in stashes over the bubble | 0.168 | 0.093 | 0.55 |
| process_items, 300 killed-zombie corpses spread out | 0.100 | 0.069 | 0.69 |
| process_items, 300 corpses + 6 fires | 0.100 | 0.069 | 0.69 |
| process_items, 20k food + 300 corpses + 6 fires | 0.177 | 0.112 | 0.63 |
| process_items, N killed corpses, N=25/100/400 | 0.0062/0.0065/0.0136 | 0.0037/0.0041/0.0096 | 0.60-0.72, k 0.27 -> 0.34 |
| process_items, N fridges x 20 apples + N lamps, N=25/100/400 | 0.014/0.068/0.495 | 0.010/0.052/0.435 | 0.75-0.88, k 1.29 -> 1.35 |
| game::do_turn, N apples loose, N=1k/4k/16k | 0.218/0.161/0.225 | 0.207/0.135/0.171 | 0.95/0.84/0.76 |
| dense tiles (16k apples loose / in bags / in van; 1.6k corpses) | 0.008-0.013 | same | ~1.0 |

The fixes are constant-factor; no exponent changed meaningfully.
The dense cases don't change because there items rarely need a temperature
update (once per 10 minutes each), so the heat scan isn't on their path.

## Where the time goes

* `process_temperature_rot` -> `weather_manager::get_temperature` ->
  `get_heat_radiation` (a 13x13 tile scan) was the largest single cost of
  `map::process_items` in every scene with spread-out items (~30-40%). The
  rest is memory-bound bookkeeping (`active_item_cache::get_for_processing`
  touching hash/list nodes and shared_ptr control blocks) and per-item flag
  checks.
* **59 comestible types have NaN specific heat** (they list no materials,
  so item_factory divides 0 by 0): gum, nic_gum, cig, cigar, handrolled_cig,
  joint, tobacco, chaw, ecig, chicken_fried, mre_*_cake/pudding, royal_jelly,
  nectar, bleach, lye, ether, many chem_*, venoms, eyedrops, nyquil/dayquil,
  etc. Their specific energy is NaN, so the "checked less than 10 minutes ago"
  gate in `process_temperature_rot` never holds and they run the full update
  (including the heat scan) every time they are processed. In a submap with
  few active items that is every turn. Not fixed: giving them materials or
  a fallback specific heat changes their temperatures and HOT/COLD flags.
* Appliances: every appliance is a vehicle, processed every turn
  (part-list ranges, `get_for_processing`, recharge lookup per cargo part).
  ~1 us per appliance per turn; superlinear (k~1.3) from cache misses.
* Carried items: every carried item is processed every turn (recursive);
  ~25-60 ns per item, k~1.3.
