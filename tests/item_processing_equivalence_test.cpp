// Equivalence tests for the per-turn item processing fast paths
// (src/item_processing_fastpath.h). Each test builds the same scene twice,
// runs it once with the original code (item_processing_fastpath::enabled =
// false) and once with the fast paths, and compares the results exactly:
// every item's full serialized state (temperature, specific energy, rot,
// last temperature check, flags, charges, active state, contents) with floats
// written at full precision, and the next roll of the RNG.

#include <limits>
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
static const mtype_id mon_zombie( "mon_zombie" );
static const ter_str_id ter_t_lava( "t_lava" );
static const ter_str_id ter_t_wall( "t_wall" );
static const vproto_id vehicle_prototype_cube_van( "cube_van" );

namespace
{

struct fastpath_switch {
    bool saved = item_processing_fastpath::enabled;
    explicit fastpath_switch( bool on ) {
        item_processing_fastpath::enabled = on;
    }
    ~fastpath_switch() {
        item_processing_fastpath::enabled = saved;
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
    map &here = get_map();
    fastpath_switch on( true );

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
    u.i_add( item( itype_apple, calendar::turn ) );
    u.i_add( item( itype_gum, calendar::turn ) );

    vehicle *van = here.add_vehicle( vehicle_prototype_cube_van, tripoint_bub_ms( 75, 50, 0 ),
                                     0_degrees, -1, veh_spawn_status::PRISTINE );
    REQUIRE( van != nullptr );
    van->engine_on = engine_on;
    for( const vpart_reference &vp : van->get_any_parts( VPFLAG_CARGO ) ) {
        van->add_item( here, vp.part(), item( itype_meat, calendar::turn ) );
        van->add_item( here, vp.part(), item( itype_gum, calendar::turn ) );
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
