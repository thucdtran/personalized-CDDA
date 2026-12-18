// Personal fork: generation spikes when travelling (tools/perf/MAPGEN.md).
//
// mapgen_matches_reference: town OMTs generated with and without the lazy
// level caches (mapgen_perf.h), from the same RNG seed, store the same
// submaps on every level and leave the RNG stream in the same place.
//
// lazy_level_caches_read_as_eager: what the lazy path skips reads the same.
//
// overmap_safe_scan_matches_full: can_place_special, with and without the
// safe_at_worldgen shortcut (mapgen_perf.h).
//
// perf_overmap_generate (hidden): time to generate the next overmaps east.
//   ./tests/cata_test --rng-seed 42 "perf_overmap_generate"
// Env: CATA_PERF_OVERMAPS (default 4).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "current_map.h"
#include "game_constants.h"
#include "json.h"
#include "level_cache.h"
#include "map.h"
#include "map_scale_constants.h"
#include "mapgen_perf.h"
#include "omdata.h"
#include "overmap.h"
#include "overmapbuffer.h"
#include "point.h"
#include "rng.h"
#include "submap.h"

// New overmaps as travel meets them: the overmaps east of the one the test
// world starts in, one after another, so neighbours are loaded as in play.
// A probe: nothing here changes overmap generation (see MAPGEN.md).
TEST_CASE( "perf_overmap_generate", "[.][perf][overmap]" )
{
    const int n = std::getenv( "CATA_PERF_OVERMAPS" ) ?
                  std::max( 1, std::atoi( std::getenv( "CATA_PERF_OVERMAPS" ) ) ) : 4;
    const point_abs_om home = project_to<coords::om>( get_avatar().pos_abs_sm().xy() );
    std::vector<double> ms;
    for( int i = 0; i < n; ++i ) {
        const auto t0 = std::chrono::steady_clock::now();
        overmap_buffer.get( home + point( 2 + i, 0 ) );
        ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                      t0 ).count() );
    }
    std::vector<double> sorted = ms;
    std::sort( sorted.begin(), sorted.end() );
    printf( "\nnew overmaps: median %.1f  worst %.1f ms; each:", sorted[sorted.size() / 2],
            sorted.back() );
    for( const double v : ms ) {
        printf( " %.0f", v );
    }
    printf( "\n" );
    // what was generated, for comparing runs with and without a switch
    std::ostringstream all;
    for( int i = 0; i < n; ++i ) {
        overmap_buffer.get( home + point( 2 + i, 0 ) ).serialize( all );
    }
    printf( "overmaps digest %016zx (%zu bytes)\n", std::hash<std::string>()( all.str() ),
            all.str().size() );
}

namespace
{

// get_submap_at_grid is protected; reach it as a derived class may
struct map_grid_access : map {
    static const submap *at( const map &m, const tripoint_rel_sm &grid ) {
        const submap *( map::*fn )( const tripoint_rel_sm & ) const = &map_grid_access::get_submap_at_grid;
        return ( m.*fn )( grid );
    }
};

// everything mapgen leaves in an OMT (all levels): the stored submaps, less
// the item uids, which count up across the whole process
std::string generate_omt_digest( const tripoint_abs_omt &omt, const unsigned seed )
{
    smallmap tmp;
    swap_map swap( *tmp.cast_to_map() );
    rng_set_engine_seed( seed );
    tmp.generate( omt, calendar::turn, false );
    std::ostringstream os;
    {
        JsonOut jsout( os );
        jsout.start_array();
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            for( int x = 0; x < 2; ++x ) {
                for( int y = 0; y < 2; ++y ) {
                    const submap *sm = map_grid_access::at( *tmp.cast_to_map(), tripoint_rel_sm( x, y, z ) );
                    jsout.start_object();
                    sm->store( jsout );
                    jsout.end_object();
                }
            }
        }
        jsout.end_array();
    }
    os << " rng " << rng( 0, 1 << 30 );
    tmp.delete_unmerged_submaps();
    static const std::regex uid( "\"uid\":[0-9]+" );
    return std::regex_replace( os.str(), uid, "\"uid\":0" );
}

} // namespace

// Generating town OMTs with the optimised mapgen paths gives, from the same RNG
// seed, the same submaps on every level (terrain, furniture, traps, fields,
// items, spawns, vehicles) and leaves the RNG stream in the same place.
TEST_CASE( "mapgen_matches_reference", "[mapgen][perf_equivalence]" )
{
    restore_on_out_of_scope restore_lazy( mapgen_lazy_caches );
    const city_reference town = overmap_buffer.closest_city( get_avatar().pos_abs_sm() );
    REQUIRE( town );
    const tripoint_abs_omt centre = project_to<coords::omt>( tripoint_abs_sm( town.abs_sm_pos.xy(), 0 ) );
    // whatever is built lazily on the first generation is built now
    generate_omt_digest( centre, 1 );
    int compared = 0;
    for( int dx = -3; dx <= 3; ++dx ) {
        for( int dy = -3; dy <= 3; dy += 2 ) {
            const tripoint_abs_omt omt = centre + point( dx, dy );
            CAPTURE( omt.to_string(), overmap_buffer.ter( omt ).id().str() );
            const unsigned seed = 500 + compared;
            mapgen_lazy_caches = false;
            // the first generation of an OMT can leave state that the next one
            // reads (one-off placements); compare from the second on
            generate_omt_digest( omt, seed );
            const std::string ref = generate_omt_digest( omt, seed );
            const std::string again = generate_omt_digest( omt, seed );
            if( ref != again ) {
                size_t k = 0;
                while( k < ref.size() && ref[k] == again[k] ) {
                    ++k;
                }
                printf( "DIFF %zu\n%s\n---\n%s\n", k, ref.substr( k > 150 ? k - 150 : 0, 400 ).c_str(), again.substr( k > 150 ? k - 150 : 0, 400 ).c_str() );
                INFO( "first difference at " << k << ": " << ref.substr( k > 150 ? k - 150 : 0, 250 ) <<
                      " ||| " << again.substr( k > 150 ? k - 150 : 0, 250 ) );
                REQUIRE( ref == again );
            }
            mapgen_lazy_caches = true;
            CHECK( ref == generate_omt_digest( omt, seed ) );
            ++compared;
        }
    }
    CHECK( compared == 28 );
}

// What the lazy path skips reads the same afterwards as what the eager path
// did: a level marked dirty before it had a cache reads dirty, a level with a
// cache already gets marked, and vehicle lists and zones come out the same.
TEST_CASE( "lazy_level_caches_read_as_eager", "[map][perf_equivalence]" )
{
    restore_on_out_of_scope restore_lazy( mapgen_lazy_caches );
    for( const bool lazy : {
             false, true
         } ) {
        CAPTURE( lazy );
        mapgen_lazy_caches = lazy;
        smallmap tmp;
        map &m = *tmp.cast_to_map();
        // levels 0 and below: dirtied before any cache exists
        m.set_lightmap_cache_dirty_below( 0 );
        m.set_lightmap_cache_dirty( 3 );
        CHECK( m.get_vehicle_zones( 2 ).empty() );
        // levels with a clean cache, then dirtied: 8 alone; 6 and 5 from 6 down
        m.access_cache( 8 ).lightmap_dirty = false;
        m.set_lightmap_cache_dirty( 8 );
        m.access_cache( 6 ).lightmap_dirty = false;
        m.access_cache( 5 ).lightmap_dirty = false;
        m.set_lightmap_cache_dirty_below( 6 );
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            CAPTURE( z );
            const level_cache &ch = m.access_cache( z );
            CHECK( ch.lightmap_dirty );
            CHECK( ch.vehicle_list.empty() );
            CHECK( ch.zone_vehicles.empty() );
        }
    }
}

// can_place_special answers the same with the safe-special scan skipping
// tiles outside safe_at_worldgen as with every tile looked up: every special
// that spawns monsters, at positions all over an overmap holding a
// SAFE_AT_WORLDGEN special, every direction, explored or not.
TEST_CASE( "overmap_safe_scan_matches_full", "[overmap][perf_equivalence]" )
{
    restore_on_out_of_scope restore_fast( overmap_safe_scan_fast );
    const point_abs_om home = project_to<coords::om>( get_avatar().pos_abs_sm().xy() );
    overmap &om = overmap_buffer.get( home + point( 1, 1 ) );
    // evac_center is GLOBALLY_UNIQUE and worldgen has usually placed it
    // already (it sits near the start), so placing it again here would log
    // "placed more than once". Forget the earlier placement first: the forced
    // placement records it again, so the global state the scan sees is the
    // same either way.
    overmap_buffer.global_state.placed_unique_specials.erase( overmap_special_id( "evac_center" ) );
    om.place_special_forced( overmap_special_id( "evac_center" ), tripoint_om_omt( 90, 90, 0 ),
                             om_direction::type::north );
    int checked = 0;
    int mismatched = 0;
    int refused_by_safe = 0;
    int allowed = 0;
    for( const overmap_special &special : overmap_specials::get_all() ) {
        if( !special.get_monster_spawns().group ) {
            continue;
        }
        // the whole overmap coarsely, and densely around the safe special
        std::vector<point> spots;
        for( int x = 4; x < OMAPX - 4; x += 11 ) {
            for( int y = 4; y < OMAPY - 4; y += 11 ) {
                spots.emplace_back( x, y );
            }
        }
        for( int x = 66; x <= 114; x += 2 ) {
            for( int y = 66; y <= 114; y += 2 ) {
                spots.emplace_back( x, y );
            }
        }
        for( const point &xy : spots ) {
            {
                const int x = xy.x;
                const int y = xy.y;
                for( om_direction::type dir : om_direction::all ) {
                    for( const bool unexplored : {
                             false, true
                         } ) {
                        const tripoint_om_omt p( x, y, 0 );
                        overmap_safe_scan_fast = false;
                        const bool full = om.can_place_special( special, p, dir, unexplored );
                        overmap_safe_scan_fast = true;
                        const bool fast = om.can_place_special( special, p, dir, unexplored );
                        mismatched += full != fast;
                        if( !full ) {
                            // what the scan alone decided: without any lookups
                            // the answer would have been yes
                            overmap_safe_scan_fast = true;
                            overmap_safe_scan_skip_all_for_test = true;
                            refused_by_safe += om.can_place_special( special, p, dir, unexplored );
                            overmap_safe_scan_skip_all_for_test = false;
                        }
                        allowed += full;
                        ++checked;
                    }
                }
            }
        }
    }
    CAPTURE( checked, allowed, refused_by_safe );
    CHECK( mismatched == 0 );
    // the safe special refuses some placements the terrain would allow
    CHECK( refused_by_safe > 0 );
    // both answers occur, or the comparison means little
    CHECK( checked > 1000 );
    CHECK( allowed > 0 );
    CHECK( allowed < checked );
}
