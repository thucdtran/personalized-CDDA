#include "npc_craft_fixture.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "coordinates.h"
#include "do_turn.h"
#include "faction.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "messages.h"
#include "npc.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "string_formatter.h"
#include "visitable.h"
#include "weather.h"

static const faction_id faction_your_followers( "your_followers" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_knife_small( "knife_small" );

namespace npc_craft_fixture
{

stable_conditions::stable_conditions() : weather( weather_type_id( "clear" ) ),
    saved_forced_temperature( get_weather().forced_temperature )
{
    get_weather().forced_temperature = units::from_celsius( 20 );
}

stable_conditions::~stable_conditions()
{
    get_weather().forced_temperature = saved_forced_temperature;
}

namespace
{

const std::vector<itype_id> &fillers()
{
    static const std::vector<itype_id> ids = {
        itype_id( "rock" ), itype_id( "scrap" ), itype_id( "stick" ), itype_id( "splinter" ),
        itype_id( "plastic_chunk" ), itype_id( "string_6" ), itype_id( "e_scrap" ),
        itype_id( "withered" ), itype_id( "steel_chunk" ), itype_id( "bottle_plastic" ),
        itype_id( "pool_cue" )
    };
    return ids;
}

// pile: 5 columns x 5 rows, south of the NPC row, every tile within PICKUP_RANGE of every NPC
std::vector<tripoint_bub_ms> pile_tiles( const tripoint_bub_ms &c )
{
    std::vector<tripoint_bub_ms> out;
    for( int dy = 2; dy <= 6; ++dy ) {
        for( int dx = -2; dx <= 2; ++dx ) {
            out.emplace_back( c + point( dx, dy ) );
        }
    }
    return out;
}

} // namespace

scene build( const options &opt )
{
    clear_map_without_vision();
    clear_avatar();
    Messages::clear_messages();
    map &here = get_map();
    avatar &u = get_avatar();
    set_time( calendar::turn_zero + 12_hours );
    const tripoint_bub_ms c = u.pos_bub();

    const std::vector<tripoint_bub_ms> tiles = pile_tiles( c );
    for( int i = 0; i < opt.items; ++i ) {
        const tripoint_bub_ms &p = tiles[i % tiles.size()];
        here.add_item( p, item( fillers()[( i / tiles.size() ) % fillers().size()], calendar::turn ) );
    }
    // the tools sit at the far end of the pile
    here.add_item( tiles.back(), item( itype_hammer, calendar::turn ) );
    here.add_item( tiles.back(), item( itype_knife_small, calendar::turn ) );

    scene s;
    for( int i = 0; i < opt.npcs; ++i ) {
        const point_bub_ms at = c.xy() + point( i - 4 + ( i >= 4 ? 1 : 0 ), 1 );
        npc &guy = spawn_npc( at, "test_talker" );
        clear_character( guy, opt.hungry );
        guy.setpos( here, tripoint_bub_ms( at, c.z() ) );
        REQUIRE( guy.pos_bub() == tripoint_bub_ms( at, c.z() ) );
        guy.set_fac( faction_your_followers );
        guy.set_attitude( NPCATT_FOLLOW );
        guy.set_mission( NPC_MISSION_NULL );
        guy.learn_recipe( &opt.recipe.obj() );
        if( opt.components_in_pile ) {
            here.add_item( tiles[i % tiles.size()], item( itype_2x4, calendar::turn ) );
        } else {
            guy.i_add( item( itype_2x4, calendar::turn ) );
        }
        s.npcs.push_back( &guy );
    }
    const auto start = std::chrono::steady_clock::now();
    if( opt.avatar_crafts ) {
        u.learn_recipe( &opt.recipe.obj() );
        u.i_add( item( itype_2x4, calendar::turn ) );
        u.make_craft( opt.recipe, 1 );
    } else {
        for( npc *guy : s.npcs ) {
            guy->make_craft( opt.recipe, 1 );
        }
    }
    s.make_craft_ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                      start ).count();
    return s;
}

void run_turn( scene &s, bool avatar_crafts )
{
    map &here = get_map();
    if( avatar_crafts ) {
        avatar &u = get_avatar();
        u.set_moves( u.get_speed() );
        while( u.get_moves() > 0 && u.activity ) {
            u.activity.do_turn( u );
        }
    }
    for( npc *guy : s.npcs ) {
        process_npc_turn( here, *guy );
    }
    calendar::turn += 1_turns;
}

std::string snapshot( const scene &s )
{
    std::string out;
    map &here = get_map();
    const auto describe = []( const item & it ) {
        return string_format( "%s/%d/%d/%d", it.typeId().str(), it.charges, it.item_counter,
                              it.is_craft() ? it.get_current_step() : -1 );
    };
    for( const npc *guy : s.npcs ) {
        out += string_format( "npc %s act=%s pos=%s moves=%d\n", guy->get_name(),
                              guy->activity.id().str(), guy->pos_bub().to_string(), guy->get_moves() );
        for( const player_activity &b : guy->backlog ) {
            out += "  backlog " + b.id().str() + "\n";
        }
        guy->visit_items( [&]( const item_location & it ) {
            out += "  has " + describe( *it ) + "\n";
            return VisitResponse::NEXT;
        } );
    }
    const avatar &u = get_avatar();
    out += string_format( "avatar act=%s moves=%d\n", u.activity.id().str(), u.get_moves() );
    u.visit_items( [&]( const item_location & it ) {
        out += "  has " + describe( *it ) + "\n";
        return VisitResponse::NEXT;
    } );
    for( const tripoint_bub_ms &p : here.points_in_radius( u.pos_bub(), 8 ) ) {
        for( const item &it : here.i_at( p ) ) {
            out += p.to_string() + " " + describe( it ) + "\n";
        }
    }
    for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 0 ) ) {
        out += "msg " + m.first + " " + m.second + "\n";
    }
    return out;
}

} // namespace npc_craft_fixture
