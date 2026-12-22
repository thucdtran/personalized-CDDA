// Arriving through a dimension change onto a vehicle tile with nothing to board
// (a frame with a board, a wreck, a cargo rack) must not log a debugmsg.
// game::travel_to_dimension boarded on any vehicle part; the portal dungeon
// sweep hit this once in 300 landings, on the way back to the normal world.

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

#include "avatar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "debug.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "path_info.h"
#include "player_helpers.h"
#include "point.h"
#include "type_id.h"
#include "units.h"
#include "veh_type.h"
#include "vehicle.h"
#include "vpart_position.h"

static const dimension_id dimension_default( "default" );
static const dimension_id dimension_portal_storm_dungeon_dimension(
    "portal_storm_dungeon_dimension" );

static const vproto_id vehicle_prototype_boarding_test_veh_board( "boarding_test_veh_board" );

TEST_CASE( "dimension_travel_onto_unboardable_vehicle_part", "[vehicle][dimension]" )
{
    clear_avatar();
    clear_map();
    map &here = get_map();
    avatar &u = get_avatar();

    const tripoint_bub_ms origin = u.pos_bub( here ) + tripoint_rel_ms( 0, -6, 0 );
    vehicle *veh = here.add_vehicle( vehicle_prototype_boarding_test_veh_board, origin, 0_degrees,
                                     0, veh_spawn_status::UNDAMAGED );
    REQUIRE( veh != nullptr );

    // a tile of the vehicle with no unbroken part to board
    std::optional<tripoint_bub_ms> board_only;
    std::optional<tripoint_bub_ms> seat;
    for( const tripoint_abs_ms &abs : veh->get_points() ) {
        const tripoint_bub_ms p = here.get_bub( abs );
        // get_points() can list tiles around the vehicle that hold no part
        if( !here.veh_at( p ) ) {
            continue;
        }
        if( here.veh_at( p ).part_with_feature( VPFLAG_BOARDABLE, true ) ) {
            seat = p;
        } else {
            board_only = p;
        }
    }
    REQUIRE( board_only );
    REQUIRE( seat );
    // boarding can shift the map, so compare where the avatar ends up in absolute terms
    const tripoint_abs_ms board_only_abs = here.get_abs( *board_only );
    const tripoint_abs_ms seat_abs = here.get_abs( *seat );

    auto round_trip = [&]( const tripoint_bub_ms & stand ) {
        u.setpos( here, stand );
        REQUIRE( g->travel_to_dimension( dimension_portal_storm_dungeon_dimension, {}, {},
                                         std::nullopt, nullptr ) );
        std::string msgs = capture_debugmsg_during( [&]() {
            g->travel_to_dimension( dimension_default, {}, {}, std::nullopt, nullptr );
        } );
        std::error_code ec;
        std::filesystem::remove_all( ( PATH_INFO::dimensions_save_path() /
                                       "portal_storm_dungeon_dimension" ).get_unrelative_path(), ec );
        return msgs;
    };

    SECTION( "standing on a board, nothing to board: no boarding debugmsg" ) {
        const std::string msgs = round_trip( *board_only );
        // the trip must end on the same vehicle tile, or this tests nothing
        CHECK( u.pos_abs() == board_only_abs );
        CHECK( get_map().veh_at( u.pos_bub() ) );
        CHECK( !get_map().veh_at( u.pos_bub() ).part_with_feature( VPFLAG_BOARDABLE, true ) );
        // Only the boarding message: the trip can log unrelated ones (a basecamp an
        // earlier test left in the world is registered again when overmaps reload).
        CHECK_THAT( msgs, !Catch::Matchers::Contains( "board_vehicle" ) );
        CHECK( !u.in_vehicle );
    }
    SECTION( "standing on a seat: boards as before" ) {
        const std::string msgs = round_trip( *seat );
        CHECK( u.pos_abs() == seat_abs );
        // Only the boarding message: the trip can log unrelated ones (a basecamp an
        // earlier test left in the world is registered again when overmaps reload).
        CHECK_THAT( msgs, !Catch::Matchers::Contains( "board_vehicle" ) );
        CHECK( u.in_vehicle );
    }
    if( u.in_vehicle ) {
        get_map().unboard_vehicle( u.pos_bub() );
    }
    clear_map();
}
