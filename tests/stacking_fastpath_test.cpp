// item::aggregated_contents() with and without the shared stacks_with() result
// (src/stacking_fastpath.h): the aggregate (header, count, segment bits) and
// the container names it produces must be identical.

#include <string>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "flag.h"
#include "item.h"
#include "item_factory.h"
#include "item_tname.h"
#include "itype.h"
#include "pocket_type.h"
#include "ret_val.h"
#include "stacking_fastpath.h"
#include "type_id.h"

static const itype_id itype_apple( "apple" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

namespace
{
struct agg_sig {
    const item *header;
    unsigned int count;
    tname::segment_bitset bits;
    std::string name;
    std::string name_many;
    bool operator==( const agg_sig &o ) const {
        return header == o.header && count == o.count && bits == o.bits && name == o.name &&
               name_many == o.name_many;
    }
};

agg_sig sig( const item &container )
{
    const item::aggregate_t a = container.aggregated_contents();
    return { a.header, a.count, a.info.bits, container.tname(), container.tname( 2 ) };
}

int check_same( const item &container, const std::string &what )
{
    stacking_fastpath::enabled = false;
    const agg_sig ref = sig( container );
    stacking_fastpath::enabled = true;
    const agg_sig fast = sig( container );
    INFO( what << ": " << ref.name << " / " << fast.name );
    CHECK( ref == fast );
    return 1;
}
} // namespace

TEST_CASE( "aggregated_contents_same_with_and_without_shared_stacking",
           "[item][tname][stacking_fastpath]" )
{
    int compared = 0;
    const auto fill = []( const std::vector<item> &items ) {
        item bag( itype_debug_backpack );
        for( const item &it : items ) {
            REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
        }
        return bag;
    };
    // identical items; mostly-identical with a few odd ones out; mixed
    std::vector<item> same( 200, item( itype_welding_rod_steel ) );
    compared += check_same( fill( same ), "identical rods" );
    std::vector<item> odd = same;
    odd[7].set_var( "item_label", "odd" );
    odd[50].set_flag( flag_FILTHY );
    odd[120].set_damage( odd[120].max_damage() / 2 );
    compared += check_same( fill( odd ), "rods, three differing" );
    std::vector<item> mixed;
    for( int i = 0; i < 60; ++i ) {
        const itype_id ids[] = { itype_jeans, itype_tshirt, itype_apple, itype_can_beans };
        mixed.emplace_back( ids[i % 4] );
    }
    compared += check_same( fill( mixed ), "four kinds" );
    std::vector<item> clothes( 30, item( itype_jeans ) );
    for( int i = 0; i < 10; ++i ) {
        clothes.emplace_back( itype_tshirt );
    }
    compared += check_same( fill( clothes ), "mostly jeans" );
    // nested containers, liquids
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_water_clean, calendar::turn_zero, 2 ), pocket_type::CONTAINER );
    std::vector<item> bottles( 20, bottle );
    compared += check_same( fill( bottles ), "bottles of water" );
    item pack( itype_backpack );
    pack.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
    std::vector<item> packs( 5, pack );
    packs.emplace_back( itype_backpack );
    compared += check_same( fill( packs ), "backpacks, one empty" );
    // every container type holding a few of one thing, and a mix
    for( const itype *type : item_controller->all() ) {
        item c( type, calendar::turn_zero );
        if( !c.is_container() ) {
            continue;
        }
        for( int i = 0; i < 3; ++i ) {
            const item rod( itype_welding_rod_steel );
            if( c.can_contain( rod ).success() ) {
                c.put_in( rod, pocket_type::CONTAINER );
            }
        }
        const item apple( itype_apple );
        if( c.can_contain( apple ).success() ) {
            c.put_in( apple, pocket_type::CONTAINER );
        }
        compared += check_same( c, type->get_id().str() );
    }
    stacking_fastpath::enabled = true;
    CAPTURE( compared );
    CHECK( compared > 100 );
}
