// Equivalence tests for the fast paths of repeated per-item lookups
// (see src/item_lookup_reference.h). Every case computes the lookup twice on
// the same item, once with the original reference code and once with the fast
// path, and requires the results to be identical.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <list>
#include <regex>
#include <string>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "cata_utility.h"
#include "effect.h"
#include "fire.h"
#include "flag.h"
#include "item.h"
#include "item_factory.h"
#include "item_pocket.h"
#include "item_lookup_reference.h"
#include "itype.h"
#include "json.h"
#include "monstergenerator.h"
#include "mtype.h"
#include "pocket_type.h"
#include "ret_val.h"
#include "rng.h"
#include "type_id.h"
#include "units.h"

static const itype_id itype_backpack( "backpack" );
static const itype_id itype_barrel_small( "barrel_small" );
static const itype_id itype_belt223( "belt223" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_shotgun_d( "shotgun_d" );
static const itype_id itype_stock_none( "stock_none" );
static const itype_id itype_water_clean( "water_clean" );

namespace
{

struct weight_probe {
    int64_t w[4];
    bool operator==( const weight_probe &o ) const {
        return w[0] == o.w[0] && w[1] == o.w[1] && w[2] == o.w[2] && w[3] == o.w[3];
    }
};

weight_probe probe_weight( const item &it, bool reference )
{
    item_lookup_reference::scope s( reference );
    return { {
            to_milligram( it.weight( true, false ) ), to_milligram( it.weight( false, false ) ),
            to_milligram( it.weight( true, true ) ), to_milligram( it.weight( false, true ) )
        }
    };
}

// Compare reference and fast weight() for `it` and everything nested in it.
// Returns the number of items compared.
int check_weight_same( const item &it, const std::string &what )
{
    int n = 0;
    std::list<const item *> all = it.all_items_ptr();
    all.push_front( &it );
    for( const item *x : all ) {
        const weight_probe ref = probe_weight( *x, true );
        const weight_probe fast = probe_weight( *x, false );
        if( !( ref == fast ) ) {
            INFO( what << " / " << x->typeId().str() << " charges " << x->charges );
            CHECK( ref.w[0] == fast.w[0] );
            CHECK( ref.w[1] == fast.w[1] );
            CHECK( ref.w[2] == fast.w[2] );
            CHECK( ref.w[3] == fast.w[3] );
        }
        ++n;
    }
    return n;
}

} // namespace

TEST_CASE( "item_weight_fast_matches_reference_every_itype", "[item][weight][lookup]" )
{
    int compared = 0;
    for( const itype *type : item_controller->all() ) {
        // as spawned, with default contents/mods/ammo
        const item sample( type, calendar::turn_zero );
        compared += check_weight_same( sample, "default " + type->get_id().str() );
        const item solitary( type, calendar::turn_zero, item::solitary_tag {} );
        compared += check_weight_same( solitary, "solitary " + type->get_id().str() );
        if( sample.count_by_charges() ) {
            for( const int charges : { 1, 2, 7, 100, 12345 } ) {
                item stack( sample );
                stack.charges = charges;
                compared += check_weight_same( stack, "stack " + type->get_id().str() );
            }
        }
        // weight overridden by item vars, plus an unrelated var
        item with_vars( sample );
        with_vars.set_var( "weight", 1234.0 );
        with_vars.set_var( "integral_weight", 567.0 );
        with_vars.set_var( "gun_heat", 3.0 );
        compared += check_weight_same( with_vars, "vars " + type->get_id().str() );
        item other_var( sample );
        other_var.set_var( "spawn_location", std::string( "x" ) );
        compared += check_weight_same( other_var, "othervar " + type->get_id().str() );
        // a sawn-off stock where only a gun would normally take it (tools have
        // MOD pockets too: the reference applies the stock reduction there)
        if( type->tool && !type->gun ) {
            item tool( sample );
            if( tool.put_in( item( itype_stock_none ), pocket_type::MOD ).success() ) {
                compared += check_weight_same( tool, "tool+stock " + type->get_id().str() );
            }
        }
    }
    CAPTURE( compared );
    CHECK( compared > 1000 );
}

TEST_CASE( "item_weight_fast_matches_reference_guns", "[item][weight][lookup]" )
{
    int compared = 0;
    for( const itype *type : item_controller->all() ) {
        if( !type->gun ) {
            continue;
        }
        const item gun( type, calendar::turn_zero );
        compared += check_weight_same( gun, "gun " + type->get_id().str() );
        for( int mask = 1; mask < 4; ++mask ) {
            item modded( gun );
            if( mask & 1 ) {
                modded.put_in( item( itype_barrel_small ), pocket_type::MOD );
            }
            if( mask & 2 ) {
                modded.put_in( item( itype_stock_none ), pocket_type::MOD );
            }
            compared += check_weight_same( modded, "modded gun " + type->get_id().str() );
        }
        // loaded, where it takes ammo
        if( !gun.ammo_default().is_null() ) {
            item loaded( gun );
            loaded.ammo_set( loaded.ammo_default() );
            compared += check_weight_same( loaded, "loaded gun " + type->get_id().str() );
        }
    }
    // the classic sawn-off double barrel
    item sawn( itype_shotgun_d );
    REQUIRE( sawn.put_in( item( itype_stock_none ), pocket_type::MOD ).success() );
    REQUIRE( sawn.put_in( item( itype_barrel_small ), pocket_type::MOD ).success() );
    {
        item_lookup_reference::scope s( true );
        CHECK( sawn.weight() < item( itype_shotgun_d ).weight() );
    }
    compared += check_weight_same( sawn, "sawn-off shotgun_d" );
    CAPTURE( compared );
    CHECK( compared > 100 );
}

TEST_CASE( "item_weight_fast_matches_reference_ammo_belts", "[item][weight][lookup]" )
{
    int compared = 0;
    for( const itype *type : item_controller->all() ) {
        if( !type->magazine || !type->magazine->linkage ) {
            continue;
        }
        const item empty( type, calendar::turn_zero );
        compared += check_weight_same( empty, "belt " + type->get_id().str() );
        const itype_id ammo = empty.ammo_default();
        if( ammo.is_null() ) {
            continue;
        }
        for( const int qty : { 1, 2, 17, -1 } ) {
            item belt( empty );
            belt.ammo_set( ammo, qty );
            compared += check_weight_same( belt, "belt " + type->get_id().str() );
        }
    }
    item belt( itype_belt223 );
    belt.ammo_set( belt.ammo_default() );
    {
        item_lookup_reference::scope s( true );
        CHECK( belt.weight() > item( itype_belt223 ).weight() );
    }
    compared += check_weight_same( belt, "full belt223" );
    CAPTURE( compared );
    CHECK( compared > 5 );
}

TEST_CASE( "item_weight_fast_matches_reference_corpses", "[item][weight][lookup]" )
{
    const std::vector<flag_id> butcher_flags = { flag_FIELD_DRESS, flag_FIELD_DRESS_FAILED,
                                                 flag_GIBBED, flag_SKINNED, flag_QUARTERED
                                               };
    int compared = 0;
    for( const mtype &mt : MonsterGenerator::generator().get_all_mtypes() ) {
        const item corpse = item::make_corpse( mt.id, calendar::turn_zero );
        for( unsigned mask = 0; mask < ( 1u << butcher_flags.size() ); ++mask ) {
            // every butcher state on a few types, the plain corpse on all of them
            if( mask != 0 && ( compared % 37 ) != 0 && mt.id.str() != "mon_zombie" ) {
                continue;
            }
            item c( corpse );
            for( size_t b = 0; b < butcher_flags.size(); ++b ) {
                if( mask & ( 1u << b ) ) {
                    c.set_flag( butcher_flags[b] );
                }
            }
            compared += check_weight_same( c, "corpse " + mt.id.str() );
        }
    }
    CAPTURE( compared );
    CHECK( compared > 100 );
}

TEST_CASE( "item_weight_fast_matches_reference_containers", "[item][weight][lookup]" )
{
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_water_clean, calendar::turn_zero, 2 ), pocket_type::CONTAINER );
    item inner( itype_backpack );
    inner.put_in( item( itype_jeans ), pocket_type::CONTAINER );
    inner.put_in( bottle, pocket_type::CONTAINER );
    item outer( itype_backpack );
    outer.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
    outer.put_in( bottle, pocket_type::CONTAINER );
    item sawn( itype_shotgun_d );
    sawn.put_in( item( itype_stock_none ), pocket_type::MOD );
    sawn.put_in( item( itype_barrel_small ), pocket_type::MOD );
    outer.put_in( sawn, pocket_type::CONTAINER );
    item belt( itype_belt223 );
    belt.ammo_set( belt.ammo_default() );
    outer.put_in( belt, pocket_type::CONTAINER );
    outer.put_in( inner, pocket_type::CONTAINER );
    REQUIRE( outer.all_items_ptr().size() >= 8 );
    int compared = check_weight_same( outer, "nested backpack" );
    // every container itype, filled with what its default contents are
    for( const itype *type : item_controller->all() ) {
        if( type->pockets.empty() ) {
            continue;
        }
        item c( type, calendar::turn_zero );
        const item beans( itype_can_beans );
        if( c.is_container() && c.can_contain( beans ).success() ) {
            c.put_in( beans, pocket_type::CONTAINER );
            compared += check_weight_same( c, "container " + type->get_id().str() );
        }
    }
    CAPTURE( compared );
    CHECK( compared > 100 );
}

TEST_CASE( "effect_type_lookup_fast_matches_reference", "[effect][lookup]" )
{
    std::vector<efftype_id> ids;
    for( const auto &kv : get_effect_types() ) {
        // fresh string_ids, so nothing is pre-cached in the id itself
        ids.emplace_back( kv.first.str() );
    }
    REQUIRE( ids.size() > 50 );
    ids.emplace_back( "not_an_effect_type_xyz" );
    ids.emplace_back( "" );
    int compared = 0;
    // twice: the second pass reads the fast path's cached entries
    for( int pass = 0; pass < 2; ++pass ) {
        for( const efftype_id &id : ids ) {
            bool ref_valid;
            bool fast_valid;
            {
                item_lookup_reference::scope s( true );
                ref_valid = id.is_valid();
            }
            {
                item_lookup_reference::scope s( false );
                fast_valid = id.is_valid();
            }
            INFO( id.str() );
            CHECK( ref_valid == fast_valid );
            if( ref_valid ) {
                const effect_type *ref;
                const effect_type *fast;
                {
                    item_lookup_reference::scope s( true );
                    ref = &id.obj();
                }
                {
                    item_lookup_reference::scope s( false );
                    fast = &id.obj();
                }
                CHECK( ref == fast );
                CHECK( fast->id == id );
            }
            ++compared;
        }
    }
    CAPTURE( compared );
    CHECK( compared == static_cast<int>( ids.size() ) * 2 );
}

namespace
{
// Serialized item, minus the per-copy unique ids (every copy gets its own).
std::string item_json( const item &it )
{
    static const std::regex uid( "\"uid\":[0-9]+," );
    return std::regex_replace( serialize_wrapper( [&it]( JsonOut & jsout ) {
        it.serialize( jsout );
    } ), uid, "" );
}

// Burn a copy of `it` on each path from the same RNG state: burn_amount() and
// apply_burn() (which heats the contents) must agree exactly, and leave
// byte-identical items. Returns the fast path's result item.
item check_burn_same( const item &it, int intensity )
{
    item ref( it );
    item fast( it );
    float ref_amount;
    float fast_amount;
    bool ref_gone;
    bool fast_gone;
    fire_data ref_frd( intensity, false );
    fire_data fast_frd( intensity, false );
    {
        item_lookup_reference::scope s( true );
        rng_set_engine_seed( 4242 );
        ref_amount = ref.burn_amount( ref_frd );
        // burn at least a little so contents get heated even for fireproof items
        ref_gone = ref.apply_burn( std::max( ref_amount, 0.5f ) );
    }
    {
        item_lookup_reference::scope s( false );
        rng_set_engine_seed( 4242 );
        fast_amount = fast.burn_amount( fast_frd );
        fast_gone = fast.apply_burn( std::max( fast_amount, 0.5f ) );
    }
    INFO( it.typeId().str() );
    CHECK( ref_amount == fast_amount );
    CHECK( ref_frd.fuel_produced == fast_frd.fuel_produced );
    CHECK( ref_frd.smoke_produced == fast_frd.smoke_produced );
    CHECK( ref_gone == fast_gone );
    CHECK( item_json( ref ) == item_json( fast ) );
    return fast;
}
} // namespace

TEST_CASE( "item_burn_fast_matches_reference", "[item][fire][lookup]" )
{
    static const itype_id itype_meat_cooked( "meat_cooked" );
    static const itype_id itype_milk( "milk" );
    static const itype_id itype_2x4( "2x4" );
    static const itype_id itype_bag_plastic( "bag_plastic" );
    int compared = 0;

    // food in nested containers: what apply_burn's heat_up changes
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_milk, calendar::turn_zero, 2 ), pocket_type::CONTAINER );
    item pack( itype_backpack );
    pack.put_in( item( itype_meat_cooked ), pocket_type::CONTAINER );
    pack.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
    pack.put_in( bottle, pocket_type::CONTAINER );
    item sawn( itype_shotgun_d );
    sawn.put_in( item( itype_stock_none ), pocket_type::MOD );
    pack.put_in( sawn, pocket_type::CONTAINER );
    for( const int intensity : { 1, 2, 3 } ) {
        const item burnt = check_burn_same( pack, intensity );
        CHECK( burnt.has_item_with( []( const item & x ) {
            return x.has_own_flag( flag_HOT );
        } ) );
        check_burn_same( bottle, intensity );
        compared += 2;
    }

    // An item whose type has no CONTAINER pocket, given one by an attached
    // pocket item: its contents must still be heated.
    item rock( itype_2x4 );
    REQUIRE( !rock.count_by_charges() );
    for( const pocket_data &pd : rock.type->pockets ) {
        REQUIRE( pd.type != pocket_type::CONTAINER );
        REQUIRE( pd.type != pocket_type::MOD );
    }
    rock.get_contents().add_pocket( item( itype_bag_plastic ) );
    REQUIRE( rock.get_contents().has_additional_pockets() );
    REQUIRE( rock.put_in( item( itype_meat_cooked ), pocket_type::CONTAINER ).success() );
    const item burnt_rock = check_burn_same( rock, 2 );
    CHECK( burnt_rock.has_item_with( []( const item & x ) {
        return x.has_own_flag( flag_HOT );
    } ) );
    ++compared;

    // UNBREAKABLE given to an item rather than its type
    item shirt( itype_jeans );
    shirt.set_flag( flag_UNBREAKABLE );
    check_burn_same( shirt, 2 );
    ++compared;

    // every itype as spawned, and every container itype with food in it
    for( const itype *type : item_controller->all() ) {
        const item sample( type, calendar::turn_zero );
        check_burn_same( sample, 2 );
        ++compared;
        if( sample.is_container() ) {
            item filled( sample );
            const item meat( itype_meat_cooked );
            if( filled.can_contain( meat ).success() &&
                filled.put_in( meat, pocket_type::CONTAINER ).success() ) {
                check_burn_same( filled, 2 );
                ++compared;
            }
        }
    }
    // corpses
    for( const mtype &mt : MonsterGenerator::generator().get_all_mtypes() ) {
        check_burn_same( item::make_corpse( mt.id, calendar::turn_zero ), 2 );
        ++compared;
    }
    CAPTURE( compared );
    CHECK( compared > 1000 );
}
