#include <cstddef>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "fire.h"
#include "item.h"
#include "item_pocket.h"
#include "mtype.h"
#include "rng.h"
#include "ret_val.h"
#include "type_id.h"
#include "units.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_log( "log" );
static const itype_id itype_material_sand( "material_sand" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );

static const mtype_id mon_zombie( "mon_zombie" );

namespace
{

struct burn_step {
    bool destroyed;
    units::mass weight_lost;
};

std::vector<item> sample_items()
{
    std::vector<item> items;
    for( const itype_id &id : {
             itype_2x4, itype_jeans, itype_tshirt, itype_rock, itype_crowbar, itype_can_beans,
             itype_glass_shard, itype_scrap, itype_material_sand, itype_log
         } ) {
        items.emplace_back( id );
    }
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_water_clean ), pocket_type::CONTAINER );
    items.push_back( bottle );
    items.push_back( item::make_corpse( mon_zombie, calendar::turn ) );
    return items;
}

// The fire field's per-item step before the change: weigh, burn, weigh again.
burn_step old_step( item &it, fire_data &frd )
{
    const units::mass old_weight = it.weight( false );
    const bool destroyed = it.burn( frd );
    const units::mass new_weight = destroyed ? 0_gram : it.weight( false );
    return { destroyed, old_weight - new_weight };
}

// The step after the change: take the burn first, weigh only if it burns.
burn_step new_step( item &it, fire_data &frd )
{
    const float burn_added = it.burn_amount( frd );
    if( burn_added <= 0 ) {
        return { false, 0_gram };
    }
    const units::mass old_weight = it.weight( false );
    const bool destroyed = it.apply_burn( burn_added );
    const units::mass new_weight = destroyed ? 0_gram : it.weight( false );
    return { destroyed, old_weight - new_weight };
}

} // namespace

// map_field.cpp's fire processor skips weighing items that take no burn. That
// must not change any outcome: same items destroyed, same weight burnt into
// products, same fuel and smoke, same item state, same random rolls.
TEST_CASE( "fire_skip_unburnable_items_is_equivalent", "[fire][item]" )
{
    for( const bool contained : { false, true } ) {
        for( int intensity = 1; intensity <= 3; ++intensity ) {
            CAPTURE( contained, intensity );
            std::vector<item> a = sample_items();
            std::vector<item> b = a;
            fire_data frd_a( intensity, contained );
            fire_data frd_b( intensity, contained );
            std::vector<burn_step> steps_a;
            std::vector<burn_step> steps_b;

            rng_set_engine_seed( 4242 );
            for( int round = 0; round < 40; ++round ) {
                for( item &it : a ) {
                    if( !it.is_null() ) {
                        steps_a.push_back( old_step( it, frd_a ) );
                    }
                }
            }
            const int next_roll_a = rng( 0, 1000000 );

            rng_set_engine_seed( 4242 );
            for( int round = 0; round < 40; ++round ) {
                for( item &it : b ) {
                    if( !it.is_null() ) {
                        steps_b.push_back( new_step( it, frd_b ) );
                    }
                }
            }
            const int next_roll_b = rng( 0, 1000000 );

            REQUIRE( steps_a.size() == steps_b.size() );
            for( size_t i = 0; i < steps_a.size(); ++i ) {
                CAPTURE( i );
                CHECK( steps_a[i].destroyed == steps_b[i].destroyed );
                CHECK( units::to_milligram( steps_a[i].weight_lost ) ==
                       units::to_milligram( steps_b[i].weight_lost ) );
            }
            CHECK( frd_a.fuel_produced == frd_b.fuel_produced );
            CHECK( frd_a.smoke_produced == frd_b.smoke_produced );
            CHECK( next_roll_a == next_roll_b );
            for( size_t i = 0; i < a.size(); ++i ) {
                CAPTURE( a[i].typeId().str() );
                CHECK( a[i].typeId() == b[i].typeId() );
                CHECK( a[i].burnt == b[i].burnt );
                CHECK( a[i].charges == b[i].charges );
                CHECK( a[i].get_contents().num_item_stacks() == b[i].get_contents().num_item_stacks() );
            }
        }
    }
}
