#include <sstream>
#include <string>

#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "character.h"
#include "coordinates.h"
#include "current_map.h"
#include "debug.h"
#include "flexbuffer_json.h"
#include "game.h"
#include "item.h"
#include "json.h"
#include "json_loader.h"
#include "map.h"
#include "map_helpers.h"
#include "npc.h"
#include "player_helpers.h"
#include "type_id.h"

static const itype_id itype_anvil( "anvil" );

static const trait_id trait_personality_ultra_selfish( "personality_ultra_selfish" );

// An NPC is read from a save when its overmap loads, which can be while the map is
// half loaded (a save load) or after the old map was freed (dimension travel).
// Reading it recomputes its speed and so its carried weight; with a weapon too heavy
// to carry that used to look for a lifting assist on the map at its spot: errors
// ("submap is not loaded"), or a read of freed memory.
TEST_CASE( "npc_load_does_not_look_at_an_unloaded_map", "[npc][save]" )
{
    clear_map();
    clear_avatar();
    // A new game never counts lifting assists; this is a game in progress.
    restore_on_out_of_scope restore_new_game( g->new_game );
    g->new_game = false;
    npc &guy = spawn_npc( point_bub_ms( 60, 60 ), "test_talker" );
    guy.set_str_base( 1 );
    guy.reset_stats();
    guy.set_wielded_item( item( itype_anvil ) );
    // Reading it clears this (clear_personality_traits), which recomputes its speed.
    guy.set_mutation( trait_personality_ultra_selfish );
    REQUIRE( guy.has_trait( trait_personality_ultra_selfish ) );
    REQUIRE( guy.get_wielded_item()->weight() > guy.weight_capacity() );
    // Its spot on a map with no submaps loaded (the map's origin is (0,0,0)).
    guy.set_pos_abs_only( tripoint_abs_ms( 60, 60, 0 ) );

    std::ostringstream os;
    JsonOut jsout( os );
    guy.serialize( jsout );

    map unloaded;
    swap_map swap( unloaded );
    REQUIRE( unloaded.inbounds( tripoint_bub_ms( 60, 60, 0 ) ) );

    npc loaded;
    loaded.set_pos_abs_only( tripoint_abs_ms( 60, 60, 0 ) );
    // The scene this guards against: looking for an assist there reads unloaded submaps.
    const std::string direct = capture_debugmsg_during( [&]() {
        loaded.best_nearby_lifting_assist();
    } );
    REQUIRE( direct.find( "not loaded" ) != std::string::npos );

    const std::string reading = capture_debugmsg_during( [&]() {
        loaded.deserialize( json_loader::from_string( os.str() ).get_object() );
    } );
    CHECK( reading == std::string() );
    CHECK_FALSE( Character::reading_npc_from_save );
}
