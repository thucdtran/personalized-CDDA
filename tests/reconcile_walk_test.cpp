// Personal fork: map::reconcile_loaded_items, which runs after every map shift,
// walks map items building an item_location only for those that can have work
// (reconcile_walk.h). Old vs new: the same scene reconciled with the full walk
// and with the fast walk must leave the same wakeup queue (serialised, dump
// and stats), the same craft reservation records and the same craft items.

#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "character.h"
#include "coordinates.h"
#include "craft_reservation.h"
#include "item.h"
#include "item_components.h"
#include "item_location.h"
#include "item_pocket.h"
#include "item_wakeup.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "reconcile_walk.h"
#include "recipe.h"
#include "rng.h"
#include "type_id.h"
#include "visitable.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_canteen( "canteen" );
static const itype_id itype_rock( "rock" );

static const recipe_id recipe_cudgel_test_only_unattended( "cudgel_test_only_unattended" );

namespace
{

struct craft_ref {
    tripoint_bub_ms pos;
    int64_t token = 0;
};

// a craft with wakeups due and a reserved tile, so the walk has work to do on it
item make_craft( const Character &crafter, const int i )
{
    item ingredient( itype_2x4, calendar::turn );
    item craft( &recipe_cudgel_test_only_unattended.obj(), 1, ingredient );
    craft.set_current_step( 0 );
    craft.set_crafter_id( crafter.getID() );
    craft.set_passive_started_at( calendar::turn );
    craft.set_ready_at( calendar::turn + time_duration::from_minutes( 30 + i ) );
    if( i % 2 == 0 ) {
        craft.set_alarm_at( calendar::turn + time_duration::from_minutes( 10 + i ) );
    }
    craft.reservation_owner_token();
    craft.set_reservation_expiry( calendar::turn + 2_hours );
    if( i % 3 != 0 ) {
        craft.set_reserved_tile( tripoint_abs_ms( 1000 + i, 2000, 0 ) );
    }
    return craft;
}

struct reconcile_result {
    std::string wakeups;
    std::vector<scheduled_wakeup_info> dump;
    int pending = 0;
    std::vector<std::optional<craft_reservation_index::record>> records;
    std::vector<int64_t> env_checks;
};

reconcile_result capture( const std::vector<int64_t> &tokens, const std::vector<item *> &crafts )
{
    reconcile_result r;
    std::ostringstream os;
    JsonOut jsout( os );
    get_item_wakeups().serialize( jsout );
    r.wakeups = os.str();
    r.dump = get_item_wakeups().dump();
    r.pending = get_item_wakeups().get_stats().total_pending;
    for( const int64_t t : tokens ) {
        const craft_reservation_index::record *rec = get_craft_reservations().find( t );
        r.records.push_back( rec ? std::optional<craft_reservation_index::record>( *rec ) : std::nullopt );
    }
    for( const item *c : crafts ) {
        r.env_checks.push_back( to_turns<int64_t>( c->get_env_check_at() - calendar::turn_zero ) );
    }
    return r;
}

// reconcile_loaded_items is protected; reach it as a derived class may
struct map_reconcile_access : map {
    static void reconcile( map &m, const bool full_rebuild ) {
        void ( map::*fn )( reconcile_scope ) = &map_reconcile_access::reconcile_loaded_items;
        ( m.*fn )( full_rebuild ? reconcile_scope::full_rebuild : reconcile_scope::additive );
    }
};

} // namespace

TEST_CASE( "reconcile_fast_walk_matches_full_walk", "[item_wakeup][craft][perf_equivalence]" )
{
    restore_on_out_of_scope restore_fast( reconcile_fast_walk );
    clear_avatar();
    clear_map();
    rng_set_engine_seed( 1717 );
    map &here = get_map();
    Character &u = get_avatar();
    REQUIRE_FALSE( item_wakeup_test_enumerators_registered() );

    // plain items everywhere, bags in bags, crafts on tiles and inside bags,
    // and plain items that hold a stale wakeup entry (both walks drop it)
    std::vector<item *> crafts;
    std::vector<int64_t> stale_uids;
    int craft_count = 0;
    for( int i = 0; i < 400; ++i ) {
        const tripoint_bub_ms p( rng( 30, 90 ), rng( 30, 90 ), 0 );
        switch( rng( 0, 5 ) ) {
            case 0: {
                item bag( itype_backpack );
                item inner( itype_backpack );
                inner.put_in( item( itype_rock ), pocket_type::CONTAINER );
                if( one_in( 2 ) ) {
                    inner.put_in( make_craft( u, craft_count++ ), pocket_type::CONTAINER );
                }
                bag.put_in( inner, pocket_type::CONTAINER );
                bag.put_in( item( itype_canteen ), pocket_type::CONTAINER );
                here.add_item( p, bag );
                break;
            }
            case 1:
                here.add_item( p, make_craft( u, craft_count++ ) );
                break;
            case 2: {
                item &it = here.add_item( p, item( itype_rock ) );
                stale_uids.push_back( it.uid().get_value() );
                break;
            }
            default:
                here.add_item( p, item( one_in( 2 ) ? itype_rock : itype_2x4 ) );
                break;
        }
    }
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        for( item &top : here.i_at( p ) ) {
            top.visit_items( [&crafts]( item * node, item * ) {
                if( node->is_craft() ) {
                    crafts.push_back( node );
                }
                return VisitResponse::NEXT;
            } );
        }
    }
    REQUIRE( crafts.size() > 20 );
    std::vector<int64_t> tokens;
    for( item *c : crafts ) {
        tokens.push_back( c->peek_reservation_owner_token() );
    }

    // each run starts from the same state: an empty index, the stale entries
    // plus one live entry for a craft, and no craft env check stamped
    const auto reset = [&]() {
        get_item_wakeups().clear();
        get_craft_reservations().clear();
        for( size_t i = 0; i < stale_uids.size(); ++i ) {
            get_item_wakeups().schedule_or_update( stale_uids[i], calendar::turn + 1_hours,
                                                   item_wakeup_kind::alarm, item_locator_hint() );
        }
        for( item *c : crafts ) {
            c->set_env_check_at( calendar::before_time_starts );
        }
    };
    const auto run = [&]( const bool fast, const bool full_rebuild ) {
        reset();
        reconcile_fast_walk = fast;
        map_reconcile_access::reconcile( here, full_rebuild );
        return capture( tokens, crafts );
    };
    for( const bool scope : {
             false, true
         } ) {
        CAPTURE( scope );
        const reconcile_result full = run( false, scope );
        const reconcile_result fast = run( true, scope );
        CHECK( full.wakeups == fast.wakeups );
        CHECK( full.pending == fast.pending );
        REQUIRE( full.dump.size() == fast.dump.size() );
        for( size_t i = 0; i < full.dump.size(); ++i ) {
            CHECK( full.dump[i].uid == fast.dump[i].uid );
            CHECK( full.dump[i].kind == fast.dump[i].kind );
            CHECK( full.dump[i].when == fast.dump[i].when );
        }
        REQUIRE( full.records.size() == fast.records.size() );
        int indexed = 0;
        for( size_t i = 0; i < full.records.size(); ++i ) {
            REQUIRE( full.records[i].has_value() == fast.records[i].has_value() );
            if( full.records[i] ) {
                ++indexed;
                CHECK( full.records[i]->craft_uid == fast.records[i]->craft_uid );
                CHECK( full.records[i]->craft_tile == fast.records[i]->craft_tile );
                CHECK( full.records[i]->provider_tiles == fast.records[i]->provider_tiles );
                CHECK( full.records[i]->provider_item_uids == fast.records[i]->provider_item_uids );
                CHECK( full.records[i]->provider_part_uids == fast.records[i]->provider_part_uids );
                CHECK( full.records[i]->expires_at == fast.records[i]->expires_at );
            }
        }
        CHECK( full.env_checks == fast.env_checks );
        // the scene exercises the work: crafts scheduled and indexed, stale
        // entries dropped
        CHECK( full.dump.size() >= crafts.size() );
        CHECK( indexed > 0 );
        CHECK( full.pending < static_cast<int>( full.dump.size() + stale_uids.size() ) );
    }
    get_item_wakeups().clear();
    get_craft_reservations().clear();
    clear_map();
}
