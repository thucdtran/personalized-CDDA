// Performance probes for adding items to a character who already carries many
// (upstream #87640, #87034). Hidden ("[.]"); run explicitly, e.g.
//   ./tests/cata_test "perf_pickup_scaling" -d yes
// Each probe times one operation at several carried counts N and fits the
// exponent k in time ~ N^k (k ~ 1: linear per call, so quadratic over N calls).

#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_scope_helpers.h"
#include "cata_catch.h"
#include "game.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "pocket_sum_cache.h"
#include "type_id.h"

static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_socks( "socks" );

namespace
{

double ms_since( std::chrono::steady_clock::time_point start )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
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
    const double denom = n * sxx - sx * sx;
    return n < 2 || denom == 0 ? 0 : ( n * sxy - sx * sy ) / denom;
}

struct pickup_probe {
    std::string name;
    std::vector<std::pair<double, double>> points; // (N, ms)
};

void print_pickup_probe( const pickup_probe &p )
{
    printf( "%-52s", p.name.c_str() );
    for( const auto &[n, ms] : p.points ) {
        printf( "  N=%-6.0f %10.4f ms", n, ms );
    }
    printf( "   k = %.2f\n", fit_k( p.points ) );
    fflush( stdout );
}

void setup_pickup_world()
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    get_map().build_map_cache( 0, true );
}

} // namespace

TEST_CASE( "perf_pickup_scaling", "[.][perf][items][pickup]" )
{
    printf( "\nPickup / i_add with N items carried (k = fitted exponent)\n" );
    // time the cache itself, not its test-only verification
    restore_on_out_of_scope restore_verify( pocket_sum_cache::verify );
    pocket_sum_cache::verify = false;
    pickup_probe setup{ "carry N: i_add N onto empty backpack (total)", {} };
    pickup_probe add_one{ "i_add one item, N carried (per item)", {} };
    pickup_probe pickup{ "pickup activity 50 from ground, N carried (total)", {} };
    pickup_probe wear{ "wear socks, N carried", {} };
    pickup_probe info{ "item::info() of one carried item, N carried", {} };
    const int extra = 50;
    for( int n : {
             1000, 4000, 16000
         } ) {
        setup_pickup_world();
        avatar &u = get_avatar();
        u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
        auto start = std::chrono::steady_clock::now();
        for( int i = 0; i < n; ++i ) {
            u.i_add( item( itype_seasoning_salt ) );
        }
        setup.points.emplace_back( n, ms_since( start ) );

        start = std::chrono::steady_clock::now();
        for( int i = 0; i < extra; ++i ) {
            u.i_add( item( itype_seasoning_salt ) );
        }
        add_one.points.emplace_back( n, ms_since( start ) / extra );

        map &here = get_map();
        std::vector<item_location> targets;
        for( int i = 0; i < extra; ++i ) {
            item &it = here.add_item( u.pos_bub(), item( itype_seasoning_salt ) );
            targets.emplace_back( map_cursor( u.pos_abs() ), &it );
        }
        const std::vector<int> quantities( targets.size(), 0 );
        u.assign_activity( pickup_activity_actor( targets, quantities, u.pos_bub(), false ) );
        start = std::chrono::steady_clock::now();
        for( int turn = 0; turn < 10000 && u.activity; ++turn ) {
            u.set_moves( 100 );
            u.activity.do_turn( u );
        }
        pickup.points.emplace_back( n, ms_since( start ) );
        CHECK( here.i_at( u.pos_bub() ).empty() );

        start = std::chrono::steady_clock::now();
        u.wear_item( item( itype_socks ), false );
        wear.points.emplace_back( n, ms_since( start ) );

        const item *one = nullptr;
        u.visit_items( [&one]( const item_location & loc ) {
            if( loc->typeId() == itype_seasoning_salt ) {
                one = loc.get_item();
                return VisitResponse::ABORT;
            }
            return VisitResponse::NEXT;
        } );
        REQUIRE( one != nullptr );
        start = std::chrono::steady_clock::now();
        ( void )one->info( true );
        info.points.emplace_back( n, ms_since( start ) );
    }
    for( const pickup_probe *p : {
             &setup, &add_one, &pickup, &wear, &info
         } ) {
        print_pickup_probe( *p );
    }
}

// Picking up K items from the ground into an empty bag: the bag holds 0..K-1
// items while they come in, so any per-item walk of the bag makes this O(K^2).
TEST_CASE( "perf_pickup_into_empty_bag", "[.][perf][items][pickup]" )
{
    printf( "\nPickup activity: K items from the ground into an empty bag\n" );
    restore_on_out_of_scope restore_verify( pocket_sum_cache::verify );
    pocket_sum_cache::verify = false;
    pickup_probe into_bag{ "pickup activity K from ground, empty bag (total)", {} };
    for( int k : {
             100, 500, 2000
         } ) {
        setup_pickup_world();
        avatar &u = get_avatar();
        u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
        map &here = get_map();
        std::vector<item_location> targets;
        for( int i = 0; i < k; ++i ) {
            item &it = here.add_item( u.pos_bub(), item( itype_seasoning_salt ) );
            targets.emplace_back( map_cursor( u.pos_abs() ), &it );
        }
        const std::vector<int> quantities( targets.size(), 0 );
        u.assign_activity( pickup_activity_actor( targets, quantities, u.pos_bub(), false ) );
        const auto start = std::chrono::steady_clock::now();
        for( int turn = 0; turn < 100000 && u.activity; ++turn ) {
            u.set_moves( 100 );
            u.activity.do_turn( u );
        }
        into_bag.points.emplace_back( k, ms_since( start ) );
        CHECK( here.i_at( u.pos_bub() ).empty() );
    }
    print_pickup_probe( into_bag );
}
