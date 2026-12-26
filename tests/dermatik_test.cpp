#include <algorithm>
#include <string>

#include "avatar.h"
#include "bodypart.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "creature_tracker.h"
#include "game.h"
#include "map_helpers.h"
#include "monster.h"
#include "mtype.h"
#include "player_helpers.h"
#include "type_id.h"
#include "worldfactory.h"

static const efftype_id effect_bleed( "bleed" );
static const efftype_id effect_dermatik( "dermatik" );

static const mtype_id mon_dermatik_larva( "mon_dermatik_larva" );

static const vitamin_id vitamin_dermatik_larva_size( "dermatik_larva_size" );

// With the Survivable Dermatik Larvae mod, hatching dermatik eggs wound the body part
// that held them, badly, and don't kill; without it they kill, as in the base game.
TEST_CASE( "dermatik_larvae_hatching_wounds_without_killing", "[dermatik][eoc]" )
{
    const std::vector<mod_id> &mods = world_generator->active_world->active_mod_order;
    const bool survivable = std::find( mods.begin(), mods.end(),
                                       mod_id( "survivable_dermatik" ) ) != mods.end();
    clear_avatar();
    clear_map();
    Character &guy = get_avatar();
    const bodypart_id arm( "arm_l" );
    REQUIRE( guy.get_part_hp_cur( arm ) == guy.get_part_hp_max( arm ) );

    guy.add_effect( effect_dermatik, 1_days, arm );
    REQUIRE( guy.has_effect( effect_dermatik ) );
    guy.vitamin_set( vitamin_dermatik_larva_size, 1440 );
    // the larvae are grown: losing the effect is the hatching
    guy.remove_effect( effect_dermatik );

    CHECK( guy.vitamin_get( vitamin_dermatik_larva_size ) == 0 );
    int larvae = 0;
    for( const monster &m : g->all_monsters() ) {
        larvae += m.type->id == mon_dermatik_larva ? 1 : 0;
    }
    CHECK( larvae > 0 );
    if( !survivable ) {
        CHECK( guy.is_dead_state() );
        return;
    }
    CHECK_FALSE( guy.is_dead_state() );
    CHECK( guy.get_part_hp_cur( arm ) >= 1 );
    CHECK( guy.get_part_hp_cur( arm ) <= guy.get_part_hp_max( arm ) / 4 + 1 );
    CHECK( guy.has_effect( effect_bleed, arm ) );
    CHECK( guy.get_pain() >= 40 );
}
