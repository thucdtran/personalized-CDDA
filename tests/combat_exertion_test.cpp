#include <string>

#include "avatar.h"
#include "cata_catch.h"
#include "character.h"
#include "combat_exertion.h"
#include "coordinates.h"
#include "game_constants.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"

// One melee attack logs the effort the Combat exertion world option asks for.
// The default keeps the game's COMBAT_EXERCISE exactly.
static float effort_of_one_attack()
{
    clear_map();
    clear_avatar();
    avatar &u = get_avatar();
    monster &target = spawn_test_monster( "mon_zombie", u.pos_bub() + tripoint_rel_ms( 1, 0, 0 ) );
    // The tracker keeps the highest effort of a turn: start a fresh one.
    u.reset_activity_level();
    u.activity_history.new_turn( false );
    u.melee_attack( target, false );
    return u.instantaneous_activity_level();
}

TEST_CASE( "combat_exertion_option_sets_melee_effort", "[weary][melee]" )
{
    SECTION( "default is the game's combat level" ) {
        CHECK( combat_exercise_level() == COMBAT_EXERCISE );
        CHECK( effort_of_one_attack() == COMBAT_EXERCISE );
        CHECK( get_avatar().maximum_exertion_level() == COMBAT_EXERCISE );
    }
    SECTION( "1.0 counts combat as Extreme exercise" ) {
        override_option opt( "COMBAT_EXERTION", "1.0" );
        CHECK( effort_of_one_attack() == EXTRA_EXERCISE );
    }
    SECTION( "5.0 counts combat as five times Extreme" ) {
        override_option opt( "COMBAT_EXERTION", "5.0" );
        CHECK( effort_of_one_attack() == 5.0f * EXTRA_EXERCISE );
    }
}
