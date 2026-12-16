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
#include "monster.h"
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
mon_run run_monster_scene( int n, int turns, bool fire, bool walls )
{
    constexpr int round_turns = 10;
    mon_run r;
    double total = 0;
    uint64_t monmove_us = 0;
    for( int done = 0; done < turns; done += round_turns ) {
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
        if( std::getenv( "CATA_PERF_VERBOSE" ) && done == 0 ) {
            printf( "--- breakdown N=%d (first round) ---\n%s\n", r.n,
                    cata_timer::stats_report( 1.0 ).c_str() );
        }
    }
    r.turn_ms = total / turns;
    r.monmove_ms = static_cast<double>( monmove_us ) / 1000.0 / turns;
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
