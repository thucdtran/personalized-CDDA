// Equivalence of the pocket sum cache (src/pocket_sum_cache.h) with plain recomputation.
//
// Random sequences of adds (i_add, copies, charges, liquids, containers), removals,
// nesting into carried containers, direct charge changes and pickups from the ground
// run twice from the same seed: with the cache (and its verify mode, which checks every
// cached sum it hands out against a fresh one) and without it. After every step, inside
// a cache scope, every carried pocket's sums and the pocket best_pocket picks for a set
// of probe items are compared with the cache on and off; at the end both runs must have
// the same inventory, weights and volumes.

#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "debug.h"
#include "item.h"
#include "item_location.h"
#include "item_pocket.h"
#include "map.h"
#include "map_helpers.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "pocket_sum_cache.h"
#include "pocket_type.h"
#include "rng.h"
#include "string_formatter.h"
#include "type_id.h"
#include "units.h"
#include "visitable.h"

static const itype_id itype_9mm( "9mm" );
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

item make_item( std::mt19937 &gen )
{
    switch( gen() % 8 ) {
        case 0:
            return item( itype_9mm, calendar::turn, 1 + static_cast<int>( gen() % 30 ) );
        case 1:
            return item( itype_water_clean, calendar::turn, 1 + static_cast<int>( gen() % 2 ) );
        case 2:
            return item( itype_box_small );
        case 3:
            return item( itype_bottle_plastic );
        case 4:
            return item( itype_socks );
        case 5:
            return item( itype_rock );
        default:
            return item( itype_seasoning_salt );
    }
}

std::vector<item_location> carried( avatar &u )
{
    std::vector<item_location> all;
    u.visit_items( [&all]( const item_location & loc ) {
        all.push_back( loc );
        return VisitResponse::NEXT;
    } );
    return all;
}

std::vector<item_pocket *> all_pockets( item &it )
{
    return it.get_pockets( []( const item_pocket & ) {
        return true;
    } );
}

// Every carried pocket's sums, read inside a cache scope with the cache on, must
// equal the same reads with the cache off; and so must best_pocket's choice.
void compare_cached_with_fresh( avatar &u, int step )
{
    CAPTURE( step );
    restore_on_out_of_scope restore_enabled( pocket_sum_cache::enabled );
    pocket_sum_cache::scope sums_scope;
    for( item_location &loc : carried( u ) ) {
        for( item_pocket *p : all_pockets( *loc.get_item() ) ) {
            pocket_sum_cache::enabled = true;
            const units::volume cv = p->contents_volume();
            const units::mass cw = p->contains_weight();
            const units::volume cs = p->item_size_modifier();
            const units::mass cm = p->item_weight_modifier();
            const units::volume crv = p->remaining_volume();
            pocket_sum_cache::enabled = false;
            CHECK( to_milliliter( cv ) == to_milliliter( p->contents_volume() ) );
            CHECK( to_milligram( cw ) == to_milligram( p->contains_weight() ) );
            CHECK( to_milliliter( cs ) == to_milliliter( p->item_size_modifier() ) );
            CHECK( to_milligram( cm ) == to_milligram( p->item_weight_modifier() ) );
            CHECK( to_milliliter( crv ) == to_milliliter( p->remaining_volume() ) );
        }
    }
    for( const itype_id &type : {
             itype_seasoning_salt, itype_9mm, itype_water_clean, itype_box_small, itype_socks
         } ) {
        const item probe( type );
        pocket_sum_cache::enabled = true;
        const std::pair<item_location, item_pocket *> cached = u.best_pocket( probe, nullptr );
        pocket_sum_cache::enabled = false;
        const std::pair<item_location, item_pocket *> fresh = u.best_pocket( probe, nullptr );
        CAPTURE( type.str() );
        CHECK( cached.second == fresh.second );
        CHECK( cached.first.get_item() == fresh.first.get_item() );
    }
}

std::vector<std::string> describe( avatar &u )
{
    std::vector<std::string> out;
    std::map<const item *, int> index;
    for( item_location &loc : carried( u ) ) {
        const int idx = static_cast<int>( index.size() );
        index[loc.get_item()] = idx;
        int parent = -1;
        int pocket_no = -1;
        if( loc.has_parent() ) {
            parent = index.at( loc.parent_item().get_item() );
            int i = 0;
            for( const item_pocket *p : all_pockets( *loc.parent_item().get_item() ) ) {
                if( p == loc.parent_pocket() ) {
                    pocket_no = i;
                }
                ++i;
            }
        }
        out.push_back( string_format( "%d in %d/%d %s charges=%d %d mg %d ml", idx, parent, pocket_no,
                                      loc->typeId().str(), loc->charges,
                                      static_cast<int>( to_milligram( loc->weight() ) ),
                                      to_milliliter( loc->volume() ) ) );
    }
    out.push_back( string_format( "carried %d mg %d ml",
                                  static_cast<int>( to_milligram( u.weight_carried() ) ),
                                  to_milliliter( u.volume_carried() ) ) );
    return out;
}

void pick_up_from_ground( avatar &u )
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

std::vector<std::string> run_sequence( unsigned seed, int steps, bool use_cache )
{
    restore_on_out_of_scope restore_enabled( pocket_sum_cache::enabled );
    restore_on_out_of_scope restore_verify( pocket_sum_cache::verify );
    pocket_sum_cache::enabled = use_cache;
    pocket_sum_cache::verify = true;
    rng_set_engine_seed( seed );
    std::mt19937 gen( seed );

    clear_avatar();
    clear_map();
    avatar &u = get_avatar();
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
    u.worn.wear_item( u, item( itype_jeans ), false, false );
    // a box in the backpack that salt and rocks prefer: adds land in a nested pocket
    item_location box = u.i_add( item( itype_box_small ) );
    REQUIRE( box );
    for( item_pocket *p : box->get_container_pockets() ) {
        p->settings.whitelist_item( itype_seasoning_salt );
        p->settings.whitelist_item( itype_rock );
    }
    map &here = get_map();

    for( int step = 0; step < steps; ++step ) {
        const unsigned action = gen() % 11;
        if( action <= 3 ) {
            u.i_add( make_item( gen ) );
        } else if( action == 4 ) {
            int copies = 1 + static_cast<int>( gen() % 4 );
            u.i_add( make_item( gen ), copies );
        } else if( action == 5 ) {
            // remove a random carried item that isn't worn
            std::vector<item_location> all = carried( u );
            std::vector<item_location> removable;
            for( item_location &loc : all ) {
                if( loc.has_parent() ) {
                    removable.push_back( loc );
                }
            }
            if( !removable.empty() ) {
                removable[gen() % removable.size()].remove_item();
            }
        } else if( action == 6 ) {
            // nest something directly into a carried container
            std::vector<item_location> containers;
            for( item_location &loc : carried( u ) ) {
                if( loc.has_parent() && loc->is_container() ) {
                    containers.push_back( loc );
                }
            }
            if( !containers.empty() ) {
                // quiet: a full container is an expected outcome here, not an error.
                item_location &c = containers[gen() % containers.size()];
                if( c->put_in( make_item( gen ), pocket_type::CONTAINER, false, nullptr, true ).success() ) {
                    c.on_contents_changed();
                }
            }
        } else if( action == 7 ) {
            // change the charges of a carried stack directly
            std::vector<item_location> stacks;
            for( item_location &loc : carried( u ) ) {
                if( loc->count_by_charges() && loc->charges > 1 ) {
                    stacks.push_back( loc );
                }
            }
            if( !stacks.empty() ) {
                stacks[gen() % stacks.size()]->charges -= 1;
            }
        } else if( action == 8 ) {
            // several adds in one scope, checked inside that scope: sums must stay
            // right across adds, not only when a scope starts afresh
            pocket_sum_cache::scope batch;
            const int n = 2 + static_cast<int>( gen() % 6 );
            for( int i = 0; i < n; ++i ) {
                u.i_add( make_item( gen ) );
                compare_cached_with_fresh( u, step );
            }
        } else {
            // pick some items up from the ground
            const int n = 1 + static_cast<int>( gen() % 6 );
            for( int i = 0; i < n; ++i ) {
                here.add_item( u.pos_bub(), make_item( gen ) );
            }
            pick_up_from_ground( u );
            here.i_clear( u.pos_bub() );
        }
        compare_cached_with_fresh( u, step );
    }
    return describe( u );
}

} // namespace

TEST_CASE( "pocket_sum_cache_matches_recomputation", "[items][pocket][pickup]" )
{
    const int failures_before = pocket_sum_cache::verify_failures;
    for( unsigned seed : {
             11u, 2024u, 777u
         } ) {
        CAPTURE( seed );
        const std::vector<std::string> with_cache = run_sequence( seed, 150, true );
        const std::vector<std::string> without_cache = run_sequence( seed, 150, false );
        CHECK( with_cache.size() > 20 );
        CHECK( with_cache == without_cache );
    }
    CHECK( pocket_sum_cache::verify_failures == failures_before );
}

// The verify mode must notice a cached sum that is out of date.
TEST_CASE( "pocket_sum_cache_verify_detects_stale_sum", "[items][pocket]" )
{
    restore_on_out_of_scope restore_verify( pocket_sum_cache::verify );
    restore_on_out_of_scope restore_enabled( pocket_sum_cache::enabled );
    pocket_sum_cache::enabled = true;
    pocket_sum_cache::verify = false;
    clear_avatar();
    avatar &u = get_avatar();
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
    item_location stack = u.i_add( item( itype_9mm, calendar::turn, 20 ) );
    REQUIRE( stack );
    item_pocket *pocket = stack.parent_pocket();
    REQUIRE( pocket != nullptr );
    pocket_sum_cache::scope sums_scope;
    const units::mass before = pocket->contains_weight();
    // a change the cache can't see, made inside a scope (which the scopes' rules forbid)
    stack->charges = 5;
    CHECK( pocket->contains_weight() == before ); // stale, as expected without verify
    pocket_sum_cache::verify = true;
    const int failures_before = pocket_sum_cache::verify_failures;
    std::string msg = capture_debugmsg_during( [&]() {
        CHECK( pocket->contains_weight() != before );
    } );
    CHECK( pocket_sum_cache::verify_failures == failures_before + 1 );
    CHECK( msg.find( "pocket sum cache out of date" ) != std::string::npos );
}
