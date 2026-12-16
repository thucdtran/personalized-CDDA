// Performance scenarios for zone-driven activities in a large base: sorting
// loot from an unsorted pile into many category zones. Hidden ([.][perf]).
//
//   ./tests/cata_test "perf_zone_sort_scaling"
//
// Env: CATA_PERF_ZONE_TURNS (turns of sorting to time, default 40),
//      CATA_PERF_ZONE_LEGACY=1 (run the pre-change code paths, zone_perf.h).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "clzones.h"
#include "coordinates.h"
#include "faction.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "type_id.h"
#include "zone_base_fixture.h"
#include "zone_perf.h"

namespace
{

struct sort_run {
    double scan_ms = 0;      // first dispatch: stage_init + THINK over all sources
    double mean_turn_ms = 0; // mean activity time per player turn while sorting
    double max_turn_ms = 0;
    int turns = 0;
    int moved = 0;           // items that left the unsorted tiles
};

double ms_since( const std::chrono::steady_clock::time_point &start )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

int turns_from_env()
{
    if( const char *v = std::getenv( "CATA_PERF_ZONE_TURNS" ) ) {
        return std::max( 1, std::atoi( v ) );
    }
    return 40;
}

sort_run run_sort( const zone_base_fixture::layout &lay, int turns )
{
    avatar &u = get_avatar();
    map &here = get_map();
    sort_run r;
    const int before = zone_base_fixture::items_on( lay.unsorted_tiles );
    u.assign_activity( zone_sort_activity_actor() );
    u.set_moves( u.get_speed() );
    {
        const auto start = std::chrono::steady_clock::now();
        u.activity.do_turn( u );
        r.scan_ms = ms_since( start );
    }
    double total = 0;
    for( int t = 0; t < turns; ++t ) {
        if( u.activity.is_null() && !u.is_auto_moving() ) {
            break;
        }
        u.set_moves( u.get_speed() );
        if( u.is_auto_moving() ) {
            // walking is not timed: teleport to the end of the route
            u.setpos( here, here.get_bub( *u.destination_point ) );
            here.build_map_cache( u.posz() );
            u.start_destination_activity();
        }
        const auto start = std::chrono::steady_clock::now();
        int dispatches = 0;
        while( u.get_moves() > 0 && u.activity ) {
            u.activity.do_turn( u );
            dispatches++;
        }
        const double ms = ms_since( start );
        if( std::getenv( "CATA_PERF_ZONE_DEBUG" ) ) {
            printf( "   turn %d: %8.2f ms dispatches %d moves %d\n", t, ms, dispatches, u.get_moves() );
        }
        calendar::turn += 1_turns;
        total += ms;
        r.max_turn_ms = std::max( r.max_turn_ms, ms );
        ++r.turns;
    }
    r.mean_turn_ms = r.turns ? total / r.turns : 0;
    r.moved = before - zone_base_fixture::items_on( lay.unsorted_tiles );
    u.cancel_activity();
    u.clear_destination();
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

void print_series( const char *label, const char *var,
                   const std::vector<std::pair<double, double>> &pts )
{
    printf( "%-44s", label );
    for( const auto &[x, y] : pts ) {
        printf( "  %s=%-6.0f %9.3f ms", var, x, y );
    }
    printf( "   k = %.2f\n", fit_k( pts ) );
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_zone_sort_scaling", "[.][perf][zones]" )
{
    const int turns = turns_from_env();
    const char *legacy_env = std::getenv( "CATA_PERF_ZONE_LEGACY" );
    zone_perf::legacy = legacy_env != nullptr && std::atoi( legacy_env ) != 0;
    printf( "\n%s code paths\n", zone_perf::legacy ? "LEGACY (pre-change)" : "current" );
    // CATA_PERF_ZONE_ONLY=<N>,<Z>,<sortable 0/1>: one configuration (for profiling)
    if( const char *only = std::getenv( "CATA_PERF_ZONE_ONLY" ) ) {
        int n = 0;
        int z = 0;
        int sortable = 1;
        if( std::sscanf( only, "%d,%d,%d", &n, &z, &sortable ) >= 2 ) {
            zone_base_fixture::layout lay = zone_base_fixture::build( z, n, sortable != 0 );
            if( std::getenv( "CATA_PERF_ZONE_DEBUG" ) ) {
                for( const item &it : get_map().i_at( lay.unsorted_tiles[0] ) ) {
                    printf( "  %s -> %s\n", it.typeId().c_str(),
                            zone_manager::get_manager().get_near_zone_type_for_item( it,
                                    get_avatar().pos_abs(), MAX_VIEW_DISTANCE,
                                    faction_id( "your_followers" ) ).c_str() );
                }
            }
            const sort_run r = run_sort( lay, turns );
            printf( "  Z=%d N=%d %s scan %9.3f ms  per-turn %8.3f ms (max %8.3f) turns %d moved %d\n",
                    z, n, sortable ? "sortable" : "unsortable", r.scan_ms, r.mean_turn_ms, r.max_turn_ms,
                    r.turns, r.moved );
            zone_perf::legacy = false;
            return;
        }
    }
    printf( "\nZone sort scaling (k = fitted exponent; per-turn = mean activity ms per player turn"
            " over %d turns)\n", turns );

    // N scaling at a fixed zone count
    for( const bool sortable : { false, true } ) {
        std::vector<std::pair<double, double>> scan;
        std::vector<std::pair<double, double>> per_turn;
        for( int n : { 1000, 2000, 5000, 10000, 20000 } ) {
            zone_base_fixture::layout lay = zone_base_fixture::build( 20, n, sortable );
            const sort_run r = run_sort( lay, sortable ? turns : 0 );
            scan.emplace_back( n, r.scan_ms );
            per_turn.emplace_back( n, r.mean_turn_ms );
            printf( "  Z=20 N=%-6d %s scan %9.3f ms  per-turn %8.3f ms (max %8.3f) turns %d moved %d\n",
                    n, sortable ? "sortable  " : "unsortable", r.scan_ms, r.mean_turn_ms,
                    r.max_turn_ms, r.turns, r.moved );
        }
        print_series( sortable ? "scan, sortable pile (Z=20)" : "scan, unsortable pile (Z=20)",
                      "N", scan );
        if( sortable ) {
            print_series( "per-turn sorting (Z=20)", "N", per_turn );
        }
    }
    // Z scaling at a fixed item count
    for( const bool sortable : { false, true } ) {
        std::vector<std::pair<double, double>> scan;
        std::vector<std::pair<double, double>> per_turn;
        for( int z : { 10, 20, 35, 50 } ) {
            zone_base_fixture::layout lay = zone_base_fixture::build( z, 5000, sortable );
            const sort_run r = run_sort( lay, sortable ? turns : 0 );
            scan.emplace_back( z, r.scan_ms );
            per_turn.emplace_back( z, r.mean_turn_ms );
            printf( "  Z=%-3d N=5000 %s scan %9.3f ms  per-turn %8.3f ms (max %8.3f) turns %d moved %d\n",
                    z, sortable ? "sortable  " : "unsortable", r.scan_ms, r.mean_turn_ms,
                    r.max_turn_ms, r.turns, r.moved );
        }
        print_series( sortable ? "scan, sortable pile (N=5000)" : "scan, unsortable pile (N=5000)",
                      "Z", scan );
        if( sortable ) {
            print_series( "per-turn sorting (N=5000)", "Z", per_turn );
        }
    }
    zone_perf::legacy = false;
}
