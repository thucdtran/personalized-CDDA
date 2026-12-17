#include <vector>

#include "cata_catch.h"
#include "debug.h"
#include "profession.h"
#include "scenario.h"
#include "type_id.h"

// scenario::permitted_professions() and permitted_hobbies() cache their result. The
// player and NPC lists differ (NPCs skip professions with chargen_allow_npc false), so
// each must match the uncached computation whichever is asked first.
// Meaningful with mods that have such professions, e.g.
//   --mods=package_bionic_professions,xedra_evolved_innawoods
TEST_CASE( "scenario_permitted_lists_match_uncached", "[scenario][profession]" )
{
    int lists_that_differ = 0;
    // Some mod scenarios only allow professions NPCs can't take; computing their NPC
    // list reports "blacklist every profession" (NPCs never use those scenarios).
    capture_debugmsg_during( [&]() {
    for( const scenario &scen : scenario::get_all() ) {
        CAPTURE( scen.ident().str() );
        // NPC first, then player: the order that used to leave the NPC list in the
        // shared cache.
        for( const bool is_npc : {
                 true, false
             } ) {
            CAPTURE( is_npc );
            CHECK( scen.permitted_professions( is_npc ) == scen.compute_permitted_professions( is_npc ) );
            CHECK( scen.permitted_hobbies( is_npc ) == scen.compute_permitted_hobbies( is_npc ) );
        }
        // And again, now that both caches are filled.
        for( const bool is_npc : {
                 false, true
             } ) {
            CAPTURE( is_npc );
            CHECK( scen.permitted_professions( is_npc ) == scen.compute_permitted_professions( is_npc ) );
            CHECK( scen.permitted_hobbies( is_npc ) == scen.compute_permitted_hobbies( is_npc ) );
        }
        if( scen.compute_permitted_professions( true ) != scen.compute_permitted_professions( false ) ) {
            ++lists_that_differ;
        }
    }
    } );
    // How many scenarios have different player and NPC lists with the loaded mods.
    WARN( "scenarios whose NPC profession list differs from the player's: " << lists_that_differ );
}
