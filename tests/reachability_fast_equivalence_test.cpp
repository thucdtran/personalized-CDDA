// Personal fork: the reachability flood's fast tile test (creature_tracker.cpp,
// fast_flood_predicate, switch reachability_fast_predicate) must give exactly
// what the original per-tile map calls give: the same zones, the same
// creatures in each zone in the same order (grouped by faction in the same
// order), and therefore the same game.
//
// 1. Lists: in a burning city and a quiet monster-heavy scene, over many game
//    turns, every creature's zone list is built with the original test and
//    with the fast one, from scratch, and compared entry by entry.
// 2. Game: the same scene from the same seed is played for a number of turns
//    with the original test and with the fast one; monster positions, hp and
//    attack targets after every turn, and the next random numbers at the end,
//    must match. A second run with the original test checks that the scene is
//    reproducible at all, so a mismatch means something.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature.h"
#include "creature_tracker.h"
#include "field.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "type_id.h"
#include "weather.h"

// creature_tracker.cpp
extern bool reachability_fast_predicate;
// perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );

namespace
{

const std::vector<std::string> kinds = { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat",
                                         "mon_dog", "mon_zombie_tough", "mon_chicken"
                                       };

void spawn_monsters( int n )
{
    map &here = get_map();
    int placed = 0;
    for( int i = 0; i < n * 40 && placed < n; ++i ) {
        const tripoint_bub_ms p( rng( 5, MAPSIZE_X - 6 ), rng( 5, MAPSIZE_Y - 6 ), rng( 0, 1 ) );
        if( !here.passable( p ) || here.field_at( p ).field_count() != 0 ||
            get_creature_tracker().creature_at( p ) != nullptr ||
            rl_dist( p, get_avatar().pos_bub() ) < 10 ) {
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

void burning_scene( int houses, int monsters, unsigned seed )
{
    build_burning_city( houses, 0 );
    rng_set_engine_seed( seed );
    for( int t = 0; t < 20; ++t ) {
        get_map().process_fields();
        calendar::turn += 1_turns;
    }
    rebuild_caches();
    spawn_monsters( monsters );
}

// closed roofed buildings with doors, stairs to a roof, open air
void quiet_scene( int monsters, unsigned seed )
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -2, 3 );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    rng_set_engine_seed( seed );
    map &here = get_map();
    for( int b = 0; b < 6; ++b ) {
        const tripoint_bub_ms c( 20 + ( b % 3 ) * 30, 25 + ( b / 3 ) * 50, 0 );
        for( int x = 0; x < 9; ++x ) {
            for( int y = 0; y < 9; ++y ) {
                const bool edge = x == 0 || y == 0 || x == 8 || y == 8;
                here.ter_set( c + point( x, y ), edge ? ter_str_id( "t_wall" ) : ter_str_id( "t_floor" ) );
                here.ter_set( c + tripoint( x, y, 1 ), ter_str_id( "t_flat_roof" ) );
            }
        }
        here.ter_set( c + point( 4, 0 ), b % 2 ? ter_str_id( "t_door_c" ) : ter_str_id( "t_door_o" ) );
        if( b == 1 ) {
            here.ter_set( c + point( 2, 2 ), ter_str_id( "t_ladder_up" ) );
            here.ter_set( c + tripoint( 2, 2, 1 ), ter_str_id( "t_ladder_down" ) );
        }
        if( b == 4 ) {
            here.ter_set( c + point( 4, 8 ), ter_str_id( "t_window" ) );
        }
    }
    rebuild_caches();
    spawn_monsters( monsters );
}

struct zone_snapshot {
    std::vector<std::vector<const Creature *>> lists;
    std::vector<int> zones;
};

// every creature asks in turn after an invalidation, as monster planning does
zone_snapshot query_all( const std::vector<Creature *> &creatures, const bool fast )
{
    reachability_fast_predicate = fast;
    creature_tracker &tracker = get_creature_tracker();
    tracker.invalidate_reachability_cache();
    zone_snapshot s;
    for( Creature *c : creatures ) {
        std::vector<const Creature *> list;
        tracker.for_each_reachable( *c, [&list]( Creature * other ) {
            list.push_back( other );
        } );
        s.lists.push_back( std::move( list ) );
    }
    for( Creature *c : creatures ) {
        // the sign flips with every invalidation; the numbers must match
        s.zones.push_back( std::abs( c->get_reachable_zone() ) );
    }
    reachability_fast_predicate = true;
    return s;
}

std::vector<Creature *> all_creatures()
{
    std::vector<Creature *> out;
    out.push_back( &get_avatar() );
    for( monster &m : g->all_monsters() ) {
        out.push_back( &m );
    }
    for( npc &n : g->all_npcs() ) {
        out.push_back( &n );
    }
    return out;
}

int compare_lists_over_turns( const int turns, const bool open_doors )
{
    avatar &u = get_avatar();
    int floods_compared = 0;
    for( int t = 0; t < turns; ++t ) {
        if( !u.activity ) {
            u.assign_activity( wait_activity_actor( time_duration::from_turns( turns + 5 ) ) );
        }
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        if( open_doors && t % 3 == 1 ) {
            // a door opening or closing joins or splits zones
            map &here = get_map();
            // As in play, a door doesn't close on a creature standing in it. A creature
            // left inside a closed door is in no zone; it keeps a stale zone number whose
            // sign then decides whether it floods again, so two queries an invalidation
            // apart differ in the original and the fast flood alike.
            const tripoint_bub_ms door( 20 + ( t % 3 ) * 30 + 4, 25, 0 );
            const bool closing = here.ter( door ) != ter_str_id( "t_door_c" );
            if( !closing || get_creature_tracker().creature_at<Creature>( door, true ) == nullptr ) {
                here.ter_set( door, closing ? ter_str_id( "t_door_c" ) : ter_str_id( "t_door_o" ) );
                rebuild_caches();
            }
        }
        const std::vector<Creature *> creatures = all_creatures();
        const zone_snapshot ref = query_all( creatures, false );
        const zone_snapshot fast = query_all( creatures, true );
        CAPTURE( t );
        REQUIRE( ref.lists.size() == fast.lists.size() );
        int mismatched = 0;
        for( size_t i = 0; i < ref.lists.size(); ++i ) {
            mismatched += ref.lists[i] != fast.lists[i];
        }
        CHECK( mismatched == 0 );
        CHECK( ref.zones == fast.zones );
        floods_compared += static_cast<int>( creatures.size() );
    }
    return floods_compared;
}

struct game_trace {
    std::vector<uint64_t> per_turn;
    std::vector<int> next_rolls;
    int monsters = 0;
};

uint64_t mix( uint64_t h, int64_t v )
{
    return ( h ^ static_cast<uint64_t>( v ) ) * 1099511628211ULL;
}

game_trace play( const std::function<void()> &build, const int turns, const bool fast,
                 const unsigned seed )
{
    reachability_fast_predicate = fast;
    // as determinism_test.cpp: state the harness carries between scenes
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
    game_trace tr;
    avatar &u = get_avatar();
    for( int t = 0; t < turns; ++t ) {
        // keep the avatar out of the input loop, and alive
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        std::vector<uint64_t> per_monster;
        for( monster &m : g->all_monsters() ) {
            const tripoint_abs_ms p = m.pos_abs();
            uint64_t h = 14695981039346656037ULL;
            h = mix( mix( mix( mix( h, p.x() ), p.y() ), p.z() ), m.get_hp() );
            const Creature *target = m.attack_target();
            if( target != nullptr ) {
                const tripoint_abs_ms tp = target->pos_abs();
                h = mix( mix( mix( h, tp.x() ), tp.y() ), tp.z() );
            } else {
                h = mix( h, -1 );
            }
            const tripoint_abs_ms w = m.wander_pos;
            h = mix( mix( mix( h, w.x() ), w.y() ), m.anger );
            per_monster.push_back( mix( h, m.morale ) );
        }
        std::sort( per_monster.begin(), per_monster.end() );
        uint64_t h = 14695981039346656037ULL;
        for( const uint64_t v : per_monster ) {
            h = mix( h, static_cast<int64_t>( v ) );
        }
        tr.per_turn.push_back( h );
    }
    for( int i = 0; i < 8; ++i ) {
        tr.next_rolls.push_back( rng( 0, 1 << 30 ) );
    }
    tr.monsters = static_cast<int>( g->num_creatures() );
    reachability_fast_predicate = true;
    return tr;
}

void compare_games( const std::function<void()> &build, const int turns, const unsigned seed )
{
    // warm-up: the first scene of a process carries lazily built state
    play( build, turns, false, seed );
    const game_trace ref = play( build, turns, false, seed );
    const game_trace ref2 = play( build, turns, false, seed );
    const game_trace fast = play( build, turns, true, seed );
    CAPTURE( ref.monsters );
    // the scene must replay identically, or the comparison means nothing
    REQUIRE( ref.per_turn == ref2.per_turn );
    REQUIRE( ref.next_rolls == ref2.next_rolls );
    CHECK( ref.per_turn == fast.per_turn );
    CHECK( ref.next_rolls == fast.next_rolls );
}

} // namespace

TEST_CASE( "reachability_fast_predicate_same_lists", "[creature][monster][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    SECTION( "burning city" ) {
        burning_scene( 6, 120, 4242 );
        CHECK( compare_lists_over_turns( 12, false ) > 0 );
    }
    SECTION( "quiet scene, closed and opened buildings" ) {
        quiet_scene( 150, 777 );
        CHECK( compare_lists_over_turns( 12, true ) > 0 );
    }
    clear_creatures();
}

TEST_CASE( "reachability_fast_predicate_same_game", "[creature][monster][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    SECTION( "burning city" ) {
        compare_games( [] {
            burning_scene( 6, 80, 99 );
        }, 15, 99 );
    }
    SECTION( "quiet scene" ) {
        compare_games( [] {
            quiet_scene( 150, 1234 );
        }, 15, 1234 );
    }
    clear_creatures();
}
