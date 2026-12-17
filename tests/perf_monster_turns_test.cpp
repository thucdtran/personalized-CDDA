// Personal fork: monster turns with many monsters, timed without a profiler.
// Hidden; run explicitly:
//
//   ./tests/cata_test "perf_monster_turns"
//
// Two scenes, each at several monster counts:
//  - burning city: build_burning_city() after 30 turns of fire, monsters in
//    the streets and houses;
//  - quiet: six closed, roofed buildings with doors, monsters outside, the
//    avatar in the open (monsters close in and fight);
//  - town: the same, with the avatar shut in a closed room (monsters wander).
// The real game loop runs (game::do_turn); the avatar stands still and is
// kept alive. Reported: mean ms per turn and mean ms per turn in monmove.
//
// Env:
//   CATA_PERF_MT_COUNTS=50,100,150,300   monster counts
//   CATA_PERF_MT_TURNS=20                timed turns per run
//   CATA_PERF_MT_HOUSES=10               burning city size
//   CATA_PERF_MT_SCENES=burning,quiet,town
//   CATA_PERF_MT_AB=1                    each run twice: original monster code
//                                        paths, then the fast ones (switch
//                                        monster_perf::reference_paths)
//   CATA_PERF_MT_PHASES=1                also print ms/turn per game-loop phase
//   CATA_NO_FAST_MONSTER_TURNS=1         whole process on the original paths

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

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
#include "options_helpers.h"
#include "perf.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "type_id.h"
#include "weather.h"

// perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );

namespace
{

int env_int( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : def;
}

std::vector<std::string> env_list( const char *name, const char *def )
{
    std::vector<std::string> out;
    const char *v = std::getenv( name );
    std::stringstream ss( v ? v : def );
    std::string tok;
    while( std::getline( ss, tok, ',' ) ) {
        if( !tok.empty() ) {
            out.push_back( tok );
        }
    }
    return out;
}

double ms_since( const std::chrono::steady_clock::time_point &t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

void spawn_monsters( int n )
{
    map &here = get_map();
    const std::vector<std::string> kinds = { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat",
                                             "mon_dog", "mon_zombie_tough", "mon_feral_human_axe"
                                           };
    int placed = 0;
    for( int i = 0; i < n * 40 && placed < n; ++i ) {
        const tripoint_bub_ms p( rng( 5, MAPSIZE_X - 6 ), rng( 5, MAPSIZE_Y - 6 ), 0 );
        if( !here.passable( p ) || here.field_at( p ).field_count() != 0 ||
            get_creature_tracker().creature_at( p ) != nullptr ||
            rl_dist( p, get_avatar().pos_bub() ) < 12 ) {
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
    for( int t = 0; t < 30; ++t ) {
        get_map().process_fields();
        calendar::turn += 1_turns;
    }
    rebuild_caches();
    spawn_monsters( monsters );
}

// hidden: the avatar is shut in a closed room, so the monsters don't notice
// them and wander, as in a town the player hasn't disturbed
void quiet_scene( int monsters, unsigned seed, bool hidden )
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
    }
    if( hidden ) {
        const tripoint_bub_ms u = get_avatar().pos_bub();
        for( int d = -2; d <= 2; ++d ) {
            for( const point &e : { point( d, -2 ), point( d, 2 ), point( -2, d ), point( 2, d ) } ) {
                here.ter_set( u + e, ter_str_id( "t_wall" ) );
            }
        }
        for( int x = -2; x <= 2; ++x ) {
            for( int y = -2; y <= 2; ++y ) {
                here.ter_set( u + tripoint( x, y, 1 ), ter_str_id( "t_flat_roof" ) );
            }
        }
    }
    rebuild_caches();
    spawn_monsters( monsters );
}

// the game loop's own timers under "Game Turn" (do_turn.cpp)
const std::vector<std::string> &turn_phases()
{
    static const std::vector<std::string> phases = { "monmove", "process_fields", "build_map_cache",
                                                     "process_items", "scent.update", "build_floor_cache", "vehmove",
                                                     "process_sounds", "refresh_display", "process_turn", "player_turn",
                                                     "update_bodytemp", "handle_weather_effects", "update_weather"
                                                   };
    return phases;
}

struct run_result {
    int monsters = 0;
    double turn_ms = 0;
    double monmove_ms = 0;
    // ms per turn in each of turn_phases()
    std::vector<double> phase_ms;
};

run_result run_scene( const std::string &scene, int n, int turns, bool reference )
{
    const bool old_mode = monster_perf::reference_paths;
    monster_perf::reference_paths = reference;
    const unsigned seed = 1000u + n;
    rng_set_engine_seed( seed );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    if( scene == "burning" ) {
        burning_scene( env_int( "CATA_PERF_MT_HOUSES", 10 ), n, seed );
    } else {
        quiet_scene( n, seed, scene == "town" );
    }
    g->set_safe_mode( SAFE_MODE_OFF );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    avatar &u = get_avatar();
    run_result r;
    r.monsters = static_cast<int>( g->num_creatures() ) - 1;
    // warm-up turn: first flood, caches
    u.set_moves( 0 );
    try {
        g->do_turn();
    } catch( const std::runtime_error & ) {
    }
    cata_timer::reset_stats();
    double total = 0;
    for( int t = 0; t < turns; ++t ) {
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        const auto t0 = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        total += ms_since( t0 );
    }
    r.turn_ms = total / turns;
    r.monmove_ms = static_cast<double>( cata_timer::compute_time_us_path( { "Game Turn", "monmove" } ) )
                   / 1000.0 / turns;
    for( const std::string &phase : turn_phases() ) {
        r.phase_ms.push_back( static_cast<double>( cata_timer::compute_time_us_path( { "Game Turn", phase } ) )
                              / 1000.0 / turns );
    }
    monster_perf::reference_paths = old_mode;
    clear_creatures();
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

TEST_CASE( "perf_monster_turns", "[.][perf][monsters]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = env_int( "CATA_PERF_MT_TURNS", 20 );
    const bool ab = env_int( "CATA_PERF_MT_AB", 0 ) != 0;
    for( const std::string &scene : env_list( "CATA_PERF_MT_SCENES", "burning,quiet,town" ) ) {
        printf( "\n%s, %d turns per run, %s\n%8s %10s %12s %10s", scene.c_str(), turns,
                ab ? "original paths vs fast paths" :
                monster_perf::reference_paths ? "original paths" : "fast paths",
                "monsters", "turn ms", "monmove ms", "us/monster" );
        if( ab ) {
            printf( " %12s %12s", "fast turn", "fast monmove" );
        }
        printf( "\n" );
        std::vector<std::pair<double, double>> turn_pts;
        std::vector<std::pair<double, double>> mon_pts;
        std::vector<std::pair<double, double>> fast_turn_pts;
        std::vector<std::pair<double, double>> fast_mon_pts;
        for( const std::string &count : env_list( "CATA_PERF_MT_COUNTS", "50,100,150,300" ) ) {
            const int n = std::atoi( count.c_str() );
            const run_result r = run_scene( scene, n, turns, ab || monster_perf::reference_paths );
            printf( "%8d %10.3f %12.3f %10.1f", r.monsters, r.turn_ms, r.monmove_ms,
                    r.monsters > 0 ? 1000.0 * r.monmove_ms / r.monsters : 0.0 );
            turn_pts.emplace_back( r.monsters, r.turn_ms );
            mon_pts.emplace_back( r.monsters, r.monmove_ms );
            if( ab ) {
                const run_result f = run_scene( scene, n, turns, false );
                printf( " %12.3f %12.3f", f.turn_ms, f.monmove_ms );
                fast_turn_pts.emplace_back( f.monsters, f.turn_ms );
                fast_mon_pts.emplace_back( f.monsters, f.monmove_ms );
            }
            printf( "\n" );
            // CATA_PERF_MT_PHASES=1: the turn split into the game loop's phases
            if( std::getenv( "CATA_PERF_MT_PHASES" ) ) {
                printf( "   phases ms/turn:" );
                for( size_t i = 0; i < turn_phases().size(); ++i ) {
                    if( r.phase_ms[i] >= 0.05 ) {
                        printf( " %s=%.2f", turn_phases()[i].c_str(), r.phase_ms[i] );
                    }
                }
                printf( "\n" );
            }
            fflush( stdout );
        }
        printf( "fitted k: turn %.2f, monmove %.2f", fit_k( turn_pts ), fit_k( mon_pts ) );
        if( ab ) {
            printf( "; fast: turn %.2f, monmove %.2f", fit_k( fast_turn_pts ), fit_k( fast_mon_pts ) );
        }
        printf( "\n" );
    }
}
