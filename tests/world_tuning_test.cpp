// Personal fork world tuning options (TUNE_*): at their defaults they leave the data's
// external option values alone; changed, they scale or override them, and set back,
// restore them.
#include <string>

#include "cata_catch.h"
#include "character.h"
#include "fungal_effects.h"
#include "options.h"
#include "options_helpers.h"

namespace
{
// Sets a tuning option, applies the tuning, and on leaving puts both back.
class tuning
{
    public:
        tuning( const std::string &name, const std::string &value ) : opt( name, value ) {
            options_manager::update_options_cache();
        }
    private:
        // Members are destroyed in reverse order: opt puts the option back first, then
        // reapply applies the tuning again.
        struct reapply {
            reapply() = default;
            reapply( const reapply & ) = delete;
            reapply &operator=( const reapply & ) = delete;
            ~reapply() {
                options_manager::update_options_cache();
            }
        };
        reapply again;
        override_option opt;
};
} // namespace

TEST_CASE( "world_tuning_defaults_leave_the_data_values", "[options][world_tuning]" )
{
    options_manager::update_options_cache();
    CHECK( get_option<float>( "PROFICIENCY_TRAINING_SPEED" ) == 1.0f );
    CHECK( get_option<float>( "SKILL_TRAINING_SPEED" ) == 1.0f );
    CHECK( get_option<float>( "WEARY_BMR_MULT" ) == Approx( 0.54f ) );
    CHECK_FALSE( get_option<bool>( "NO_FAULTS" ) );
    CHECK_FALSE( get_option<bool>( "NO_VITAMINS" ) );
}

TEST_CASE( "world_tuning_scales_and_restores", "[options][world_tuning]" )
{
    const float base = get_option<float>( "PROFICIENCY_TRAINING_SPEED" );
    {
        tuning t( "TUNE_PROFICIENCY_SPEED", "2.0" );
        CHECK( get_option<float>( "PROFICIENCY_TRAINING_SPEED" ) == Approx( base * 2.0f ) );
    }
    CHECK( get_option<float>( "PROFICIENCY_TRAINING_SPEED" ) == Approx( base ) );

    const float weary = get_option<float>( "WEARY_BMR_MULT" );
    {
        // twice the buildup: half the exertion before weariness grows
        tuning t( "TUNE_WEARINESS_BUILDUP", "2.0" );
        CHECK( get_option<float>( "WEARY_BMR_MULT" ) == Approx( weary / 2.0f ) );
    }
    CHECK( get_option<float>( "WEARY_BMR_MULT" ) == Approx( weary ) );
}

TEST_CASE( "world_tuning_toggles_and_stat_cap", "[options][world_tuning]" )
{
    {
        tuning t( "TUNE_VEHICLE_FAULTS", "off" );
        CHECK( get_option<bool>( "NO_FAULTS" ) );
    }
    CHECK_FALSE( get_option<bool>( "NO_FAULTS" ) );
    {
        tuning t( "TUNE_RAD_MUTATION", "on" );
        CHECK( get_option<bool>( "RAD_MUTATION" ) );
    }
    const int cap = character_max_str;
    {
        tuning t( "TUNE_STAT_CAP", "35" );
        CHECK( get_option<int>( "PLAYER_MAX_STR_VALUE" ) == 35 );
        CHECK( character_max_str == 35 );
        CHECK( character_max_int == 35 );
    }
    CHECK( character_max_str == cap );
}

TEST_CASE( "world_tuning_leaves_untuned_changes_alone", "[options][world_tuning]" )
{
    // a value changed some other way stays when the tuning is at its default
    override_option faults( "NO_FAULTS", "true" );
    options_manager::update_options_cache();
    CHECK( get_option<bool>( "NO_FAULTS" ) );
}

TEST_CASE( "fungal_spread_rate", "[options][world_tuning][fungal_containment]" )
{
    override_option spread( "FUNGAL_TERRAIN_SPREAD", "true" );
    override_option spawn( "FUNGAL_SPAWNING", "true" );
    const auto count = []( bool( *roll )() ) {
        int n = 0;
        for( int i = 0; i < 10000; ++i ) {
            n += roll() ? 1 : 0;
        }
        return n;
    };
    SECTION( "100% always spreads" ) {
        override_option rate( "TUNE_FUNGAL_SPREAD_RATE", "100" );
        CHECK( count( fungal_effects::terrain_spread_roll ) == 10000 );
        CHECK( count( fungal_effects::spawning_roll ) == 10000 );
    }
    SECTION( "0% never spreads" ) {
        override_option rate( "TUNE_FUNGAL_SPREAD_RATE", "0" );
        CHECK( count( fungal_effects::terrain_spread_roll ) == 0 );
        CHECK( count( fungal_effects::spawning_roll ) == 0 );
    }
    SECTION( "25% spreads about a quarter of the time" ) {
        override_option rate( "TUNE_FUNGAL_SPREAD_RATE", "25" );
        const int n = count( fungal_effects::terrain_spread_roll );
        CHECK( n > 2200 );
        CHECK( n < 2800 );
    }
    SECTION( "the spread switch turns it on over the data" ) {
        {
            // the data turning spread off, as the Contained Fungus mod does
            override_option off( "FUNGAL_TERRAIN_SPREAD", "false" );
            options_manager::note_external_base( "FUNGAL_TERRAIN_SPREAD" );
            {
                tuning t( "TUNE_FUNGAL_SPREAD", "on" );
                CHECK( fungal_effects::terrain_spread_enabled() );
            }
            CHECK_FALSE( fungal_effects::terrain_spread_enabled() );
        }
        options_manager::note_external_base( "FUNGAL_TERRAIN_SPREAD" );
    }
}
