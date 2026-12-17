// The zone-activity speedups (zone_perf.h) must not change behaviour. These
// tests run the pre-change code paths (zone_perf::legacy) and the new ones on
// identical synthetic bases and compare everything observable.

#include <climits>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "achievement.h"
#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "clzones.h"
#include "coordinates.h"
#include "game.h"
#include "item.h"
#include "item_location.h"
#include "map_scale_constants.h"
#include "map.h"
#include "messages.h"
#include "npc.h"
#include "player_activity.h"
#include "point.h"
#include "rng.h"
#include "stats_tracker.h"
#include "string_formatter.h"
#include "type_id.h"
#include "units.h"
#include "vehicle.h"
#include "visitable.h"
#include "vpart_position.h"
#include "zone_base_fixture.h"
#include "zone_perf.h"

static const faction_id faction_your_followers( "your_followers" );

namespace
{

struct legacy_guard {
    explicit legacy_guard( bool on ) {
        zone_perf::set_all_old( on );
    }
    ~legacy_guard() {
        zone_perf::set_all_old( false );
    }
    legacy_guard( const legacy_guard & ) = delete;
    legacy_guard &operator=( const legacy_guard & ) = delete;
};

std::string describe( const item &it )
{
    return string_format( "%s*%d", it.typeId().str(), it.count() );
}

// Every item on the map, in vehicle cargo and carried, in storage order.
std::vector<std::string> world_snapshot()
{
    map &here = get_map();
    std::vector<std::string> out;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            const tripoint_bub_ms p( x, y, 0 );
            if( !here.has_items( p ) ) {
                continue;
            }
            std::string line = string_format( "%d,%d:", x, y );
            for( const item &it : here.i_at( p ) ) {
                line += " " + describe( it );
            }
            out.push_back( line );
        }
    }
    for( const wrapped_vehicle &wv : here.get_vehicles() ) {
        for( const vpart_reference &vp : wv.v->get_any_parts( "CARGO" ) ) {
            std::string line = string_format( "veh %d,%d:", vp.pos_bub( here ).x(),
                                              vp.pos_bub( here ).y() );
            for( const item &it : vp.items() ) {
                line += " " + describe( it );
            }
            out.push_back( line );
        }
    }
    std::string carried = "carried:";
    get_avatar().visit_items( [&carried]( const item_location & it ) {
        carried += " " + describe( *it );
        return VisitResponse::NEXT;
    } );
    out.push_back( carried );
    return out;
}

struct sort_trace {
    std::vector<std::string> steps;    // per dispatch: moves, position, activity state
    std::vector<std::string> world;
    std::vector<std::string> messages;
    int next_roll = 0;
    bool finished = false;
    int moved = 0; // items that left the unsorted pile
};

// how full the destinations start
struct dest_load {
    int fill = 0;        // scrap on every destination tile
    bool crowd = false;  // the first zone's tiles packed to under 3 L free
};

sort_trace run_traced( bool legacy, int zones, int items, bool sortable, bool carts,
                       int max_turns, bool npc_sorter = false, dest_load load = {} )
{
    const legacy_guard guard( legacy );
    // same day and no achievement tracking whatever ran before
    calendar::turn = calendar::turn_zero;
    get_stats().clear();
    get_achievements().clear();
    // items roll variants when made
    rng_set_engine_seed( 4242 );
    const zone_base_fixture::layout lay = zone_base_fixture::build( zones, items, sortable, carts,
                                          load.fill );
    if( load.crowd ) {
        map &m = get_map();
        for( size_t i = 0; i < 9 && i < lay.zone_tiles.size(); ++i ) {
            const tripoint_bub_ms &p = lay.zone_tiles[i];
            while( m.free_volume( p ) >= 3_liter ) {
                m.add_item( p, item( itype_id( "2x4" ), calendar::turn_zero ) );
            }
        }
    }
    const int pile_before = zone_base_fixture::items_on( lay.unsorted_tiles );
    avatar &avatar_ch = get_avatar();
    map &here = get_map();
    std::unique_ptr<standard_npc> worker;
    if( npc_sorter ) {
        // the avatar's personal zones are off limits to NPC sorters
        zone_manager &zm = zone_manager::get_manager();
        zm.add( "Personal clothing", zone_type_id( "LOOT_CLOTHING" ), faction_your_followers, false,
                true, tripoint_rel_ms( 2, -3, 0 ), tripoint_rel_ms( 4, -1, 0 ), nullptr );
        zm.cache_avatar_location();
        worker = std::make_unique<standard_npc>( "Worker", avatar_ch.pos_bub() + tripoint::east,
                 std::vector<itype_id>(), 0, 8, 8, 8, 8 );
        worker->set_fac( faction_your_followers );
        worker->set_pos_abs_only( here.get_abs( avatar_ch.pos_bub() + tripoint::east ) );
        worker->wear_item( item( itype_id( "backpack" ) ) );
    }
    Character &u = npc_sorter ? static_cast<Character &>( *worker ) : avatar_ch;
    // making an NPC draws on the RNG differently on the first one made in a run
    rng_set_engine_seed( 4243 );
    Messages::clear_messages();
    sort_trace tr;
    u.assign_activity( zone_sort_activity_actor() );
    for( int t = 0; t < max_turns; ++t ) {
        if( u.activity.is_null() && !u.is_auto_moving() ) {
            if( worker ) {
                worker->end_cancelled_task();
            }
            tr.finished = true;
            break;
        }
        u.set_moves( u.get_speed() );
        if( u.is_auto_moving() ) {
            u.setpos( here, here.get_bub( *u.destination_point ) );
            here.build_map_cache( u.posz() );
            u.start_destination_activity();
            tr.steps.push_back( string_format( "t%d arrive %d,%d", t, u.pos_bub().x(), u.pos_bub().y() ) );
        }
        while( u.get_moves() > 0 && u.activity ) {
            u.activity.do_turn( u );
            tr.steps.push_back( string_format( "t%d moves %d pos %d,%d act %s dest %d", t,
                                               u.get_moves(), u.pos_bub().x(), u.pos_bub().y(),
                                               u.activity.id().str(), u.has_destination() ? 1 : 0 ) );
        }
        calendar::turn += 1_turns;
    }
    tr.moved = pile_before - zone_base_fixture::items_on( lay.unsorted_tiles );
    tr.world = world_snapshot();
    if( worker ) {
        std::string carried = "worker carried:";
        worker->visit_items( [&carried]( const item_location & it ) {
            carried += " " + describe( *it );
            return VisitResponse::NEXT;
        } );
        tr.world.push_back( carried );
    }
    for( const auto &m : Messages::recent_messages( 100000 ) ) {
        tr.messages.push_back( m.first + "|" + m.second );
    }
    tr.next_roll = rng( 0, INT_MAX - 1 );
    u.cancel_activity();
    u.clear_destination();
    return tr;
}

// CHECK equality, reporting the first differing entry instead of both lists
void check_same( const std::vector<std::string> &got, const std::vector<std::string> &want,
                 const char *what )
{
    CAPTURE( what );
    CHECK( got.size() == want.size() );
    for( size_t i = 0; i < std::min( got.size(), want.size() ); ++i ) {
        if( got[i] != want[i] ) {
            CAPTURE( i );
            CHECK( got[i] == want[i] );
            return;
        }
    }
}

void compare_runs( int zones, int items, bool sortable, bool carts, int max_turns,
                   bool npc_sorter, int min_moved, dest_load load = {} )
{
    CAPTURE( zones, items, sortable, carts, npc_sorter, load.fill, load.crowd );
    const sort_trace old_run = run_traced( true, zones, items, sortable, carts, max_turns, npc_sorter,
                                           load );
    const sort_trace new_run = run_traced( false, zones, items, sortable, carts, max_turns,
                                           npc_sorter, load );
    const sort_trace again = run_traced( false, zones, items, sortable, carts, max_turns,
                                         npc_sorter, load );
    CHECK( old_run.finished );
    CHECK( new_run.finished == old_run.finished );
    CHECK( !old_run.steps.empty() );
    CHECK( old_run.moved >= min_moved );
    CHECK( new_run.moved == old_run.moved );
    check_same( new_run.steps, old_run.steps, "steps" );
    check_same( new_run.world, old_run.world, "world" );
    check_same( new_run.messages, old_run.messages, "messages" );
    CHECK( new_run.next_roll == old_run.next_roll );
    // the new path again on the same seed
    check_same( again.steps, new_run.steps, "steps, repeat" );
    check_same( again.world, new_run.world, "world, repeat" );
    CHECK( again.next_roll == new_run.next_roll );
}

std::vector<tripoint_abs_ms> ordered( const std::unordered_set<tripoint_abs_ms> &s )
{
    return std::vector<tripoint_abs_ms>( s.begin(), s.end() );
}

const std::vector<zone_type_id> &queried_types()
{
    static const std::vector<zone_type_id> types = {
        zone_type_id( "LOOT_UNSORTED" ), zone_type_id( "LOOT_CUSTOM" ), zone_type_id( "LOOT_FOOD" ),
        zone_type_id( "LOOT_CLOTHING" ), zone_type_id( "LOOT_TOOLS" ), zone_type_id( "LOOT_BOOKS" ),
        zone_type_id( "LOOT_SPARE_PARTS" ), zone_type_id( "LOOT_WOOD" ), zone_type_id( "LOOT_DEFAULT" ),
        zone_type_id( "LOOT_ITEM_GROUP" ), zone_type_id( "UNLOAD_ALL" ),
    };
    return types;
}

// Every query the sort makes, for every item in the pile, from several places.
std::vector<std::string> query_answers( const zone_base_fixture::layout &lay )
{
    map &here = get_map();
    const zone_manager &mgr = zone_manager::get_manager();
    std::vector<tripoint_abs_ms> from = { get_avatar().pos_abs() };
    from.push_back( here.get_abs( lay.zone_tiles.front() ) );
    from.push_back( here.get_abs( lay.zone_tiles.back() ) );
    for( const tripoint_bub_ms &p : lay.cart_tiles ) {
        from.push_back( here.get_abs( p ) );
    }
    std::vector<std::string> out;
    std::vector<const item *> samples;
    for( const tripoint_bub_ms &p : lay.unsorted_tiles ) {
        for( const item &it : here.i_at( p ) ) {
            samples.push_back( &it );
        }
    }
    for( const tripoint_abs_ms &where : from ) {
        for( const int range : { 0, 1, 5, MAX_VIEW_DISTANCE } ) {
            for( const item *it : samples ) {
                out.push_back( mgr.get_near_zone_type_for_item( *it, where, range,
                               faction_your_followers ).str() );
            }
            for( const zone_type_id &type : queried_types() ) {
                std::string line = string_format( "%s r%d has_near %d", type.str(), range,
                                                  mgr.has_near( type, where, range, faction_your_followers ) );
                const std::optional<tripoint_abs_ms> nearest = mgr.get_nearest( type, where, range,
                        faction_your_followers );
                line += nearest ? " nearest " + nearest->to_string() : " no nearest";
                out.push_back( line );
                for( const tripoint_abs_ms &p : ordered( mgr.get_near( type, where, range, nullptr,
                        faction_your_followers ) ) ) {
                    out.push_back( p.to_string() );
                }
                for( size_t i = 0; i < samples.size(); i += 7 ) {
                    for( const tripoint_abs_ms &p : ordered( mgr.get_near( type, where, range, samples[i],
                            faction_your_followers ) ) ) {
                        out.push_back( p.to_string() );
                    }
                }
            }
        }
    }
    return out;
}

} // namespace

TEST_CASE( "zone_queries_match_legacy", "[zones][sorting]" )
{
    for( const bool sortable : { true, false } ) {
        for( const bool carts : { false, true } ) {
            CAPTURE( sortable, carts );
            // one world for both: vehicle zone order follows heap addresses,
            // which differ between builds
            rng_set_engine_seed( 77 );
            const zone_base_fixture::layout lay = zone_base_fixture::build( 25, 300, sortable, carts );
            std::vector<std::string> answers[2];
            for( const bool legacy : { true, false } ) {
                const legacy_guard guard( legacy );
                answers[legacy ? 0 : 1] = query_answers( lay );
            }
            CHECK( answers[0].size() > 1000 );
            check_same( answers[1], answers[0], "answers" );
        }
    }
}

TEST_CASE( "zone_sort_activity_matches_legacy", "[zones][sorting][activities]" )
{
    SECTION( "sortable pile, category and custom zones" ) {
        compare_runs( 20, 400, true, false, 4000, false, 300 );
    }
    SECTION( "sortable pile with vehicle zones" ) {
        compare_runs( 12, 250, true, true, 4000, false, 200 );
    }
    SECTION( "nothing sortable" ) {
        compare_runs( 30, 600, false, false, 200, false, 0 );
    }
    SECTION( "only the cart zones take anything" ) {
        compare_runs( 30, 300, false, true, 4000, false, 20 );
    }
    SECTION( "NPC sorter, avatar has a personal zone" ) {
        compare_runs( 20, 300, true, true, 4000, true, 200 );
    }
    SECTION( "established base: destinations already hold items" ) {
        compare_runs( 20, 400, true, false, 4000, false, 300, dest_load{ 60, false } );
    }
    SECTION( "a destination zone fills up while sorting" ) {
        compare_runs( 20, 400, true, false, 4000, false, 250, dest_load{ 0, true } );
    }
    SECTION( "NPC sorter, a destination fills up" ) {
        compare_runs( 20, 300, true, false, 4000, true, 150, dest_load{ 30, true } );
    }
}
