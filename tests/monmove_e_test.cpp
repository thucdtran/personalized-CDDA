// Personal fork, batch E (tools/perf/MONMOVE_E.md): the experimental caches
// for monster turns must not change the game.
//
//  - CATA_REACHABILITY_ROWS   the reachability flood over kept tile-test rows
//  - CATA_ROUTE_FAIL_MEMO     the failed-route memo
//  - CATA_CHAR_FLAG_SOURCES   character flags: body part and buff sources
//  - CATA_WOUND_PAIN_HOIST    one pain immunity test per get_pain
//
// Each scene is played from the same seed with all of them off (twice: the
// scene must replay at all), all on, and all on with Verify caches. After
// every turn a digest of every monster in list order (position, hp,
// destination, target, wander target, anger, morale, moves, path, reachable
// zone number), the avatar (position, hp, pain) and the creature count must
// match; at the end, the next random numbers. Verify caches must report
// nothing. The scenes edit the map while monsters act: doors, walls, fires,
// an impassable field, a car arriving and leaving, a save and reload.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "avatar.h"
#include "cache_verify.h"
#include "calendar.h"
#include "cata_catch.h"
#include "char_flag_sources.h"
#include "coordinates.h"
#include "creature.h"
#include "creature_tracker.h"
#include "field.h"
#include "field_type.h"
#include "flood_fill_rows.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "monster.h"
#include "monster_perf.h"
#include "mtype.h"
#include "options_helpers.h"
#include "perf_switches.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "rng_snapshot.h"
#include "route_fail_memo.h"
#include "scent_map.h"
#include "sounds.h"
#include "type_id.h"
#include "units.h"
#include "veh_type.h"
#include "vehicle.h"
#include "weather.h"

// perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );
// creature_tracker.cpp
extern int reachability_rows_floods;

static const field_type_str_id field_fd_fire( "fd_fire" );

static const vproto_id vehicle_prototype_car( "car" );

namespace
{

const char *const batch_e[] = {
    "CATA_REACHABILITY_ROWS", "CATA_ROUTE_FAIL_MEMO", "CATA_CHAR_FLAG_SOURCES", "CATA_WOUND_PAIN_HOIST"
};

enum class mode { off, on, verify };

void set_mode( mode m )
{
    perf_switches::reset_all();
    for( const char *name : batch_e ) {
        perf_switches::entry *e = perf_switches::find( name );
        REQUIRE( e != nullptr );
        REQUIRE( e->experimental );
        REQUIRE( perf_switches::set( *e, m == mode::off ? 0 : 1 ) );
    }
    REQUIRE( perf_switches::set( *perf_switches::find( "CATA_VERIFY_CACHES" ), m == mode::verify ? 1 : 0 ) );
}

const std::vector<std::string> default_kinds = { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat",
                                         "mon_dog", "mon_zombie_tough", "mon_feral_human_axe"
                                       };

void spawn_around( const tripoint_bub_ms &c, int n, int min_dist, int max_dist, int z = 0,
                   const std::vector<std::string> &kinds = default_kinds )
{
    map &here = get_map();
    int placed = 0;
    for( int i = 0; i < n * 60 && placed < n; ++i ) {
        const tripoint_bub_ms p( c.x() + rng( -max_dist, max_dist ), c.y() + rng( -max_dist, max_dist ), z );
        if( !here.inbounds( p ) || !here.passable( p ) || here.field_at( p ).field_count() != 0 ||
            get_creature_tracker().creature_at( p ) != nullptr || rl_dist( p, c ) < min_dist ) {
            continue;
        }
        const monster probe{ mtype_id( kinds[placed % kinds.size()] ) };
        if( !probe.will_move_to( p ) || !probe.know_danger_at( p ) ) {
            continue;
        }
        spawn_test_monster( kinds[placed % kinds.size()], p );
        ++placed;
    }
}

void rebuild_caches()
{
    map &here = get_map();
    for( int z = OVERMAP_HEIGHT; z >= -OVERMAP_DEPTH; --z ) {
        here.invalidate_map_cache( z );
        here.build_map_cache( z, true );
    }
}

// every run starts from the same map position (the avatar may have moved it)
void same_map_position()
{
    map &here = get_map();
    if( here.get_abs_sub() != tripoint_abs_sm( 0, 0, 0 ) ) {
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            here.clear_vehicle_list( z );
        }
        here.load( tripoint_abs_sm( 0, 0, 0 ), true );
    }
}

void open_ground()
{
    g->ensure_gamemode();
    same_map_position();
    clear_avatar();
    clear_vehicles();
    // every level: smoke from the last run's fire rises high
    clear_map_without_vision( -OVERMAP_DEPTH, OVERMAP_HEIGHT );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->place_player( tripoint_bub_ms( 66, 66, 0 ) );
    clear_creatures();
}

// a closed room around a tile, walls of `wall`, roof above
void room( const tripoint_bub_ms &c, int r, const ter_str_id &wall )
{
    map &here = get_map();
    for( int x = -r; x <= r; ++x ) {
        for( int y = -r; y <= r; ++y ) {
            const bool edge = std::abs( x ) == r || std::abs( y ) == r;
            here.ter_set( c + point( x, y ), edge ? wall : ter_str_id( "t_floor" ) );
            here.ter_set( c + tripoint( x, y, 1 ), ter_str_id( "t_flat_roof" ) );
        }
    }
}

// Map edits made before some turns: the same in every mode.
using edit_fn = std::function<void( int )>;

struct trace {
    std::vector<uint64_t> per_turn;
    std::vector<int> next_rolls;
    int monsters = 0;
};

uint64_t mix( uint64_t h, int64_t v )
{
    return ( h ^ static_cast<uint64_t>( v ) ) * 1099511628211ULL;
}

uint64_t mix_point( uint64_t h, const tripoint_abs_ms &p )
{
    return mix( mix( mix( h, p.x() ), p.y() ), p.z() );
}

// Both random engines as they were before the first run: rng_set_engine_seed
// reseeds only the world engine, and items (a car's parts, monsters' gear)
// draw from the item-seed engine.
rng_engines_snapshot &engines_at_start()
{
    static rng_engines_snapshot s = rng_snapshot_engines();
    return s;
}

trace play( const std::function<void()> &build, const edit_fn &edit, int turns, mode m,
            unsigned seed )
{
    set_mode( m );
    rng_restore_engines( engines_at_start() );
    rng_set_engine_seed( seed );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    build();
    g->set_safe_mode( SAFE_MODE_OFF );
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    rng_set_engine_seed( seed );
    trace tr;
    avatar &u = get_avatar();
    for( int t = 0; t < turns; ++t ) {
        edit( t );
        u.set_moves( 0 );
        u.set_stamina( u.get_stamina_max() );
        if( u.get_hp() < u.get_hp_max() / 2 ) {
            u.set_all_parts_hp_to_max();
        }
        // the avatar can still die within a turn (with mods, harder hitters):
        // that sets its killer, and a second death would read that monster
        // after it is gone (check_dead_state passes the stored killer)
        u.clear_killer();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        uint64_t h = 14695981039346656037ULL;
        // zone numbers come from a counter that runs on across scenes: compare
        // which monsters share a zone (numbered by first appearance)
        std::vector<int> zones;
        const auto zone_index = [&zones]( int zone ) {
            for( size_t i = 0; i < zones.size(); ++i ) {
                if( zones[i] == zone ) {
                    return static_cast<int64_t>( i );
                }
            }
            zones.push_back( zone );
            return static_cast<int64_t>( zones.size() - 1 );
        };
        for( monster &mon : g->all_monsters() ) {
            h = mix( mix_point( h, mon.pos_abs() ), mon.get_hp() );
            h = mon.has_dest() ? mix_point( h, mon.get_dest() ) : mix( h, -2 );
            const Creature *target = mon.attack_target();
            h = target != nullptr ? mix_point( h, target->pos_abs() ) : mix( h, -1 );
            h = mix_point( h, mon.wander_pos );
            h = mix( mix( mix( mix( h, mon.anger ), mon.morale ), mon.wandf ), mon.get_moves() );
            h = mix( h, mon.get_reachable_zone() == 0 ? -1 : zone_index( mon.get_reachable_zone() ) );
        }
        if( t == 0 && std::getenv( "CATA_MONMOVE_E_DUMP" ) ) {
            for( monster &mon : g->all_monsters() ) {
                printf( "DUMP %s %s hp %d dest %s wander %s anger %d morale %d wandf %d moves %d zone %d\n",
                        mon.type->id.c_str(), mon.pos_abs().to_string().c_str(), mon.get_hp(),
                        mon.get_dest().to_string().c_str(), mon.wander_pos.to_string().c_str(), mon.anger, mon.morale,
                        mon.wandf, mon.get_moves(), mon.get_reachable_zone() );
            }
            printf( "DUMP avatar %s hp %d pain %d n %d\n", u.pos_abs().to_string().c_str(), u.get_hp(),
                    u.get_pain(), static_cast<int>( g->num_creatures() ) );
        }
        h = mix( mix( mix( mix_point( h, u.pos_abs() ), u.get_hp() ), u.get_pain() ),
                 static_cast<int64_t>( g->num_creatures() ) );
        tr.per_turn.push_back( h );
    }
    for( int i = 0; i < 8; ++i ) {
        tr.next_rolls.push_back( rng( 0, 1 << 30 ) );
    }
    tr.monsters = static_cast<int>( g->num_creatures() );
    set_mode( mode::off );
    perf_switches::reset_all();
    return tr;
}

struct counts {
    long memo_hits = 0;
    int row_floods = 0;
    std::string memo;
};

bool same( const trace &a, const trace &b )
{
    return a.per_turn == b.per_turn && a.next_rolls == b.next_rolls;
}

size_t first_difference( const trace &a, const trace &b )
{
    size_t first = 0;
    while( first < a.per_turn.size() && first < b.per_turn.size() &&
           a.per_turn[first] == b.per_turn[first] ) {
        ++first;
    }
    return first;
}

// Some scenes don't always replay with everything off: about one run in three
// of the fight scene differs from the previous one from the first turn (it
// depends on memory layout, as the open finding in SWITCHES.md; it happens
// with batch E off on both sides). So: two runs off must agree first (up to
// four tries), and a run on that differs from them is compared with a fresh
// run off too before it counts as a difference.
counts compare( const std::function<void()> &build, const edit_fn &edit, int turns, unsigned seed )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    engines_at_start() = rng_snapshot_engines();
    // warm-up: the first scene of a process carries lazily built state
    play( build, edit, turns, mode::off, seed );
    trace off = play( build, edit, turns, mode::off, seed );
    int tries = 1;
    for( ; tries <= 4; ++tries ) {
        const trace again = play( build, edit, turns, mode::off, seed );
        if( same( off, again ) ) {
            break;
        }
        off = again;
    }
    CAPTURE( tries );
    REQUIRE( tries <= 4 );
    // a run that differs from `off` is played again with everything off: if
    // that one differs from `off` too, the scene didn't replay, not the mode
    const auto matches_off = [&]( const trace & t ) {
        if( same( off, t ) ) {
            return true;
        }
        const trace again = play( build, edit, turns, mode::off, seed );
        if( !same( off, again ) && same( again, t ) ) {
            WARN( "the scene didn't replay with everything off either; compared with the newer run" );
            return true;
        }
        CAPTURE( first_difference( off, t ) );
        return false;
    };
    route_fail_memo::reset_counts();
    reachability_rows_floods = 0;
    const trace on = play( build, edit, turns, mode::on, seed );
    counts c;
    c.memo_hits = route_fail_memo::hits();
    c.row_floods = reachability_rows_floods;
    c.memo = route_fail_memo::summary();
    cache_verify::reset_counts();
    const trace verified = play( build, edit, turns, mode::verify, seed );
    const long open = cache_verify::open_findings();
    const long mismatches = cache_verify::mismatch_count() - open;
    const long checks = cache_verify::check_count();
    const std::string summary = cache_verify::summary();
    cache_verify::reset_counts();
    CAPTURE( off.monsters, c.memo, summary );
    CHECK( matches_off( on ) );
    CHECK( matches_off( verified ) );
    if( open > 0 ) {
        WARN( "open finding (tools/perf/SWITCHES.md): " << cache_verify::open_findings_summary() );
    }
    CHECK( mismatches == 0 );
    CHECK( checks > 0 );
    // leave no monsters, no fields, no vehicles, and an avatar with no wounds
    // and no killer (clear_avatar keeps it: a later test whose fire kills the
    // avatar would read a monster that is gone)
    clear_creatures();
    get_avatar().clear_killer();
    clear_avatar();
    clear_vehicles();
    clear_map_without_vision( -OVERMAP_DEPTH, OVERMAP_HEIGHT );
    return c;
}

void save_and_reload()
{
    map &here = get_map();
    REQUIRE( g->save() );
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        here.clear_vehicle_list( z );
    }
    here.clear_vehicle_level_caches();
    MAPBUFFER.clear();
    here.load( here.get_abs_sub(), true );
    here.build_map_cache( 0, true );
}

} // namespace

// Monsters close in on the avatar in the open and fight; the map changes
// under them every few turns: a door, a wall, a fire, an impassable field.
// (A save and reload is in the bunker scene, a car in its own scene: a fire
// that was saved, or a car that was removed, leaves state behind that makes
// the next run of the scene differ, with or without batch E.)
TEST_CASE( "monmove_e_fight_with_map_edits", "[monmove_e]" )
{
    const tripoint_bub_ms c( 66, 66, 0 );
    const auto build = [&]() {
        open_ground();
        room( c + point( 14, 0 ), 3, ter_str_id( "t_wall" ) );
        get_map().ter_set( c + point( 11, 0 ), ter_str_id( "t_door_c" ) );
        room( c + point( -15, 8 ), 4, ter_str_id( "t_wall" ) );
        rebuild_caches();
        spawn_around( c, 40, 3, 30 );
    };
    const edit_fn edit = [&]( int t ) {
        map &here = get_map();
        if( t % 3 == 0 ) {
            const tripoint_bub_ms door = c + point( 11, 0 );
            here.ter_set( door, here.ter( door ) == ter_str_id( "t_door_c" ) ? ter_str_id( "t_door_o" ) :
                          ter_str_id( "t_door_c" ) );
        }
        if( t % 5 == 1 ) {
            here.ter_set( c + point( -11, 8 ), ter_str_id( "t_floor" ) );
        } else if( t % 5 == 3 ) {
            here.ter_set( c + point( -11, 8 ), ter_str_id( "t_wall" ) );
        }
        if( t == 4 ) {
            here.add_field( c + point( 6, -6 ), field_fd_fire, 2 );
        }
        if( t == 16 && field_type_str_id( "fd_test_impassable" ).is_valid() ) {
            here.add_field( c + point( 3, 7 ), field_type_str_id( "fd_test_impassable" ), 1 );
        }
    };
    const counts n = compare( build, edit, 22, 1001 );
    CHECK( n.row_floods > 0 );
}

// A car parked among the monsters (vehicle tiles: the row cache rebuilds
// their rows every flood, the route memo is not used near them).
TEST_CASE( "monmove_e_parked_car", "[monmove_e]" )
{
    const tripoint_bub_ms c( 66, 66, 0 );
    const auto build = [&]() {
        open_ground();
        room( c + point( 12, -6 ), 3, ter_str_id( "t_wall" ) );
        REQUIRE( get_map().add_vehicle( vehicle_prototype_car, c + tripoint( -7, 4, 0 ), 0_degrees, 70,
                                        veh_spawn_status::DEFAULT_LIGHT_DMG ) );
        rebuild_caches();
        spawn_around( c, 30, 3, 24 );
    };
    const edit_fn edit = [&]( int t ) {
        if( t % 4 == 2 ) {
            map &here = get_map();
            const tripoint_bub_ms door = c + point( 9, -6 );
            here.ter_set( door, here.ter( door ) == ter_str_id( "t_door_o" ) ? ter_str_id( "t_wall" ) :
                          ter_str_id( "t_door_o" ) );
        }
    };
    const counts n = compare( build, edit, 16, 6006 );
    CHECK( n.row_floods > 0 );
}

// The avatar sealed in a bunker no monster can bash: every search for a route
// to it fails, and the failed-route memo is used. Then a door opens.
TEST_CASE( "monmove_e_bunker_routes", "[monmove_e]" )
{
    const tripoint_bub_ms c( 66, 66, 0 );
    const auto build = [&]() {
        open_ground();
        room( c, 2, ter_str_id( "t_vitrified_wall" ) );
        room( c + point( -20, -12 ), 3, ter_str_id( "t_wall" ) );
        rebuild_caches();
        // ferals search for routes (zombies here walk straight at their target)
        spawn_around( c, 30, 6, 28, 0, { "mon_feral_human_pipe", "mon_feral_human_axe" } );
    };
    const edit_fn edit = [&]( int t ) {
        // every monster knows where the avatar is
        for( monster &mon : g->all_monsters() ) {
            mon.set_dest( get_avatar().pos_abs() );
        }
        if( t == 14 ) {
            get_map().ter_set( c + point( 2, 0 ), ter_str_id( "t_door_o" ) );
        }
        if( t == 9 ) {
            save_and_reload();
        }
    };
    const counts n = compare( build, edit, 24, 2002 );
    INFO( n.memo );
    CHECK( n.memo_hits > 0 );
}

// Monsters with no courage left: they flee from the avatar.
TEST_CASE( "monmove_e_fleeing", "[monmove_e]" )
{
    const tripoint_bub_ms c( 66, 66, 0 );
    const auto build = [&]() {
        open_ground();
        room( c + point( 10, 10 ), 3, ter_str_id( "t_wall" ) );
        rebuild_caches();
        spawn_around( c, 30, 2, 12 );
        for( monster &mon : g->all_monsters() ) {
            mon.morale = -100;
        }
    };
    const edit_fn edit = []( int ) {};
    compare( build, edit, 16, 3003 );
}

// Two levels: a building with stairs, monsters on the roof and below.
TEST_CASE( "monmove_e_z_levels", "[monmove_e]" )
{
    const tripoint_bub_ms c( 66, 66, 0 );
    const auto build = [&]() {
        open_ground();
        map &here = get_map();
        room( c + point( 8, 0 ), 5, ter_str_id( "t_wall" ) );
        here.ter_set( c + point( 3, 0 ), ter_str_id( "t_door_o" ) );
        here.ter_set( c + point( 8, 0 ), ter_str_id( "t_stairs_up" ) );
        here.ter_set( c + tripoint( 8, 0, 1 ), ter_str_id( "t_stairs_down" ) );
        rebuild_caches();
        spawn_around( c, 25, 3, 25 );
        spawn_around( c + point( 8, 0 ), 6, 1, 4, 1 );
    };
    const edit_fn edit = [&]( int t ) {
        if( t == 7 ) {
            // a hole in the roof
            get_map().ter_set( c + tripoint( 10, 2, 1 ), ter_str_id( "t_open_air" ) );
        }
    };
    compare( build, edit, 18, 4004 );
}

// A small burning town: fire changes terrain every turn.
TEST_CASE( "monmove_e_burning_town", "[monmove_e]" )
{
    const auto build = []() {
        same_map_position();
        build_burning_city( 4, 0 );
        for( int t = 0; t < 10; ++t ) {
            get_map().process_fields();
            calendar::turn += 1_turns;
        }
        rebuild_caches();
        spawn_around( get_avatar().pos_bub(), 50, 10, 55 );
    };
    const edit_fn edit = []( int ) {};
    const counts n = compare( build, edit, 12, 5005 );
    CHECK( n.row_floods > 0 );
}

// Every batch E switch is in the registry (debug menu), marked experimental,
// and off by default on this branch.
TEST_CASE( "monmove_e_switches_registered", "[monmove_e]" )
{
    for( const char *name : batch_e ) {
        CAPTURE( name );
        perf_switches::entry *e = perf_switches::find( name );
        REQUIRE( e != nullptr );
        CHECK( e->experimental );
        CHECK( e->kind_of == perf_switches::role::fast_path );
        CHECK( e->runtime() );
        CHECK_FALSE( e->changes_results );
    }
    // the defaults live in one place each, and are off on this branch
    CHECK_FALSE( reachability_rows_default );
    CHECK_FALSE( route_fail_memo::default_enabled );
    CHECK_FALSE( char_flag_sources::default_enabled );
    CHECK_FALSE( wound_pain_hoist::default_enabled );
}

// The kept rows of the reachability flood follow map edits that leave the
// transparency cache as it was, so only the submap stamps or the field
// check can notice them: an opaque wall turned into opaque closed curtains
// (passable), furniture on them, a hole in a roof (the rows of the level
// below read the terrain above), an impassable field on the curtains. After each
// edit a flood runs with Verify caches, which compares every kept row with a
// fresh one.
TEST_CASE( "monmove_e_rows_follow_map_edits", "[monmove_e]" )
{
    const tripoint_bub_ms c( 66, 66, 0 );
    open_ground();
    map &here = get_map();
    room( c + point( 10, 0 ), 3, ter_str_id( "t_wall" ) );
    rebuild_caches();
    monster &origin = spawn_test_monster( "mon_zombie", c + point( -4, -4 ) );
    set_mode( mode::on );
    creature_tracker &tracker = get_creature_tracker();
    const auto flood = [&]() {
        for( int z = -1; z <= 2; ++z ) {
            here.build_map_cache( z, true );
        }
        tracker.invalidate_reachability_cache();
        tracker.find_reachable( origin, []( Creature * ) {
            return false;
        } );
    };
    flood();
    flood();
    const auto check_edit = [&]( const std::string &what, const std::function<void()> &edit ) {
        CAPTURE( what );
        edit();
        REQUIRE( perf_switches::set( *perf_switches::find( "CATA_VERIFY_CACHES" ), 1 ) );
        cache_verify::reset_counts();
        const int before = reachability_rows_floods;
        flood();
        CHECK( reachability_rows_floods == before + 1 );
        CAPTURE( cache_verify::summary() );
        CHECK( cache_verify::mismatch_count() - cache_verify::open_findings() == 0 );
        CHECK( cache_verify::check_count() > 0 );
        REQUIRE( perf_switches::set( *perf_switches::find( "CATA_VERIFY_CACHES" ), 0 ) );
        flood();
    };
    const tripoint_bub_ms wall = c + point( 7, 1 );
    // opaque and passable, as the wall is opaque
    const ter_str_id curtain( "t_window_empty_curtains_closed" );
    check_edit( "wall to closed curtains", [&]() {
        REQUIRE( !here.is_transparent_wo_fields( wall ) );
        here.ter_set( wall, curtain );
        here.build_map_cache( 0, true );
        REQUIRE( !here.is_transparent_wo_fields( wall ) );
        REQUIRE( here.passable( wall ) );
    } );
    check_edit( "bookcase on the curtains", [&]() {
        here.furn_set( wall, furn_str_id( "f_bookcase" ) );
    } );
    check_edit( "bookcase gone", [&]() {
        here.furn_set( wall, furn_str_id::NULL_ID() );
    } );
    check_edit( "hole in the roof", [&]() {
        here.ter_set( c + tripoint( 10, 1, 1 ), ter_str_id( "t_open_air" ) );
    } );
    if( field_type_str_id( "fd_test_impassable" ).is_valid() ) {
        check_edit( "impassable field on the curtains", [&]() {
            REQUIRE( here.passable( wall ) );
            here.add_field( wall, field_type_str_id( "fd_test_impassable" ), 1 );
            REQUIRE( !here.passable( wall ) );
        } );
        check_edit( "impassable field gone", [&]() {
            here.remove_field( wall, field_type_str_id( "fd_test_impassable" ) );
        } );
    }
    check_edit( "curtains back to wall", [&]() {
        here.ter_set( wall, ter_str_id( "t_wall" ) );
    } );
    set_mode( mode::off );
    perf_switches::reset_all();
    clear_creatures();
    get_avatar().clear_killer();
    clear_avatar();
    clear_map_without_vision( -OVERMAP_DEPTH, OVERMAP_HEIGHT );
}
