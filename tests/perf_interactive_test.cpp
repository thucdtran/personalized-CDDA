// Interactive menus other than crafting, at 16k items around: what each one computes
// when it opens or redraws, outside the UI (best of 3, ms).  Hidden; run e.g.
//   ./tests/cata_test "perf_interactive_menus"
// CATA_PERF_INTERACTIVE_N sets the item count (default 16000).
//
// - butcher menu (B): can_disassemble() of every item on the tile, then the rows
//   (generate_butcher_stack_display), as game::butcher() does before showing the menu
// - disassemble menu: can_disassemble() of every item in reach (the preset's is_shown)
// - look around, item pile under the cursor: tname() of every item on the tile, grouped
//   by name (what print_items_info() does on every cursor move onto the tile)
// - construction menu, cycling the "ready / buildable" filter: player_can_build() for
//   every construction against the crafting inventory

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "butcher_stack_display.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "character_attire.h"
#include "construction.h"
#include "coordinates.h"
#include "game.h"
#include "item.h"
#include "item_location.h"
#include "visitable.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "point.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"

static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_2x4( "2x4" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_scrap( "scrap" );

namespace
{

double ms_since( std::chrono::steady_clock::time_point t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

double best_of3( const std::function<void()> &f )
{
    double best = 1e300;
    for( int i = 0; i < 3; ++i ) {
        const auto t0 = std::chrono::steady_clock::now();
        f();
        best = std::min( best, ms_since( t0 ) );
    }
    return best;
}

enum class pile { salt, kinds10, distinct_shirts };

item pile_item( pile k, int i )
{
    switch( k ) {
        case pile::salt:
            return item( itype_seasoning_salt );
        case pile::kinds10: {
            static const itype_id kinds[] = { itype_2x4, itype_rock, itype_jeans, itype_tshirt,
                                              itype_scrap, itype_seasoning_salt, itype_2x4, itype_rock,
                                              itype_jeans, itype_tshirt
                                            };
            return item( kinds[i % 10] );
        }
        case pile::distinct_shirts: {
            // a label keeps items from stacking and names them: N rows, N names
            item it( itype_tshirt );
            it.set_var( "item_label", "shirt " + std::to_string( i ) );
            return it;
        }
    }
    return item();
}

const char *pile_name( pile k )
{
    switch( k ) {
        case pile::salt:
            return "identical salt";
        case pile::kinds10:
            return "10 kinds";
        case pile::distinct_shirts:
            return "distinct (labelled) t-shirts";
    }
    return "";
}

} // namespace

TEST_CASE( "perf_interactive_menus", "[.][perf][items][interactive]" )
{
    int n = 16000;
    if( const char *v = std::getenv( "CATA_PERF_INTERACTIVE_N" ) ) {
        n = std::max( 1, std::atoi( v ) );
    }
    printf( "\ninteractive menus, %d items on the avatar's tile (best of 3, ms)\n", n );
    printf( "%-30s %12s %12s %12s %12s %12s\n", "pile", "butcher", "  rows only", "disassemble",
            "look pile", "construct" );
    for( const pile k : {
             pile::salt, pile::kinds10, pile::distinct_shirts
         } ) {
        clear_avatar();
        clear_map_without_vision();
        clear_vehicles();
        set_time_to_day();
        avatar &u = get_avatar();
        map &here = get_map();
        const tripoint_bub_ms c( 60, 60, 0 );
        u.setpos( here, c );
        u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
        u.i_add( item( itype_knife_hunting ) );
        for( int i = 0; i < n; ++i ) {
            here.add_item( c, pile_item( k, i ) );
        }
        here.build_map_cache( 0, true );
        temp_crafting_inventory::query_cache_scope scope;
        u.invalidate_crafting_inventory();
        const temp_crafting_inventory &inv = u.crafting_inventory();

        std::vector<map_stack::iterator> listed;
        const double butcher = best_of3( [&]() {
            map_stack items = here.i_at( c );
            std::vector<map_stack::iterator> disassembles;
            for( map_stack::iterator it = items.begin(); it != items.end(); ++it ) {
                if( !it->is_corpse() && u.can_disassemble( *it, inv ).success() ) {
                    disassembles.push_back( it );
                }
            }
            ( void )generate_butcher_stack_display( disassembles );
            listed = std::move( disassembles );
        } );
        // the rows alone, for every item on the tile whether disassemblable or not
        std::vector<map_stack::iterator> all;
        map_stack items = here.i_at( c );
        for( map_stack::iterator it = items.begin(); it != items.end(); ++it ) {
            all.push_back( it );
        }
        const double rows = best_of3( [&]() {
            ( void )generate_butcher_stack_display( all );
        } );
        const double disassemble = best_of3( [&]() {
            int shown = 0;
            u.visit_items( [&]( const item_location & it ) {
                shown += u.can_disassemble( *it, inv ).success() ? 1 : 0;
                return VisitResponse::NEXT;
            } );
            for( const item &it : here.i_at( c ) ) {
                shown += u.can_disassemble( it, inv ).success() ? 1 : 0;
            }
            ( void )shown;
        } );
        const double look = best_of3( [&]() {
            std::map<std::string, int> names;
            for( const item &it : here.i_at( c ) ) {
                ++names[it.tname()];
            }
        } );
        const double construct = best_of3( [&]() {
            int ok = 0;
            for( const construction &con : get_constructions() ) {
                if( con.on_display && !con.is_blacklisted() ) {
                    ok += player_can_build( u, inv, con, true ) ? 1 : 0;
                }
            }
            ( void )ok;
        } );
        printf( "%-30s %12.1f %12.1f %12.1f %12.1f %12.1f   (%zu disassemblable)\n", pile_name( k ),
                butcher, rows, disassemble, look, construct, listed.size() );
        fflush( stdout );
    }
}
