// Equivalence tests for the per-turn item processing fast paths
// (src/item_processing_fastpath.h). Each test builds the same scene twice,
// runs it once with the original code (item_processing_fastpath::enabled =
// false) and once with the fast paths, and compares the results exactly:
// every item's full serialized state (temperature, specific energy, rot,
// last temperature check, flags, charges, active state, contents) with floats
// written at full precision, and the next roll of the RNG.

#include <limits>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_scope_helpers.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "item.h"
#include "item_location.h"
#include "item_processing_fastpath.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "string_formatter.h"
#include "type_id.h"
#include "units.h"
#include "veh_type.h"
#include "veh_appliance.h"
#include "vehicle.h"
#include "vpart_position.h"
#include "vpart_range.h"
#include "weather.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const furn_str_id furn_f_fireplace( "f_fireplace" );
static const itype_id itype_apple( "apple" );
static const itype_id itype_bag_plastic( "bag_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_cig( "cig" );
static const itype_id itype_gum( "gum" );
static const itype_id itype_meat( "meat" );
static const itype_id itype_milk( "milk" );
static const itype_id itype_water_clean( "water_clean" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_bread( "bread" );
static const itype_id itype_jar_glass_sealed( "jar_glass_sealed" );
static const itype_id itype_meat_cooked( "meat_cooked" );
static const itype_id itype_test_storage_battery( "test_storage_battery" );
static const mtype_id mon_zombie( "mon_zombie" );
static const vpart_id vpart_ap_apartment_freezer( "ap_apartment_freezer" );
static const vpart_id vpart_ap_apartment_fridge( "ap_apartment_fridge" );
static const vpart_id vpart_ap_test_storage_battery( "ap_test_storage_battery" );
static const ter_str_id ter_t_lava( "t_lava" );
static const ter_str_id ter_t_wall( "t_wall" );
static const vproto_id vehicle_prototype_cube_van( "cube_van" );

namespace
{

// Sets the master switch and the per-change switches; restores them after.
struct fastpath_switch {
    bool saved = item_processing_fastpath::enabled;
    bool saved_memo = item_processing_fastpath::heat_ter_memo;
    bool saved_lazy = item_processing_fastpath::lazy_watertight;
    explicit fastpath_switch( bool on, bool memo = true, bool lazy = true ) {
        item_processing_fastpath::enabled = on;
        item_processing_fastpath::heat_ter_memo = memo;
        item_processing_fastpath::lazy_watertight = lazy;
    }
    ~fastpath_switch() {
        item_processing_fastpath::enabled = saved;
        item_processing_fastpath::heat_ter_memo = saved_memo;
        item_processing_fastpath::lazy_watertight = saved_lazy;
    }
};

std::string exact_thermal( const item &it )
{
    return string_format( " [%s T=%a E=%a]", it.typeId().str(), units::to_kelvin( it.temperature ),
                          units::to_joule_per_gram( it.specific_energy ) );
}

// Full serialized state minus the global uid counter, plus the exact bits of
// temperature and specific energy (serialization rounds them) of the item and
// everything nested in it.
std::string serialize_exact( item &it )
{
    std::ostringstream os;
    os.precision( std::numeric_limits<float>::max_digits10 );
    JsonOut jsout( os );
    it.serialize( jsout );
    std::string out = std::regex_replace( os.str(), std::regex( "\"uid\":[0-9]+," ), "" );
    out += exact_thermal( it );
    for( const item *nested : it.all_items_ptr() ) {
        out += exact_thermal( *nested );
    }
    return out;
}

// Fires (intensity 1-3), lava, and a wall line that blocks some of the heat.
// Several sit on submap edges (multiples of SEEX) and near the map edge.
void build_heat_scene()
{
    map &here = get_map();
    const struct {
        int x;
        int y;
        int intensity;
    } fires[] = {
        { 50, 52, 3 }, { 59, 60, 2 }, { 60, 59, 1 }, { 71, 72, 3 }, { 72, 71, 2 },
        { 2, 3, 3 }, { 129, 128, 2 }, { 35, 47, 1 }, { 36, 48, 3 }
    };
    for( const auto &f : fires ) {
        const tripoint_bub_ms p( f.x, f.y, 0 );
        here.furn_set( p, furn_f_fireplace );
        here.add_field( p, field_fd_fire, f.intensity );
    }
    for( const tripoint_bub_ms &p : {
             tripoint_bub_ms( 84, 84, 0 ), tripoint_bub_ms( 95, 84, 0 ), tripoint_bub_ms( 96, 84, 0 ), tripoint_bub_ms( 84, 95, 0 )
         } ) {
        here.ter_set( p, ter_t_lava );
    }
    for( int y = 44; y < 58; ++y ) {
        here.ter_set( tripoint_bub_ms( 55, y, 0 ), ter_t_wall );
    }
    here.build_map_cache( 0, true );
}

void setup_scene_base()
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
}

} // namespace

TEST_CASE( "heat_radiation_fast_path_matches_reference", "[temperature][item_processing]" )
{
    setup_scene_base();
    build_heat_scene();
    for( const bool memo : { true, false } ) {
    CAPTURE( memo );
    fastpath_switch on( true, memo );

    int heated_tiles = 0;
    int compared = 0;
    for( int z : { -1, 0, 1 } ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                if( z != 0 && ( x % 3 != 0 || y % 3 != 0 ) ) {
                    continue;
                }
                const tripoint_bub_ms p( x, y, z );
                rng_set_engine_seed( 77 );
                const float ref = units::to_kelvin_delta( get_heat_radiation_reference( p ) );
                const int ref_roll = rng( 0, 1000000 );
                rng_set_engine_seed( 77 );
                const float fast = units::to_kelvin_delta( get_heat_radiation( p ) );
                const int fast_roll = rng( 0, 1000000 );
                if( ref != fast || ref_roll != fast_roll ) {
                    CAPTURE( p, ref, fast, ref_roll, fast_roll );
                    FAIL_CHECK( "heat radiation differs" );
                }
                heated_tiles += ref != 0.0f;
                ++compared;
            }
        }
    }
    // The scene really exercises fires, lava, blocked sight and the player's tile.
    CHECK( compared > MAPSIZE_X * MAPSIZE_Y );
    CHECK( heated_tiles > 500 );
    CHECK( units::to_kelvin_delta( get_heat_radiation( get_avatar().pos_bub() ) ) > 0.0f );
    CHECK( units::to_kelvin_delta( get_heat_radiation( tripoint_bub_ms( 54, 50, 0 ) ) ) !=
           units::to_kelvin_delta( get_heat_radiation( tripoint_bub_ms( 56, 50, 0 ) ) ) );
    }
}

namespace
{

struct processing_result {
    std::vector<std::string> items;
    int next_roll = 0;
    float near_fire_item_kelvin = 0;
    float ambient_kelvin = 0;
};

// Perishables near and far from heat, a NaN-specific-heat item (gum, cig),
// a corpse, food in a bag, food carried, and food in a van whose engine
// heater is on or off. Processed for 3 hours of turns.
processing_result run_processing_scene( bool fast, bool engine_on )
{
    fastpath_switch sw( fast );
    // get_temperature() ignores heat sources while a new game is being set up.
    restore_on_out_of_scope<bool> restore_new_game( g->new_game );
    g->new_game = false;
    setup_scene_base();
    build_heat_scene();
    map &here = get_map();
    avatar &u = get_avatar();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    rng_set_engine_seed( 4242 );

    const itype_id loose[] = { itype_apple, itype_gum, itype_cig, itype_can_beans, itype_meat };
    std::vector<tripoint_bub_ms> spots;
    for( int i = 0; i < 60; ++i ) {
        spots.emplace_back( 30 + ( i * 7 ) % 50, 40 + ( i * 11 ) % 40, 0 );
    }
    spots.emplace_back( 51, 52, 0 );
    spots.emplace_back( 59, 61, 0 );
    spots.emplace_back( 60, 60, 0 );
    spots.emplace_back( 54, 50, 0 );
    spots.emplace_back( 85, 84, 0 );
    for( size_t i = 0; i < spots.size(); ++i ) {
        here.add_item( spots[i], item( loose[i % 5], calendar::turn ) );
        here.add_item( spots[i], item( loose[( i + 2 ) % 5], calendar::turn - 3_hours ) );
        if( i % 7 == 0 ) {
            here.add_item( spots[i], item::make_corpse( mon_zombie, calendar::turn - 1_hours ) );
        }
        if( i % 5 == 0 ) {
            item bag( itype_bag_plastic, calendar::turn );
            bag.put_in( item( itype_apple, calendar::turn ), pocket_type::CONTAINER );
            bag.put_in( item( itype_gum, calendar::turn ), pocket_type::CONTAINER );
            here.add_item( spots[i], bag );
        }
    }
    // Liquids in watertight containers: clean water decays in air (it has a
    // transform), milk doesn't; the lazy watertight check must agree on both.
    for( size_t i = 0; i < spots.size(); i += 3 ) {
        item bottle( itype_bottle_plastic, calendar::turn );
        bottle.fill_with( item( i % 2 ? itype_water_clean : itype_milk, calendar::turn ) );
        here.add_item( spots[i], bottle );
    }
    u.i_add( item( itype_apple, calendar::turn ) );
    u.i_add( item( itype_gum, calendar::turn ) );

    vehicle *van = here.add_vehicle( vehicle_prototype_cube_van, tripoint_bub_ms( 75, 50, 0 ),
                                     0_degrees, -1, veh_spawn_status::PRISTINE );
    REQUIRE( van != nullptr );
    van->engine_on = engine_on;
    for( const vpart_reference &vp : van->get_any_parts( VPFLAG_CARGO ) ) {
        van->add_item( here, vp.part(), item( itype_meat, calendar::turn ) );
        van->add_item( here, vp.part(), item( itype_gum, calendar::turn ) );
        item bottle( itype_bottle_plastic, calendar::turn );
        bottle.fill_with( item( itype_water_clean, calendar::turn ) );
        van->add_item( here, vp.part(), bottle );
    }

    for( int t = 0; t < to_turns<int>( 3_hours ); ++t ) {
        calendar::turn += 1_turns;
        get_weather().temperature_cache.clear();
        here.process_items();
        u.process_items( &here );
    }

    processing_result res;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            for( item &it : here.i_at( tripoint_bub_ms( x, y, 0 ) ) ) {
                res.items.push_back( string_format( "(%d,%d) %s", x, y, serialize_exact( it ) ) );
            }
        }
    }
    for( const vpart_reference &vp : van->get_any_parts( VPFLAG_CARGO ) ) {
        for( item &it : van->get_items( vp.part() ) ) {
            res.items.push_back( "van " + serialize_exact( it ) );
        }
    }
    for( item_location &it : u.top_items_loc() ) {
        res.items.push_back( "carried " + serialize_exact( *it ) );
    }
    res.near_fire_item_kelvin = units::to_kelvin( here.i_at( tripoint_bub_ms( 51, 52, 0 ) ).begin()->temperature );
    res.ambient_kelvin = units::to_kelvin( get_weather().get_temperature( tripoint_bub_ms( 20, 100, 0 ) ) );
    res.next_roll = rng( 0, 1000000000 );
    return res;
}

void compare_results( const processing_result &ref, const processing_result &fast )
{
    REQUIRE( ref.items.size() == fast.items.size() );
    for( size_t i = 0; i < ref.items.size(); ++i ) {
        if( ref.items[i] != fast.items[i] ) {
            CAPTURE( i, ref.items[i], fast.items[i] );
            FAIL_CHECK( "item state differs" );
        }
    }
    CHECK( ref.next_roll == fast.next_roll );
}

} // namespace

TEST_CASE( "item_processing_fast_paths_match_reference", "[item][temperature][item_processing]" )
{
    // Warm-up: some code paths draw from the RNG once per process the first time
    // they run (lazy statics such as null_item_reference()).  Whichever variant ran
    // first would take that draw, so run the scene once and discard the result.
    run_processing_scene( false, true );
    for( bool engine_on : { false, true } ) {
        CAPTURE( engine_on );
        const processing_result ref = run_processing_scene( false, engine_on );
        const processing_result fast = run_processing_scene( true, engine_on );
        CHECK( ref.items.size() > 150 );
        compare_results( ref, fast );
        // The scene is sensitive to what it tests: food next to a fire warmed up.
        CHECK( ref.near_fire_item_kelvin > ref.ambient_kelvin + 5 );
    }
}

namespace
{

// A small stockpile: food loose and in jars, water and milk in bottles, a
// fridge and a freezer (powered) holding food, and a cooking fire beside it.
// Processed for 8 hours of turns with the given switches.
processing_result run_stockpile_scene( bool fast, bool memo, bool lazy )
{
    fastpath_switch sw( fast, memo, lazy );
    restore_on_out_of_scope<bool> restore_new_game( g->new_game );
    g->new_game = false;
    setup_scene_base();
    map &here = get_map();
    avatar &u = get_avatar();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    rng_set_engine_seed( 9001 );

    const tripoint_bub_ms corner( 62, 50, 0 );
    const itype_id food[] = { itype_apple, itype_meat, itype_bread, itype_can_beans, itype_meat_cooked };
    for( int i = 0; i < 2000; ++i ) {
        const tripoint_bub_ms p = corner + tripoint( i % 7, ( i / 7 ) % 6, 0 );
        if( i % 10 == 7 ) {
            item jar( itype_jar_glass_sealed, calendar::turn );
            jar.put_in( item( itype_meat_cooked, calendar::turn ), pocket_type::CONTAINER );
            here.add_item( p, jar );
        } else if( i % 10 == 8 ) {
            item bottle( itype_bottle_plastic, calendar::turn );
            bottle.fill_with( item( i % 20 < 10 ? itype_water_clean : itype_milk, calendar::turn ) );
            here.add_item( p, bottle );
        } else {
            here.add_item( p, item( food[i % 5], calendar::turn - time_duration::from_hours( i % 4 ) ) );
        }
    }
    const tripoint_bub_ms hearth = corner + tripoint( -2, 2, 0 );
    here.furn_set( hearth, furn_f_fireplace );
    here.add_field( hearth, field_fd_fire, 2 );
    here.add_item( hearth + tripoint::south, item( itype_meat, calendar::turn ) );

    const std::optional<item> battery = item( itype_test_storage_battery );
    REQUIRE( place_appliance( here, corner + tripoint( 0, 8, 0 ), vpart_ap_test_storage_battery, u,
                              battery ) );
    const tripoint_bub_ms boxes[] = { corner + tripoint( 1, 8, 0 ), corner + tripoint( 2, 8, 0 ) };
    REQUIRE( place_appliance( here, boxes[0], vpart_ap_apartment_fridge, u ) );
    REQUIRE( place_appliance( here, boxes[1], vpart_ap_apartment_freezer, u ) );
    for( int b = 0; b < 2; ++b ) {
        const optional_vpart_position vp = here.veh_at( boxes[b] );
        REQUIRE( vp );
        const std::optional<vpart_reference> cargo = vp.cargo();
        REQUIRE( cargo );
        cargo->part().enabled = true;
        for( int i = 0; i < 30; ++i ) {
            vp->vehicle().add_item( here, cargo->part(), item( food[i % 5], calendar::turn ) );
        }
        item bottle( itype_bottle_plastic, calendar::turn );
        bottle.fill_with( item( itype_water_clean, calendar::turn ) );
        vp->vehicle().add_item( here, cargo->part(), bottle );
    }
    here.build_map_cache( 0, true );

    for( int t = 0; t < to_turns<int>( 8_hours ); ++t ) {
        calendar::turn += 1_turns;
        get_weather().temperature_cache.clear();
        here.process_items();
        u.process_items( &here );
    }

    processing_result res;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            for( item &it : here.i_at( tripoint_bub_ms( x, y, 0 ) ) ) {
                res.items.push_back( string_format( "(%d,%d) %s", x, y, serialize_exact( it ) ) );
            }
        }
    }
    for( const tripoint_bub_ms &p : boxes ) {
        const optional_vpart_position vp = here.veh_at( p );
        REQUIRE( vp );
        for( item &it : vp->vehicle().get_items( vp.cargo()->part() ) ) {
            res.items.push_back( "box " + serialize_exact( it ) );
        }
    }
    res.next_roll = rng( 0, 1000000000 );
    return res;
}

} // namespace

// Same seed, 8 hours of stockpile processing: the original code against all
// fast paths, and against each per-change switch turned off on its own.
TEST_CASE( "stockpile_processing_fast_paths_match_reference",
           "[item][temperature][item_processing]" )
{
    run_stockpile_scene( false, false, false ); // warm-up, see above
    const processing_result ref = run_stockpile_scene( false, false, false );
    CHECK( ref.items.size() > 2000 );
    struct variant {
        const char *name;
        bool memo;
        bool lazy;
    };
    for( const variant &v : {
             variant{ "all fast paths", true, true },
             variant{ "no terrain memo", false, true },
             variant{ "no lazy watertight", true, false }
         } ) {
        CAPTURE( v.name );
        compare_results( ref, run_stockpile_scene( true, v.memo, v.lazy ) );
    }
    // The scene covers what it tests: something froze, something rotted.
    int frozen = 0;
    int rotting = 0;
    for( const std::string &s : ref.items ) {
        frozen += s.find( "\"FROZEN\"" ) != std::string::npos;
        rotting += s.find( "\"rot\":" ) != std::string::npos;
    }
    CHECK( frozen > 0 );
    CHECK( rotting > 100 );
}
