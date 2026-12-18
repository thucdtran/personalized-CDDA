#include <string>

#include "avatar.h"
#include "cata_catch.h"
#include "character.h"
#include "dialogue.h"
#include "effect_on_condition.h"
#include "magic.h"
#include "mutation.h"
#include "player_helpers.h"
#include "talker.h"
#include "type_id.h"

// Checks for the personal Unlocked Magic mod (data/mods/Unlocked_Magic). They
// only do anything when it is loaded together with Magiclysm, e.g.
//   cata_test --mods=magiclysm,unlocked_magic [unlocked_magic]

TEST_CASE( "unlocked_magic_schools_and_attunements_coexist", "[unlocked_magic]" )
{
    const trait_id magus( "MAGUS" );
    const trait_id animist( "ANIMIST" );
    const effect_on_condition_id toggle_animist( "EOC_UNLOCKED_MAGIC_MAGICLYSM_TOGGLE_ANIMIST" );
    if( !magus.is_valid() || !toggle_animist.is_valid() ) {
        WARN( "skipped: needs --mods=magiclysm,unlocked_magic" );
        return;
    }
    // no school or attunement locks out another school or attunement
    for( const char *id : {
             "MAGUS", "ANIMIST", "KELVINIST", "STORMSHAPER", "TECHNOMANCER", "EARTHSHAPER",
             "BIOMANCER", "DRUID", "ARTIFICER", "ALCHEMIST", "BIOTEK"
         } ) {
        for( const trait_id &c : trait_id( id )->cancels ) {
            CAPTURE( id, c.str() );
            CHECK( c == trait_id( "MAGIC_EMPTY" ) );
        }
    }

    clear_avatar();
    avatar &u = get_avatar();
    u.set_mutation( magus );
    // an Animist spell is learnable as a Magus
    CHECK( u.magic->can_learn_spell( u, spell_id( "smite" ) ) );

    // the codex's toggle adds the trait, keeps the other school, and removes it again
    dialogue d( get_talker_for( u ), nullptr );
    toggle_animist->activate( d );
    CHECK( u.has_trait( animist ) );
    CHECK( u.has_trait( magus ) );
    toggle_animist->activate( d );
    CHECK_FALSE( u.has_trait( animist ) );
    CHECK( u.has_trait( magus ) );

    // grant everything gives every attunement at once
    const effect_on_condition_id grant_all( "EOC_UNLOCKED_MAGIC_MAGICLYSM_GRANT_ALL" );
    grant_all->activate( d );
    for( const char *id : {
             "ARTIFICER", "ALCHEMIST", "BIOTEK", "MAGUS", "ANIMIST", "DRUID", "BIOMANCER"
         } ) {
        CAPTURE( id );
        CHECK( u.has_trait( trait_id( id ) ) );
    }
}

TEST_CASE( "unlocked_magic_dreamer_and_eater", "[unlocked_magic]" )
{
    const trait_id dreamer( "DREAMER" );
    const trait_id eater( "EATER" );
    const effect_on_condition_id grant_all( "EOC_UNLOCKED_MAGIC_XEDRA_GRANT_ALL" );
    if( !dreamer.is_valid() || !grant_all.is_valid() ) {
        WARN( "skipped: needs --mods=xedra_evolved,unlocked_magic" );
        return;
    }
    CHECK( dreamer->cancels.empty() );
    CHECK( eater->cancels.empty() );
    clear_avatar();
    avatar &u = get_avatar();
    dialogue d( get_talker_for( u ), nullptr );
    grant_all->activate( d );
    CHECK( u.has_trait( dreamer ) );
    CHECK( u.has_trait( eater ) );
    CHECK( u.has_trait( trait_id( "DREAMSMITH" ) ) );
    CHECK( u.has_trait( trait_id( "INVENTOR" ) ) );
}
