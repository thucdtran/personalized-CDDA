// Personal fork: the incremental sunlight pass (sunlight_incremental,
// sunlight_cache.h) redoes only the tiles of a level whose inputs changed. Old vs
// new: the same scene, mutated the same way turn after turn, is run once with
// every tile redone and once incrementally; each level's sunlight grid, fill
// state and whether its revision moved must match after every turn. Then the
// incremental result is checked against the from-scratch reference build.

#include <cstring>
#include <memory>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "game_constants.h"
#include "level_cache.h"
#include "lightmap.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "sunlight_cache.h"
#include "type_id.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const ter_str_id ter_t_wall( "t_wall" );
static const ter_str_id ter_t_window( "t_window" );

namespace
{

constexpr int snap_min_z = -3;
constexpr int snap_max_z = 5;

struct sun_level_snapshot {
    cata::mdarray<four_quadrants, point_bub_ms> sun_lm;
    float sun_fill = 0.0f;
    float sun_uniform = 0.0f;
    float natural = 0.0f;
    bool revision_moved = false;
};

using turn_snapshot = std::vector<std::unique_ptr<sun_level_snapshot>>;

// three storey buildings with roofs, windows and a courtyard, so sunlight
// takes the slow path on several levels
void build_scene()
{
    clear_avatar();
    clear_map_without_vision( -2, 4 );
    clear_vehicles();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    map &here = get_map();
    for( int bx = 0; bx < 4; ++bx ) {
        for( int by = 0; by < 4; ++by ) {
            const int x0 = 20 + bx * 24;
            const int y0 = 20 + by * 24;
            const int storeys = 1 + ( bx + by ) % 3;
            for( int z = 0; z <= storeys; ++z ) {
                for( int x = x0; x < x0 + 15; ++x ) {
                    for( int y = y0; y < y0 + 15; ++y ) {
                        const bool edge = x == x0 || x == x0 + 14 || y == y0 || y == y0 + 14;
                        const bool courtyard = x > x0 + 5 && x < x0 + 9 && y > y0 + 5 && y < y0 + 9;
                        if( z > 0 && !courtyard ) {
                            here.ter_set( tripoint_bub_ms( x, y, z ), ter_t_floor );
                        }
                        if( edge && z < storeys ) {
                            here.ter_set( tripoint_bub_ms( x, y, z ), ( x + y ) % 5 == 0 ? ter_t_window : ter_t_wall );
                        }
                    }
                }
            }
        }
    }
}

// a turn of a burning town: smoke and fire coming and going on the lower
// levels, now and then a floor burning away or a wall falling
void mutate()
{
    map &here = get_map();
    for( int i = 0; i < 80; ++i ) {
        const tripoint_bub_ms p( rng( 10, 120 ), rng( 10, 120 ), rng( 0, 3 ) );
        if( one_in( 10 ) ) {
            const ter_str_id ters[] = { ter_t_floor, ter_t_open_air, ter_t_wall, ter_t_window };
            here.ter_set( p, ters[rng( 0, 3 )] );
            continue;
        }
        switch( rng( 0, 4 ) ) {
            case 0:
                here.remove_field( p, field_fd_smoke );
                break;
            case 1:
            case 2:
                here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
                break;
            case 3:
                here.add_field( p, field_fd_fire, rng( 1, 3 ) );
                break;
            default:
                here.remove_field( p, field_fd_fire );
                break;
        }
    }
}

turn_snapshot snapshot( const std::vector<uint64_t> &revisions_before )
{
    const map &here = get_map();
    turn_snapshot snap;
    for( int z = snap_min_z; z <= snap_max_z; ++z ) {
        const level_cache &ch = here.access_cache( z );
        std::unique_ptr<sun_level_snapshot> s = std::make_unique<sun_level_snapshot>();
        s->sun_lm = ch.sun_lm;
        s->sun_fill = ch.sun_fill;
        s->sun_uniform = ch.sun_uniform;
        s->natural = ch.natural_light_level_cache;
        s->revision_moved = ch.sun_revision != revisions_before[z - snap_min_z];
        snap.push_back( std::move( s ) );
    }
    return snap;
}

std::vector<uint64_t> revisions()
{
    std::vector<uint64_t> r;
    for( int z = snap_min_z; z <= snap_max_z; ++z ) {
        r.push_back( get_map().access_cache( z ).sun_revision );
    }
    return r;
}

// the whole run, one snapshot per turn
std::vector<turn_snapshot> run( const bool incremental, const time_point &start, int &slow_levels )
{
    restore_on_out_of_scope restore_incremental( sunlight_incremental );
    sunlight_incremental = incremental;
    light_cast_reference_mode = false;
    set_time( start );
    build_scene();
    map &here = get_map();
    here.rebuild_vision_caches_from_scratch( 0 );
    // after the setup, which may draw on the RNG differently run to run
    rng_set_engine_seed( 1216 );
    std::vector<turn_snapshot> turns;
    slow_levels = 0;
    for( int step = 0; step < 10; ++step ) {
        // time moves on; across dusk the indoor light level changes
        calendar::turn += 7_minutes;
        mutate();
        const std::vector<uint64_t> before = revisions();
        here.build_map_cache( 0 );
        turns.push_back( snapshot( before ) );
        for( const std::unique_ptr<sun_level_snapshot> &s : turns.back() ) {
            slow_levels += s->sun_fill < 0.0f && s->sun_uniform < 0.0f;
        }
    }
    return turns;
}

} // namespace

TEST_CASE( "sunlight_incremental_matches_full_pass", "[light][perf_equivalence]" )
{
    const time_point day = calendar::turn_zero + 2_days;
    // noon, dusk into night, and dawn
    const time_point start = GENERATE_COPY( day + 12_hours, day + 18_hours + 30_minutes,
                                            day + 5_hours + 30_minutes );
    CAPTURE( to_string( start ) );
    int slow_full = 0;
    int slow_inc = 0;
    const std::vector<turn_snapshot> full = run( false, start, slow_full );
    const std::vector<turn_snapshot> inc = run( true, start, slow_inc );
    REQUIRE( full.size() == inc.size() );
    CHECK( slow_full == slow_inc );
    // the scene takes the slow path on a few levels every turn
    CHECK( slow_inc >= 2 * static_cast<int>( inc.size() ) );
    int moved = 0;
    int kept = 0;
    for( size_t step = 0; step < full.size(); ++step ) {
        CAPTURE( step );
        for( int z = snap_min_z; z <= snap_max_z; ++z ) {
            CAPTURE( z );
            const sun_level_snapshot &a = *full[step][z - snap_min_z];
            const sun_level_snapshot &b = *inc[step][z - snap_min_z];
            CHECK( std::memcmp( &a.sun_lm, &b.sun_lm, sizeof( a.sun_lm ) ) == 0 );
            CHECK( std::memcmp( &a.sun_fill, &b.sun_fill, sizeof( float ) ) == 0 );
            CHECK( std::memcmp( &a.sun_uniform, &b.sun_uniform, sizeof( float ) ) == 0 );
            CHECK( std::memcmp( &a.natural, &b.natural, sizeof( float ) ) == 0 );
            CHECK( a.revision_moved == b.revision_moved );
            moved += b.revision_moved;
            kept += !b.revision_moved;
        }
    }
    // both outcomes happened, or the comparison means little
    CHECK( moved > 0 );
    CHECK( kept > 0 );

    // and the incremental pass agrees with the reference pass after a
    // from-scratch rebuild (which also refreshes the game's light level, so
    // both sides see the same one)
    get_map().rebuild_vision_caches_from_scratch( 0 );
    std::vector<std::unique_ptr<cata::mdarray<four_quadrants, point_bub_ms>>> now;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        now.push_back( std::make_unique<cata::mdarray<four_quadrants, point_bub_ms>>
                       ( get_map().access_cache( z ).sun_lm ) );
    }
    light_cast_reference_mode = true;
    get_map().rebuild_vision_caches_from_scratch( 0 );
    light_cast_reference_mode = false;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        CAPTURE( z );
        const level_cache &ch = get_map().access_cache( z );
        if( ch.sun_uniform < 0.0f ) {
            CHECK( std::memcmp( now[z + OVERMAP_DEPTH].get(), &ch.sun_lm, sizeof( ch.sun_lm ) ) == 0 );
        }
    }
    get_map().rebuild_vision_caches_from_scratch( 0 );
    clear_map_without_vision( -2, 4 );
}
