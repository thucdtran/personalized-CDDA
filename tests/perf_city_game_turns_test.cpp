#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "game.h"
#include "field.h"
#include "map.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "options_helpers.h"
#include "rng.h"
#include "submap.h"
#include "weather.h"

// Whole game turns (game::do_turn()) in the synthetic burning city of
// perf_fields_city_test.cpp: the "real game run" measurement for
// tools/perf/FLAT_FIELDS_RESULTS.md. Hidden.
//
//   ./tests/cata_test "perf_city_game_turns"
//
// CATA_PERF_GAME_HOUSES=10  city size
// CATA_PERF_GAME_WARMUP=10  unmeasured turns first
// CATA_PERF_GAME_TURNS=40   measured turns
// The kill switches (CATA_NO_FIRE_FUEL_SUMMARY, CATA_NO_FLAT_FIELDS) are read
// at startup: run the binary once with and once without.
// CATA_PERF_FLAT_ALTERNATE=1: in one process, blocks of 10 turns with the
// bubble's fields in std::maps and in field_blocks in turn (both give the
// same game, so the run goes on exactly).

void build_burning_city( int houses, int windspeed );

namespace
{
int env_int( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : def;
}

void set_bubble_flat( bool flat )
{
    set_flat_fields_enabled( flat );
    map &here = get_map();
    const tripoint_abs_sm origin = here.get_abs_sub();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE; ++x ) {
            for( int y = 0; y < MAPSIZE; ++y ) {
                submap *sm = MAPBUFFER.lookup_submap( tripoint_abs_sm( origin.x() + x, origin.y() + y, z ) );
                if( sm != nullptr ) {
                    sm->set_flat_fields( flat );
                }
            }
        }
    }
}

double thread_cpu_ms()
{
    timespec ts{};
    clock_gettime( CLOCK_THREAD_CPUTIME_ID, &ts );
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
} // namespace

TEST_CASE( "perf_city_game_turns", "[.][perf][fields]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int houses = env_int( "CATA_PERF_GAME_HOUSES", 10 );
    const int warmup = env_int( "CATA_PERF_GAME_WARMUP", 10 );
    const int turns = env_int( "CATA_PERF_GAME_TURNS", 40 );
    rng_set_engine_seed( 1001 );
    build_burning_city( houses, 0 );
    g->new_game = false;
    avatar &u = get_avatar();
    rng_set_engine_seed( 2002 );
    std::vector<double> cpu;
    std::vector<double> wall;
    const bool flat_alternate = std::getenv( "CATA_PERF_FLAT_ALTERNATE" ) != nullptr;
    std::vector<double> cpu_map;
    std::vector<double> cpu_flat;
    for( int t = 0; t < warmup + turns; ++t ) {
        if( flat_alternate && t >= warmup && ( t - warmup ) % 10 == 0 ) {
            set_bubble_flat( ( ( t - warmup ) / 10 ) % 2 == 1 );
        }
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        const double c0 = thread_cpu_ms();
        const auto w0 = std::chrono::steady_clock::now();
        g->do_turn();
        if( t >= warmup ) {
            cpu.push_back( thread_cpu_ms() - c0 );
            if( flat_alternate ) {
                ( ( ( t - warmup ) / 10 ) % 2 == 1 ? cpu_flat : cpu_map ).push_back( cpu.back() );
            }
            wall.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                            w0 ).count() );
        }
    }
    std::vector<double> sc = cpu;
    std::sort( sc.begin(), sc.end() );
    double sum = 0;
    for( const double w : wall ) {
        sum += w;
    }
    printf( "\ngame turns, %dx%d burning city: %d turns, cpu median %.2f ms, cpu p10 %.2f, p90 %.2f, wall mean %.2f ms (unprofiled)\n",
            houses, houses, turns, sc[sc.size() / 2], sc[sc.size() / 10], sc[sc.size() * 9 / 10],
            sum / wall.size() );
    if( flat_alternate ) {
        set_bubble_flat( true );
        std::sort( cpu_map.begin(), cpu_map.end() );
        std::sort( cpu_flat.begin(), cpu_flat.end() );
        printf( "alternating blocks of 10 turns, cpu median: std::map storage %.2f ms, flat fields %.2f ms\n",
                cpu_map[cpu_map.size() / 2], cpu_flat[cpu_flat.size() / 2] );
        const auto pct = []( const std::vector<double> &v, double q ) {
            return v[std::min( v.size() - 1, static_cast<size_t>( q * v.size() ) )];
        };
        printf( "  std::map p50 %.2f p95 %.2f p99 %.2f max %.2f | flat p50 %.2f p95 %.2f p99 %.2f max %.2f ms\n",
                pct( cpu_map, 0.5 ), pct( cpu_map, 0.95 ), pct( cpu_map, 0.99 ), cpu_map.back(),
                pct( cpu_flat, 0.5 ), pct( cpu_flat, 0.95 ), pct( cpu_flat, 0.99 ), cpu_flat.back() );
    }
    printf( "next roll %d\n", rng( 0, 1000000000 ) );
}
