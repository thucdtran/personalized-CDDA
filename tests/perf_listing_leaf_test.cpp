// Identical-item piles in the examine-container and pickup menus, with the
// childless-item skip (src/inventory_listing_fastpath.h) off and on,
// interleaved in one process, best of 7 rounds each. The lists themselves are
// compared by inventory_menus_same_with_and_without_childless_skip.
//
// Run: ./tests/cata_test perf_listing_childless_skip   (CATA_PERF_LISTING_N, default 16000)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "game.h"
#include "inventory_listing_fastpath.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_selector.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "type_id.h"

static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

namespace
{
double best_ms( const std::function<void()> &f, bool skip, double &best )
{
    inventory_listing::skip_childless = skip;
    const auto t0 = std::chrono::steady_clock::now();
    f();
    const double ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                      t0 ).count();
    best = std::min( best, ms );
    return ms;
}
} // namespace

TEST_CASE( "perf_listing_childless_skip", "[.][perf][items][inventory]" )
{
    const int n = std::getenv( "CATA_PERF_LISTING_N" ) ?
                  std::max( 1, std::atoi( std::getenv( "CATA_PERF_LISTING_N" ) ) ) : 16000;
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    map &here = get_map();
    const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
    item &bag = here.add_item( p, item( itype_debug_backpack ) );
    for( int i = 0; i < n; ++i ) {
        bag.put_in( item( itype_welding_rod_steel ), pocket_type::CONTAINER );
    }
    const tripoint_bub_ms q = get_avatar().pos_bub() + tripoint::west;
    for( int i = 0; i < n; ++i ) {
        here.add_item( q, item( itype_welding_rod_steel ) );
    }
    item_location loc( map_cursor( here.get_abs( p ) ), &bag );
    const std::function<void()> examine = [&]() {
        inventory_examiner ex( get_avatar(), loc );
        ex.add_contained_items( loc );
    };
    const std::function<void()> pickup = [&]() {
        pickup_selector ps( get_avatar() );
        ps.add_map_items( q );
    };
    printf( "\n%d identical items; best of 7 interleaved rounds (ms)\n", n );
    printf( "%-34s %10s %10s %7s\n", "", "skip off", "skip on", "x" );
    for( const auto &[name, f] : {
             std::make_pair( "examine container (identical)", examine ),
             std::make_pair( "pickup menu, one tile (identical)", pickup )
         } ) {
        double off = 1e300;
        double on = 1e300;
        for( int r = 0; r < 7; ++r ) {
            best_ms( f, false, off );
            best_ms( f, true, on );
        }
        printf( "%-34s %10.3f %10.3f %7.2f\n", name, off, on, off / on );
        fflush( stdout );
    }
    inventory_listing::skip_childless = true;
}
