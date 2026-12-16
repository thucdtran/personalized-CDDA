// Personal fork: timing of the parallel buffered-light pass (light_parallel.h)
// against the serial loop, on one frozen scene per row. Each round
// invalidates every cache and rebuilds what game::draw builds, rotating
// through the thread counts so drift hits all of them alike.
//
//   ./tests/cata_test "perf_light_parallel"
//
// CATA_PERF_LP_HOUSES=10     burning city size (houses per side)
// CATA_PERF_LP_ITERS=30      rounds per thread count
// CATA_PERF_LP_THREADS=0,1,2,4   thread counts (0 = the serial loop)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "game_constants.h"
#include "item.h"
#include "light_parallel.h"
#include "lightmap.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "type_id.h"

// perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );

static const field_type_str_id field_fd_fire( "fd_fire" );
static const itype_id itype_2x4( "2x4" );
static const ter_str_id ter_t_test_red_light( "t_test_red_light" );
static const ter_str_id ter_t_wall( "t_wall" );

namespace
{

std::vector<int> env_list( const char *name, std::vector<int> def )
{
    if( const char *v = std::getenv( name ) ) {
        def.clear();
        std::stringstream ss( v );
        std::string tok;
        while( std::getline( ss, tok, ',' ) ) {
            def.push_back( std::atoi( tok.c_str() ) );
        }
    }
    return def;
}

double median( std::vector<double> v )
{
    std::sort( v.begin(), v.end() );
    return v.empty() ? 0.0 : v[v.size() / 2];
}

int count_sources( const int zlev )
{
    const level_cache &c = get_map().access_cache( zlev );
    int n = 0;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            n += c.light_source_buffer[x][y].luminance > 0.0f;
        }
    }
    return n;
}

void time_scene( const char *name, const int iters )
{
    const std::vector<int> modes = env_list( "CATA_PERF_LP_THREADS", { 0, 1, 2, 4 } );
    map &here = get_map();
    std::map<int, std::vector<double>> total;
    std::map<int, std::vector<double>> cast;
    std::map<int, std::vector<double>> vis;
    for( int i = 0; i < iters; ++i ) {
        for( size_t k = 0; k < modes.size(); ++k ) {
            const int mode = modes[( k + i ) % modes.size()];
            light_parallel_threads() = mode;
            for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                here.invalidate_map_cache( z );
            }
            here.invalidate_visibility_cache();
            light_parallel::buffered_cast_ns() = 0;
            const auto t0 = std::chrono::steady_clock::now();
            here.build_map_cache( 0 );
            const auto t1 = std::chrono::steady_clock::now();
            here.update_visibility_cache( 0 );
            vis[mode].push_back( std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - t1 ).count() );
            total[mode].push_back( std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - t0 ).count() );
            cast[mode].push_back( light_parallel::buffered_cast_ns() / 1e6 );
        }
    }
    light_parallel_threads() = 0;
    printf( "\n%s: %d buffered sources on z=0, median of %d rounds\n", name, count_sources( 0 ),
            iters );
    printf( "  %-8s %12s %14s %16s %10s\n", "threads", "buffered ms", "visibility ms",
            "full rebuild ms", "saved ms" );
    const double base_total = median( total[modes.front()] );
    for( const int mode : modes ) {
        printf( "  %-8s %12.3f %14.3f %16.3f %10.3f\n",
                mode == 0 ? "serial" : std::to_string( mode ).c_str(), median( cast[mode] ),
                median( vis[mode] ), median( total[mode] ), base_total - median( total[mode] ) );
    }
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_light_parallel", "[.][perf][light]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int iters = env_list( "CATA_PERF_LP_ITERS", { 30 } ).front();
    printf( "\nhardware threads: %u\n", std::thread::hardware_concurrency() );

    for( const int houses : env_list( "CATA_PERF_LP_HOUSES", { 10 } ) ) {
        build_burning_city( houses, 0 );
        rng_set_engine_seed( 4242 );
        for( int t = 0; t < 40; ++t ) {
            get_map().process_fields();
            calendar::turn += 1_turns;
        }
        for( const bool night : { false, true } ) {
            calendar::turn = calendar::turn_zero + 2_days + ( night ? 0_hours : 12_hours ) + 40_turns;
            const std::string name = "burning city, " + std::to_string( houses ) + " houses/side, " +
                                     ( night ? "midnight" : "noon" );
            time_scene( name.c_str(), iters );
        }
    }

    // burning block (perf_draw_caches_burning_block's scene, side 60)
    {
        clear_avatar();
        clear_map_without_vision();
        clear_vehicles();
        set_time( calendar::turn_zero + 2_days );
        g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
        clear_creatures();
        rng_set_engine_seed( 777 );
        map &here = get_map();
        const int side = 60;
        const tripoint_bub_ms block( 60 - side / 2 + 5, 60 - side / 2, 0 );
        for( int dx = 0; dx < side; ++dx ) {
            for( int dy = 0; dy < side; ++dy ) {
                here.add_field( block + tripoint( dx, dy, 0 ), field_fd_fire, 1 + ( dx * 7 + dy * 3 ) % 3 );
                for( int i = 0; i < 5; ++i ) {
                    here.add_item( block + tripoint( dx, dy, 0 ), item( itype_2x4 ) );
                }
            }
        }
        for( int i = 0; i < 20; ++i ) {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        time_scene( "burning block 60x60, midnight", iters );
    }

    // quiet night: a few walls and lamps, nothing burning
    {
        clear_avatar();
        clear_map_without_vision();
        clear_vehicles();
        set_time( calendar::turn_zero + 2_days );
        g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
        clear_creatures();
        rng_set_engine_seed( 5 );
        map &here = get_map();
        for( int i = 0; i < 300; ++i ) {
            here.ter_set( tripoint_bub_ms( rng( 0, MAPSIZE_X - 1 ), rng( 0, MAPSIZE_Y - 1 ), 0 ), ter_t_wall );
        }
        for( int i = 0; i < 12; ++i ) {
            here.ter_set( tripoint_bub_ms( rng( 10, MAPSIZE_X - 10 ), rng( 10, MAPSIZE_Y - 10 ), 0 ),
                          ter_t_test_red_light );
        }
        time_scene( "quiet night, 12 lamps", iters );
    }
}
