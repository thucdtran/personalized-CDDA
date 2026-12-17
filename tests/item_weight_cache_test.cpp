// Equivalence tests for the cached pocket weights (src/item_weight_epoch.h).
//
// Each check warms every cache (by reading every weight with the cache on),
// applies one mutation through a pointer taken *before* the warm-up (so only
// the mutation's own invalidation can save a stale cache), then reads every
// weight again with the cache on and compares with the uncached computation.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <string>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "cata_utility.h"
#include "flag.h"
#include "item.h"
#include "item_pocket.h"
#include "item_weight_epoch.h"
#include "itype.h"
#include "json.h"
#include "json_loader.h"
#include "pocket_type.h"
#include "ret_val.h"
#include "rng.h"
#include "type_id.h"
#include "units.h"

static const itype_id itype_9mm( "9mm" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bag_plastic( "bag_plastic" );
static const itype_id itype_barrel_small( "barrel_small" );
static const itype_id itype_belt223( "belt223" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_shotgun_d( "shotgun_d" );
static const itype_id itype_stock_none( "stock_none" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );

static const mtype_id mon_zombie( "mon_zombie" );
static const mtype_id mon_dog( "mon_dog" );

namespace
{

// Every weight the cache can answer for, over the item and all it holds.
std::vector<int64_t> snapshot( const item &root )
{
    std::vector<int64_t> out;
    std::list<const item *> all = root.all_items_ptr();
    all.push_front( &root );
    for( const item *x : all ) {
        out.push_back( to_milligram( x->weight( true, false ) ) );
        out.push_back( to_milligram( x->weight( true, true ) ) );
        out.push_back( to_milligram( x->weight( false, false ) ) );
        for( const item_pocket *p : x->get_pockets( []( const item_pocket & ) {
        return true;
    } ) ) {
            out.push_back( to_milligram( p->contains_weight() ) );
            out.push_back( to_milligram( p->remaining_weight() ) );
            out.push_back( to_milligram( p->item_weight_modifier() ) );
        }
    }
    return out;
}

std::vector<int64_t> snapshot_uncached( const item &root )
{
    item_weight_epoch::set_cache_enabled( false );
    std::vector<int64_t> out = snapshot( root );
    item_weight_epoch::set_cache_enabled( true );
    return out;
}

// Warm the caches over `roots`, run `mutate`, then compare cached and uncached.
void check_mutation( const std::vector<item *> &roots, const std::string &what,
                     const std::function<void()> &mutate )
{
    item_weight_epoch::set_cache_enabled( true );
    for( const item *r : roots ) {
        snapshot( *r );
    }
    mutate();
    for( const item *r : roots ) {
        const std::vector<int64_t> cached = snapshot( *r );
        const std::vector<int64_t> truth = snapshot_uncached( *r );
        INFO( what << " / root " << r->typeId().str() );
        REQUIRE( cached == truth );
    }
}

item packed_backpack()
{
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_water_clean, calendar::turn_zero, 2 ), pocket_type::CONTAINER );
    item bag( itype_bag_plastic );
    bag.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
    bag.put_in( item( itype_9mm, calendar::turn_zero, 20 ), pocket_type::CONTAINER );
    item belt( itype_belt223 );
    belt.ammo_set( belt.ammo_default() );
    item gun( itype_shotgun_d );
    gun.put_in( item( itype_stock_none ), pocket_type::MOD );
    item pack( itype_backpack );
    pack.put_in( bottle, pocket_type::CONTAINER );
    pack.put_in( bag, pocket_type::CONTAINER );
    pack.put_in( belt, pocket_type::CONTAINER );
    pack.put_in( gun, pocket_type::CONTAINER );
    pack.put_in( item( itype_jeans ), pocket_type::CONTAINER );
    return pack;
}

item dressed_corpse()
{
    item corpse = item::make_corpse( mon_zombie, calendar::turn_zero );
    corpse.force_insert_item( item( itype_jeans ), pocket_type::CORPSE );
    item shirt( itype_tshirt );
    corpse.force_insert_item( shirt, pocket_type::CORPSE );
    return corpse;
}

// Every item in the trees, nested ones included (non-const traversal: call it
// before warming the caches).
std::vector<item *> all_targets( const std::vector<item *> &roots )
{
    std::vector<item *> out;
    for( item *r : roots ) {
        out.push_back( r );
        for( item *x : r->all_items_ptr() ) {
            out.push_back( x );
        }
    }
    return out;
}

} // namespace

TEST_CASE( "item_weight_cache_each_mutation_invalidates", "[item][weight][weight_cache]" )
{
    item pack = packed_backpack();
    item corpse = dressed_corpse();
    std::vector<item *> roots = { &pack, &corpse };

    const auto find = [&]( const itype_id & id ) -> item * {
        for( item *x : all_targets( roots ) )
        {
            if( x->typeId() == id ) {
                return x;
            }
        }
        return nullptr;
    };

    // charges through every write form
    {
        item *ammo = find( itype_9mm );
        REQUIRE( ammo != nullptr );
        check_mutation( roots, "charges -=", [ammo]() {
            ammo->charges -= 3;
        } );
        check_mutation( roots, "charges =", [ammo]() {
            ammo->charges = 11;
        } );
        check_mutation( roots, "++charges", [ammo]() {
            ++ammo->charges;
        } );
        check_mutation( roots, "charges++", [ammo]() {
            ammo->charges++;
        } );
        check_mutation( roots, "charges +=", [ammo]() {
            ammo->charges += 5;
        } );
    }
    {
        item *water = find( itype_water_clean );
        REQUIRE( water != nullptr );
        check_mutation( roots, "liquid charges", [water]() {
            water->charges = 1;
        } );
    }
    // weight vars and weight-relevant flags on a nested item
    {
        item *beans = find( itype_can_beans );
        REQUIRE( beans != nullptr );
        check_mutation( roots, "set_var weight", [beans]() {
            beans->set_var( "weight", 123456.0 );
        } );
        check_mutation( roots, "set_var integral_weight", [beans]() {
            beans->set_var( "integral_weight", 2345.0 );
        } );
        check_mutation( roots, "remove_var weight", [beans]() {
            beans->remove_var( "weight" );
        } );
        check_mutation( roots, "erase_var integral_weight", [beans]() {
            beans->erase_var( "integral_weight" );
        } );
        check_mutation( roots, "set_var weight again", [beans]() {
            beans->set_var( "weight", 777.0 );
        } );
        check_mutation( roots, "clear_vars", [beans]() {
            beans->clear_vars();
        } );
        check_mutation( roots, "set_flag REDUCED_WEIGHT", [beans]() {
            beans->set_flag( flag_REDUCED_WEIGHT );
        } );
        check_mutation( roots, "unset_flag REDUCED_WEIGHT", [beans]() {
            beans->unset_flag( flag_REDUCED_WEIGHT );
        } );
        check_mutation( roots, "set_flag NO_DROP", [beans]() {
            beans->set_flag( flag_NO_DROP );
        } );
        check_mutation( roots, "unset_flags", [beans]() {
            beans->unset_flags();
        } );
    }
    // type change of a nested item
    {
        item *jeans = find( itype_jeans );
        REQUIRE( jeans != nullptr );
        check_mutation( roots, "convert", [jeans]() {
            jeans->convert( itype_tshirt );
        } );
    }
    // contents changes deep inside
    {
        item *bag = find( itype_bag_plastic );
        REQUIRE( bag != nullptr );
        check_mutation( roots, "put_in nested", [bag]() {
            bag->put_in( item( itype_rock ), pocket_type::CONTAINER );
        } );
        check_mutation( roots, "put_in stacking", [bag]() {
            bag->put_in( item( itype_9mm, calendar::turn_zero, 7 ), pocket_type::CONTAINER );
        } );
        check_mutation( roots, "remove_items_if", [bag]() {
            bag->get_contents().remove_items_if( []( item & x ) {
                return x.typeId() == itype_rock;
            } );
        } );
        check_mutation( roots, "add_pocket", [bag]() {
            bag->get_contents().add_pocket( item( itype_bag_plastic ) );
        } );
        check_mutation( roots, "clear_items", [bag]() {
            bag->clear_items();
        } );
    }
    // gunmods and ammo
    {
        item *gun = find( itype_shotgun_d );
        REQUIRE( gun != nullptr );
        check_mutation( roots, "install barrel_small", [gun]() {
            gun->put_in( item( itype_barrel_small ), pocket_type::MOD );
        } );
        item *belt = find( itype_belt223 );
        REQUIRE( belt != nullptr );
        check_mutation( roots, "belt ammo_consume", [belt]() {
            belt->ammo_consume( 7, tripoint_bub_ms::zero, nullptr );
        } );
        check_mutation( roots, "belt ammo_unset", [belt]() {
            belt->ammo_unset();
        } );
    }
    // corpse state
    {
        check_mutation( roots, "corpse QUARTERED", [&corpse]() {
            corpse.set_flag( flag_QUARTERED );
        } );
        check_mutation( roots, "corpse FIELD_DRESS", [&corpse]() {
            corpse.set_flag( flag_FIELD_DRESS );
        } );
        check_mutation( roots, "corpse set_mtype", [&corpse]() {
            corpse.set_mtype( &mon_dog.obj() );
        } );
        check_mutation( roots, "corpse apply_burn", [&corpse]() {
            corpse.apply_burn( 2.0f );
        } );
    }
    // whole-item replacement of a nested item
    {
        item *bottle = find( itype_bottle_plastic );
        REQUIRE( bottle != nullptr );
        check_mutation( roots, "copy-assign nested", [bottle]() {
            *bottle = item( itype_can_beans );
        } );
        item *beans = find( itype_can_beans );
        REQUIRE( beans != nullptr );
        item replacement = packed_backpack();
        check_mutation( roots, "move-assign nested", [beans, &replacement]() {
            *beans = std::move( replacement );
        } );
        item *shirt = find( itype_tshirt );
        REQUIRE( shirt != nullptr );
        const std::string json = serialize_wrapper( []( JsonOut & jsout ) {
            item( itype_backpack ).serialize( jsout );
        } );
        check_mutation( roots, "deserialize nested", [shirt, &json]() {
            JsonValue jv = json_loader::from_string( json );
            shirt->deserialize( jv.get_object() );
        } );
    }
}

TEST_CASE( "item_weight_cache_fill_one_by_one", "[item][weight][weight_cache]" )
{
    // the incremental path: put_in onto a pocket whose cached sum is current
    item pack( itype_backpack );
    std::vector<item *> roots = { &pack };
    const itype_id kinds[] = { itype_rock, itype_can_beans, itype_jeans, itype_9mm };
    int inserted = 0;
    for( int i = 0; i < 40; ++i ) {
        const item next = kinds[i % 4] == itype_9mm ? item( itype_9mm, calendar::turn_zero, 5 ) :
                          item( kinds[i % 4] );
        if( !pack.can_contain( next ).success() ) {
            continue;
        }
        check_mutation( roots, "fill " + std::to_string( i ), [&pack, &next]() {
            pack.put_in( next, pocket_type::CONTAINER );
        } );
        ++inserted;
    }
    CHECK( inserted > 10 );
}

TEST_CASE( "item_weight_cache_random_mutations", "[item][weight][weight_cache]" )
{
    rng_set_engine_seed( 20261217 );
    item pack = packed_backpack();
    item pack2 = packed_backpack();
    item corpse = dressed_corpse();
    std::vector<item *> roots = { &pack, &pack2, &corpse };
    const itype_id spawnable[] = { itype_rock, itype_can_beans, itype_jeans, itype_tshirt,
                                   itype_bag_plastic, itype_bottle_plastic
                                 };
    int done = 0;
    for( int step = 0; step < 600; ++step ) {
        std::vector<item *> targets = all_targets( roots );
        item *t = targets[rng( 0, static_cast<int>( targets.size() ) - 1 )];
        const bool is_root = t == &pack || t == &pack2 || t == &corpse;
        const int kind = rng( 0, 11 );
        const std::string what = "step " + std::to_string( step ) + " kind " +
                                 std::to_string( kind ) + " on " + t->typeId().str();
        check_mutation( roots, what, [&]() {
            switch( kind ) {
                case 0:
                    if( t->count_by_charges() && t->charges > 1 ) {
                        t->charges -= 1;
                    }
                    break;
                case 1:
                    if( t->count_by_charges() ) {
                        t->charges += rng( 1, 3 );
                    }
                    break;
                case 2:
                    t->set_var( "weight", static_cast<double>( rng( 1, 500000 ) ) );
                    break;
                case 3:
                    t->remove_var( "weight" );
                    break;
                case 4:
                    if( one_in( 2 ) ) {
                        t->set_flag( flag_REDUCED_WEIGHT );
                    } else {
                        t->unset_flag( flag_REDUCED_WEIGHT );
                    }
                    break;
                case 5: {
                    const item add( spawnable[rng( 0, 5 )] );
                    if( t->can_contain( add ).success() ) {
                        t->put_in( add, pocket_type::CONTAINER );
                    }
                    break;
                }
                case 6:
                    if( !t->empty() && one_in( 3 ) ) {
                        t->clear_items();
                    }
                    break;
                case 7:
                    if( !is_root && t->empty() && !t->count_by_charges() ) {
                        *t = item( spawnable[rng( 0, 5 )] );
                    }
                    break;
                case 8:
                    if( !is_root && t->empty() && !t->count_by_charges() && !t->is_corpse() &&
                        !t->is_gun() && !t->is_tool() && !t->is_magazine() ) {
                        t->convert( spawnable[rng( 0, 5 )] );
                    }
                    break;
                case 9:
                    if( t->is_magazine() || t->is_gun() ) {
                        if( t->ammo_remaining() > 0 ) {
                            t->ammo_consume( 1, tripoint_bub_ms::zero, nullptr );
                        } else if( !t->ammo_default().is_null() ) {
                            t->ammo_set( t->ammo_default() );
                        }
                    }
                    break;
                case 10:
                    t->apply_burn( 0.5f );
                    break;
                default:
                    if( t->is_gun() ) {
                        t->put_in( item( itype_stock_none ), pocket_type::MOD );
                    }
                    break;
            }
        } );
        ++done;
    }
    CHECK( done == 600 );
}
