#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <tuple>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "map.h"
#include "map_scale_constants.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"

// defined in perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );
uint64_t burning_city_digest();

// The field-processing fast paths (set_field_fast_paths_enabled) must not
// change any outcome of map::process_fields(). A small burning city (brick
// houses with roofs, fires over wood, burning debris and dust in the
// streets; smoke and hot air build up) is run on the reference code and on
// the fast paths from the same seed, and compared exactly: every field
// entry on every z-level (type, intensity, age), the scent map, the next
// random roll, and the cache flags process_fields() leaves behind.

namespace
{

using field_state = std::tuple<int, int, int, int, int, int>; // x, y, z, type, intensity, age

struct city_result {
    std::vector<field_state> fields;
    std::vector<int> scent;
    std::vector<int> field_cache;
    int next_roll = 0;
};

city_result run_city( bool fast, int houses, int wind, int turns )
{
    build_burning_city( houses, wind );
    map &here = get_map();
    set_field_fast_paths_enabled( fast );
    rng_set_engine_seed( 31337 );
    for( int t = 0; t < turns; ++t ) {
        here.process_fields();
        calendar::turn += 1_turns;
    }
    city_result r;
    r.next_roll = rng( 0, 1000000000 );
    set_field_fast_paths_enabled( true );
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                r.fields.emplace_back( p.x(), p.y(), z, fe.first.to_i(), fe.second.get_field_intensity(),
                                       to_turns<int>( fe.second.get_field_age() ) );
            }
        }
        const auto &fc = here.access_cache( z ).field_cache;
        for( size_t i = 0; i < fc.size(); ++i ) {
            r.field_cache.push_back( fc[i] );
        }
    }
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        r.scent.push_back( get_scent().get( p ) );
    }
    return r;
}

} // namespace

TEST_CASE( "field_process_fast_path_is_equivalent_burning_city", "[field][fire]" )
{
    struct variant {
        int houses;
        int wind;
        int turns;
    };
    for( const variant &v : {
             variant{ 3, 0, 40 }, variant{ 3, 30, 40 }
         } ) {
        CAPTURE( v.houses, v.wind, v.turns );
        const city_result ref = run_city( false, v.houses, v.wind, v.turns );
        const city_result ref2 = run_city( false, v.houses, v.wind, v.turns );
        const city_result fast = run_city( true, v.houses, v.wind, v.turns );
        // the comparison means something only if a scene replays exactly
        REQUIRE( ref.fields == ref2.fields );
        REQUIRE( ref.next_roll == ref2.next_roll );
        // the scene does have fire, smoke and hot air
        CHECK( ref.fields.size() > 1000 );
        CHECK( ref.fields.size() == fast.fields.size() );
        CHECK( ref.fields == fast.fields );
        CHECK( ref.scent == fast.scent );
        CHECK( ref.field_cache == fast.field_cache );
        CHECK( ref.next_roll == fast.next_roll );
    }
}

// The same scenes against digests recorded on the build before the field
// storage change (std::map per tile), so the storage swap is checked against
// the original code: a fixed seed replays exactly within and across
// processes (tools/perf/DETERMINISM.md). The digest covers every field entry
// on every z-level in iteration order (type, intensity, age) and the next
// random roll. CATA_FIELD_DIGEST_PRINT=1 prints the values.
// Re-recorded 2026-12-27 after upstream #90100 added a field type
// (fd_ebon_shrike_shadow_spines): adding a field type changes these scenes, and
// CATA_NO_FLAT_FIELDS=1 (the original storage) gives the same new values.
TEST_CASE( "field_process_burning_city_matches_recorded_digest", "[field][fire]" )
{
    struct variant {
        int houses;
        int wind;
        int turns;
        uint64_t expected;
    };
    const bool print = std::getenv( "CATA_FIELD_DIGEST_PRINT" ) != nullptr;
    for( const variant &v : {
             variant{ 3, 0, 60, 0x1265ffeda9b3750fULL },
             variant{ 3, 30, 60, 0xd0e8e4407c9f22f9ULL },
             variant{ 5, 10, 30, 0xab1a0b178c1e9273ULL }
         } ) {
        CAPTURE( v.houses, v.wind, v.turns );
        build_burning_city( v.houses, v.wind );
        map &here = get_map();
        rng_set_engine_seed( 2718 );
        for( int t = 0; t < v.turns; ++t ) {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        const uint64_t digest = burning_city_digest() * 31 + static_cast<uint64_t>( rng( 0, 1 << 30 ) );
        if( print ) {
            printf( "houses %d wind %d turns %d digest 0x%llxULL\n", v.houses, v.wind, v.turns,
                    static_cast<unsigned long long>( digest ) );
        }
#if defined(__GLIBCXX__)
        CHECK( digest == v.expected );
#else
        // The digests were recorded with libstdc++; other standard libraries
        // (libc++ on macOS) implement the random distributions differently,
        // so the same seed gives different, equally valid, games. The
        // in-process comparison in the test above still runs everywhere.
        WARN( "recorded digest skipped: not libstdc++ (digest " << digest << ")" );
#endif
    }
}
