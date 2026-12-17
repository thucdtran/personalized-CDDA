// Map cache and lighting cost with many fire light sources (personal fork).
// The benchmark is hidden ("[.][perf]"); run it explicitly:
//   ./tests/cata_test "perf_lightmap_fire_scaling" -d yes
// Env: CATA_PERF_LIGHT_REF=1 (reference paths), CATA_PERF_LIGHT_ITERS (default 40), CATA_PERF_LIGHT_SIDES ("0,10,20,40,60"),
//      CATA_PERF_LIGHT_NIGHT=1 (night instead of noon).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "item.h"
#include "game.h"
#include "lightmap.h"
#include "map_scale_constants.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "type_id.h"

static const field_type_str_id field_fd_fire( "fd_fire" );

namespace
{

std::vector<int> sides_from_env()
{
    std::vector<int> sides = { 0, 10, 20, 40, 60 };
    if( const char *v = std::getenv( "CATA_PERF_LIGHT_SIDES" ) ) {
        sides.clear();
        std::stringstream ss( v );
        std::string tok;
        while( std::getline( ss, tok, ',' ) ) {
            sides.push_back( std::atoi( tok.c_str() ) );
        }
    }
    return sides;
}

// Clear map, avatar at (60,60,0), fire over a side x side block to the east,
// intensity varying 1..3 by position.
void setup_fire_block( const int side, const bool night )
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    if( night ) {
        set_time( calendar::turn_zero + 2_days );
    } else {
        set_time( calendar::turn_zero + 2_days + 12_hours );
    }
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    map &here = get_map();
    const tripoint_bub_ms block( 60 - side / 2 + 5, 60 - side / 2, 0 );
    for( int dx = 0; dx < side; ++dx ) {
        for( int dy = 0; dy < side; ++dy ) {
            here.add_field( block + tripoint( dx, dy, 0 ), field_fd_fire, 1 + ( dx * 7 + dy * 3 ) % 3 );
        }
    }
}

// Flicker: change the intensity of some fires, which dirties the lightmap the
// way field processing does in a burning town.
void flicker_fires( const int side, const int iter )
{
    if( side == 0 ) {
        return;
    }
    map &here = get_map();
    const tripoint_bub_ms block( 60 - side / 2 + 5, 60 - side / 2, 0 );
    for( int dx = 0; dx < side; ++dx ) {
        for( int dy = 0; dy < side; ++dy ) {
            if( ( dx + dy + iter ) % 5 == 0 ) {
                const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
                here.set_field_intensity( p, field_fd_fire, 1 + ( dx + dy * 5 + iter ) % 3 );
            }
        }
    }
}

double ms_since( const std::chrono::steady_clock::time_point &t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

double mean( const std::vector<double> &v )
{
    return v.empty() ? 0.0 : std::accumulate( v.begin(), v.end(), 0.0 ) / v.size();
}

} // namespace

// Per call cost of what do_turn and game::draw build each turn, with N burning
// tiles that flicker every turn:
//   turn cache : build_map_cache( z, true )   (do_turn, no light)
//   draw cache : build_map_cache( z ) + update_visibility_cache( z )   (game::draw)
//   idle draw  : the same again with nothing changed in between
TEST_CASE( "perf_lightmap_fire_scaling", "[.][perf][light]" )
{
    const int iters = std::getenv( "CATA_PERF_LIGHT_ITERS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_LIGHT_ITERS" ) ) ) : 40;
    const bool night = std::getenv( "CATA_PERF_LIGHT_NIGHT" ) != nullptr;
    // A/B in one binary: the unoptimised reference light paths
    light_cast_reference_mode = std::getenv( "CATA_PERF_LIGHT_REF" ) != nullptr;
    printf( "\n%s light paths, %s\n", light_cast_reference_mode ? "reference" : "optimised",
            night ? "midnight" : "noon" );
    printf( "\n%-8s %8s %12s %12s %12s %12s\n", "side", "fires", "turn cache", "draw cache",
            "visibility", "idle draw" );
    std::vector<std::pair<double, double>> fit;
    for( const int side : sides_from_env() ) {
        setup_fire_block( side, night );
        map &here = get_map();
        here.build_map_cache( 0 );
        here.update_visibility_cache( 0 );
        std::vector<double> turn_ms;
        std::vector<double> draw_ms;
        std::vector<double> vis_ms;
        std::vector<double> idle_ms;
        for( int i = 0; i < iters; ++i ) {
            flicker_fires( side, i );
            auto t0 = std::chrono::steady_clock::now();
            here.build_map_cache( 0, true );
            turn_ms.push_back( ms_since( t0 ) );
            t0 = std::chrono::steady_clock::now();
            here.build_map_cache( 0 );
            const double light = ms_since( t0 );
            t0 = std::chrono::steady_clock::now();
            here.update_visibility_cache( 0 );
            vis_ms.push_back( ms_since( t0 ) );
            draw_ms.push_back( light + vis_ms.back() );
            t0 = std::chrono::steady_clock::now();
            here.build_map_cache( 0 );
            here.update_visibility_cache( 0 );
            idle_ms.push_back( ms_since( t0 ) );
        }
        printf( "%-8d %8d %12.3f %12.3f %12.3f %12.3f\n", side, side * side, mean( turn_ms ),
                mean( draw_ms ), mean( vis_ms ), mean( idle_ms ) );
        fflush( stdout );
        if( side > 0 ) {
            fit.emplace_back( std::log( side * side ), std::log( mean( draw_ms ) ) );
        }
    }
    if( fit.size() >= 2 ) {
        double sx = 0;
        double sy = 0;
        double sxx = 0;
        double sxy = 0;
        for( const auto &[x, y] : fit ) {
            sx += x;
            sy += y;
            sxx += x * x;
            sxy += x * y;
        }
        const double n = fit.size();
        printf( "draw cache ~ fires^k, k = %.2f\n", ( n * sxy - sx * sy ) / ( n * sxx - sx * sx ) );
    }
    light_cast_reference_mode = false;
}

static const itype_id itype_2x4( "2x4" );

// A burning block with fuel, fields processed between measurements so smoke
// and hot air spread as in a burning town. Per turn, median ms of:
//   turn cache : build_map_cache( 0, true )  (do_turn)
//   light      : build_map_cache( 0 )        (game::draw: sunlight + lightmap)
//   visibility : update_visibility_cache( 0 ) (game::draw / map::draw)
// CATA_PERF_LIGHT_REF=1 for the reference light paths; fixed seed, so a run
// with and one without see the same fields.
TEST_CASE( "perf_draw_caches_burning_block", "[.][perf][light]" )
{
    const int iters = std::getenv( "CATA_PERF_LIGHT_ITERS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_LIGHT_ITERS" ) ) ) : 60;
    const bool night = std::getenv( "CATA_PERF_LIGHT_NIGHT" ) != nullptr;
    light_cast_reference_mode = std::getenv( "CATA_PERF_LIGHT_REF" ) != nullptr;
    printf( "\n%s light paths, %s\n", light_cast_reference_mode ? "reference" : "optimised",
            night ? "midnight" : "noon" );
    printf( "%-8s %8s %12s %12s %12s %12s\n", "side", "fires", "turn cache", "light",
            "visibility", "fields now" );
    const auto median = []( std::vector<double> v ) {
        std::sort( v.begin(), v.end() );
        return v.empty() ? 0.0 : v[v.size() / 2];
    };
    for( const int side : sides_from_env() ) {
        setup_fire_block( side, night );
        rng_set_engine_seed( 777 );
        map &here = get_map();
        const tripoint_bub_ms block( 60 - side / 2 + 5, 60 - side / 2, 0 );
        for( int dx = 0; dx < side; ++dx ) {
            for( int dy = 0; dy < side; ++dy ) {
                for( int i = 0; i < 5; ++i ) {
                    here.add_item( block + tripoint( dx, dy, 0 ), item( itype_2x4 ) );
                }
            }
        }
        for( int i = 0; i < 10; ++i ) {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        here.build_map_cache( 0 );
        here.update_visibility_cache( 0 );
        std::vector<double> turn_ms;
        std::vector<double> light_ms;
        std::vector<double> vis_ms;
        for( int i = 0; i < iters; ++i ) {
            here.process_fields();
            calendar::turn += 1_turns;
            auto t0 = std::chrono::steady_clock::now();
            here.build_map_cache( 0, true );
            turn_ms.push_back( ms_since( t0 ) );
            t0 = std::chrono::steady_clock::now();
            here.build_map_cache( 0 );
            light_ms.push_back( ms_since( t0 ) );
            t0 = std::chrono::steady_clock::now();
            here.update_visibility_cache( 0 );
            vis_ms.push_back( ms_since( t0 ) );
        }
        int fields = 0;
        for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
            fields += here.field_at( p ).field_count();
        }
        printf( "%-8d %8d %12.3f %12.3f %12.3f %12d\n", side, side * side, median( turn_ms ),
                median( light_ms ), median( vis_ms ), fields );
        fflush( stdout );
    }
    light_cast_reference_mode = false;
}

// In-process A/B on one frozen scene: a burning block after some turns of
// field processing; each round invalidates every cache and rebuilds what
// game::draw builds, alternating the optimised and reference paths.
TEST_CASE( "perf_draw_caches_ab", "[.][perf][light]" )
{
    const int iters = std::getenv( "CATA_PERF_LIGHT_ITERS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_LIGHT_ITERS" ) ) ) : 40;
    const bool night = std::getenv( "CATA_PERF_LIGHT_NIGHT" ) != nullptr;
    printf( "\n%s; full rebuild (invalidate_map_cache + build_map_cache + visibility), median ms\n",
            night ? "midnight" : "noon" );
    printf( "%-8s %8s %12s %12s %8s\n", "side", "fires", "optimised", "reference", "ratio" );
    const auto median = []( std::vector<double> v ) {
        std::sort( v.begin(), v.end() );
        return v.empty() ? 0.0 : v[v.size() / 2];
    };
    for( const int side : sides_from_env() ) {
        setup_fire_block( side, night );
        rng_set_engine_seed( 777 );
        map &here = get_map();
        const tripoint_bub_ms block( 60 - side / 2 + 5, 60 - side / 2, 0 );
        for( int dx = 0; dx < side; ++dx ) {
            for( int dy = 0; dy < side; ++dy ) {
                for( int i = 0; i < 5; ++i ) {
                    here.add_item( block + tripoint( dx, dy, 0 ), item( itype_2x4 ) );
                }
            }
        }
        for( int i = 0; i < 20; ++i ) {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        std::vector<double> ms[2];
        for( int i = 0; i < 2 * iters; ++i ) {
            const int mode = i % 2;
            light_cast_reference_mode = mode == 1;
            for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                here.invalidate_map_cache( z );
            }
            here.invalidate_visibility_cache();
            const auto t0 = std::chrono::steady_clock::now();
            here.build_map_cache( 0 );
            here.update_visibility_cache( 0 );
            ms[mode].push_back( ms_since( t0 ) );
        }
        light_cast_reference_mode = false;
        const double a = median( ms[0] );
        const double b = median( ms[1] );
        printf( "%-8d %8d %12.3f %12.3f %8.3f\n", side, side * side, a, b, b > 0 ? a / b : 0.0 );
        fflush( stdout );
    }
}

static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_wall( "t_wall" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

// A town: a grid of three storey roofed buildings around the avatar, smoke
// drifting at street level (changed every turn), a few fires indoors.
// Reports per-turn median ms of what do_turn and game::draw build.
TEST_CASE( "perf_draw_caches_town", "[.][perf][light]" )
{
    const int iters = std::getenv( "CATA_PERF_LIGHT_ITERS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_LIGHT_ITERS" ) ) ) : 60;
    const bool night = std::getenv( "CATA_PERF_LIGHT_NIGHT" ) != nullptr;
    light_cast_reference_mode = std::getenv( "CATA_PERF_LIGHT_REF" ) != nullptr;
    setup_fire_block( 0, night );
    rng_set_engine_seed( 99 );
    map &here = get_map();
    for( int bx = 0; bx < 8; ++bx ) {
        for( int by = 0; by < 8; ++by ) {
            const int x0 = 4 + bx * 16;
            const int y0 = 4 + by * 16;
            if( x0 <= 60 && 60 < x0 + 11 && y0 <= 60 && 60 < y0 + 11 ) {
                continue;
            }
            for( int z = 0; z <= 2; ++z ) {
                for( int x = x0; x < x0 + 11; ++x ) {
                    for( int y = y0; y < y0 + 11; ++y ) {
                        const bool edge = x == x0 || x == x0 + 10 || y == y0 || y == y0 + 10;
                        if( z > 0 ) {
                            here.ter_set( tripoint_bub_ms( x, y, z ), ter_t_floor );
                        }
                        if( edge && !( x == x0 + 5 && z == 0 ) ) {
                            here.ter_set( tripoint_bub_ms( x, y, z ), ter_t_wall );
                        }
                    }
                }
            }
            if( ( bx + by ) % 3 == 0 ) {
                here.add_field( tripoint_bub_ms( x0 + 5, y0 + 5, 0 ), field_fd_fire, 2 );
            }
        }
    }
    here.build_map_cache( 0 );
    here.update_visibility_cache( 0 );
    std::vector<double> turn_ms;
    std::vector<double> light_ms;
    std::vector<double> vis_ms;
    for( int i = 0; i < iters; ++i ) {
        // smoke drifts through the streets
        for( int k = 0; k < 40; ++k ) {
            const int street = 1 + 16 * rng( 0, 7 );
            const tripoint_bub_ms p = one_in( 2 ) ? tripoint_bub_ms( street + rng( 0, 1 ), rng( 0, 131 ), 0 ) :
                                      tripoint_bub_ms( rng( 0, 131 ), street + rng( 0, 1 ), 0 );
            if( one_in( 2 ) ) {
                here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
            } else {
                here.remove_field( p, field_fd_smoke );
            }
        }
        calendar::turn += 1_turns;
        auto t0 = std::chrono::steady_clock::now();
        here.build_map_cache( 0, true );
        turn_ms.push_back( ms_since( t0 ) );
        t0 = std::chrono::steady_clock::now();
        here.build_map_cache( 0 );
        light_ms.push_back( ms_since( t0 ) );
        t0 = std::chrono::steady_clock::now();
        here.update_visibility_cache( 0 );
        vis_ms.push_back( ms_since( t0 ) );
    }
    const auto median = []( std::vector<double> v ) {
        std::sort( v.begin(), v.end() );
        return v.empty() ? 0.0 : v[v.size() / 2];
    };
    printf( "\n%s light paths, %s, town with street smoke\n",
            light_cast_reference_mode ? "reference" : "optimised", night ? "midnight" : "noon" );
    printf( "%12s %12s %12s\n", "turn cache", "light", "visibility" );
    printf( "%12.3f %12.3f %12.3f\n", median( turn_ms ), median( light_ms ), median( vis_ms ) );
    light_cast_reference_mode = false;
}
