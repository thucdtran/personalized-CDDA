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
#include <cstdint>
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
#include "char_flag_sources.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "field.h"
#include "flood_fill_rows.h"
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
#include "route_fail_memo.h"
#include "scent_map.h"
#include "sounds.h"
#include "type_id.h"
#include "weather.h"

// perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );
// creature_tracker.cpp
extern int reachability_floods;
void set_reachability_rows( bool on );
extern long long reachability_flood_ns;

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

// siege (batch E, failed-route memo): the avatar sealed in a shelter of walls
// nothing can bash, ferals around it that know where it is (run_scene sets
// their destination every turn), so their route searches keep failing
void siege_scene( int monsters, unsigned seed )
{
    quiet_scene( 0, seed, false );
    map &here = get_map();
    const tripoint_bub_ms u = get_avatar().pos_bub();
    for( int d = -2; d <= 2; ++d ) {
        for( const point &e : { point( d, -2 ), point( d, 2 ), point( -2, d ), point( 2, d ) } ) {
            here.ter_set( u + e, ter_str_id( "t_vitrified_wall" ) );
        }
    }
    rebuild_caches();
    int placed = 0;
    for( int i = 0; i < monsters * 40 && placed < monsters; ++i ) {
        const tripoint_bub_ms p( rng( 5, MAPSIZE_X - 6 ), rng( 5, MAPSIZE_Y - 6 ), 0 );
        if( !here.passable( p ) || get_creature_tracker().creature_at( p ) != nullptr ||
            rl_dist( p, u ) < 6 || rl_dist( p, u ) > 40 ) {
            continue;
        }
        spawn_test_monster( placed % 2 ? "mon_feral_human_axe" : "mon_feral_human_pipe", p );
        ++placed;
    }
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
    // each timed turn: whole turn, and monmove within it
    std::vector<double> turn_each;
    std::vector<double> mon_each;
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
    } else if( scene == "siege" ) {
        siege_scene( n, seed );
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
        if( scene == "siege" ) {
            // they know where the avatar is, and keep trying
            for( monster &mon : g->all_monsters() ) {
                mon.set_dest( u.pos_abs() );
            }
        }
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        const uint64_t mon_before = cata_timer::compute_time_us_path( { "Game Turn", "monmove" } );
        reachability_floods = 0;
        reachability_flood_ns = 0;
        const auto t0 = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        const double ms = ms_since( t0 );
        total += ms;
        r.turn_each.push_back( ms );
        r.mon_each.push_back( static_cast<double>( cata_timer::compute_time_us_path( { "Game Turn", "monmove" } ) -
                              mon_before ) / 1000.0 );
        // CATA_PERF_MT_EACH=1: every turn, to find what makes the slow ones slow
        if( std::getenv( "CATA_PERF_MT_EACH" ) ) {
            printf( "    turn %2d: %7.3f ms, monmove %7.3f ms, reachability %d floods %6.3f ms\n", t, ms,
                    r.mon_each.back(), reachability_floods, reachability_flood_ns / 1e6 );
        }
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

namespace
{

double percentile( std::vector<double> v, double q )
{
    if( v.empty() ) {
        return 0;
    }
    std::sort( v.begin(), v.end() );
    const size_t i = std::min( v.size() - 1, static_cast<size_t>( q * static_cast<double>( v.size() ) ) );
    return v[i];
}

double mean( const std::vector<double> &v )
{
    double sum = 0;
    for( const double x : v ) {
        sum += x;
    }
    return v.empty() ? 0 : sum / static_cast<double>( v.size() );
}

// fast == false: the original code for the path being compared
void set_compared_path( const std::string &which, bool fast )
{
    if( which == "all" ) {
        monster_perf::reference_paths = !fast;
        return;
    }
    // batch E caches (tools/perf/MONMOVE_E.md): off by default, "fast" turns them on
    if( which == "route_fail" || which == "batch_e" ) {
        route_fail_memo::set_enabled( fast );
    }
    if( which == "rows" || which == "batch_e" ) {
        set_reachability_rows( fast );
    }
    if( which == "flag_sources" || which == "batch_e" ) {
        char_flag_sources::enabled = fast;
    }
    if( which == "pain_hoist" || which == "batch_e" ) {
        wound_pain_hoist::enabled = fast;
    }
    if( which == "route_fail" || which == "rows" || which == "flag_sources" || which == "pain_hoist" ||
        which == "batch_e" ) {
        return;
    }
    for( int i = 0; i < static_cast<int>( monster_perf::fast::num ); ++i ) {
        const monster_perf::fast f = static_cast<monster_perf::fast>( i );
        if( which == monster_perf::name( f ) ) {
            monster_perf::set( f, fast );
            return;
        }
    }
    FAIL( "unknown fast path " << which );
}

void print_distribution( const char *label, const std::vector<double> &v,
                         const std::vector<double> &rep_means )
{
    double lo = 0;
    double hi = 0;
    if( !rep_means.empty() ) {
        lo = *std::min_element( rep_means.begin(), rep_means.end() );
        hi = *std::max_element( rep_means.begin(), rep_means.end() );
    }
    printf( "    %-14s mean %7.3f  p50 %7.3f  p95 %7.3f  p99 %7.3f  max %7.3f   rep means %.3f..%.3f\n",
            label, mean( v ), percentile( v, 0.50 ), percentile( v, 0.95 ), percentile( v, 0.99 ),
            percentile( v, 1.0 ), lo, hi );
}

} // namespace

// Interleaved same-process A/B of one fast path (or all of them) against the
// original code, with the per-turn distribution.
//   CATA_PERF_MT_AB_PATH=all|tile_flags|...   what to compare (default all);
//     batch E (off by default, "fast" = on): rows, route_fail, flag_sources,
//     pain_hoist, or batch_e for all four
//   CATA_PERF_MT_REPS=3                      runs per side, alternating order
// Other env as perf_monster_turns.
TEST_CASE( "perf_monster_turns_ab", "[.][perf][monsters]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = env_int( "CATA_PERF_MT_TURNS", 20 );
    const int reps = env_int( "CATA_PERF_MT_REPS", 3 );
    const char *path_env = std::getenv( "CATA_PERF_MT_AB_PATH" );
    const std::string path = path_env ? path_env : "all";
    for( const std::string &scene : env_list( "CATA_PERF_MT_SCENES", "burning,quiet,town" ) ) {
        for( const std::string &count : env_list( "CATA_PERF_MT_COUNTS", "50,150,300" ) ) {
            const int n = std::atoi( count.c_str() );
            std::vector<double> turn[2];
            std::vector<double> mon[2];
            std::vector<double> turn_means[2];
            std::vector<double> mon_means[2];
            int monsters = 0;
            for( int r = 0; r < reps; ++r ) {
                for( int k = 0; k < 2; ++k ) {
                    // alternate which side runs first
                    const int side = ( k + r ) % 2;
                    set_compared_path( path, side == 1 );
                    route_fail_memo::reset_counts();
                    const run_result res = run_scene( scene, n, turns, monster_perf::reference_paths );
                    if( std::getenv( "CATA_PERF_MT_MEMO_COUNTS" ) ) {
                        printf( "    side %d rep %d: failed-route memo: %s\n", side, r,
                                route_fail_memo::summary().c_str() );
                    }
                    set_compared_path( path, true );
                    if( path == "route_fail" || path == "batch_e" ) {
                        route_fail_memo::set_enabled( route_fail_memo::default_enabled );
                    }
                    if( path == "rows" || path == "batch_e" ) {
                        set_reachability_rows( reachability_rows_default );
                    }
                    if( path == "flag_sources" || path == "batch_e" ) {
                        char_flag_sources::enabled = char_flag_sources::default_enabled;
                    }
                    if( path == "pain_hoist" || path == "batch_e" ) {
                        wound_pain_hoist::enabled = wound_pain_hoist::default_enabled;
                    }
                    monsters = res.monsters;
                    turn[side].insert( turn[side].end(), res.turn_each.begin(), res.turn_each.end() );
                    mon[side].insert( mon[side].end(), res.mon_each.begin(), res.mon_each.end() );
                    turn_means[side].push_back( mean( res.turn_each ) );
                    mon_means[side].push_back( mean( res.mon_each ) );
                }
            }
            printf( "\n%s, %d monsters, path %s, %d reps x %d turns per side (ms per turn)\n",
                    scene.c_str(), monsters, path.c_str(), reps, turns );
            print_distribution( "turn original", turn[0], turn_means[0] );
            print_distribution( "turn fast", turn[1], turn_means[1] );
            print_distribution( "mon original", mon[0], mon_means[0] );
            print_distribution( "mon fast", mon[1], mon_means[1] );
            fflush( stdout );
        }
    }
}
