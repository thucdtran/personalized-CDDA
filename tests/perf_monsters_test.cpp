// Monster-count scaling scenarios. Hidden ("[.]"); run explicitly:
//   ./tests/cata_test "perf_monster_scaling"
// Env:
//   CATA_PERF_MON_COUNTS=25,50,100,200   monster counts to probe
//   CATA_PERF_MON_TURNS=20               timed turns per count
//   CATA_PERF_MON_FIRE=0                 no fire (fire invalidates reachability every turn)
//   CATA_PERF_MON_WALLS=1                put the avatar in a closed room (monsters can't reach)
//   CATA_PERF_MON_MIX=zombies|ferals|mixed|animals   (default mixed)
//   CATA_PERF_VERBOSE=1                  print the cata_timer breakdown per count
//
// The scene mimics a city fight: an avatar standing still, N hostile monsters
// spread 15..47 tiles around them, half of them ferals (PARROT_AT_DANGER with
// cooldown 0), and a few fires burning between them. The real game loop
// (game::do_turn) runs, so monster planning, movement, special attacks and
// effects are all measured as the game runs them.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "field.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "monster.h"
#include "monster_perf.h"
#include "mtype.h"
#include "perf.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "type_id.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const ter_str_id ter_t_wall( "t_wall" );

namespace
{

std::vector<int> counts_from_env()
{
    std::vector<int> out;
    const char *v = std::getenv( "CATA_PERF_MON_COUNTS" );
    std::stringstream ss( v ? v : "25,50,100,200" );
    std::string tok;
    while( std::getline( ss, tok, ',' ) ) {
        if( !tok.empty() ) {
            out.push_back( std::atoi( tok.c_str() ) );
        }
    }
    return out;
}

int int_env( const char *name, int fallback )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : fallback;
}

std::vector<std::string> mix_from_env()
{
    const char *v = std::getenv( "CATA_PERF_MON_MIX" );
    const std::string mix = v ? v : "mixed";
    if( mix == "zombies" ) {
        return { "mon_zombie", "mon_zombie_fat", "mon_zombie_tough" };
    }
    if( mix == "ferals" ) {
        return { "mon_feral_human_pipe", "mon_feral_human_axe", "mon_feral_human_crowbar" };
    }
    if( mix == "animals" ) {
        return { "mon_zombie", "mon_feral_human_pipe", "mon_dog", "mon_wolf", "mon_zombie_dog" };
    }
    return { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat", "mon_feral_human_axe",
             "mon_zombie_tough", "mon_feral_human_crowbar" };
}

// Deterministic spread of n spots 15..47 tiles from center, on free tiles.
std::vector<tripoint_bub_ms> monster_spots( const tripoint_bub_ms &center, int n )
{
    std::vector<tripoint_bub_ms> out;
    map &here = get_map();
    for( int i = 0; static_cast<int>( out.size() ) < n && i < n * 50; ++i ) {
        const double angle = i * 2.399963; // golden angle
        const double r = 15.0 + std::fmod( i * 7.31, 32.0 );
        const tripoint_bub_ms p = center + tripoint( static_cast<int>( std::lround( r * std::cos(
                                      angle ) ) ), static_cast<int>( std::lround( r * std::sin( angle ) ) ), 0 );
        if( !here.inbounds( p ) || !here.passable( p ) ||
            get_creature_tracker().creature_at( p ) != nullptr ) {
            continue;
        }
        out.push_back( p );
    }
    return out;
}

struct mon_run {
    int n = 0;
    // hash of every monster's type, position and hp at the end of each round
    uint64_t digest = 0;
    double turn_ms = 0;
    double monmove_ms = 0;
};

// Builds the scene: cleared map, avatar at center, optional walls and fires,
// n monsters. Returns the number placed.
int build_monster_scene( int n, bool fire, bool walls )
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    const tripoint_bub_ms center( 60, 60, 0 );
    g->place_player( center );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    map &here = get_map();
    if( walls ) {
        for( int d = -5; d <= 5; ++d ) {
            here.ter_set( center + point( d, -5 ), ter_t_wall );
            here.ter_set( center + point( d, 5 ), ter_t_wall );
            here.ter_set( center + point( -5, d ), ter_t_wall );
            here.ter_set( center + point( 5, d ), ter_t_wall );
        }
    }
    if( fire ) {
        // a few burning patches spread across the area, as in a burning city
        for( int k = 0; k < 8; ++k ) {
            const tripoint_bub_ms f = center + point( static_cast<int>( 25 * std::cos( k * 0.785 ) ),
                                      static_cast<int>( 25 * std::sin( k * 0.785 ) ) );
            here.add_field( f, field_fd_fire, 3 );
        }
    }
    here.build_map_cache( 0, true );

    const std::vector<std::string> mix = mix_from_env();
    const std::vector<tripoint_bub_ms> spots = monster_spots( center, n );
    for( size_t i = 0; i < spots.size(); ++i ) {
        spawn_test_monster( mix[i % mix.size()], spots[i] );
    }
    return static_cast<int>( spots.size() );
}

// Rounds of at most 10 turns, each on a freshly built scene, so the monsters
// (15+ tiles away at the start) never get to kill the avatar.
// reference: run monster processing through the original code paths
// (monster_perf::reference_paths) instead of the fast ones.
mon_run run_monster_scene( int n, int turns, bool fire, bool walls, bool reference = false,
                           unsigned seed = 0 )
{
    constexpr int round_turns = 10;
    const bool old_mode = monster_perf::reference_paths;
    monster_perf::reference_paths = reference;
    mon_run r;
    double total = 0;
    uint64_t monmove_us = 0;
    for( int done = 0; done < turns; done += round_turns ) {
        if( seed != 0 ) {
            rng_set_engine_seed( seed + done );
        }
        r.n = build_monster_scene( n, fire, walls );
        avatar &u = get_avatar();
        u.assign_activity( wait_activity_actor( time_duration::from_turns( round_turns + 10 ) ) );
        // warm-up turn (first flood fill, caches)
        g->do_turn();
        cata_timer::reset_stats();
        const int this_round = std::min( round_turns, turns - done );
        for( int t = 0; t < this_round; ++t ) {
            u.set_stamina( u.get_stamina_max() );
            if( !u.activity ) {
                u.assign_activity( wait_activity_actor( time_duration::from_turns( round_turns ) ) );
            }
            const auto start = std::chrono::steady_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
                // the wait got interrupted and the loop asked for input
            }
            total += std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                     start ).count();
        }
        monmove_us += cata_timer::compute_time_us_path( { "Game Turn", "monmove" } );
        for( const monster &m : g->all_monsters() ) {
            const tripoint_abs_ms p = m.pos_abs();
            for( const int v : { p.x(), p.y(), p.z(), m.get_hp(), static_cast<int>( std::hash<std::string>()( m.type->id.str() ) ) } ) {
                r.digest = ( r.digest ^ static_cast<uint64_t>( static_cast<uint32_t>( v ) ) ) * 1099511628211ULL;
            }
        }
        if( std::getenv( "CATA_PERF_VERBOSE" ) && done == 0 ) {
            printf( "--- breakdown N=%d (first round) ---\n%s\n", r.n,
                    cata_timer::stats_report( 1.0 ).c_str() );
        }
    }
    r.turn_ms = total / turns;
    r.monmove_ms = static_cast<double>( monmove_us ) / 1000.0 / turns;
    monster_perf::reference_paths = old_mode;
    return r;
}

double fit_k( const std::vector<std::pair<double, double>> &pts )
{
    double sx = 0;
    double sy = 0;
    double sxx = 0;
    double sxy = 0;
    int n = 0;
    for( const auto &[x, y] : pts ) {
        if( x <= 0 || y <= 0 ) {
            continue;
        }
        sx += std::log( x );
        sy += std::log( y );
        sxx += std::log( x ) * std::log( x );
        sxy += std::log( x ) * std::log( y );
        ++n;
    }
    const double d = n * sxx - sx * sx;
    return n < 2 || d == 0 ? 0 : ( n * sxy - sx * sy ) / d;
}

} // namespace

TEST_CASE( "perf_monster_scaling", "[.][perf][monsters]" )
{
    const int turns = int_env( "CATA_PERF_MON_TURNS", 20 );
    const bool fire = int_env( "CATA_PERF_MON_FIRE", 1 ) != 0;
    const bool walls = int_env( "CATA_PERF_MON_WALLS", 0 ) != 0;
    printf( "\nmonster scaling (fire=%d walls=%d turns=%d)\n%8s %12s %12s %14s\n", fire, walls,
            turns, "N", "turn ms", "monmove ms", "monmove us/mon" );
    std::vector<std::pair<double, double>> turn_pts;
    std::vector<std::pair<double, double>> mon_pts;
    for( const int n : counts_from_env() ) {
        // same RNG stream for every build being compared
        rng_set_engine_seed( 12345 );
        const mon_run r = run_monster_scene( n, turns, fire, walls );
        printf( "%8d %12.3f %12.3f %14.1f\n", r.n, r.turn_ms, r.monmove_ms,
                r.n ? 1000.0 * r.monmove_ms / r.n : 0.0 );
        fflush( stdout );
        turn_pts.emplace_back( r.n, r.turn_ms );
        mon_pts.emplace_back( r.n, r.monmove_ms );
    }
    printf( "fitted k: turn %.2f, monmove %.2f\n", fit_k( turn_pts ), fit_k( mon_pts ) );
    clear_creatures();
}

// The same scenes through the original code paths and through the fast ones
// (monster_perf::reference_paths), alternating round by round within one
// binary so machine noise hits both alike. Both modes are equivalent (see
// monster_turn_equivalence_test.cpp), so they simulate the same fights.
TEST_CASE( "perf_monster_fastpaths_ab", "[.][perf][monsters]" )
{
    const int turns = int_env( "CATA_PERF_MON_TURNS", 50 );
    const int reps = int_env( "CATA_PERF_MON_REPS", 3 );
    const bool fire = int_env( "CATA_PERF_MON_FIRE", 1 ) != 0;
    const bool walls = int_env( "CATA_PERF_MON_WALLS", 0 ) != 0;
    printf( "\nmonmove ms/turn, original vs fast paths (fire=%d walls=%d turns=%d x %d reps)\n"
            "%8s %12s %12s %8s %12s %12s\n", fire, walls, turns, reps, "N", "orig monmove",
            "fast monmove", "ratio", "orig turn", "fast turn" );
    std::vector<std::pair<double, double>> ref_pts;
    std::vector<std::pair<double, double>> fast_pts;
    for( const int n : counts_from_env() ) {
        double ref_mm = 0;
        double fast_mm = 0;
        double ref_turn = 0;
        double fast_turn = 0;
        int placed = 0;
        int same = 0;
        for( int r = 0; r < reps; ++r ) {
            uint64_t digests[2] = { 0, 0 };
            const unsigned seed = 1000u * ( r + 1 ) + n;
            // alternate which mode goes first
            for( int k = 0; k < 2; ++k ) {
                const bool reference = ( k + r ) % 2 == 0;
                // CATA_PERF_MON_AB_MODE=ref|fast runs both halves in one mode,
                // to see the run-to-run spread of the outcome digest
                const char *only = std::getenv( "CATA_PERF_MON_AB_MODE" );
                const bool run_reference = only ? std::string( only ) == "ref" : reference;
                const mon_run run = run_monster_scene( n, turns, fire, walls, run_reference, seed );
                placed = run.n;
                digests[reference ? 0 : 1] = run.digest;
                ( reference ? ref_mm : fast_mm ) += run.monmove_ms / reps;
                ( reference ? ref_turn : fast_turn ) += run.turn_ms / reps;
            }
            same += digests[0] == digests[1];
        }
        printf( "%8d %12.3f %12.3f %8.3f %12.3f %12.3f   same outcome %d/%d\n", placed, ref_mm,
                fast_mm, ref_mm > 0 ? fast_mm / ref_mm : 0.0, ref_turn, fast_turn, same, reps );
        fflush( stdout );
        ref_pts.emplace_back( placed, ref_mm );
        fast_pts.emplace_back( placed, fast_mm );
    }
    printf( "fitted k (monmove): original %.2f, fast %.2f\n", fit_k( ref_pts ), fit_k( fast_pts ) );
    clear_creatures();
}

// How often does the creature reachability cache (creature_tracker's zones)
// get rebuilt in a burning scene, and which tile changes trigger it?
// Every invalidation flips the sign of the zone numbers handed out, and each
// flood after it hands out the next number, so the monsters' zone numbers
// show both from outside. Also counts tiles whose terrain or furniture changed
// each turn and how many of those changed the flood's own tile test
// (transparent without fields, or passable).
TEST_CASE( "perf_reachability_invalidation", "[.][perf][monsters]" )
{
    const int n = int_env( "CATA_PERF_MON_COUNT", 100 );
    const int turns = int_env( "CATA_PERF_MON_TURNS", 30 );
    const bool building = int_env( "CATA_PERF_MON_BUILDING", 1 ) != 0;
    rng_set_engine_seed( 4242 );
    build_monster_scene( n, true, false );
    map &here = get_map();
    const tripoint_bub_ms center( 60, 60, 0 );
    if( building ) {
        // a burning wooden building between the monsters and the avatar
        const tripoint_bub_ms b = center + point( 12, -6 );
        for( int x = 0; x < 12; ++x ) {
            for( int y = 0; y < 12; ++y ) {
                const tripoint_bub_ms p = b + point( x, y );
                if( get_creature_tracker().creature_at( p ) != nullptr ) {
                    continue;
                }
                const bool edge = x == 0 || y == 0 || x == 11 || y == 11;
                here.ter_set( p, edge && ( x + y ) % 5 != 0 ? ter_str_id( "t_wall_wood" ) :
                              ter_str_id( "t_floor" ) );
                if( !edge && ( x * 7 + y ) % 4 == 0 ) {
                    here.furn_set( p, furn_str_id( "f_bookcase" ) );
                }
            }
        }
        for( int k = 0; k < 4; ++k ) {
            here.add_field( b + point( 2 + 2 * k, 2 + k ), field_fd_fire, 3 );
        }
        here.build_map_cache( 0, true );
    }
    const auto floodable = [&here]( const tripoint_bub_ms & p ) {
        return here.is_transparent_wo_fields( p ) || here.passable( p );
    };
    std::vector<ter_id> ter_before( MAPSIZE_X * MAPSIZE_Y );
    std::vector<furn_id> furn_before( MAPSIZE_X * MAPSIZE_Y );
    std::vector<char> flood_before( MAPSIZE_X * MAPSIZE_Y );
    const auto snapshot = [&]() {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, 0 );
                ter_before[x * MAPSIZE_Y + y] = here.ter( p );
                furn_before[x * MAPSIZE_Y + y] = here.furn( p );
                flood_before[x * MAPSIZE_Y + y] = floodable( p );
            }
        }
    };
    avatar &u = get_avatar();
    u.assign_activity( wait_activity_actor( time_duration::from_turns( turns + 10 ) ) );
    g->do_turn();
    int last_sign = 0;
    int invalidated_turns = 0;
    printf( "\nreachability cache in a burning scene (N=%d, building=%d)\n%5s %6s %6s %10s %12s\n",
            n, building, "turn", "inval", "zones", "tiles chgd", "flood chgd" );
    for( int t = 0; t < turns; ++t ) {
        snapshot();
        if( !u.activity ) {
            u.assign_activity( wait_activity_actor( time_duration::from_turns( turns ) ) );
        }
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        int changed = 0;
        int flood_changed = 0;
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, 0 );
                const size_t i = x * MAPSIZE_Y + y;
                if( here.ter( p ) != ter_before[i] || here.furn( p ) != furn_before[i] ) {
                    ++changed;
                    flood_changed += floodable( p ) != static_cast<bool>( flood_before[i] );
                }
            }
        }
        std::set<int> zones;
        int sign = 0;
        for( const monster &m : g->all_monsters() ) {
            const int z = m.get_reachable_zone();
            zones.insert( z );
            sign = z > 0 ? 1 : z < 0 ? -1 : sign;
        }
        const bool inval = last_sign != 0 && sign != 0 && sign != last_sign;
        invalidated_turns += inval;
        last_sign = sign;
        printf( "%5d %6s %6zu %10d %12d\n", t, inval ? "yes" : "-", zones.size(), changed,
                flood_changed );
    }
    printf( "turns with a rebuilt reachability cache: %d of %d (sign flips only: an even\n"
            "number of invalidations in one turn would hide; zones = fills since the last one)\n",
            invalidated_turns, turns );
    clear_creatures();
}
