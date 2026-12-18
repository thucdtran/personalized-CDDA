Callgrind: 1,674,462,895 Ir inside game::do_turn; census: 1 scene file(s).

| census op | census count | function | callgrind calls | match |
|---|---:|---|---:|---|
| sees_call | 75,478 | `Creature::sees(map const&, Creature const&) const` | 75,484 | 1.000x |
| sees_point | 46,043 | `Creature::sees(map const&, coords::coord_point_ob<tripoint, (coords::o` | 46,043 | exact |
| map_sees | 52,094 | `map::sees(coords::coord_point_ob<tripoint, (coords::origin)5, (coords:` | 52,094 | exact |
| path_route | 619 | `map::route(coords::coord_point_ob<tripoint, (coords::origin)5, (coords` | 619 | exact |
| monster_plan | 6,184 | `monster::plan(bool)` | 6,184 | exact |
| monster_move | 6,184 | `monster::move()` | 6,184 | exact |
| monster_step | 2,934 | `monster::move_to(coords::coord_point_ob<tripoint, (coords::origin)5, (` | 2,934 | exact |
| monster_process_turn | 8,537 | `monster::process_turn()` | 8,537 | exact |
| monster_melee | 472 | `monster::melee_attack(Creature&, float)` | 472 | exact |
| can_move_to | 99,000 | `monster::can_move_to(coords::coord_point_ob<tripoint, (coords::origin)` | 99,000 | exact |
| attitude_check | 11,675 | `monster::attitude_to(Creature const&) const` | 11,729 | 1.005x |
| reach_query | 13,238 | `creature_tracker::flood_fill_zone(Creature const&)` | 13,238 | exact |
| rng_draw | 714,776 | `rng_get_engine()` | 3,066,197 | 4.290x |
| rng_item_seed | 1,103 | `rng_item_seed()` | 1,237,573 | 1122.006x |
| creature_in_field | 14,786 | `map::creature_in_field(Creature&)` | 14,786 | exact |
| field_submap | 1,393 | `map::process_fields_in_submap(submap*, coords::coord_point_ob<tripoint` | 1,393 | exact |
| scent_update | 65 | `scent_map::update(coords::coord_point_ob<tripoint, (coords::origin)5, ` | 65 | exact |
| sound_event | 2,410 | `sounds::sound(coords::coord_point_ob<tripoint, (coords::origin)5, (coo` | 2,410 | exact |
| sound_heard_check | 64,904 | `monster::hear_sound(coords::coord_point_ob<tripoint, (coords::origin)5` | 64,904 | exact |
| eoc_activate | 1,460 | `effect_on_condition::activate(dialogue&, bool) const` | 1,462 | 1.001x |
| character_update_body | 65 | `Character::update_body(time_point const&, time_point const&)` | 65 | exact |
| item_process_call | 893 | `item::process(map&, Character*, coords::coord_point_ob<tripoint, (coor` | 923 | 1.034x |
| activity_turn | 64 | `player_activity::do_turn(Character&)` | 64 | exact |
| mon_info_update | 130 | `game::mon_info_update()` | 130 | exact |
| timed_event | 65 | `timed_event_manager::process()` | 65 | exact |

| function (inclusive, inside do_turn) | Ir | share |
|---|---:|---:|
| `(anonymous namespace)::monmove()` | 1,303,008,214 | 77.8% |
| `monster::plan(bool)` | 322,252,041 | 19.2% |
| `monster::move()` | 732,495,799 | 43.7% |
| `creature_tracker::flood_fill_zone(Creature const&)` | 87,201,074 | 5.2% |
| `Creature::sees(map const&, Creature const&) const` | 180,596,022 | 10.8% |
| `map::route(coords::coord_point_ob<tripoint, (coords::origin)5, (coords::scale)0>` | 194,100,490 | 11.6% |
| `monster::process_turn()` | 68,853,014 | 4.1% |
| `map::process_fields()` | 13,038,011 | 0.8% |
| `map::process_items()` | 4,222,277 | 0.3% |
| `map::build_map_cache(int, bool)` | 114,202,505 | 6.8% |
| `sounds::process_sounds()` | 53,322,380 | 3.2% |
| `scent_map::update(coords::coord_point_ob<tripoint, (coords::origin)5, (coords::s` | 17,155,232 | 1.0% |
| `Character::process_turn()` | 8,691,196 | 0.5% |
| `Character::update_body(time_point const&, time_point const&)` | 12,504,223 | 0.7% |
| `map::vehmove()` | 903,484 | 0.1% |
| `rng_get_engine()` | 53,608,200 | 3.2% |
| `operator new(unsigned long)` | 56,818,863 | 3.4% |
| `game::mon_info_update()` | 30,923,012 | 1.8% |

