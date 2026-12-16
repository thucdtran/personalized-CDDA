#include <cmath>

#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "flag.h"
#include "item.h"
#include "map.h"
#include "type_id.h"
#include "units.h"
#include "weather.h"

// Defined in item.cpp, cached from the FOOD_NO_MATERIAL_DEFAULT_HEAT option.
extern bool food_no_material_default_heat;

static const itype_id itype_gum( "gum" );
static const itype_id itype_meat_cooked( "meat_cooked" );

namespace
{
void set_map_temperature( units::temperature new_temperature )
{
    get_weather().temperature = new_temperature;
    get_weather().clear_temp_cache();
}

struct scoped_default_heat {
    bool old;
    explicit scoped_default_heat( bool enabled ) : old( food_no_material_default_heat ) {
        food_no_material_default_heat = enabled;
    }
    ~scoped_default_heat() {
        food_no_material_default_heat = old;
    }
};

// Spawn at 50 C, then sit in -20 C for `hours`, processed every 11 minutes.
void chill( item &it, int hours )
{
    map &here = get_map();
    set_map_temperature( units::from_celsius( 50 ) );
    it.process_temperature_rot( 1, tripoint_bub_ms::zero, here, nullptr );
    set_map_temperature( units::from_celsius( -20 ) );
    for( int i = 0; i < hours * 60 / 11; ++i ) {
        calendar::turn += 11_minutes;
        it.process_temperature_rot( 1, tripoint_bub_ms::zero, here, nullptr );
    }
}
} // namespace

TEST_CASE( "food_without_materials_keeps_old_heat_by_default", "[temperature]" )
{
    scoped_default_heat off( false );
    item gum( itype_gum );
    // No materials: the averaged heat values are 0/0.
    CHECK( std::isnan( gum.get_specific_heat_liquid() ) );
    CHECK( std::isnan( gum.get_specific_heat_solid() ) );
    CHECK( std::isnan( gum.get_latent_heat() ) );

    chill( gum, 4 );
    // Original behaviour: stuck at its freezing point, never frozen.
    CHECK( units::to_kelvin( gum.temperature ) == Approx( units::to_kelvin( gum.get_freeze_point() ) ) );
    CHECK_FALSE( gum.has_own_flag( flag_FROZEN ) );
}

TEST_CASE( "food_without_materials_uses_default_heat_when_enabled", "[temperature]" )
{
    scoped_default_heat on( true );
    item gum( itype_gum );
    CHECK( gum.get_specific_heat_liquid() == 4.186f );
    CHECK( gum.get_specific_heat_solid() == 2.108f );
    CHECK( gum.get_latent_heat() == 333.0f );

    chill( gum, 4 );
    CHECK_FALSE( std::isnan( units::to_kelvin( gum.temperature ) ) );
    CHECK_FALSE( std::isnan( units::to_joule_per_gram( gum.specific_energy ) ) );
    CHECK( units::to_kelvin( gum.temperature ) < units::to_kelvin( gum.get_freeze_point() ) );
    CHECK( gum.has_own_flag( flag_FROZEN ) );
}

TEST_CASE( "food_without_materials_recovers_when_option_turned_on", "[temperature]" )
{
    item gum( itype_gum );
    {
        scoped_default_heat off( false );
        chill( gum, 1 );
        REQUIRE( std::isnan( units::to_joule_per_gram( gum.specific_energy ) ) );
    }
    scoped_default_heat on( true );
    map &here = get_map();
    set_map_temperature( units::from_celsius( 30 ) );
    calendar::turn += 11_minutes;
    gum.process_temperature_rot( 1, tripoint_bub_ms::zero, here, nullptr );
    // NaN energy from the old values is reset to the environment, as for a never-processed item.
    CHECK( units::to_kelvin( gum.temperature ) == Approx( units::to_kelvin( units::from_celsius( 30 ) ) ) );
    CHECK_FALSE( std::isnan( units::to_joule_per_gram( gum.specific_energy ) ) );
}

TEST_CASE( "food_with_materials_unaffected_by_default_heat_option", "[temperature]" )
{
    // Each item is spawned right before its run, so both see the same history.
    const time_point start = calendar::turn;
    item off_meat;
    item on_meat;
    {
        scoped_default_heat off( false );
        calendar::turn = start;
        off_meat = item( itype_meat_cooked );
        chill( off_meat, 4 );
    }
    {
        scoped_default_heat on( true );
        calendar::turn = start;
        on_meat = item( itype_meat_cooked );
        chill( on_meat, 4 );
    }
    CHECK( on_meat.get_specific_heat_solid() == off_meat.get_specific_heat_solid() );
    CHECK( units::to_kelvin( on_meat.temperature ) == units::to_kelvin( off_meat.temperature ) );
    CHECK( units::to_joule_per_gram( on_meat.specific_energy ) ==
           units::to_joule_per_gram( off_meat.specific_energy ) );
}
