// Personal fork: the parallel buffered-light pass (light_parallel.h) must leave
// exactly the lightmap the serial loop leaves, whatever the thread count.
// Scenes: a burning block with smoke spread by field processing, scattered
// coloured terrain lights and fires, a car with its headlights on (a coloured
// one), fire on two storeys of a roofed building; noon, dusk (tinted light)
// and midnight. Each step rebuilds every level from scratch with the serial
// loop, then with 1, 2, 3 and 4 workers, and compares lm, sm, the colour
// cache (bit for bit) and has_colored_lights on every level, plus the
// visibility cache of the avatar's level.

#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "game_constants.h"
#include "item.h"
#include "level_cache.h"
#include "light_parallel.h"
#include "lightmap.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "shadowcasting.h"
#include "type_id.h"
#include "vehicle.h"
#include "veh_type.h"
#include "vpart_range.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const itype_id itype_2x4( "2x4" );

static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const ter_str_id ter_t_test_blue_light( "t_test_blue_light" );
static const ter_str_id ter_t_test_red_light( "t_test_red_light" );
static const ter_str_id ter_t_wall( "t_wall" );

static const vpart_id vpart_test_red_headlight( "test_red_headlight" );
static const vproto_id vehicle_prototype_car( "car" );

namespace
{

struct level_light {
    std::unique_ptr<cata::mdarray<four_quadrants, point_bub_ms>> lm;
    std::unique_ptr<cata::mdarray<float, point_bub_ms>> sm;
    std::unique_ptr<cata::mdarray<light_color_rgb, point_bub_ms>> color;
    bool has_colored_lights = false;
};

struct light_snapshot {
    std::map<int, level_light> levels;
    std::unique_ptr<cata::mdarray<lit_level, point_bub_ms>> visibility;
};

constexpr int zmin = -1;
constexpr int zmax = 2;

light_snapshot rebuild_and_snapshot( const int threads, const int zlev )
{
    light_parallel_threads() = threads;
    // every level with a source takes the parallel path, however few
    light_parallel::min_sources() = 0;
    map &here = get_map();
    here.rebuild_vision_caches_from_scratch( zlev );
    light_snapshot snap;
    for( int z = zmin; z <= zmax; ++z ) {
        // what any reader asking for this level's light would get
        here.light_at( tripoint_bub_ms( 0, 0, z ) );
        const level_cache &c = here.access_cache( z );
        level_light l;
        l.lm = std::make_unique<cata::mdarray<four_quadrants, point_bub_ms>>( c.lm );
        l.sm = std::make_unique<cata::mdarray<float, point_bub_ms>>( c.sm );
        l.color = std::make_unique<cata::mdarray<light_color_rgb, point_bub_ms>>( c.light_color_cache );
        l.has_colored_lights = c.has_colored_lights;
        snap.levels.emplace( z, std::move( l ) );
    }
    snap.visibility = std::make_unique<cata::mdarray<lit_level, point_bub_ms>>
                      ( here.access_cache( zlev ).visibility_cache );
    light_parallel_threads() = 0;
    light_parallel::min_sources() = 64;
    return snap;
}

template<typename Grid>
int count_differences( const Grid &a, const Grid &b )
{
    int n = 0;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            n += std::memcmp( &a[x][y], &b[x][y], sizeof( a[x][y] ) ) != 0;
        }
    }
    return n;
}

struct scene_stats {
    int colored_tiles = 0;
    int lit_tiles = 0;
};

scene_stats stats_of( const light_snapshot &s, const int zlev )
{
    scene_stats st;
    const level_light &l = s.levels.at( zlev );
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            st.colored_tiles += ( *l.color )[x][y].is_colored();
            st.lit_tiles += ( *l.sm )[x][y] > 0.0f;
        }
    }
    return st;
}

void check_same( const light_snapshot &par, const light_snapshot &ser )
{
    for( const auto &[z, a] : par.levels ) {
        const level_light &b = ser.levels.at( z );
        CAPTURE( z );
        CHECK( count_differences( *a.lm, *b.lm ) == 0 );
        CHECK( count_differences( *a.sm, *b.sm ) == 0 );
        CHECK( count_differences( *a.color, *b.color ) == 0 );
        CHECK( a.has_colored_lights == b.has_colored_lights );
    }
    CHECK( count_differences( *par.visibility, *ser.visibility ) == 0 );
}

void compare_all_thread_counts( const int zlev, const bool expect_color )
{
    const light_snapshot ser = rebuild_and_snapshot( 0, zlev );
    const scene_stats st = stats_of( ser, zlev );
    CAPTURE( st.colored_tiles, st.lit_tiles );
    // the scene must exercise the parallel path: sources, colour '+=' tiles
    CHECK( st.lit_tiles > 0 );
    if( expect_color ) {
        CHECK( st.colored_tiles > 0 );
    }
    for( const int threads : { 1, 2, 3, 4 } ) {
        CAPTURE( threads );
        check_same( rebuild_and_snapshot( threads, zlev ), ser );
    }
}

void setup_scene( const time_point &when )
{
    clear_avatar();
    clear_map_without_vision( zmin, zmax );
    clear_vehicles();
    set_time( when );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    map &here = get_map();
    // a roofed building north west with fire on both storeys
    for( int x = 30; x < 50; ++x ) {
        for( int y = 30; y < 50; ++y ) {
            const bool edge = x == 30 || x == 49 || y == 30 || y == 49;
            if( edge && !( y == 49 && x == 40 ) ) {
                here.ter_set( tripoint_bub_ms( x, y, 0 ), ter_t_wall );
                here.ter_set( tripoint_bub_ms( x, y, 1 ), ter_t_wall );
            }
            here.ter_set( tripoint_bub_ms( x, y, 1 ), edge ? ter_t_wall : ter_t_floor );
            here.ter_set( tripoint_bub_ms( x, y, 2 ), ter_t_floor );
        }
    }
    for( int i = 0; i < 25; ++i ) {
        here.add_field( tripoint_bub_ms( rng( 32, 47 ), rng( 32, 47 ), 1 ), field_fd_fire, rng( 1, 3 ) );
        here.add_field( tripoint_bub_ms( rng( 32, 47 ), rng( 32, 47 ), 0 ), field_fd_fire, rng( 1, 3 ) );
    }
}

// red and blue terrain lights, fires and smoke scattered east
void scatter_colored( const int count )
{
    map &here = get_map();
    for( int i = 0; i < count; ++i ) {
        const tripoint_bub_ms p( rng( 62, 120 ), rng( 10, 120 ), 0 );
        switch( rng( 0, 6 ) ) {
            case 0:
                here.ter_set( p, ter_t_wall );
                break;
            case 1:
                here.ter_set( p, ter_t_test_red_light );
                break;
            case 2:
                here.ter_set( p, ter_t_test_blue_light );
                break;
            case 3:
                here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
                break;
            default:
                here.add_field( p, field_fd_fire, rng( 1, 3 ) );
                break;
        }
    }
}

// a burning block with fuel; field processing spreads smoke and changes fires
void burning_block( const tripoint_bub_ms &corner, const int side, const int turns )
{
    map &here = get_map();
    for( int dx = 0; dx < side; ++dx ) {
        for( int dy = 0; dy < side; ++dy ) {
            const tripoint_bub_ms p = corner + tripoint( dx, dy, 0 );
            here.add_field( p, field_fd_fire, rng( 1, 3 ) );
            for( int i = 0; i < 3; ++i ) {
                here.add_item( p, item( itype_2x4 ) );
            }
        }
    }
    for( int i = 0; i < turns; ++i ) {
        here.process_fields();
        calendar::turn += 1_turns;
    }
}

void car_with_lights( const tripoint_bub_ms &pos )
{
    map &here = get_map();
    vehicle *veh = here.add_vehicle( vehicle_prototype_car, pos, 30_degrees, 100,
                                     veh_spawn_status::UNDAMAGED );
    REQUIRE( veh != nullptr );
    std::vector<point_rel_ms> mounts;
    for( const vpart_reference &vpr : veh->get_any_parts( VPFLAG_CONE_LIGHT ) ) {
        mounts.push_back( vpr.part().mount );
    }
    REQUIRE( !mounts.empty() );
    // one stock headlight becomes a red one; all of them on
    veh->remove_part( veh->part( veh->part_with_feature( mounts.front(), VPFLAG_CONE_LIGHT, false ) ) );
    veh->part_removal_cleanup( here );
    const int idx = veh->install_part( here, mounts.front(), vpart_test_red_headlight );
    REQUIRE( idx >= 0 );
    for( const vpart_reference &vpr : veh->get_any_parts( VPFLAG_CONE_LIGHT ) ) {
        vpr.part().enabled = true;
    }
    here.add_vehicle_to_cache( veh );
}

void run_scene( const time_point &when, const bool block, const bool car )
{
    rng_set_engine_seed( 4242 );
    setup_scene( when );
    scatter_colored( 300 );
    if( car ) {
        car_with_lights( tripoint_bub_ms( 66, 64, 0 ) );
    }
    if( block ) {
        burning_block( tripoint_bub_ms( 75, 75, 0 ), 25, 8 );
    }
    for( const int zlev : { 0, 1 } ) {
        INFO( "avatar level " << zlev );
        compare_all_thread_counts( zlev, true );
    }
    // the game's incremental path too: a few more turns of fire, built as
    // do_turn and game::draw build it, serial and then parallel
    for( int step = 0; step < 3; ++step ) {
        INFO( "turn " << step );
        get_map().process_fields();
        calendar::turn += 1_turns;
        compare_all_thread_counts( 0, true );
    }
}

} // namespace

TEST_CASE( "light_parallel_matches_serial", "[light][perf_equivalence]" )
{
    restore_on_out_of_scope restore_threads( light_parallel_threads() );
    const time_point midnight = calendar::turn_zero + 2_days;
    SECTION( "burning block with smoke, midnight" ) {
        run_scene( midnight, true, false );
    }
    SECTION( "burning block, coloured lights and a car, midnight" ) {
        run_scene( midnight, true, true );
    }
    SECTION( "coloured lights and a car, noon" ) {
        run_scene( midnight + 12_hours, false, true );
    }
    SECTION( "burning block, dusk (tinted sunlight)" ) {
        run_scene( midnight + 18_hours + 30_minutes, true, true );
    }
}

// The reduction must not depend on the order sources run in: with one worker
// per source block and many workers, any interleaving is covered by the
// thread counts above; this checks the colour '+=' tiles specifically, where
// a cast from a source before and one after the tile's own source both land.
TEST_CASE( "light_parallel_color_add_ordering", "[light][perf_equivalence]" )
{
    restore_on_out_of_scope restore_threads( light_parallel_threads() );
    rng_set_engine_seed( 99 );
    setup_scene( calendar::turn_zero + 2_days );
    map &here = get_map();
    // a row of coloured lights of rising then falling brightness: every
    // light's tile is written by lights on both sides of it in scan order
    for( int x = 60; x < 100; ++x ) {
        here.ter_set( tripoint_bub_ms( x, 70, 0 ), x % 2 ? ter_t_test_red_light : ter_t_test_blue_light );
        here.add_field( tripoint_bub_ms( x, 72, 0 ), field_fd_fire, 1 + ( x * 7 ) % 3 );
    }
    compare_all_thread_counts( 0, true );
}
