// Creature::sees checks "can the observer see through invisibility" with the
// critter's own (cheap) flags first and the observer's json flag second. This
// pins down the outcomes that order must not change.

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "player_helpers.h"
#include "point.h"
#include "type_id.h"

static const efftype_id effect_invisibility( "invisibility" );
static const efftype_id effect_true_seeing( "effect_true_seeing" );

TEST_CASE( "true_seeing_reveals_invisible_monsters", "[vision][monster]" )
{
    clear_avatar();
    clear_map_without_vision();
    set_time_to_day();
    map &here = get_map();
    avatar &u = get_avatar();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    here.build_map_cache( 0, true );
    monster &zed = spawn_test_monster( "mon_zombie", u.pos_bub() + point( 5, 0 ) );
    here.build_map_cache( 0, true );

    REQUIRE( u.sees( here, zed ) );
    REQUIRE( zed.sees( here, u ) );

    zed.add_effect( effect_invisibility, 1_hours );
    CHECK_FALSE( u.sees( here, zed ) );

    u.add_effect( effect_true_seeing, 1_hours );
    CHECK( u.sees( here, zed ) );

    zed.remove_effect( effect_invisibility );
    CHECK( u.sees( here, zed ) );

    // the other direction: an invisible avatar, a monster without true sight
    u.remove_effect( effect_true_seeing );
    u.add_effect( effect_invisibility, 1_hours );
    CHECK_FALSE( zed.sees( here, u ) );
    u.remove_effect( effect_invisibility );
    CHECK( zed.sees( here, u ) );
}
