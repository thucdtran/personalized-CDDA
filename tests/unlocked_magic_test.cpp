#include <string>

#include "avatar.h"
#include "cata_catch.h"
#include "character.h"
#include "dialogue.h"
#include "effect_on_condition.h"
#include "global_vars.h"
#include "magic.h"
#include "mutation.h"
#include "player_helpers.h"
#include "talker.h"
#include "type_id.h"

// Checks for the personal Unlocked Magic mod (data/mods/Unlocked_Magic). They
// only do anything when it is loaded together with the magic mods, e.g.
//   cata_test --mods=magiclysm,xedra_evolved,unlocked_magic [unlocked_magic]

static bool unlocked_magic_loaded()
{
    // the mod's override drops ANIMIST from MAGUS's cancels
    const trait_id magus( "MAGUS" );
    if( !magus.is_valid() ) {
        return false;
    }
    for( const trait_id &c : magus->cancels ) {
        if( c == trait_id( "ANIMIST" ) ) {
            return false;
        }
    }
    return true;
}

TEST_CASE( "unlocked_magic_schools_and_attunements_coexist", "[unlocked_magic]" )
{
    if( !unlocked_magic_loaded() ) {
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
    u.set_mutation( trait_id( "MAGUS" ) );
    // an Animist spell is learnable as a Magus
    CHECK( u.magic->can_learn_spell( u, spell_id( "smite" ) ) );
}

static void ready_for_attunement( avatar &u )
{
    // stand in for 12 spells and 200 levels in each school
    u.set_value( "required_attunement_spell_count", 0.0 );
    u.set_value( "required_attunement_spell_levels", 0.0 );
    u.add_proficiency( proficiency_id( "prof_magic_evocation_master" ), true );
    u.set_mutation( trait_id( "STORMSHAPER" ) );
    u.set_mutation( trait_id( "TECHNOMANCER" ) );
    u.set_mutation( trait_id( "DRUID" ) );
}

TEST_CASE( "unlocked_magic_second_attunement_at_the_altar", "[unlocked_magic]" )
{
    if( !unlocked_magic_loaded() ) {
        WARN( "skipped: needs --mods=magiclysm,unlocked_magic" );
        return;
    }
    const effect_on_condition_id artificer( "EOC_GIVE_ATTUNEMENT_ARTIFICER" );
    const effect_on_condition_id stormcaller( "EOC_GIVE_ATTUNEMENT_STORMCALLER" );
    REQUIRE( artificer.is_valid() );
    REQUIRE( stormcaller.is_valid() );

    clear_avatar();
    avatar &u = get_avatar();
    ready_for_attunement( u );
    dialogue d( get_talker_for( u ), nullptr );
    artificer->activate( d );
    REQUIRE( u.has_trait( trait_id( "ARTIFICER" ) ) );
    // a second attunement (Druid + Stormshaper) is still offered, and the first one stays
    stormcaller->activate( d );
    CHECK( u.has_trait( trait_id( "STORMCALLER" ) ) );
    CHECK( u.has_trait( trait_id( "ARTIFICER" ) ) );

    // Magic Empty still bars attunement
    clear_avatar();
    ready_for_attunement( u );
    u.set_mutation( trait_id( "MAGIC_EMPTY" ) );
    artificer->activate( d );
    CHECK_FALSE( u.has_trait( trait_id( "ARTIFICER" ) ) );
}

TEST_CASE( "unlocked_magic_dreams_continue_after_first_class", "[unlocked_magic]" )
{
    const trait_id dreamer( "DREAMER" );
    const trait_id eater( "EATER" );
    if( !dreamer.is_valid() || !unlocked_magic_loaded() ) {
        WARN( "skipped: needs --mods=magiclysm,xedra_evolved,unlocked_magic" );
        return;
    }
    CHECK( dreamer->cancels.empty() );
    CHECK( eater->cancels.empty() );

    clear_avatar();
    avatar &u = get_avatar();
    global_variables &g = get_globals();
    dialogue d( get_talker_for( u ), nullptr );
    const effect_on_condition_id allow( "EOC_XE_ALLOW_MAGIC_SEQUENCE" );
    const effect_on_condition_id start( "EOC_XE_ALLOW_GIVING_CLASS" );
    const auto num = [&g]( const char *k ) {
        return g.get_global_value( k ).dbl();
    };

    // a Dreamer whose first dream sequence ended starts the next one, for Eater
    u.set_mutation( dreamer );
    g.set_global_value( "magic_potential", 1.0 );
    g.set_global_value( "allow_sequence", 0.0 );
    g.set_global_value( "eater_dreamer_sequence", -99999.0 );
    g.set_global_value( "inventor_dreamsmith_sequence", 0.0 );
    allow->activate( d );
    CHECK( num( "allow_sequence" ) == 1 );
    start->activate( d );
    CHECK( num( "eater_dreamer_sequence" ) == 1 );
    CHECK( num( "inventor_dreamsmith_sequence" ) == 0 );

    // with both, the Dreamsmith / Mad Genius sequence starts
    u.set_mutation( eater );
    g.set_global_value( "eater_dreamer_sequence", -99999.0 );
    g.set_global_value( "allow_sequence", 0.0 );
    allow->activate( d );
    start->activate( d );
    CHECK( num( "inventor_dreamsmith_sequence" ) == 1 );

    // with all four, no more sequences
    u.set_mutation( trait_id( "INVENTOR" ) );
    u.set_mutation( trait_id( "DREAMSMITH" ) );
    g.set_global_value( "inventor_dreamsmith_sequence", -99999.0 );
    g.set_global_value( "allow_sequence", 0.0 );
    allow->activate( d );
    CHECK( num( "allow_sequence" ) == 0 );
}
