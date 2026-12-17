// Personal fork: a map shift keeps the transparency caches, moved with the
// map, and rebuilds only the submaps it loaded or whose inputs changed
// (map_shift_caches.h). After every step of a walk through town (fresh
// ground, then back over ground loaded from disk, diagonals included), every
// level's caches must equal what a full rebuild in the same state gives:
// transparency, sight, vision, outside, floor, sunlight, light and the
// avatar's view.

#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "game.h"
#include "game_constants.h"
#include "level_cache.h"
#include "map.h"
#include "map_scale_constants.h"
#include "map_shift_caches.h"
#include "mapbuffer.h"
#include "overmapbuffer.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "submap.h"

namespace
{

using snapshot = std::vector<std::unique_ptr<level_cache_default_zero_members>>;

snapshot take_snapshot()
{
    map &here = get_map();
    snapshot s;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        here.light_at( tripoint_bub_ms( 0, 0, z ) );
        s.push_back( std::make_unique<level_cache_default_zero_members>( here.access_cache( z ) ) );
    }
    return s;
}

template<typename Grid>
int differences( const Grid &a, const Grid &b )
{
    int n = 0;
    for( size_t x = 0; x < a.size(); ++x ) {
        n += std::memcmp( &a[x], &b[x], sizeof( a[x] ) ) != 0;
    }
    return n;
}

void compare( const snapshot &kept, const snapshot &rebuilt )
{
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        CAPTURE( z );
        const level_cache_default_zero_members &a = *kept[z + OVERMAP_DEPTH];
        const level_cache_default_zero_members &b = *rebuilt[z + OVERMAP_DEPTH];
        CHECK( std::memcmp( &a.transparency_cache, &b.transparency_cache,
                            sizeof( a.transparency_cache ) ) == 0 );
        CHECK( std::memcmp( &a.sight_cache, &b.sight_cache, sizeof( a.sight_cache ) ) == 0 );
        CHECK( differences( a.transparent_cache_wo_fields, b.transparent_cache_wo_fields ) == 0 );
        CHECK( differences( a.sight_cache_wo_fields, b.sight_cache_wo_fields ) == 0 );
        CHECK( std::memcmp( &a.vision_transparency_cache, &b.vision_transparency_cache,
                            sizeof( a.vision_transparency_cache ) ) == 0 );
        CHECK( std::memcmp( &a.outside_cache, &b.outside_cache, sizeof( a.outside_cache ) ) == 0 );
        CHECK( std::memcmp( &a.floor_cache, &b.floor_cache, sizeof( a.floor_cache ) ) == 0 );
        CHECK( std::memcmp( &a.sun_lm, &b.sun_lm, sizeof( a.sun_lm ) ) == 0 );
        CHECK( std::memcmp( &a.lm, &b.lm, sizeof( a.lm ) ) == 0 );
        CHECK( std::memcmp( &a.seen_cache, &b.seen_cache, sizeof( a.seen_cache ) ) == 0 );
    }
}

// a step of the given submaps, then the check
void step_and_check( const point &d )
{
    map &here = get_map();
    avatar &u = get_avatar();
    u.setpos( here, u.pos_bub( here ) + tripoint( d.x * SEEX, d.y * SEEY, 0 ) );
    g->update_map( u );
    here.build_map_cache( u.posz() );
    const snapshot kept = take_snapshot();
    // the reference: every submap of every level rebuilt from scratch
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        here.set_transparency_cache_dirty( z );
    }
    here.rebuild_vision_caches_from_scratch( u.posz() );
    compare( kept, take_snapshot() );
}

// get_submap_at_grid is protected; reach it as a derived class may
struct map_submap_access : map {
    static const submap *at( const map &m, const tripoint_rel_sm &grid ) {
        const submap *( map::*fn )( const tripoint_rel_sm & ) const = &map_submap_access::get_submap_at_grid;
        return ( m.*fn )( grid );
    }
};

} // namespace

TEST_CASE( "shift_keeps_transparency_matches_rebuild", "[map][vision][perf_equivalence]" )
{
    restore_on_out_of_scope restore_keep( shift_keeps_transparency );
    shift_keeps_transparency = true;
    clear_avatar();
    rng_set_engine_seed( 4713 );
    avatar &u = get_avatar();
    const city_reference town = overmap_buffer.closest_city( u.pos_abs_sm() );
    REQUIRE( town );
    const tripoint_abs_sm start = tripoint_abs_sm( town.abs_sm_pos.xy(), 0 ) - point( 8, 0 );
    g->place_player_overmap( project_to<coords::omt>( start ) );
    get_map().rebuild_vision_caches_from_scratch( u.posz() );
    const std::vector<point> route = {
        point::east, point::east, point::east, point::south_east, point::east, point::north_east,
        point::east, point::east, point::south, point::east, point::east, point::north,
        point( 2, 0 ), point::east, point::east, point::south_west, point::east, point::east
    };
    {
        INFO( "fresh ground" );
        for( size_t i = 0; i < route.size(); ++i ) {
            CAPTURE( i );
            step_and_check( route[i] );
        }
    }
    // a save drops what's outside the bubble; walking back loads it from disk
    MAPBUFFER.save();
    {
        INFO( "back over ground loaded from disk" );
        for( size_t i = route.size(); i-- > 0; ) {
            CAPTURE( i );
            step_and_check( -route[i] );
        }
    }
}

// The outside and floor caches built with the uniform-submap shortcut equal
// those built tile by tile, on every level of a town (sky and rock levels are
// mostly uniform submaps, the ground and buildings are not).
TEST_CASE( "scene_uniform_shortcut_matches_per_tile", "[map][perf_equivalence]" )
{
    restore_on_out_of_scope restore_shortcut( scene_uniform_shortcut );
    clear_avatar();
    avatar &u = get_avatar();
    const city_reference town = overmap_buffer.closest_city( u.pos_abs_sm() );
    REQUIRE( town );
    g->place_player_overmap( project_to<coords::omt>( tripoint_abs_sm( town.abs_sm_pos.xy(), 0 ) ) );
    map &here = get_map();
    int uniform = 0;
    int non_uniform = 0;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE; ++x ) {
            for( int y = 0; y < MAPSIZE; ++y ) {
                const submap *sm = map_submap_access::at( here, tripoint_rel_sm( x, y, z ) );
                ( sm->is_uniform() ? uniform : non_uniform )++;
            }
        }
    }
    // both kinds present, or the comparison means little
    CHECK( uniform > 100 );
    CHECK( non_uniform > 100 );
    const auto build = [&]( const bool shortcut ) {
        scene_uniform_shortcut = shortcut;
        snapshot s;
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            here.set_outside_cache_dirty( z );
            here.set_floor_cache_dirty( z );
            here.build_outside_cache( z );
            here.build_floor_cache( z );
        }
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            s.push_back( std::make_unique<level_cache_default_zero_members>( here.access_cache( z ) ) );
        }
        std::vector<bool> gaps;
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            gaps.push_back( here.access_cache( z ).no_floor_gaps );
        }
        return std::make_pair( std::move( s ), gaps );
    };
    const auto per_tile = build( false );
    const auto shortcut = build( true );
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        CAPTURE( z );
        const level_cache_default_zero_members &a = *per_tile.first[z + OVERMAP_DEPTH];
        const level_cache_default_zero_members &b = *shortcut.first[z + OVERMAP_DEPTH];
        CHECK( std::memcmp( &a.outside_cache, &b.outside_cache, sizeof( a.outside_cache ) ) == 0 );
        CHECK( std::memcmp( &a.floor_cache, &b.floor_cache, sizeof( a.floor_cache ) ) == 0 );
    }
    CHECK( per_tile.second == shortcut.second );
    here.rebuild_vision_caches_from_scratch( u.posz() );
}
