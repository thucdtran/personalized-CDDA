#include <cstddef>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "fire.h"
#include "fire_burn.h"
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
static const itype_id itype_charcoal( "charcoal" );
static const itype_id itype_cotton_patchwork( "cotton_patchwork" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_lamp_oil( "lamp_oil" );
static const itype_id itype_log( "log" );
static const itype_id itype_material_sand( "material_sand" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );
static const itype_id itype_withered( "withered" );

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
             itype_glass_shard, itype_scrap, itype_material_sand, itype_log, itype_cotton_patchwork,
             itype_withered
         } ) {
        items.emplace_back( id );
    }
    items.emplace_back( itype_charcoal, calendar::turn, 40 );
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_water_clean ), pocket_type::CONTAINER );
    items.push_back( bottle );
    item oil_bottle( itype_bottle_plastic );
    oil_bottle.put_in( item( itype_lamp_oil, calendar::turn, 250 ), pocket_type::CONTAINER );
    items.push_back( oil_bottle );
    // loose liquid takes the random "smother" roll in simulate_burn
    items.emplace_back( itype_lamp_oil, calendar::turn, 100 );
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

// The step after the change, as map_field.cpp runs it (with the burn cache).
burn_step new_step( item &it, fire_data &frd )
{
    const fire_item_burn b = burn_item_in_fire( it, frd );
    return { b.destroyed, b.burned_mass };
}

} // namespace

// map_field.cpp's fire processor skips weighing items that take no burn or
// can't lose weight until destroyed, and caches per-type burn results. None of
// that may change any outcome: same items destroyed, same weight burnt into
// products, same fuel and smoke, same item state, same random rolls.
// The reference path runs the pre-change step with the cache off.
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
            // destroyed items leave the fire, as the map erases them
            std::vector<bool> gone_a( a.size(), false );
            std::vector<bool> gone_b( b.size(), false );

            set_burn_simulation_cache_enabled( false );
            rng_set_engine_seed( 4242 );
            for( int round = 0; round < 40; ++round ) {
                for( item &it : a ) {
                    if( !gone_a[&it - a.data()] ) {
                        const burn_step st = old_step( it, frd_a );
                        gone_a[&it - a.data()] = st.destroyed;
                        steps_a.push_back( st );
                    }
                }
            }
            const int next_roll_a = rng( 0, 1000000 );

            set_burn_simulation_cache_enabled( true );
            rng_set_engine_seed( 4242 );
            for( int round = 0; round < 40; ++round ) {
                for( item &it : b ) {
                    if( !gone_b[&it - b.data()] ) {
                        const burn_step st = new_step( it, frd_b );
                        gone_b[&it - b.data()] = st.destroyed;
                        steps_b.push_back( st );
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
            int destroyed_count = 0;
            int burnt_count = 0;
            for( const burn_step &st : steps_a ) {
                destroyed_count += st.destroyed;
                burnt_count += st.weight_lost != 0_gram;
            }
            // the sample exercises destruction and weight loss, not only inert items
            CHECK( destroyed_count > 0 );
            CHECK( burnt_count > 0 );
            for( size_t i = 0; i < a.size(); ++i ) {
                CAPTURE( a[i].typeId().str() );
                CHECK( gone_a[i] == gone_b[i] );
                CHECK( a[i].typeId() == b[i].typeId() );
                CHECK( a[i].burnt == b[i].burnt );
                CHECK( a[i].charges == b[i].charges );
                CHECK( a[i].get_contents().num_item_stacks() == b[i].get_contents().num_item_stacks() );
            }
        }
    }
    set_burn_simulation_cache_enabled( true );
}
