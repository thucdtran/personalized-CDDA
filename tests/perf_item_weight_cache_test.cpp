// Cached pocket weights (src/item_weight_epoch.h): filling one container item by
// item, the pattern behind AIM moves, pickup and zone sorting. Every put_in
// asks the pocket for its remaining weight; uncached that re-weighs everything
// already inside, so a fill of N items costs O(N^2) weight() calls.
//
// Run: ./tests/cata_test perf_item_weight_cache_fill
// Each size is timed with the cache on and off (CATA_ITEM_WEIGHT_CACHE=0
// behaviour) in the same process, and the resulting weights must match.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "item.h"
#include "item_weight_epoch.h"
#include "pocket_type.h"
#include "ret_val.h"
#include "type_id.h"
#include "units.h"

static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_can_beans( "can_beans" );

namespace
{
// fill a fresh debug backpack with n non-stacking items; returns ms
double fill_ms( int n, int64_t &weight_out )
{
    const itype_id kinds[] = { itype_jeans, itype_tshirt, itype_can_beans };
    item pack( itype_debug_backpack );
    const auto start = std::chrono::steady_clock::now();
    for( int i = 0; i < n; ++i ) {
        item it( kinds[i % 3] );
        // a distinct label keeps identical items from merging, as in a real pile
        it.set_var( "item_label", std::to_string( i ) );
        pack.put_in( it, pocket_type::CONTAINER );
    }
    const double ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                      start ).count();
    weight_out = to_milligram( pack.weight() );
    return ms;
}
} // namespace

TEST_CASE( "perf_item_weight_cache_fill", "[.][perf][items][weight_cache]" )
{
    printf( "\nFill one container item by item (put_in), cache on vs off\n" );
    printf( "%8s %14s %14s %8s %s\n", "N", "cache off ms", "cache on ms", "x", "weights" );
    std::vector<std::pair<int, std::pair<double, double>>> pts;
    for( const int n : {
             500, 1000, 2000, 4000
         } ) {
        int64_t w_off = 0;
        int64_t w_on = 0;
        item_weight_epoch::set_cache_enabled( false );
        const double off = fill_ms( n, w_off );
        item_weight_epoch::set_cache_enabled( true );
        const double on = fill_ms( n, w_on );
        printf( "%8d %14.2f %14.2f %8.1f %s\n", n, off, on, off / on,
                w_off == w_on ? "same" : "DIFFERENT" );
        fflush( stdout );
        CHECK( w_off == w_on );
        pts.emplace_back( n, std::make_pair( off, on ) );
    }
    const auto k = [&]( bool on ) {
        const double x0 = std::log( pts.front().first );
        const double x1 = std::log( pts.back().first );
        const double y0 = std::log( on ? pts.front().second.second : pts.front().second.first );
        const double y1 = std::log( on ? pts.back().second.second : pts.back().second.first );
        return ( y1 - y0 ) / ( x1 - x0 );
    };
    printf( "fitted exponent k (ms ~ N^k): cache off %.2f, cache on %.2f\n", k( false ), k( true ) );
}

namespace
{
struct latency_stats {
    double total_ms = 0;
    double p50_us = 0;
    double p95_us = 0;
    double p99_us = 0;
    double max_us = 0;
};

latency_stats summarize_us( std::vector<double> us )
{
    latency_stats s;
    std::sort( us.begin(), us.end() );
    for( const double v : us ) {
        s.total_ms += v / 1000.0;
    }
    const auto pct = [&us]( double p ) {
        return us[std::min( us.size() - 1, static_cast<size_t>( p * ( us.size() - 1 ) ) )];
    };
    s.p50_us = pct( 0.50 );
    s.p95_us = pct( 0.95 );
    s.p99_us = pct( 0.99 );
    s.max_us = us.back();
    return s;
}

// Per-put_in latency while growing a container from `start` to `start + ops`
// items. If `disturb_every` > 0, every that many inserts an unrelated item
// elsewhere changes its charges first, which invalidates every cached weight
// (the worst case for the cache: the next insert re-weighs the whole pocket).
latency_stats insert_latencies( int start, int ops, int disturb_every )
{
    const itype_id kinds[] = { itype_jeans, itype_tshirt, itype_can_beans };
    item pack( itype_debug_backpack );
    for( int i = 0; i < start; ++i ) {
        pack.put_in( item( kinds[i % 3] ), pocket_type::CONTAINER );
    }
    item elsewhere( itype_can_beans );
    std::vector<double> us;
    us.reserve( ops );
    for( int i = 0; i < ops; ++i ) {
        if( disturb_every > 0 && i % disturb_every == 0 ) {
            elsewhere.charges = elsewhere.charges + 0;
        }
        const item it( kinds[i % 3] );
        const auto t0 = std::chrono::steady_clock::now();
        pack.put_in( it, pocket_type::CONTAINER );
        us.push_back( std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() -
                      t0 ).count() );
    }
    return summarize_us( us );
}
} // namespace

// Variance view of the same thing: per-insert p50/p95/p99/max with the cache
// off and on, 3 interleaved reps each, and the burst case where every 50th
// insert follows an unrelated change that invalidates all caches.
TEST_CASE( "perf_item_weight_cache_insert_latency", "[.][perf][items][weight_cache]" )
{
    printf( "\nput_in latency into a container already holding 2000 items, 1000 inserts\n" );
    printf( "%-28s %4s %10s %9s %9s %9s %9s\n", "case", "rep", "total ms", "p50 us", "p95 us",
            "p99 us", "max us" );
    for( const int disturb : {
             0, 50
         } ) {
        for( int rep = 0; rep < 3; ++rep ) {
            for( const bool on : {
                     false, true
                 } ) {
                item_weight_epoch::set_cache_enabled( on );
                const latency_stats s = insert_latencies( 2000, 1000, disturb );
                const std::string label = std::string( on ? "cache on" : "cache off" ) +
                                          ( disturb ? ", invalidate /50" : "" );
                printf( "%-28s %4d %10.2f %9.1f %9.1f %9.1f %9.1f\n", label.c_str(), rep, s.total_ms,
                        s.p50_us, s.p95_us, s.p99_us, s.max_us );
                fflush( stdout );
            }
        }
    }
    item_weight_epoch::set_cache_enabled( true );
}
