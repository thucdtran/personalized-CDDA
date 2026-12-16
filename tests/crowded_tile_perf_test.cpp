// Crowded-tile probes: the cost of adding one item to a tile that already holds
// N items, and of zombies dying onto a growing pile. Hidden ("[.]"); run with
//   ./tests/cata_test "[crowded_tile]"
// k is the fitted exponent of time ~ N^k (see perf_scenarios_test.cpp).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <list>
#include <string>
#include <utility>
#include <vector>

#include "activity_handlers.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "mapgen_functions.h"
#include "monster.h"
#include "player_helpers.h"
#include "point.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "type_id.h"

static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_nail( "nail" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

static const mtype_id mon_zombie( "mon_zombie" );

namespace
{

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

void print_points( const std::string &name, const std::vector<std::pair<double, double>> &pts )
{
    printf( "%-52s", name.c_str() );
    for( const auto &[n, us] : pts ) {
        printf( "  N=%-5.0f %9.2f us", n, us );
    }
    printf( "   k = %.2f\n", fit_k( pts ) );
    fflush( stdout );
}

void fresh_world()
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    clear_creatures();
}

// A mixed pile: rods, clothes, cans, nails (count by charges, one stack) and corpses.
void fill_mixed( const tripoint_bub_ms &p, int n )
{
    map &here = get_map();
    for( int i = 0; i < n; ++i ) {
        switch( i % 5 ) {
            case 0:
                here.add_item( p, item( itype_welding_rod_steel ) );
                break;
            case 1:
                here.add_item( p, item( itype_jeans ) );
                break;
            case 2:
                here.add_item( p, item( itype_can_beans ) );
                break;
            case 3:
                here.add_item( p, item( itype_welding_rod_steel ) );
                break;
            default:
                here.add_item( p, item::make_corpse( mon_zombie, calendar::turn ) );
                break;
        }
    }
}

} // namespace

TEST_CASE( "crowded_tile_add_item_scaling", "[.][perf][crowded_tile]" )
{
    const tripoint_bub_ms pile( 61, 60, 0 );
    const int adds = 64;
    struct kind {
        const char *name;
        std::function<item()> make;
    };
    const std::vector<kind> kinds = {
        { "add_item_or_charges rod onto N-item tile", [] { return item( itype_welding_rod_steel ); } },
        { "add_item_or_charges nails (charges) onto N-item tile", [] { return item( itype_nail, calendar::turn, 5 ); } },
        { "add_item_or_charges corpse onto N-item tile", [] { return item::make_corpse( mon_zombie, calendar::turn ); } },
    };
    printf( "\nper-add cost, %d adds per point\n", adds );
    for( const kind &k : kinds ) {
        std::vector<std::pair<double, double>> pts;
        for( int n : {
                 250, 1000, 4000
             } ) {
            fresh_world();
            fill_mixed( pile, n - adds );
            const auto start = std::chrono::steady_clock::now();
            for( int i = 0; i < adds; ++i ) {
                get_map().add_item_or_charges( pile, k.make() );
            }
            const double us = std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() -
                              start ).count() / adds;
            pts.emplace_back( n, us );
        }
        print_points( k.name, pts );
    }

    // Zombies (wearing their gear) dying one after another onto the same tile.
    {
        std::vector<std::pair<double, double>> pts;
        for( int n : {
                 10, 30, 100
             } ) {
            fresh_world();
            map &here = get_map();
            const auto start = std::chrono::steady_clock::now();
            for( int i = 0; i < n; ++i ) {
                monster &zed = spawn_test_monster( "mon_zombie", pile, true );
                zed.die( &here, nullptr );
                g->cleanup_dead();
            }
            const double us = std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() -
                              start ).count() / n;
            pts.emplace_back( n, us );
            printf( "  (%d zombies left %zu items on the tile)\n", n, here.i_at( pile ).size() );
        }
        print_points( "zombie dies onto a pile of N corpses, per death", pts );
    }
}


// spawn_items() of K items onto a tile already holding N items, with the
// add_items_batch memo off (old path) and on.
TEST_CASE( "crowded_tile_spawn_items_batch", "[.][perf][crowded_tile]" )
{
    const tripoint_bub_ms pile( 61, 60, 0 );
    const int k = 200;
    printf( "\nspawn_items of %d rods onto a tile holding N items, per item\n", k );
    const bool was_enabled = map::add_items_batch_enabled;
    for( bool enabled : {
             false, true
         } ) {
        map::add_items_batch_enabled = enabled;
        std::vector<std::pair<double, double>> pts;
        for( int n : {
                 250, 1000, 3800
             } ) {
            fresh_world();
            fill_mixed( pile, n );
            const std::vector<item> batch( k, item( itype_welding_rod_steel ) );
            const auto start = std::chrono::steady_clock::now();
            get_map().spawn_items( pile, batch );
            pts.emplace_back( n, std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() -
                              start ).count() / k );
        }
        print_points( enabled ? "  memo on" : "  memo off (old path)", pts );
    }
    printf( "drop_on_map of %d rods by the avatar onto a tile holding N items, per item\n", k );
    for( bool enabled : {
             false, true
         } ) {
        map::add_items_batch_enabled = enabled;
        std::vector<std::pair<double, double>> pts;
        for( int n : {
                 250, 1000, 3800
             } ) {
            fresh_world();
            fill_mixed( pile, n );
            const std::list<item> batch( k, item( itype_welding_rod_steel ) );
            const auto start = std::chrono::steady_clock::now();
            drop_on_map( get_avatar(), item_drop_reason::deliberate, batch, &get_map(), pile );
            pts.emplace_back( n, std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() -
                              start ).count() / k );
        }
        print_points( enabled ? "  memo on" : "  memo off (old path)", pts );
    }
    map::add_items_batch_enabled = was_enabled;
}

// What every data load spends computing blueprint requirements
// (recipe finalize -> get_changed_ids_from_update), memo off and on.
TEST_CASE( "crowded_tile_blueprint_scan", "[.][perf][crowded_tile]" )
{
    const bool was_enabled = map::add_items_batch_enabled;
    for( bool enabled : {
             false, true
         } ) {
        map::add_items_batch_enabled = enabled;
        std::vector<std::pair<double, std::string>> t;
        for( const auto &[id, rec] : recipe_dict ) {
            if( !rec.is_blueprint() ) {
                continue;
            }
            const auto start = std::chrono::steady_clock::now();
            get_changed_ids_from_update( rec.get_blueprint(), {} );
            t.emplace_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                            start ).count(), rec.get_blueprint().str() );
        }
        std::sort( t.rbegin(), t.rend() );
        double total = 0;
        for( const auto &e : t ) {
            total += e.first;
        }
        printf( "\nblueprint reqs, memo %s: total %.1f ms over %zu blueprints\n", enabled ? "on" : "off",
                total, t.size() );
        for( size_t i = 0; i < 4 && i < t.size(); ++i ) {
            printf( "%10.1f ms %s\n", t[i].first, t[i].second.c_str() );
        }
    }
    map::add_items_batch_enabled = was_enabled;
}
