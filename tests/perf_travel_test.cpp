// Personal fork: travel stutter. Walk the avatar through a town one submap at a
// time and time each map shift (game::update_map: shift, load or generate the
// new submaps, cache rebuild, monster spawns, overmap seen).
// Hidden ("[.][perf]"); run explicitly:
//   ./tests/cata_test "perf_travel_walk"
// Env: CATA_PERF_TRAVEL_STEPS (default 50), CATA_PERF_TRAVEL_SHUTTLE (extra passes
//      back and forth over ground in memory), CATA_PERF_TRAVEL_STEPS_DUMP (per step),
//      CATA_PERF_TRAVEL_AB=reconcile|transparency|uniform|all (old vs new,
//      alternating steps over ground in memory).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "game.h"
#include "item.h"
#include "item_pocket.h"
#include "map.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "overmapbuffer.h"
#include "map_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "map_shift_caches.h"
#include "reconcile_walk.h"
#include "rng.h"
#include "type_id.h"

static const itype_id itype_backpack( "backpack" );
static const itype_id itype_rock( "rock" );

namespace
{

struct leg_stats {
    double median = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
    double worst = 0.0;
    double mean = 0.0;
};

leg_stats stats_of( std::vector<double> v )
{
    leg_stats s;
    if( v.empty() ) {
        return s;
    }
    s.mean = std::accumulate( v.begin(), v.end(), 0.0 ) / v.size();
    std::sort( v.begin(), v.end() );
    s.median = v[v.size() / 2];
    // nearest rank
    const auto rank = [&v]( const double q ) {
        return v[std::min( v.size() - 1, static_cast<size_t>( std::ceil( q * v.size() ) ) - 1 )];
    };
    s.p95 = rank( 0.95 );
    s.p99 = rank( 0.99 );
    s.worst = v.back();
    return s;
}

// one step: the avatar moves a submap in direction dx, the map follows
double step( const int dx )
{
    map &here = get_map();
    avatar &u = get_avatar();
    u.setpos( here, u.pos_bub( here ) + tripoint( dx * SEEX, 0, 0 ) );
    const auto t0 = std::chrono::steady_clock::now();
    g->update_map( u );
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

void print_leg( const char *name, const std::vector<double> &ms )
{
    const leg_stats s = stats_of( ms );
    printf( "%-34s steps %3zu  p50 %7.2f  p95 %7.2f  p99 %7.2f  max %7.2f  mean %7.2f ms\n", name,
            ms.size(), s.median, s.p95, s.p99, s.worst, s.mean );
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_travel_walk", "[.][perf][travel]" )
{
    const int steps = std::getenv( "CATA_PERF_TRAVEL_STEPS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_TRAVEL_STEPS" ) ) ) : 50;
    clear_avatar();
    rng_set_engine_seed( 4711 );
    avatar &u = get_avatar();
    const city_reference town = overmap_buffer.closest_city( u.pos_abs_sm() );
    REQUIRE( town );
    // start half the walk west of the town centre, at ground level
    const tripoint_abs_sm start = tripoint_abs_sm( town.abs_sm_pos.xy(), 0 ) - point( steps / 2, 0 );
    g->place_player_overmap( project_to<coords::omt>( start ) );
    printf( "\ntown at %s; walking %d submaps east from %s and back\n",
            town.abs_sm_pos.to_string().c_str(), steps, u.pos_abs_sm().to_string().c_str() );

    std::vector<double> out;
    for( int i = 0; i < steps; ++i ) {
        out.push_back( step( 1 ) );
    }
    print_leg( "out (fresh ground, mapgen)", out );

    // what a save does: write everything, drop the quads outside the bubble
    const auto t0 = std::chrono::steady_clock::now();
    MAPBUFFER.save();
    printf( "save + unload: %.1f ms\n", std::chrono::duration<double, std::milli>
            ( std::chrono::steady_clock::now() - t0 ).count() );

    std::vector<double> back;
    for( int i = 0; i < steps; ++i ) {
        back.push_back( step( -1 ) );
    }
    print_leg( "back (visited, loaded from disk)", back );

    std::vector<double> again;
    for( int i = 0; i < steps; ++i ) {
        again.push_back( step( 1 ) );
    }
    print_leg( "out again (visited, in memory)", again );
    // more walking over ground already in memory, back and forth, for profiling
    // the shift itself
    if( const char *v = std::getenv( "CATA_PERF_TRAVEL_SHUTTLE" ) ) {
        std::vector<double> shuttle;
        for( int pass = 0; pass < std::atoi( v ); ++pass ) {
            for( int i = 0; i < steps; ++i ) {
                shuttle.push_back( step( pass % 2 == 0 ? -1 : 1 ) );
            }
        }
        print_leg( "shuttle (visited, in memory)", shuttle );
    }
    // in-process A/B over ground in memory: each step alternates a switch
    // (reconcile, transparency, uniform, or all of them)
    if( const char *which = std::getenv( "CATA_PERF_TRAVEL_AB" ) ) {
        const std::string w = which;
        std::vector<double> ab[2];
        for( int pass = 0; pass < 6; ++pass ) {
            for( int i = 0; i < steps; ++i ) {
                const int mode = i % 2;
                if( w == "reconcile" || w == "all" ) {
                    reconcile_fast_walk = mode == 1;
                }
                if( w == "transparency" || w == "all" ) {
                    shift_keeps_transparency = mode == 1;
                }
                if( w == "uniform" || w == "all" ) {
                    scene_uniform_shortcut = mode == 1;
                }
                ab[mode].push_back( step( pass % 2 == 0 ? -1 : 1 ) );
            }
        }
        reconcile_fast_walk = true;
        shift_keeps_transparency = true;
        scene_uniform_shortcut = true;
        print_leg( ( "A/B " + w + ": old" ).c_str(), ab[0] );
        print_leg( ( "A/B " + w + ": new" ).c_str(), ab[1] );
    }
    if( std::getenv( "CATA_PERF_TRAVEL_STEPS_DUMP" ) ) {
        for( size_t i = 0; i < out.size(); ++i ) {
            printf( "step %3zu  out %8.2f  back %8.2f  again %8.2f\n", i, out[i], back[i], again[i] );
        }
    }
}

// A shift's cost against the number of items in the bubble (a big base):
// N rocks and filled backpacks spread over the map, then steps back and forth
// over ground in memory, alternating the full and the fast reconcile walk.
TEST_CASE( "perf_travel_items_scaling", "[.][perf][travel]" )
{
    clear_avatar();
    clear_map();
    rng_set_engine_seed( 4712 );
    map &here = get_map();
    printf( "\nshift over ground in memory with N items in the bubble, median ms\n" );
    printf( "%8s %12s %12s\n", "items", "full walk", "fast walk" );
    std::vector<std::pair<double, double>> fit[2];
    int placed = 0;
    for( const int target : {
             2000, 8000, 32000, 128000
         } ) {
        while( placed < target ) {
            const tripoint_bub_ms p( rng( 0, MAPSIZE_X - 1 ), rng( 0, MAPSIZE_Y - 1 ), 0 );
            if( one_in( 8 ) ) {
                item bag( itype_backpack );
                for( int k = 0; k < 7; ++k ) {
                    bag.put_in( item( itype_rock ), pocket_type::CONTAINER );
                }
                here.add_item( p, bag );
                placed += 8;
            } else {
                here.add_item( p, item( itype_rock ) );
                ++placed;
            }
        }
        std::vector<double> ab[2];
        for( int i = 0; i < 24; ++i ) {
            const int mode = ( i / 2 ) % 2;
            reconcile_fast_walk = mode == 1;
            // out and back, so the items stay in the bubble
            ab[mode].push_back( step( i % 2 == 0 ? 1 : -1 ) );
        }
        reconcile_fast_walk = true;
        const double a = stats_of( ab[0] ).median;
        const double b = stats_of( ab[1] ).median;
        printf( "%8d %12.2f %12.2f\n", placed, a, b );
        fflush( stdout );
        fit[0].emplace_back( placed, a );
        fit[1].emplace_back( placed, b );
    }
    for( int mode = 0; mode < 2; ++mode ) {
        double sx = 0;
        double sy = 0;
        double sxx = 0;
        double sxy = 0;
        for( const auto &[x, y] : fit[mode] ) {
            sx += std::log( x );
            sy += std::log( y );
            sxx += std::log( x ) * std::log( x );
            sxy += std::log( x ) * std::log( y );
        }
        const double n = fit[mode].size();
        printf( "%s walk: shift ~ items^k, k = %.2f\n", mode == 0 ? "full" : "fast",
                ( n * sxy - sx * sy ) / ( n * sxx - sx * sx ) );
    }
    clear_map();
}
