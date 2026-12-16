#include <functional>
#include <vector>

#include "avatar.h"
#include "cata_catch.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_location.h"
#include "item_pocket.h"
#include "player_helpers.h"
#include "type_id.h"

// The inventory UI builds child locations with the pocket that holds each item
// (#87034: searching for it per item made menus O(n^2)). These tests check that
// the pocket given matches what parent_pocket() finds by searching.

static const itype_id itype_9mm( "9mm" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_glock_19( "glock_19" );
static const itype_id itype_glockmag( "glockmag" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_pants_cargo( "pants_cargo" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_survivor_vest( "survivor_vest" );

namespace
{

class hint_test_selector : public inventory_selector
{
    public:
        using inventory_selector::inventory_selector;
        using inventory_selector::get_all_columns;
};

// Every pocket of `container` with the items directly in it.
void for_each_direct_child( item_location &container,
                            const std::function<void( item *, item_pocket * )> &fn )
{
    for( item_pocket *pocket : container->get_pockets( []( const item_pocket & ) {
    return true;
} ) ) {
        for( item *it : pocket->all_items_top() ) {
            fn( it, pocket );
        }
    }
}

int check_tree( item_location &container )
{
    int checked = 0;
    for_each_direct_child( container, [&]( item * it, item_pocket * pocket ) {
        item_location searched( container, it );
        item_location hinted( container, it, pocket );
        CHECK( hinted.parent_pocket() == searched.parent_pocket() );
        CHECK( hinted.parent_item() == searched.parent_item() );
        CHECK( hinted.get_item() == searched.get_item() );
        ++checked;
        checked += check_tree( hinted );
    } );
    return checked;
}

void fill_gear( avatar &u )
{
    item backpack( itype_backpack );
    item jeans( itype_jeans );
    for( int i = 0; i < 3; ++i ) {
        jeans.put_in( item( itype_rock ), pocket_type::CONTAINER );
    }
    backpack.put_in( jeans, pocket_type::CONTAINER );
    item gun( itype_glock_19 );
    item mag( itype_glockmag );
    mag.ammo_set( itype_9mm, 5 );
    gun.put_in( mag, pocket_type::MAGAZINE_WELL );
    backpack.put_in( gun, pocket_type::CONTAINER );
    for( int i = 0; i < 20; ++i ) {
        backpack.put_in( item( itype_seasoning_salt ), pocket_type::CONTAINER );
    }
    u.wear_item( backpack, false );
    u.wear_item( item( itype_pants_cargo ), false );
    u.wear_item( item( itype_survivor_vest ), false );
    // Spread items over the many pockets of the cargo pants and the vest.
    for( int i = 0; i < 12; ++i ) {
        u.i_add( item( i % 2 ? itype_rock : itype_seasoning_salt ) );
    }
}

} // namespace

TEST_CASE( "item_location_pocket_hint_matches_search", "[item][item_location][inventory]" )
{
    clear_avatar();
    avatar &u = get_avatar();
    fill_gear( u );

    int checked = 0;
    for( item_location &worn : u.top_items_loc() ) {
        checked += check_tree( worn );
    }
    // Backpack, jeans, rocks, gun, magazine, salts and the i_add items (33 today).
    CHECK( checked > 25 );
}

TEST_CASE( "inventory_menu_entries_have_searched_parent_pocket", "[item][inventory]" )
{
    clear_avatar();
    avatar &u = get_avatar();
    fill_gear( u );

    hint_test_selector sel( u );
    sel.add_character_items( u );
    int checked = 0;
    for( const inventory_column *col : sel.get_all_columns() ) {
        for( inventory_entry *entry : col->get_entries( []( const inventory_entry & ) {
        return true;
    }, true ) ) {
            if( !entry->is_item() ) {
                continue;
            }
            for( const item_location &loc : entry->locations ) {
                if( !loc.has_parent() ) {
                    continue;
                }
                item_location searched( loc.parent_item(), const_cast<item *>( loc.get_item() ) );
                CHECK( loc.parent_pocket() == searched.parent_pocket() );
                ++checked;
            }
        }
    }
    CHECK( checked > 30 );
}
