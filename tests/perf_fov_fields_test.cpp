// Field of view recast through changing fields (smoke, fire) in a burning town
// (personal fork). The benchmarks are hidden ("[.][perf]"):
//   ./tests/cata_test "perf_fov_fields_turn"
//   ./tests/cata_test "perf_fov_fields_cast_scaling"
// Env: CATA_PERF_FOV_ITERS (default 40), CATA_PERF_FOV_DENSITY (percent of open
//      tiles with a field, default 40), CATA_PERF_FOV_SIDES (cast scaling, default
//      "10,20,40,60,80,100,120"), CATA_PERF_FOV_REF=1 (reference cast).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "fragment_cloud.h"
#include "game.h"
#include "level_cache.h"
#include "lightmap.h"
#include "line.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mdarray.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "shadowcasting.h"
#include "type_id.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_wall( "t_wall" );

namespace
{

int env_int( const char *name, const int def )
{
    const char *v = std::getenv( name );
    return v ? std::max( 0, std::atoi( v ) ) : def;
}

double ms_since( const std::chrono::steady_clock::time_point &t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

double median( std::vector<double> v )
{
    std::sort( v.begin(), v.end() );
    return v.empty() ? 0.0 : v[v.size() / 2];
}

// A town: three storey buildings on a 16 tile grid, open streets, the avatar in
// a street at (60,60,0), fires indoors and outdoors.
void setup_burning_town()
{
    clear_avatar();
    clear_map_without_vision( -2, OVERMAP_HEIGHT );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    map &here = get_map();
    for( int bx = 0; bx < 8; ++bx ) {
        for( int by = 0; by < 8; ++by ) {
            const int x0 = 4 + bx * 16;
            const int y0 = 4 + by * 16;
            if( x0 <= 60 && 60 < x0 + 11 && y0 <= 60 && 60 < y0 + 11 ) {
                continue;
            }
            for( int z = 0; z <= 2; ++z ) {
                for( int x = x0; x < x0 + 11; ++x ) {
                    for( int y = y0; y < y0 + 11; ++y ) {
                        const bool edge = x == x0 || x == x0 + 10 || y == y0 || y == y0 + 10;
                        if( z > 0 ) {
                            here.ter_set( tripoint_bub_ms( x, y, z ), ter_t_floor );
                        }
                        // doorways and windows gaps
                        if( edge && !( x == x0 + 5 || y == y0 + 3 ) ) {
                            here.ter_set( tripoint_bub_ms( x, y, z ), ter_t_wall );
                        }
                    }
                }
            }
            if( ( bx + by ) % 3 == 0 ) {
                here.add_field( tripoint_bub_ms( x0 + 5, y0 + 5, 0 ), field_fd_fire, 2 );
            }
        }
    }
}

// Smoke drifting through the town: every tile gets a deterministic chance of
// smoke (1..3) or fire; `turn` reshuffles a fraction of them.
void drift_smoke( const int density, const int churn_percent )
{
    map &here = get_map();
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            if( !x_in_y( churn_percent, 100 ) ) {
                continue;
            }
            const tripoint_bub_ms p( x, y, 0 );
            if( here.impassable( p ) ) {
                continue;
            }
            if( x_in_y( density, 100 ) ) {
                if( one_in( 8 ) ) {
                    here.add_field( p, field_fd_fire, rng( 1, 3 ) );
                } else {
                    here.remove_field( p, field_fd_smoke );
                    // mostly thin and medium smoke, some thick
                    here.add_field( p, field_fd_smoke, one_in( 6 ) ? 3 : rng( 1, 2 ) );
                }
            } else {
                here.remove_field( p, field_fd_smoke );
                here.remove_field( p, field_fd_fire );
            }
        }
    }
}

using grids = array_of_grids_of<float>;
using const_grids = array_of_grids_of<const float>;
using floor_grids = array_of_grids_of<const bool>;

struct cast_inputs {
    std::unique_ptr<std::array<cata::mdarray<float, point_bub_ms>, OVERMAP_LAYERS>> transparency =
                std::make_unique<std::array<cata::mdarray<float, point_bub_ms>, OVERMAP_LAYERS>>();
    std::unique_ptr<std::array<cata::mdarray<bool, point_bub_ms>, OVERMAP_LAYERS>> floors =
                std::make_unique<std::array<cata::mdarray<bool, point_bub_ms>, OVERMAP_LAYERS>>();
};

// a copy of what the avatar's cast reads
void capture( cast_inputs &in )
{
    map &here = get_map();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        const level_cache &ch = here.access_cache( z );
        ( *in.transparency )[z + OVERMAP_DEPTH] = ch.vision_transparency_cache;
        ( *in.floors )[z + OVERMAP_DEPTH] = ch.floor_cache;
    }
}

} // namespace

// Reference cast (the code before the optimisation), defined in shadowcasting.cpp.
template<typename T, T( *calc )( const T &, const T &, const int & ),
         bool( *check )( const T &, const T & ),
         T( *accumulate )( const T &, const T &, const int & )>
void cast_zlight_reference(
    const array_of_grids_of<T> &output_caches,
    const array_of_grids_of<const T> &input_arrays,
    const array_of_grids_of<const bool> &floor_caches,
    const tripoint_bub_ms &origin, int offset_distance, T numerator,
    vertical_direction dir );

namespace
{

// one cast of the avatar's kind into fresh output grids
void run_cast( const cast_inputs &in, std::array<cata::mdarray<float, point_bub_ms>, OVERMAP_LAYERS>
               &out, const tripoint_bub_ms &origin, const vertical_direction dir, const bool reference,
               const int offset_distance = 0 )
{
    grids outs;
    const_grids ins;
    floor_grids floors;
    for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
        out[z].fill( LIGHT_TRANSPARENCY_SOLID );
        outs[z] = &out[z];
        ins[z] = &( *in.transparency )[z];
        floors[z] = &( *in.floors )[z];
    }
    if( reference ) {
        cast_zlight_reference<float, sight_calc, sight_check, accumulate_transparency>(
            outs, ins, floors, origin, offset_distance, 1.0f, dir );
    } else {
        cast_zlight<float, sight_calc, sight_check, accumulate_transparency>(
            outs, ins, floors, origin, offset_distance, 1.0f, dir );
    }
}

using grid_set = std::array<cata::mdarray<float, point_bub_ms>, OVERMAP_LAYERS>;

// every value on every level, bit for bit
int count_differences( const grid_set &a, const grid_set &b )
{
    int diffs = 0;
    for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                if( std::memcmp( &a[z][x][y], &b[z][x][y], sizeof( float ) ) != 0 ) {
                    ++diffs;
                }
            }
        }
    }
    return diffs;
}

} // namespace

// The optimised cast against the reference cast, on burning town scenes with
// changing smoke and fire, from several origins and both vertical directions.
TEST_CASE( "fov_cast_matches_reference_through_fields",
           "[vision][shadowcasting][perf_equivalence]" )
{
    rng_set_engine_seed( 4242 );
    setup_burning_town();
    map &here = get_map();
    std::unique_ptr<grid_set> ref = std::make_unique<grid_set>();
    std::unique_ptr<grid_set> opt = std::make_unique<grid_set>();
    cast_inputs in;
    const std::vector<tripoint_bub_ms> origins = {
        { 60, 60, 0 }, { 2, 2, 0 }, { 130, 3, 0 }, { 66, 20, 1 }, { 21, 100, 2 }, { 64, 64, -1 },
        { 0, 131, 0 }, { 99, 99, 3 }
    };
    int casts = 0;
    for( int turn = 0; turn < 6; ++turn ) {
        // turn 0 is a quiet town with no fields at all (pulping, walking
        // around); then smoke and fire grow denser
        drift_smoke( turn == 0 ? 0 : 5 + turn * 15, turn <= 1 ? 100 : 30 );
        here.build_map_cache( 0, true );
        capture( in );
        // some hand made transparency: random values, also between levels
        if( turn == 5 ) {
            for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
                for( int x = 0; x < MAPSIZE_X; ++x ) {
                    for( int y = 0; y < MAPSIZE_Y; ++y ) {
                        // sparse noise: dense noise on every level makes the
                        // reference cast take minutes
                        if( one_in( 6 ) ) {
                            const int r = rng( 0, 4 );
                            ( *in.transparency )[z][x][y] = r == 0 ? LIGHT_TRANSPARENCY_SOLID :
                                                            LIGHT_TRANSPARENCY_OPEN_AIR * static_cast<float>( r );
                        }
                        // floors with holes
                        ( *in.floors )[z][x][y] = !one_in( 8 );
                    }
                }
            }
        }
        for( const tripoint_bub_ms &o : origins ) {
            for( const vertical_direction dir : {
                     vertical_direction::BOTH, vertical_direction::UP, vertical_direction::DOWN
                 } ) {
                for( const int offset : {
                         0, 7
                     } ) {
                    // circular and square distances
                    for( const bool trig : {
                             true, false
                         } ) {
                        const bool trig_before = trigdist;
                        trigdist = trig;
                        run_cast( in, *ref, o, dir, true, offset );
                        run_cast( in, *opt, o, dir, false, offset );
                        trigdist = trig_before;
                        CAPTURE( turn, o.to_string(), static_cast<int>( dir ), offset, trig );
                        CHECK( count_differences( *ref, *opt ) == 0 );
                        ++casts;
                    }
                }
            }
        }
    }
    CHECK( casts == 6 * 8 * 3 * 2 * 2 );
}

// The same cast carries shrapnel from explosions: random clouds and floors,
// optimised against reference on every tile of every level.
TEST_CASE( "shrapnel_cast_matches_reference", "[shadowcasting][explosion][perf_equivalence]" )
{
    rng_set_engine_seed( 777 );
    using cloud_grids = std::array<cata::mdarray<fragment_cloud, point_bub_ms>, OVERMAP_LAYERS>;
    std::unique_ptr<cloud_grids> in = std::make_unique<cloud_grids>();
    std::unique_ptr<cloud_grids> ref = std::make_unique<cloud_grids>();
    std::unique_ptr<cloud_grids> opt = std::make_unique<cloud_grids>();
    std::unique_ptr<std::array<cata::mdarray<bool, point_bub_ms>, OVERMAP_LAYERS>> floors =
                std::make_unique<std::array<cata::mdarray<bool, point_bub_ms>, OVERMAP_LAYERS>>();
    for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                // mostly open, some partial cover and walls, as explosions see
                const int r = rng( 0, 11 );
                ( *in )[z][x][y] = r == 0 ? fragment_cloud( 0.0f, 0.0f ) :
                                   r == 1 ? fragment_cloud( 0.5f, 0.5f ) : fragment_cloud( 1.0f, 1.0f );
                ( *floors )[z][x][y] = !one_in( 6 );
            }
        }
    }
    array_of_grids_of<const fragment_cloud> ins;
    array_of_grids_of<const bool> fl;
    array_of_grids_of<fragment_cloud> r_out;
    array_of_grids_of<fragment_cloud> o_out;
    for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
        ins[z] = &( *in )[z];
        fl[z] = &( *floors )[z];
        r_out[z] = &( *ref )[z];
        o_out[z] = &( *opt )[z];
    }
    int casts = 0;
    for( const tripoint_bub_ms &o : {
             tripoint_bub_ms( 60, 60, 0 ), tripoint_bub_ms( 3, 120, 2 ), tripoint_bub_ms( 128, 5, -3 )
         } ) {
        for( const bool trig : {
                 true, false
             } ) {
            const bool trig_before = trigdist;
            trigdist = trig;
            for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
                ( *ref )[z].fill( fragment_cloud( 0.0f, 0.0f ) );
                ( *opt )[z].fill( fragment_cloud( 0.0f, 0.0f ) );
            }
            const fragment_cloud initial( 1000.0f, 50.0f );
            cast_zlight_reference<fragment_cloud, shrapnel_calc, shrapnel_check, accumulate_fragment_cloud>(
                r_out, ins, fl, o, 0, initial, vertical_direction::BOTH );
            cast_zlight<fragment_cloud, shrapnel_calc, shrapnel_check, accumulate_fragment_cloud>(
                o_out, ins, fl, o, 0, initial, vertical_direction::BOTH );
            trigdist = trig_before;
            int diffs = 0;
            int reached = 0;
            for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
                diffs += std::memcmp( &( *ref )[z], &( *opt )[z], sizeof( ( *ref )[z] ) ) != 0;
                for( int x = 0; x < MAPSIZE_X; ++x ) {
                    for( int y = 0; y < MAPSIZE_Y; ++y ) {
                        reached += ( *ref )[z][x][y].velocity > 0.0f;
                    }
                }
            }
            CAPTURE( o.to_string(), trig, reached );
            CHECK( diffs == 0 );
            // the comparison means something only if the cloud spread
            CHECK( reached > 300 );
            ++casts;
        }
    }
    CHECK( casts == 6 );
}

// What a turn of field changes costs the avatar's field of view: the scene
// caches, then the cast alone (reference and optimised) on the same inputs.
TEST_CASE( "perf_fov_fields_turn", "[.][perf][vision]" )
{
    const int iters = std::max( 1, env_int( "CATA_PERF_FOV_ITERS", 40 ) );
    const int density = env_int( "CATA_PERF_FOV_DENSITY", 40 );
    rng_set_engine_seed( 99 );
    setup_burning_town();
    map &here = get_map();
    drift_smoke( density, 100 );
    here.build_map_cache( 0, true );
    std::unique_ptr<grid_set> out = std::make_unique<grid_set>();
    cast_inputs in;
    std::vector<double> turn_ms;
    std::vector<double> ref_ms;
    std::vector<double> opt_ms;
    int recasts = 0;
    for( int i = 0; i < iters; ++i ) {
        drift_smoke( density, 10 );
        calendar::turn += 1_turns;
        const auto gen_before = here.access_cache( 0 ).sight_revision;
        auto t0 = std::chrono::steady_clock::now();
        here.build_map_cache( 0, true );
        turn_ms.push_back( ms_since( t0 ) );
        recasts += here.access_cache( 0 ).sight_revision != gen_before;
        capture( in );
        const tripoint_bub_ms o = get_avatar().pos_bub();
        t0 = std::chrono::steady_clock::now();
        run_cast( in, *out, o, vertical_direction::BOTH, true );
        ref_ms.push_back( ms_since( t0 ) );
        t0 = std::chrono::steady_clock::now();
        run_cast( in, *out, o, vertical_direction::BOTH, false );
        opt_ms.push_back( ms_since( t0 ) );
    }
    printf( "\nburning town, field density %d%%, %d turns, %d sight changes\n", density, iters,
            recasts );
    printf( "%16s %16s %16s\n", "build_map_cache", "cast reference", "cast optimised" );
    printf( "%16.3f %16.3f %16.3f  (median ms)\n", median( turn_ms ), median( ref_ms ),
            median( opt_ms ) );
}

// Cast cost against the side of a square of smoke around the avatar (N = side^2
// tiles of varied transparency), reference and optimised, with fitted exponent.
TEST_CASE( "perf_fov_fields_cast_scaling", "[.][perf][vision]" )
{
    const int iters = std::max( 1, env_int( "CATA_PERF_FOV_ITERS", 20 ) );
    std::vector<int> sides = { 10, 20, 40, 60, 80, 100, 120 };
    if( const char *v = std::getenv( "CATA_PERF_FOV_SIDES" ) ) {
        sides.clear();
        std::stringstream ss( v );
        std::string tok;
        while( std::getline( ss, tok, ',' ) ) {
            sides.push_back( std::atoi( tok.c_str() ) );
        }
    }
    rng_set_engine_seed( 7 );
    std::unique_ptr<grid_set> out = std::make_unique<grid_set>();
    cast_inputs in;
    const tripoint_bub_ms o( 66, 66, 0 );
    printf( "\n%6s %10s %14s %14s\n", "side", "N", "reference ms", "optimised ms" );
    std::vector<double> lx;
    std::vector<double> lr;
    std::vector<double> lo;
    for( const int side : sides ) {
        for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
            ( *in.transparency )[z].fill( LIGHT_TRANSPARENCY_OPEN_AIR );
            ( *in.floors )[z].fill( z >= OVERMAP_DEPTH );
        }
        for( int x = o.x() - side / 2; x < o.x() + side / 2; ++x ) {
            for( int y = o.y() - side / 2; y < o.y() + side / 2; ++y ) {
                if( x < 0 || y < 0 || x >= MAPSIZE_X || y >= MAPSIZE_Y ) {
                    continue;
                }
                // thin, medium smoke and hot fire values, rarely thick smoke,
                // in 3x3 patches (independent noise per tile makes the cast
                // split into very many spans: minutes per cast at side 120)
                const int r = static_cast<int>( ( ( x / 3 ) * 7919 + ( y / 3 ) * 104729 + side ) % 20 );
                ( *in.transparency )[OVERMAP_DEPTH][x][y] = r == 0 ? LIGHT_TRANSPARENCY_SOLID :
                        LIGHT_TRANSPARENCY_OPEN_AIR * ( r < 8 ? 10.0f : r < 12 ? 0.7f : 1.0f );
            }
        }
        std::vector<double> r_ms;
        std::vector<double> o_ms;
        for( int i = 0; i < iters; ++i ) {
            auto t0 = std::chrono::steady_clock::now();
            run_cast( in, *out, o, vertical_direction::BOTH, true );
            r_ms.push_back( ms_since( t0 ) );
            t0 = std::chrono::steady_clock::now();
            run_cast( in, *out, o, vertical_direction::BOTH, false );
            o_ms.push_back( ms_since( t0 ) );
        }
        printf( "%6d %10d %14.3f %14.3f\n", side, side * side, median( r_ms ), median( o_ms ) );
        fflush( stdout );
        lx.push_back( std::log( static_cast<double>( side * side ) ) );
        lr.push_back( std::log( median( r_ms ) ) );
        lo.push_back( std::log( median( o_ms ) ) );
    }
    const auto slope_of = [&]( const std::vector<double> &ly ) {
        const double n = lx.size();
        double sx = 0;
        double sy = 0;
        double sxx = 0;
        double sxy = 0;
        for( size_t i = 0; i < lx.size(); ++i ) {
            sx += lx[i];
            sy += ly[i];
            sxx += lx[i] * lx[i];
            sxy += lx[i] * ly[i];
        }
        return ( n * sxy - sx * sy ) / ( n * sxx - sx * sx );
    };
    printf( "fitted exponent k: reference %.2f, optimised %.2f\n", slope_of( lr ), slope_of( lo ) );
}

// Profiling aid: CATA_PERF_FOV_CASTS optimised casts of one burning town scene.
TEST_CASE( "perf_fov_fields_cast_loop", "[.][perf][vision]" )
{
    const int casts = std::max( 1, env_int( "CATA_PERF_FOV_CASTS", 500 ) );
    const bool reference = std::getenv( "CATA_PERF_FOV_REF" ) != nullptr;
    rng_set_engine_seed( 99 );
    setup_burning_town();
    map &here = get_map();
    drift_smoke( env_int( "CATA_PERF_FOV_DENSITY", 40 ), 100 );
    here.build_map_cache( 0, true );
    std::unique_ptr<grid_set> out = std::make_unique<grid_set>();
    cast_inputs in;
    capture( in );
    const tripoint_bub_ms o = get_avatar().pos_bub();
    const auto t0 = std::chrono::steady_clock::now();
    for( int i = 0; i < casts; ++i ) {
        run_cast( in, *out, o, vertical_direction::BOTH, reference );
    }
    printf( "\n%s cast: %.3f ms per cast\n", reference ? "reference" : "optimised",
            ms_since( t0 ) / casts );
}
