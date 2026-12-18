Callgrind: 1,242,398,245 Ir inside game::do_turn; census: 3 scene file(s).

| census op | census count | function | callgrind calls | match |
|---|---:|---|---:|---|
| sees_call | 5,399 | `Creature::sees(map const&, Creature const&) const` | 5,405 | 1.001x |
| sees_point | 3,063 | `Creature::sees(map const&, coords::coord_point_ob<tripoint, (coords::o` | 3,063 | exact |
| map_sees | 58 | `map::sees(coords::coord_point_ob<tripoint, (coords::origin)5, (coords:` | 58 | exact |
| monster_plan | 1,437 | `monster::plan(bool)` | 1,437 | exact |
| monster_move | 1,437 | `monster::move()` | 1,437 | exact |
| monster_step | 1,045 | `monster::move_to(coords::coord_point_ob<tripoint, (coords::origin)5, (` | 1,045 | exact |
| monster_process_turn | 1,080 | `monster::process_turn()` | 1,080 | exact |
| can_move_to | 15,824 | `monster::can_move_to(coords::coord_point_ob<tripoint, (coords::origin)` | 15,824 | exact |
| attitude_check | 684 | `monster::attitude_to(Creature const&) const` | 761 | 1.113x |
| reach_query | 1,867 | `creature_tracker::flood_fill_zone(Creature const&)` | 1,867 | exact |
| rng_draw | 100,343 | `rng_get_engine()` | 2,298,115 | 22.903x |
| rng_item_seed | 2 | `rng_item_seed()` | 1,228,534 | 614267.000x |
| creature_in_field | 2,607 | `map::creature_in_field(Creature&)` | 2,607 | exact |
| field_submap | 629 | `map::process_fields_in_submap(submap*, coords::coord_point_ob<tripoint` | 629 | exact |
| scent_update | 90 | `scent_map::update(coords::coord_point_ob<tripoint, (coords::origin)5, ` | 90 | exact |
| sound_event | 9 | `sounds::sound(coords::coord_point_ob<tripoint, (coords::origin)5, (coo` | 9 | exact |
| sound_heard_check | 40 | `monster::hear_sound(coords::coord_point_ob<tripoint, (coords::origin)5` | 40 | exact |
| eoc_activate | 95 | `effect_on_condition::activate(dialogue&, bool) const` | 98 | 1.032x |
| seen_cache_build | 27 | `map::build_seen_cache(coords::coord_point_ob<tripoint, (coords::origin` | 37 | 1.370x |
| character_update_body | 90 | `Character::update_body(time_point const&, time_point const&)` | 90 | exact |
| item_process_call | 90 | `item::process(map&, Character*, coords::coord_point_ob<tripoint, (coor` | 90 | exact |
| mon_info_update | 180 | `game::mon_info_update()` | 180 | exact |
| timed_event | 90 | `timed_event_manager::process()` | 90 | exact |

| function (inclusive, inside do_turn) | Ir | share |
|---|---:|---:|
| `(anonymous namespace)::monmove()` | 367,672,661 | 29.6% |
| `monster::plan(bool)` | 270,020,628 | 21.7% |
| `monster::move()` | 71,188,195 | 5.7% |
| `creature_tracker::flood_fill_zone(Creature const&)` | 247,872,179 | 20.0% |
| `Creature::sees(map const&, Creature const&) const` | 39,769,816 | 3.2% |
| `monster::process_turn()` | 1,920,188 | 0.2% |
| `map::process_fields()` | 54,059,097 | 4.4% |
| `map::process_items()` | 87,570 | 0.0% |
| `map::build_map_cache(int, bool)` | 638,762,892 | 51.4% |
| `sounds::process_sounds()` | 148,532 | 0.0% |
| `scent_map::update(coords::coord_point_ob<tripoint, (coords::origin)5, (coords::s` | 25,870,635 | 2.1% |
| `Character::process_turn()` | 15,576,955 | 1.3% |
| `Character::update_body(time_point const&, time_point const&)` | 10,636,922 | 0.9% |
| `map::vehmove()` | 1,234,967 | 0.1% |
| `rng_get_engine()` | 7,525,725 | 0.6% |
| `operator new(unsigned long)` | 7,355,911 | 0.6% |
| `game::mon_info_update()` | 37,213,867 | 3.0% |

