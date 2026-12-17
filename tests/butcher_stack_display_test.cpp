// The butcher menu's rows must not change with the name index: same rows (first item of
// each name, in order of first appearance) and the same counts.

#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "butcher_stack_display.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "point.h"
#include "type_id.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );

namespace
{
std::vector<std::pair<int, int>> rows_of( map_stack &items,
        const std::vector<map_stack::iterator> &its, bool indexed )
{
    const bool was = butcher_stack_index_enabled();
    butcher_stack_index_enabled() = indexed;
    std::vector<std::pair<int, int>> out;
    for( const auto &[it, count] : generate_butcher_stack_display( its ) ) {
        out.emplace_back( static_cast<int>( std::distance( items.begin(), it ) ), count );
    }
    butcher_stack_index_enabled() = was;
    return out;
}
} // namespace

TEST_CASE( "butcher_rows_same_with_name_index", "[item]" )
{
    clear_map_without_vision();
    map &here = get_map();
    const tripoint_bub_ms p( 60, 60, 0 );
    for( int i = 0; i < 300; ++i ) {
        if( i % 7 == 0 ) {
            item shirt( itype_tshirt );
            shirt.set_var( "item_label", "shirt " + std::to_string( i % 21 ) );
            here.add_item( p, shirt );
        } else if( i % 5 == 0 ) {
            here.add_item( p, item( itype_water_clean, calendar::turn, 1 + i % 4 ) );
        } else {
            here.add_item( p, item( i % 3 == 0 ? itype_2x4 : i % 3 == 1 ? itype_rock : itype_scrap ) );
        }
    }
    map_stack items = here.i_at( p );
    std::vector<map_stack::iterator> all;
    std::vector<map_stack::iterator> some;
    int i = 0;
    for( map_stack::iterator it = items.begin(); it != items.end(); ++it, ++i ) {
        all.push_back( it );
        if( i % 3 != 1 ) {
            some.push_back( it );
        }
    }
    for( const std::vector<map_stack::iterator> *its : {
             &all, &some
         } ) {
        const std::vector<std::pair<int, int>> scanned = rows_of( items, *its, false );
        const std::vector<std::pair<int, int>> indexed = rows_of( items, *its, true );
        CHECK( scanned.size() > 3 );
        CHECK( scanned == indexed );
    }
    CHECK( rows_of( items, {}, true ).empty() );
}
