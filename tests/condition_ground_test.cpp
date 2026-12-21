// The "is on terrain / furniture" conditions (src/condition.cpp) read the ground
// under a talker without a debug message when that ground's submap is not loaded
// yet (an NPC read from an overmap while a save loads, evaluating an
// enchantment such as Magiclysm's "u_is_on_terrain": "t_tree_young"). On loaded
// ground they must give the same answers as before, and print nothing.

#include <memory>
#include <string>

#include "avatar.h"
#include "cata_catch.h"
#include "condition.h"
#include "coordinates.h"
#include "debug.h"
#include "dialogue.h"
#include "flexbuffer_json.h"
#include "json_loader.h"
#include "map.h"
#include "map_helpers.h"
#include "player_helpers.h"
#include "talker.h"
#include "type_id.h"

namespace
{

conditional_t ground_condition( const std::string &json )
{
    JsonValue jv = json_loader::from_string( json );
    return conditional_t( jv.get_object() );
}

} // namespace

TEST_CASE( "ground_conditions_same_results_on_loaded_ground", "[condition]" )
{
    clear_map();
    clear_avatar();
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms pos = u.pos_bub( here );

    const conditional_t on_dirt = ground_condition( R"({ "u_is_on_terrain": "t_dirt" })" );
    const conditional_t on_grass = ground_condition( R"({ "u_is_on_terrain": "t_grass" })" );
    const conditional_t on_flat = ground_condition(
                                      R"({ "u_is_on_terrain_with_flag": "FLAT" })" );
    const conditional_t on_chair = ground_condition( R"({ "u_is_on_furniture": "f_chair" })" );
    const conditional_t on_mountable = ground_condition(
                                           R"({ "u_is_on_furniture_with_flag": "MOUNTABLE" })" );

    dialogue d( get_talker_for( u ), std::make_unique<talker>() );
    const auto answers = [&]() {
        std::string out;
        for( const conditional_t *c : {
                 &on_dirt, &on_grass, &on_flat, &on_chair, &on_mountable
             } ) {
            out += ( *c )( d ) ? '1' : '0';
        }
        return out;
    };

    here.ter_set( pos, ter_id( "t_dirt" ) );
    here.furn_set( pos, furn_id( "f_null" ) );
    std::string got;
    const std::string messages = capture_debugmsg_during( [&]() {
        got = answers();
    } );
    CHECK( messages.empty() );
    CHECK( got[0] == '1' );
    CHECK( got[1] == '0' );
    CHECK( got[3] == '0' );
    // Same answers as the map's own lookups.
    CHECK( ( got[2] == '1' ) == here.ter( pos )->has_flag( "FLAT" ) );
    CHECK( ( got[4] == '1' ) == here.furn( pos )->has_flag( "MOUNTABLE" ) );

    here.ter_set( pos, ter_id( "t_grass" ) );
    here.furn_set( pos, furn_id( "f_chair" ) );
    const std::string messages2 = capture_debugmsg_during( [&]() {
        got = answers();
    } );
    CHECK( messages2.empty() );
    CHECK( got[0] == '0' );
    CHECK( got[1] == '1' );
    CHECK( got[3] == '1' );
    CHECK( ( got[2] == '1' ) == here.ter( pos )->has_flag( "FLAT" ) );
    CHECK( ( got[4] == '1' ) == here.furn( pos )->has_flag( "MOUNTABLE" ) );
}
