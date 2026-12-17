#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "item.h"
#include "itype.h"
#include "map.h"
#include "map_helpers.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "point.h"
#include "stomach.h"
#include "tile_food_summary.h"
#include "type_id.h"
#include "value_ptr.h"

static const itype_id itype_apple( "apple" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_protein_bar_evac( "protein_bar_evac" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_water_clean( "water_clean" );
static const itype_id itype_wrapper_pr( "wrapper_pr" );

TEST_CASE( "tile_food_summary_totals_what_you_could_eat", "[tile_food_summary]" )
{
    clear_map();
    clear_avatar();
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms pos = u.pos_bub() + tripoint::east;

    const item apple( itype_apple );
    const int apple_kcal = u.compute_effective_nutrients( apple ).kcal();
    const int apple_quench = apple.get_comestible()->quench;
    REQUIRE( apple_kcal > 0 );

    SECTION( "empty tile has no food" ) {
        const tile_food_summary::totals t = tile_food_summary::sum_at( u, here, pos );
        CHECK( t.count == 0 );
        CHECK( t.kcal == 0 );
    }

    SECTION( "non-food is ignored and each apple counts" ) {
        here.add_item( pos, item( itype_rock ) );
        for( int i = 0; i < 3; ++i ) {
            here.add_item( pos, item( itype_apple ) );
        }
        const tile_food_summary::totals t = tile_food_summary::sum_at( u, here, pos );
        CHECK( t.count == 3 );
        CHECK( t.kcal == 3 * apple_kcal );
        CHECK( t.quench == 3 * apple_quench );
    }

    SECTION( "food in an opaque wrapper counts" ) {
        item bar( itype_protein_bar_evac );
        const int bar_kcal = u.compute_effective_nutrients( bar ).kcal();
        REQUIRE( bar_kcal > 0 );
        item wrapper( itype_wrapper_pr );
        for( int i = 0; i < 3; ++i ) {
            REQUIRE( wrapper.put_in( item( itype_protein_bar_evac ), pocket_type::CONTAINER ).success() );
        }
        here.add_item( pos, wrapper );
        const tile_food_summary::totals t = tile_food_summary::sum_at( u, here, pos );
        CHECK( t.count == 3 );
        CHECK( t.kcal == 3 * bar_kcal );
    }

    SECTION( "spilt water is not drinkable, bottled water is" ) {
        item water( itype_water_clean, calendar::turn, 2 );
        const int quench_per_charge = water.get_comestible()->quench;
        REQUIRE( quench_per_charge > 0 );

        here.add_item( pos, water );
        CHECK( tile_food_summary::sum_at( u, here, pos ).count == 0 );

        here.i_clear( pos );
        item bottle( itype_bottle_plastic );
        REQUIRE( bottle.put_in( water, pocket_type::CONTAINER ).success() );
        here.add_item( pos, bottle );
        const tile_food_summary::totals t = tile_food_summary::sum_at( u, here, pos );
        CHECK( t.count == 2 );
        CHECK( t.quench == 2 * quench_per_charge );
    }
}
