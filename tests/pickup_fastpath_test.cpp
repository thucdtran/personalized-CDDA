// Equivalence of the pickup / i_add shortcuts (src/pickup_fastpath.h) with the
// searches they replace. Each scenario runs twice, with pickup_fastpath::reference_path
// on (original code paths) and off, and everything observable is compared exactly:
// every carried item in order, which pocket of which container holds it, its invlet,
// charges and name; the item locations stored in the inventory search caches; the
// assigned invlets; the items left on the ground; and the message log.

#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "flag.h"
#include "item.h"
#include "item_location.h"
#include "item_pocket.h"
#include "map.h"
#include "map_helpers.h"
#include "messages.h"
#include "options_helpers.h"
#include "pickup_fastpath.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "pocket_sum_cache.h"
#include "pocket_type.h"
#include "rng.h"
#include "string_formatter.h"
#include "type_id.h"
#include "visitable.h"

static const itype_id itype_9mm( "9mm" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_box_small( "box_small" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_socks( "socks" );
static const itype_id itype_water_clean( "water_clean" );

namespace
{

struct pickup_outcome {
    std::vector<std::string> inventory;
    std::vector<std::string> search_caches;
    std::vector<std::string> assigned;
    std::vector<std::string> ground;
    std::vector<std::string> messages;
};

std::string describe_location( const item_location &loc, const std::map<const item *, int> &index )
{
    std::string chain;
    for( item_location l = loc; ; l = l.parent_item() ) {
        const auto found = index.find( l.get_item() );
        chain = string_format( "%d:%d", found == index.end() ? -1 : found->second,
                               static_cast<int>( l.where() ) ) + ( chain.empty() ? "" : "/" ) + chain;
        if( !l.has_parent() ) {
            break;
        }
    }
    return chain;
}

pickup_outcome record_outcome( avatar &u )
{
    pickup_outcome out;
    std::map<const item *, int> index;
    u.visit_items( [&]( const item_location & loc ) {
        const int idx = static_cast<int>( index.size() );
        index[loc.get_item()] = idx;
        std::string where = "top";
        if( loc.has_parent() ) {
            const item_location parent = loc.parent_item();
            const item_pocket *pocket = loc.parent_pocket();
            int pocket_no = -1;
            int i = 0;
            for( const item_pocket *p : parent->get_pockets( []( const item_pocket & ) {
            return true;
        } ) ) {
                if( p == pocket ) {
                    pocket_no = i;
                }
                ++i;
            }
            where = string_format( "in %d pocket %d", index.at( parent.get_item() ), pocket_no );
        }
        out.inventory.push_back( string_format( "%d %s %s invlet=%d charges=%d '%s'", idx, where,
                                                loc->typeId().str(), static_cast<int>( loc->invlet ), loc->charges,
                                                loc->tname( 1, false ) ) );
        return VisitResponse::NEXT;
    } );
    for( const itype_id &type : {
             itype_seasoning_salt, itype_9mm, itype_socks, itype_water_clean
         } ) {
        u.cache_visit_items_with( type, [&]( const item_location & loc ) {
            out.search_caches.push_back( type.str() + " " + describe_location( loc, index ) );
        } );
    }
    u.cache_visit_items_with( flag_id( "FILTHY" ), [&]( const item_location & loc ) {
        out.search_caches.push_back( "FILTHY " + describe_location( loc, index ) );
    } );
    for( int c = 1; c < 128; ++c ) {
        const itype_id assigned = u.get_itype_by_invlet( static_cast<char>( c ) );
        if( !assigned.is_null() ) {
            out.assigned.push_back( string_format( "%d=%s", c, assigned.str() ) );
        }
    }
    for( const item &it : get_map().i_at( u.pos_bub() ) ) {
        out.ground.push_back( string_format( "%s charges=%d '%s'", it.typeId().str(), it.charges,
                                             it.tname( 1, false ) ) );
    }
    for( const auto &[when, msg] : Messages::recent_messages( 1000 ) ) {
        out.messages.push_back( msg );
    }
    return out;
}

void pick_up_all_from_ground( avatar &u )
{
    map &here = get_map();
    std::vector<item_location> targets;
    for( item &it : here.i_at( u.pos_bub() ) ) {
        targets.emplace_back( map_cursor( u.pos_abs() ), &it );
    }
    const std::vector<int> quantities( targets.size(), 0 );
    u.assign_activity( pickup_activity_actor( targets, quantities, u.pos_bub(), false ) );
    for( int turn = 0; turn < 1000 && u.activity; ++turn ) {
        u.set_moves( 100 );
        u.activity.do_turn( u );
    }
}

// The scenario: nested and whitelisted containers, more items than invlets,
// a user-assigned invlet, colliding invlets, copies, charges, liquids, and a
// pickup from the ground of items that don't stack with what is carried.
pickup_outcome run_scenario( bool reference_path, const std::string &auto_assign,
                             bool sum_cache = true )
{
    restore_on_out_of_scope restore_path( pickup_fastpath::reference_path );
    pickup_fastpath::reference_path = reference_path;
    restore_on_out_of_scope restore_cache( pocket_sum_cache::enabled );
    pocket_sum_cache::enabled = sum_cache;
    override_option opt( "AUTO_INV_ASSIGN", auto_assign );
    rng_set_engine_seed( 4242 );

    clear_avatar();
    clear_map();
    Messages::clear_messages();
    avatar &u = get_avatar();
    // clear_avatar keeps assigned invlets and invlet favorites; forget them all so
    // both runs start alike (with nothing carried this only erases)
    for( int c = 1; c < 128; ++c ) {
        item dummy( itype_rock );
        dummy.invlet = static_cast<char>( c );
        u.reassign_item( dummy, 0 );
    }
    REQUIRE( record_outcome( u ).assigned.empty() );
    // create the search caches up front so on_pickup fills them
    for( const itype_id &type : {
             itype_seasoning_salt, itype_9mm, itype_socks, itype_water_clean
         } ) {
        ( void )u.cache_has_item_with( type );
    }
    ( void )u.cache_has_item_with( flag_id( "FILTHY" ) );

    u.worn.wear_item( u, item( itype_backpack ), false, false );
    // salt already in the jeans: items that stack with it are drawn there, not to a backpack
    item jeans( itype_jeans );
    REQUIRE( jeans.put_in( item( itype_seasoning_salt ), pocket_type::CONTAINER ).success() );
    u.worn.wear_item( u, jeans, false, false );
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
    u.set_wielded_item( item( itype_rock ) );

    // wearing remembers the socks' letter as a favorite; dropping them frees the letter for
    // the salt below, so the socks picked up later must not get it back
    const auto worn_socks = u.wear_item( item( itype_socks ), false );
    REQUIRE( worn_socks );
    const char socks_letter = ( *worn_socks )->invlet;
    CHECK( ( socks_letter != 0 ) == ( auto_assign == "enabled" ) );
    u.i_rem( & **worn_socks );

    item_location box = u.i_add( item( itype_box_small ) );
    REQUIRE( box );
    for( item_pocket *p : box->get_container_pockets() ) {
        p->settings.whitelist_item( itype_9mm );
    }
    u.i_add( item( itype_bottle_plastic ) );

    item_location first_salt = u.i_add( item( itype_seasoning_salt ) );
    REQUIRE( first_salt );
    u.reassign_item( *first_salt, 'z' );

    for( int i = 0; i < 70; ++i ) {
        item salt( itype_seasoning_salt );
        if( i % 7 == 0 ) {
            salt.set_flag( flag_id( "FILTHY" ) );
        }
        if( i % 11 == 0 ) {
            salt.invlet = 'a'; // usually taken already
        }
        u.i_add( salt );
    }
    // a different item keeping the invlet of the item it replaces
    item_location some_salt = u.i_add( item( itype_seasoning_salt ) );
    REQUIRE( some_salt );
    item replacement( itype_socks );
    replacement.invlet = some_salt->invlet;
    u.i_add( replacement, true, nullptr, some_salt.get_item() );

    u.i_add( item( itype_socks ) );
    int copies = 5;
    u.i_add( item( itype_socks ), copies );
    item ammo( itype_9mm, calendar::turn, 50 );
    u.i_add( ammo );
    item water( itype_water_clean, calendar::turn, 2 );
    u.i_add( water );

    map &here = get_map();
    for( int i = 0; i < 30; ++i ) {
        here.add_item( u.pos_bub(), item( itype_seasoning_salt ) );
    }
    here.add_item( u.pos_bub(), item( itype_9mm, calendar::turn, 20 ) );
    here.add_item( u.pos_bub(), item( itype_socks ) );
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_water_clean, calendar::turn, 1 ), pocket_type::CONTAINER );
    here.add_item( u.pos_bub(), bottle );
    pick_up_all_from_ground( u );

    return record_outcome( u );
}

} // namespace

TEST_CASE( "pickup_fastpath_matches_reference", "[items][pickup][invlet]" )
{
    for( const char *auto_assign : {
             "enabled", "favorites", "disabled"
         } ) {
        CAPTURE( auto_assign );
        const pickup_outcome ref = run_scenario( true, auto_assign );
        const pickup_outcome fast = run_scenario( false, auto_assign );
        const pickup_outcome no_cache = run_scenario( false, auto_assign, false );
        CHECK( no_cache.inventory == fast.inventory );
        CHECK( no_cache.search_caches == fast.search_caches );
        CHECK( no_cache.assigned == fast.assigned );
        CHECK( no_cache.ground == fast.ground );
        CHECK( no_cache.messages == fast.messages );
        // the scenario must exercise what it is meant to
        CHECK( ref.inventory.size() > 100 );
        CHECK( ref.search_caches.size() > 100 );
        CHECK( ref.ground.empty() );
        CHECK( ref.inventory == fast.inventory );
        CHECK( ref.search_caches == fast.search_caches );
        CHECK( ref.assigned == fast.assigned );
        CHECK( ref.ground == fast.ground );
        CHECK( ref.messages == fast.messages );
    }
}

// on_pickup is given the location try_add built; it must be the one the search finds.
TEST_CASE( "pickup_known_location_matches_search", "[items][pickup]" )
{
    clear_avatar();
    clear_map();
    avatar &u = get_avatar();
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
    u.worn.wear_item( u, item( itype_jeans ), false, false );
    u.i_add( item( itype_box_small ) );
    u.i_add( item( itype_bottle_plastic ) );
    int checked = 0;
    for( const itype_id &type : {
             itype_seasoning_salt, itype_socks, itype_9mm, itype_water_clean, itype_seasoning_salt
         } ) {
        item_location added = u.i_add( item( type ) );
        REQUIRE( added );
        const item_location searched = item_location::form_loc_recursive<Character>( u, *added );
        std::vector<const item *> chain_added;
        std::vector<const item *> chain_searched;
        for( item_location l = added; ; l = l.parent_item() ) {
            chain_added.push_back( l.get_item() );
            if( !l.has_parent() ) {
                break;
            }
        }
        for( item_location l = searched; ; l = l.parent_item() ) {
            chain_searched.push_back( l.get_item() );
            if( !l.has_parent() ) {
                break;
            }
        }
        CHECK( chain_added == chain_searched );
        CHECK( added.where() == searched.where() );
        CHECK( added.parent_pocket() == searched.parent_pocket() );
        ++checked;
    }
    CHECK( checked == 5 );
}
