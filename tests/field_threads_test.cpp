#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "field_type.h"
#include "game.h"
#include "map.h"
#include "map_scale_constants.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "weather.h"

// defined in perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );
uint64_t burning_city_digest();
// defined in map_field.cpp (option FIELDS_THREADS)
extern int fields_threads;

// Threaded gas spreading (FIELDS_THREADS > 0, tools/perf/FIELDS_THREADED.md):
// - the result must not depend on the number of threads (1, 2, 4) or on
//   timing: same fields, scent, caches and next world roll;
// - it must behave like the serial code (0) in bulk: gas mass and how far it
//   gets, within a tolerance, averaged over seeds;
// - switching it on and off must leave the serial code exactly as it was.

namespace
{

struct threads_guard {
    int old = fields_threads;
    explicit threads_guard( int n ) {
        fields_threads = n;
    }
    ~threads_guard() {
        fields_threads = old;
    }
};

using field_state = std::tuple<int, int, int, int, int, int>; // x, y, z, type, intensity, age

struct city_result {
    std::vector<field_state> fields;
    std::vector<int> scent;
    std::vector<int> field_cache;
    int next_roll = 0;
};

city_result run_city( int threads, int houses, int wind, int turns, unsigned seed )
{
    build_burning_city( houses, wind );
    map &here = get_map();
    threads_guard guard( threads );
    rng_set_engine_seed( seed );
    for( int t = 0; t < turns; ++t ) {
        here.process_fields();
        calendar::turn += 1_turns;
    }
    city_result r;
    r.next_roll = rng( 0, 1000000000 );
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

struct gas_stats {
    // per gas type: summed intensity, tiles, tiles outside the city footprint
    std::map<std::string, double> mass;
    std::map<std::string, double> tiles;
    std::map<std::string, double> mean_dist;
    double fires = 0;
};

gas_stats stats_of( const city_result &r )
{
    gas_stats s;
    std::map<std::string, double> dist_sum;
    for( const field_state &f : r.fields ) {
        const field_type_id id( std::get<3>( f ) );
        const std::string name = id.id().str();
        if( name == "fd_fire" ) {
            s.fires += 1;
        }
        if( !id->gas_can_spread() ) {
            continue;
        }
        s.mass[name] += std::get<4>( f );
        s.tiles[name] += 1;
        // distance from the bubble centre, a measure of how far it got
        const double dx = std::get<0>( f ) - MAPSIZE_X / 2.0;
        const double dy = std::get<1>( f ) - MAPSIZE_Y / 2.0;
        dist_sum[name] += std::sqrt( dx * dx + dy * dy ) + 10.0 * std::abs( std::get<2>( f ) );
    }
    for( const auto &e : dist_sum ) {
        s.mean_dist[e.first] = e.second / s.tiles[e.first];
    }
    return s;
}

} // namespace

TEST_CASE( "field_threads_result_does_not_depend_on_thread_count", "[field][fire][determinism]" )
{
    struct variant {
        int houses;
        int wind;
        int turns;
    };
    for( const variant &v : {
             variant{ 3, 0, 40 }, variant{ 3, 30, 40 }, variant{ 5, 10, 25 }
         } ) {
        CAPTURE( v.houses, v.wind, v.turns );
        const city_result one = run_city( 1, v.houses, v.wind, v.turns, 31337 );
        const city_result two = run_city( 2, v.houses, v.wind, v.turns, 31337 );
        const city_result four = run_city( 4, v.houses, v.wind, v.turns, 31337 );
        const city_result four_again = run_city( 4, v.houses, v.wind, v.turns, 31337 );
        const city_result serial = run_city( 0, v.houses, v.wind, v.turns, 31337 );
        CHECK( one.fields.size() > 1000 );
        CHECK( one.fields == two.fields );
        CHECK( one.fields == four.fields );
        CHECK( one.fields == four_again.fields );
        CHECK( one.scent == two.scent );
        CHECK( one.scent == four.scent );
        CHECK( one.field_cache == two.field_cache );
        CHECK( one.field_cache == four.field_cache );
        CHECK( one.next_roll == two.next_roll );
        CHECK( one.next_roll == four.next_roll );
        CHECK( one.next_roll == four_again.next_roll );
        // the threaded mode is a different random stream and dynamics
        CHECK( one.fields != serial.fields );
    }
}

// The same through whole game turns (game::do_turn: fields among everything
// else that draws from the world stream).
TEST_CASE( "field_threads_whole_turns_do_not_depend_on_thread_count", "[field][fire][determinism]" )
{
    const auto run = []( int threads ) {
        build_burning_city( 3, 10 );
        threads_guard guard( threads );
        // as determinism_test.cpp: state that outlives the scene
        g->new_game = false;
        g->set_safe_mode( SAFE_MODE_OFF );
        sounds::reset_sounds();
        sounds::reset_markers();
        rng_set_engine_seed( 4711 );
        get_weather().set_nextweather( calendar::turn );
        get_weather().update_weather();
        avatar &u = get_avatar();
        for( int t = 0; t < 20; ++t ) {
            u.set_moves( 0 );
            u.set_all_parts_hp_to_max();
            u.set_stamina( u.get_stamina_max() );
            g->do_turn();
        }
        return burning_city_digest() * 31 + static_cast<uint64_t>( rng( 0, 1 << 30 ) );
    };
    // the scene replays exactly on the serial code
    const uint64_t serial = run( 0 );
    REQUIRE( serial == run( 0 ) );
    const uint64_t one = run( 1 );
    CHECK( one == run( 2 ) );
    CHECK( one == run( 4 ) );
    CHECK( one == run( 4 ) );
    CHECK( one != serial );
}

// The serial code is untouched by the option: after threaded runs in the same
// process, FIELDS_THREADS = 0 still reproduces the digest recorded on the
// original code (field_process_burning_city_matches_recorded_digest).
TEST_CASE( "field_threads_off_is_the_original_code", "[field][fire]" )
{
    run_city( 4, 3, 0, 10, 99 );
    threads_guard guard( 0 );
    build_burning_city( 3, 0 );
    map &here = get_map();
    rng_set_engine_seed( 2718 );
    for( int t = 0; t < 60; ++t ) {
        here.process_fields();
        calendar::turn += 1_turns;
    }
    const uint64_t digest = burning_city_digest() * 31 + static_cast<uint64_t>( rng( 0, 1 << 30 ) );
    CHECK( digest == 0x9ed97859d839218fULL );
}

// In bulk, threaded gas behaves like serial gas: per gas type, the summed
// intensity, the number of tiles and the mean distance from the centre after
// N turns agree within a tolerance, averaged over several seeds.
// CATA_FIELD_THREADS_PRINT=1 prints the numbers.
TEST_CASE( "field_threads_gas_is_statistically_close_to_serial", "[field][fire]" )
{
    const bool print = std::getenv( "CATA_FIELD_THREADS_PRINT" ) != nullptr;
    for( const int wind : { 0, 30 } ) {
        CAPTURE( wind );
        gas_stats serial;
        gas_stats threaded;
        const int seeds = 4;
        for( int s = 0; s < seeds; ++s ) {
            for( int mode : { 0, 2 } ) {
                const gas_stats st = stats_of( run_city( mode, 4, wind, 40, 1000 + s ) );
                gas_stats &acc = mode == 0 ? serial : threaded;
                for( const auto &e : st.mass ) {
                    acc.mass[e.first] += e.second / seeds;
                    acc.tiles[e.first] += st.tiles.at( e.first ) / seeds;
                    acc.mean_dist[e.first] += st.mean_dist.at( e.first ) / seeds;
                }
                acc.fires += st.fires / seeds;
            }
        }
        if( print ) {
            printf( "wind %d: fires serial %.0f threaded %.0f\n", wind, serial.fires, threaded.fires );
            for( const auto &e : serial.mass ) {
                printf( "  %-14s mass %8.1f / %8.1f  tiles %8.1f / %8.1f  mean dist %6.2f / %6.2f\n",
                        e.first.c_str(), e.second, threaded.mass[e.first], serial.tiles[e.first],
                        threaded.tiles[e.first], serial.mean_dist[e.first], threaded.mean_dist[e.first] );
            }
        }
        // fire itself is not threaded; it only sees different gas
        CHECK( threaded.fires == Approx( serial.fires ).epsilon( 0.05 ) );
        for( const auto &e : serial.mass ) {
            CAPTURE( e.first );
            if( e.second < 200 ) {
                continue;
            }
            CHECK( threaded.mass[e.first] == Approx( e.second ).epsilon( 0.10 ) );
            CHECK( threaded.tiles[e.first] == Approx( serial.tiles[e.first] ).epsilon( 0.10 ) );
            CHECK( threaded.mean_dist[e.first] == Approx( serial.mean_dist[e.first] ).epsilon( 0.05 ) );
        }
    }
}
