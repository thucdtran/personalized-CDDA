#include <cstdint>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "field_type.h"
#include "generic_factory.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "type_id.h"
#include "weather.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );
static const field_type_str_id field_fd_hot_air3( "fd_hot_air3" );

static const itype_id itype_2x4( "2x4" );

static const ter_str_id ter_t_concrete_roof( "t_concrete_roof" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const ter_str_id ter_t_water_sh( "t_water_sh" );

// The field-processing fast paths (map::add_field, map::spread_gas,
// field_entry::do_decay; see set_field_fast_paths_enabled) must not change any
// outcome. Each scene is built twice from scratch, run once on the reference
// (original) code and once on the fast path with the same seed, and compared
// field by field on every z-level, along with scent and the next random roll
// (same rolls consumed in the same order).

namespace
{

using field_state = std::tuple<int, int, int, int, int, int>; // x, y, z, type, intensity, age

struct scene_result {
    std::vector<field_state> fields;
    std::vector<int> scent;
    int next_roll = 0;
};

enum class scene_kind : int {
    outdoor_calm,
    outdoor_windy,
    indoor,
    hot_air_only_windy,
    hot_air_only_indoor,
};

void reset_world()
{
    clear_avatar();
    clear_map_without_vision( -2, 0 );
    map &here = get_map();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        clear_fields( z );
    }
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    get_scent().reset();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    here.build_map_cache( 0, true );
}

scene_result run_scene( scene_kind kind, bool fast, int turns )
{
    reset_world();
    map &here = get_map();
    weather_manager &weather = get_weather();
    const bool windy = kind == scene_kind::outdoor_windy || kind == scene_kind::hot_air_only_windy;
    weather.windspeed = windy ? 40 : 0;
    weather.winddirection = windy ? 100 : 0;

    const tripoint_bub_ms c = get_avatar().pos_bub();
    const tripoint_bub_ms block = c + tripoint( 4, -6, 0 );
    const int side = 12;
    for( int dx = -3; dx < side + 3; ++dx ) {
        for( int dy = -3; dy < side + 3; ++dy ) {
            const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
            const bool core = dx >= 0 && dy >= 0 && dx < side && dy < side;
            if( kind == scene_kind::indoor || kind == scene_kind::hot_air_only_indoor ) {
                here.ter_set( p, ter_t_floor );
                // leave a hole in the roof so some gas rises
                if( !( dx == 5 && dy == 5 ) ) {
                    here.ter_set( p + tripoint::above, ter_t_concrete_roof );
                }
            }
            here.add_field( p, field_fd_smoke, 3 );
            if( kind == scene_kind::hot_air_only_windy || kind == scene_kind::hot_air_only_indoor ) {
                here.add_field( p, field_fd_hot_air3, 1 + ( dx + dy ) % 3 );
            } else if( core ) {
                here.add_item( p, item( itype_2x4 ) );
                here.add_item( p, item( itype_2x4 ) );
                here.add_field( p, field_fd_fire, 1 + ( dx * 7 + dy ) % 3 );
            }
        }
    }
    here.build_map_cache( 0, true );

    set_field_fast_paths_enabled( fast );
    rng_set_engine_seed( 9001 );
    for( int t = 0; t < turns; ++t ) {
        here.process_fields();
        calendar::turn += 1_turns;
    }
    scene_result r;
    r.next_roll = rng( 0, 1000000000 );
    set_field_fast_paths_enabled( true );

    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                r.fields.emplace_back( p.x(), p.y(), z, fe.first.to_i(), fe.second.get_field_intensity(),
                                       to_turns<int>( fe.second.get_field_age() ) );
            }
        }
    }
    for( const tripoint_bub_ms &p : here.points_in_radius( block + tripoint( side / 2, side / 2, 0 ),
            side ) ) {
        r.scent.push_back( get_scent().get( p ) );
    }
    return r;
}

} // namespace

TEST_CASE( "field_gas_spread_fast_path_is_equivalent", "[field][fire]" )
{
    const std::vector<std::pair<scene_kind, std::string>> scenes = {
        { scene_kind::outdoor_calm, "outdoor calm" },
        { scene_kind::outdoor_windy, "outdoor windy" },
        { scene_kind::indoor, "indoor" },
        { scene_kind::hot_air_only_windy, "hot air only, windy" },
        { scene_kind::hot_air_only_indoor, "hot air only, indoor" },
    };
    for( const auto &scene : scenes ) {
        CAPTURE( scene.second );
        // outdoor hot air without a fire feeding it is gone within ~20 turns
        const int turns = scene.first == scene_kind::hot_air_only_windy ? 12 : 40;
        const scene_result ref = run_scene( scene.first, false, turns );
        const scene_result ref2 = run_scene( scene.first, false, turns );
        const scene_result fast = run_scene( scene.first, true, turns );
        // the comparison means something only if a scene replays exactly
        REQUIRE( ref.fields == ref2.fields );
        REQUIRE( ref.next_roll == ref2.next_roll );
        // the scene does produce spreading gas
        CHECK( ref.fields.size() > 200 );
        CHECK( ref.fields.size() == fast.fields.size() );
        CHECK( ref.fields == fast.fields );
        CHECK( ref.scent == fast.scent );
        CHECK( ref.next_roll == fast.next_roll );
    }
}

// map::add_field's fast path reorders side-effect-free checks (phase before
// terrain flags) and tests for electricity by string id. Every field type on
// floor, open air and water, at several intensities, must give the same
// result and the same tile contents as the original path.
TEST_CASE( "field_add_field_fast_path_is_equivalent", "[field]" )
{
    const std::vector<ter_str_id> terrains = { ter_t_floor, ter_t_open_air, ter_t_water_sh };
    const auto run = [&]( bool fast ) {
        reset_world();
        map &here = get_map();
        const tripoint_bub_ms origin = get_avatar().pos_bub() + tripoint( -40, -40, 0 );
        int i = 0;
        const size_t num_types = get_all_field_types().get_all().size();
        for( const ter_str_id &ter : terrains ) {
            for( size_t k = 0; k < num_types; ++k ) {
                const tripoint_bub_ms p = origin + tripoint( i % 80, i / 80, 0 );
                here.ter_set( p, ter );
                ++i;
            }
        }
        here.build_map_cache( 0, true );
        set_field_fast_paths_enabled( fast );
        rng_set_engine_seed( 77 );
        std::vector<int> results;
        i = 0;
        for( size_t t = 0; t < terrains.size(); ++t ) {
            for( const field_type &ft : get_all_field_types().get_all() ) {
                const tripoint_bub_ms p = origin + tripoint( i % 80, i / 80, 0 );
                for( const int intensity : {
                         0, 1, 2, 5
                     } ) {
                    results.push_back( here.add_field( p, ft.id.id(), intensity ) );
                }
                for( const auto &fe : here.field_at( p ) ) {
                    results.push_back( fe.first.to_i() );
                    results.push_back( fe.second.get_field_intensity() );
                }
                ++i;
            }
        }
        results.push_back( rng( 0, 1000000000 ) );
        set_field_fast_paths_enabled( true );
        return results;
    };
    const std::vector<int> ref = run( false );
    const std::vector<int> fast = run( true );
    CHECK( ref.size() > 100 );
    CHECK( ref == fast );
}
