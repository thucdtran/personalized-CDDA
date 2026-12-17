// Personal fork: the optimised light and sunlight paths must leave exactly the
// caches the reference paths leave (light_cast_reference_mode, lightmap.h).
// Scenes: scattered and clustered fires of every intensity, smoke, walls, a
// roofed building with fire upstairs; noon, midnight and dusk (tinted light).
// Each step: the game's incremental build with the optimised paths, then a
// from-scratch rebuild with the reference paths, compared bit for bit.

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "avatar.h"
#include "cached_options.h"
#include "calendar.h"
#include "cata_scope_helpers.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "game_constants.h"
#include "level_cache.h"
#include "lightmap.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "shadowcasting.h"
#include "type_id.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const ter_str_id ter_t_wall( "t_wall" );

namespace
{

struct light_snapshot {
    std::map<int, std::unique_ptr<level_cache_default_zero_members>> levels;
};

light_snapshot snapshot_light()
{
    const map &here = get_map();
    light_snapshot snap;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        // what any reader asking for this level's light would get
        here.light_at( tripoint_bub_ms( 0, 0, z ) );
        snap.levels.emplace( z, std::make_unique<level_cache_default_zero_members>
                             ( here.access_cache( z ) ) );
    }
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

void check_same_light( const light_snapshot &opt, const light_snapshot &ref, const int zlev )
{
    for( const auto &[z, lp] : opt.levels ) {
        const level_cache_default_zero_members &a = *lp;
        const level_cache_default_zero_members &b = *ref.levels.at( z );
        CAPTURE( z );
        CHECK( count_differences( a.sun_lm, b.sun_lm ) == 0 );
        CHECK( count_differences( a.lm, b.lm ) == 0 );
        CHECK( count_differences( a.sm, b.sm ) == 0 );
        CHECK( count_differences( a.light_color_cache, b.light_color_cache ) == 0 );
        CHECK( count_differences( a.transparency_cache, b.transparency_cache ) == 0 );
        CHECK( count_differences( a.seen_cache, b.seen_cache ) == 0 );
        if( z == zlev ) {
            CHECK( count_differences( a.visibility_cache, b.visibility_cache ) == 0 );
        }
    }
}

// the game's own path: what do_turn and game::draw build
void build_incremental( const int z )
{
    map &here = get_map();
    here.build_map_cache( z, true );
    here.build_map_cache( z );
    here.update_visibility_cache( z );
}

light_snapshot build_reference( const int z )
{
    map &here = get_map();
    light_cast_reference_mode = true;
    here.rebuild_vision_caches_from_scratch( z );
    light_snapshot snap = snapshot_light();
    light_cast_reference_mode = false;
    // leave the caches as the optimised path builds them from scratch
    here.rebuild_vision_caches_from_scratch( z );
    return snap;
}

void setup_scene( const time_point &when )
{
    clear_avatar();
    clear_map_without_vision( -2, 2 );
    clear_vehicles();
    set_time( when );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    map &here = get_map();
    // a roofed building north west: walls, a floor above, fire upstairs
    for( int x = 40; x < 55; ++x ) {
        for( int y = 40; y < 55; ++y ) {
            const bool edge = x == 40 || x == 54 || y == 40 || y == 54;
            if( edge && !( y == 54 && x == 47 ) ) {
                here.ter_set( tripoint_bub_ms( x, y, 0 ), ter_t_wall );
            }
            here.ter_set( tripoint_bub_ms( x, y, 1 ), ter_t_floor );
            if( x < 48 ) {
                // a roof over part of it, two storeys up
                here.ter_set( tripoint_bub_ms( x, y, 2 ), ter_t_floor );
            }
        }
    }
    here.add_field( tripoint_bub_ms( 45, 45, 1 ), field_fd_fire, 3 );
    here.add_field( tripoint_bub_ms( 46, 48, 0 ), field_fd_fire, 2 );
}

// scattered fires and smoke over the east, some walls among them
void scatter( const int count )
{
    map &here = get_map();
    for( int i = 0; i < count; ++i ) {
        const tripoint_bub_ms p( rng( 62, 110 ), rng( 20, 110 ), 0 );
        switch( rng( 0, 5 ) ) {
            case 0:
                here.ter_set( p, ter_t_wall );
                break;
            case 1:
                here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
                break;
            default:
                here.add_field( p, field_fd_fire, rng( 1, 3 ) );
                break;
        }
    }
}

// a burning block: every tile alight, intensity random
void burning_block( const tripoint_bub_ms &corner, const int side )
{
    map &here = get_map();
    for( int dx = 0; dx < side; ++dx ) {
        for( int dy = 0; dy < side; ++dy ) {
            here.add_field( corner + tripoint( dx, dy, 0 ), field_fd_fire, rng( 1, 3 ) );
        }
    }
}

// what field processing does to a burning town in a turn, and now and then
// a roof or wall upstairs burning away or a floor appearing
void mutate( const int count )
{
    map &here = get_map();
    for( int i = 0; i < count; ++i ) {
        const tripoint_bub_ms p( rng( 30, 110 ), rng( 20, 110 ), rng( 0, 1 ) );
        if( one_in( 15 ) ) {
            const tripoint_bub_ms up( rng( 38, 56 ), rng( 38, 56 ), rng( 1, 2 ) );
            const ter_str_id ters[] = { ter_t_floor, ter_t_open_air, ter_t_wall };
            here.ter_set( up, ters[rng( 0, 2 )] );
            continue;
        }
        switch( rng( 0, 4 ) ) {
            case 0:
                here.remove_field( p, field_fd_fire );
                break;
            case 1:
                here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
                break;
            case 2:
                here.remove_field( p, field_fd_smoke );
                break;
            default:
                here.set_field_intensity( p, field_fd_fire, rng( 1, 3 ) );
                break;
        }
    }
}

void run_scene( const time_point &when, const bool block )
{
    rng_set_engine_seed( 4242 );
    setup_scene( when );
    scatter( 400 );
    if( block ) {
        burning_block( tripoint_bub_ms( 70, 70, 0 ), 25 );
    }
    const int z = 0;
    light_cast_reference_mode = false;
    get_map().rebuild_vision_caches_from_scratch( z );
    {
        INFO( "from scratch" );
        const light_snapshot opt = snapshot_light();
        check_same_light( opt, build_reference( z ), z );
    }
    for( int step = 0; step < 6; ++step ) {
        INFO( "incremental step " << step );
        mutate( 60 );
        build_incremental( z );
        const light_snapshot opt = snapshot_light();
        check_same_light( opt, build_reference( z ), z );
    }
}

} // namespace

TEST_CASE( "light_cache_optimised_matches_reference", "[light][vision][perf_equivalence]" )
{
    const time_point day = calendar::turn_zero + 2_days;
    restore_on_out_of_scope restore_trigdist( trigdist );
    // both distance metrics: the casts reuse values keyed on distance
    trigdist = GENERATE( true, false );
    CAPTURE( trigdist );
    SECTION( "noon" ) {
        run_scene( day + 12_hours, false );
    }
    SECTION( "midnight" ) {
        run_scene( day, false );
    }
    SECTION( "midnight, burning block" ) {
        run_scene( day, true );
    }
    SECTION( "dusk, burning block" ) {
        run_scene( day + 19_hours, true );
    }
    light_cast_reference_mode = false;
    // leave no fire or smoke behind for later tests
    clear_map_without_vision( -2, 2 );
}

// The optimisation is real: smoke moving at ground level redoes the sunlight
// of ground level and the level above at most, and a level whose sunlight
// came out the same keeps its revision, so nothing relights it.
TEST_CASE( "sunlight_pass_skips_levels_a_change_cannot_reach", "[light][vision][perf_equivalence]" )
{
    rng_set_engine_seed( 4242 );
    setup_scene( calendar::turn_zero + 2_days + 12_hours );
    map &here = get_map();
    light_cast_reference_mode = false;
    here.rebuild_vision_caches_from_scratch( 0 );
    std::map<int, uint64_t> before;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        before[z] = here.access_cache( z ).sun_revision;
    }
    here.add_field( tripoint_bub_ms( 70, 60, 0 ), field_fd_smoke, 3 );
    here.add_field( tripoint_bub_ms( 47, 47, 0 ), field_fd_smoke, 3 );
    build_incremental( 0 );
    int kept = 0;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        CAPTURE( z );
        if( z >= 2 ) {
            CHECK( here.access_cache( z ).sun_revision == before[z] );
        }
        kept += here.access_cache( z ).sun_revision == before[z];
    }
    // smoke changes no level's sunlight here: ground level's comes from above
    CHECK( kept == OVERMAP_LAYERS );
    const light_snapshot opt = snapshot_light();
    check_same_light( opt, build_reference( 0 ), 0 );
    clear_map_without_vision( -2, 2 );
}
