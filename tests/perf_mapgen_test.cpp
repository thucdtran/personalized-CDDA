// Personal fork: generation spikes when travelling (tools/perf/MAPGEN.md).
//
// mapgen_matches_reference: town OMTs generated with and without the lazy
// level caches (mapgen_perf.h), from the same RNG seed, store the same
// submaps on every level and leave the RNG stream in the same place.
//
// lazy_level_caches_read_as_eager: what the lazy path skips reads the same.
//
// perf_overmap_generate (hidden): time to generate the next overmaps east.
//   ./tests/cata_test --rng-seed 42 "perf_overmap_generate"
// Env: CATA_PERF_OVERMAPS (default 4).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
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
#include "mapgen_perf.h"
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
