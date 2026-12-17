// Personal fork: A/B benchmark for the incremental sunlight pass
// (sunlight_cache.h). Hidden ("[.][perf]"); run explicitly:
//   ./tests/cata_test "perf_sunlight_incremental_ab"
// Env: CATA_PERF_LIGHT_ITERS (turns per run), CATA_PERF_LIGHT_NIGHT=1
//      (midnight instead of noon).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "sunlight_cache.h"
#include "lightmap.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "sunlight_cache.h"
#include "type_id.h"

static const field_type_str_id field_fd_smoke( "fd_smoke" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_wall( "t_wall" );

namespace
{

int env_int( const char *name, const int fallback )
{
    const char *v = std::getenv( name );
    return v ? std::max( 1, std::atoi( v ) ) : fallback;
}

double ms_since( const std::chrono::steady_clock::time_point &t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

double median( std::vector<double> v )
{
    std::sort( v.begin(), v.end() );
    return v.empty() ? 0.0 : v[v.size() / 2];
}

double fit_exponent( const std::vector<std::pair<double, double>> &pts )
{
    double sx = 0;
    double sy = 0;
    double sxx = 0;
    double sxy = 0;
    for( const auto &[x, y] : pts ) {
        sx += std::log( x );
        sy += std::log( y );
        sxx += std::log( x ) * std::log( x );
        sxy += std::log( x ) * std::log( y );
    }
    const double n = pts.size();
    return ( n * sxy - sx * sy ) / ( n * sxx - sx * sx );
}

void set_scene_time()
{
    if( std::getenv( "CATA_PERF_LIGHT_NIGHT" ) ) {
        set_time( calendar::turn_zero + 2_days );
    } else {
        set_time( calendar::turn_zero + 2_days + 12_hours );
    }
}

} // namespace

// Three storey buildings (roofs, so sunlight takes its slow path on several
// levels) with smoke drifting on the lower three levels every turn. Two runs
// from the same seed, every tile redone vs only changed tiles; median ms of
// the full cache build game::draw does (sunlight + light + views). The
// sunlight pass's own saving is the difference between the columns.
TEST_CASE( "perf_sunlight_incremental_ab", "[.][perf][light]" )
{
    const int iters = env_int( "CATA_PERF_LIGHT_ITERS", 40 );
    restore_on_out_of_scope restore_inc( sunlight_incremental );
    printf( "\nsunlight: town, smoke on levels 0-2 each turn, median ms of build_map_cache( 0 )\n" );
    printf( "%-9s %10s %10s\n", "smoke/turn", "full", "incremental" );
    std::vector<std::pair<double, double>> fit_full;
    std::vector<std::pair<double, double>> fit_inc;
    for( const int smoke : {
             10, 40, 160, 640
         } ) {
        double res[2] = { 0.0, 0.0 };
        for( int mode = 0; mode < 2; ++mode ) {
            sunlight_incremental = mode == 1;
            clear_avatar();
            clear_map_without_vision( -2, 4 );
            clear_vehicles();
            set_scene_time();
            g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
            clear_creatures();
            rng_set_engine_seed( 99 );
            map &here = get_map();
            for( int bx = 0; bx < 8; ++bx ) {
                for( int by = 0; by < 8; ++by ) {
                    const int x0 = 4 + bx * 16;
                    const int y0 = 4 + by * 16;
                    for( int z = 0; z <= 3; ++z ) {
                        for( int x = x0; x < x0 + 11; ++x ) {
                            for( int y = y0; y < y0 + 11; ++y ) {
                                const bool edge = x == x0 || x == x0 + 10 || y == y0 || y == y0 + 10;
                                if( z > 0 ) {
                                    here.ter_set( tripoint_bub_ms( x, y, z ), ter_t_floor );
                                }
                                if( edge && z < 3 && !( x == x0 + 5 && z == 0 ) ) {
                                    here.ter_set( tripoint_bub_ms( x, y, z ), ter_t_wall );
                                }
                            }
                        }
                    }
                }
            }
            here.build_map_cache( 0 );
            std::vector<double> ms;
            for( int i = 0; i < iters; ++i ) {
                for( int k = 0; k < smoke; ++k ) {
                    const tripoint_bub_ms p( rng( 0, 131 ), rng( 0, 131 ), rng( 0, 2 ) );
                    if( one_in( 2 ) ) {
                        here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
                    } else {
                        here.remove_field( p, field_fd_smoke );
                    }
                }
                calendar::turn += 1_turns;
                here.build_map_cache( 0, true );
                const auto t0 = std::chrono::steady_clock::now();
                here.build_map_cache( 0 );
                ms.push_back( ms_since( t0 ) );
            }
            res[mode] = median( ms );
        }
        printf( "%-9d %10.3f %10.3f\n", smoke, res[0], res[1] );
        fflush( stdout );
        fit_full.emplace_back( smoke, res[0] );
        fit_inc.emplace_back( smoke, res[1] );
    }
    printf( "build ~ smoke^k: full k = %.2f, incremental k = %.2f\n", fit_exponent( fit_full ),
            fit_exponent( fit_inc ) );
    clear_map_without_vision( -2, 4 );
}
