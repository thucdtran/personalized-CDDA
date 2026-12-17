// Equivalence tests for the fast scent diffusion path (scent_map::update_fast) against the
// original code kept as scent_map::update_reference (also reachable at runtime through the
// kill switch scent_map::use_reference_update / CATA_SCENT_REFERENCE=1).
//
// Both paths run on identical scent grids over identical maps (walls, doors, windows,
// REDUCE_SCENT terrain and furniture, vehicles with open and closed doors, fields, several
// z-levels) and the resulting integer grids must match exactly, cell for cell, turn after turn.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "cuboid_rectangle.h"
#include "field_type.h"
#include "game.h"
#include "generic_factory.h"
#include "map.h"
#include "map_helpers.h"
#include "map_scale_constants.h"
#include "mapdata.h"
#include "point.h"
#include "scent_map.h"
#include "type_id.h"
#include "units.h"
#include "veh_type.h"
#include "vehicle.h"
#include "vpart_position.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const scenttype_id scent_sc_human( "sc_human" );
static const scenttype_id scent_sc_fetid( "sc_fetid" );

static const vproto_id vehicle_prototype_car( "car" );

namespace
{

class scent_map_probe : public scent_map
{
    public:
        explicit scent_map_probe( const game &g ) : scent_map( g ) {
            reset();
        }
        template<typename T>
        using scent_array = std::array<std::array<T, MAPSIZE_Y>, MAPSIZE_X>;

        scent_array<int> &grid() {
            return grscent;
        }
        const scent_array<int> &grid() const {
            return grscent;
        }
        // The kill switch also selects the original map::scent_blockers loop, so the reference
        // run is entirely the old code and the fast run entirely the new.
        void run_reference( const tripoint_bub_ms &center, map &m ) {
            const bool old = use_reference_update;
            use_reference_update = true;
            update_reference( center, m );
            use_reference_update = old;
        }
        void run_fast( const tripoint_bub_ms &center, map &m ) {
            const bool old = use_reference_update;
            use_reference_update = false;
            update_fast( center, m );
            use_reference_update = old;
        }
};

struct kill_switch_guard {
    bool old = scent_map::use_reference_update;
    ~kill_switch_guard() {
        scent_map::use_reference_update = old;
    }
};

ter_id find_ter( bool want_block, bool want_reduce )
{
    for( const ter_t &t : mapdata::terrain_data.get_all() ) {
        if( t.id.is_null() || t.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ) {
            continue;
        }
        const bool b = t.has_flag( ter_furn_flag::TFLAG_NO_SCENT );
        const bool r = t.has_flag( ter_furn_flag::TFLAG_REDUCE_SCENT );
        if( b == want_block && r == want_reduce ) {
            return t.id.id();
        }
    }
    return ter_id();
}

furn_id find_reduce_furn()
{
    for( const furn_t &f : mapdata::furniture_data.get_all() ) {
        if( !f.id.is_null() && f.has_flag( ter_furn_flag::TFLAG_REDUCE_SCENT ) ) {
            return f.id.id();
        }
    }
    return furn_id();
}

struct palette {
    std::vector<ter_id> ters;
    furn_id reduce_furn;
};

palette make_palette()
{
    palette p;
    p.ters.emplace_back( ter_str_id( "t_floor" ) );
    p.ters.emplace_back( ter_str_id( "t_grass" ) );
    p.ters.emplace_back( ter_str_id( "t_wall" ) );
    p.ters.emplace_back( ter_str_id( "t_door_c" ) );
    p.ters.emplace_back( ter_str_id( "t_door_o" ) );
    p.ters.emplace_back( ter_str_id( "t_window" ) );
    // Whatever the data defines as blocking / reducing, so both branches are exercised even if
    // the ids above change flags.
    p.ters.push_back( find_ter( true, false ) );
    p.ters.push_back( find_ter( false, true ) );
    p.ters.push_back( find_ter( true, true ) );
    p.reduce_furn = find_reduce_furn();
    return p;
}

void paint_level( map &here, const palette &pal, std::mt19937 &rng, int z, int wall_pct )
{
    std::uniform_int_distribution<int> pct( 0, 99 );
    std::uniform_int_distribution<size_t> pick( 0, pal.ters.size() - 1 );
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            const tripoint_bub_ms p( x, y, z );
            ter_id t = ter_str_id( "t_floor" ).id();
            const int r = pct( rng );
            if( r < wall_pct ) {
                t = pal.ters[pick( rng )];
            }
            // A walled base outline every 24 tiles, with door gaps.
            if( ( x % 24 == 3 || y % 24 == 3 ) && pct( rng ) < 85 ) {
                t = ter_str_id( pct( rng ) < 10 ? "t_door_c" : "t_wall" ).id();
            }
            if( t == ter_id() ) {
                t = ter_str_id( "t_floor" ).id();
            }
            here.ter_set( p, t );
            here.furn_set( p, furn_str_id::NULL_ID() );
            if( pal.reduce_furn && pct( rng ) < 4 ) {
                here.furn_set( p, pal.reduce_furn );
            }
            if( pct( rng ) < 2 ) {
                here.add_field( p, pct( rng ) < 50 ? field_fd_fire : field_fd_smoke, 1 );
            }
        }
    }
}

enum class scent_pattern { zero, point, trail, sparse, dense, negative, edge };

void fill_scent( scent_map_probe::scent_array<int> &g, scent_pattern pat, std::mt19937 &rng,
                 const tripoint_bub_ms &center )
{
    for( auto &col : g ) {
        col.fill( 0 );
    }
    std::uniform_int_distribution<int> coord( 0, MAPSIZE_X - 1 );
    std::uniform_int_distribution<int> val( 1, 3000 );
    switch( pat ) {
        case scent_pattern::zero:
            break;
        case scent_pattern::point:
            g[center.x()][center.y()] = 500;
            break;
        case scent_pattern::trail:
            for( int i = -30; i <= 30; ++i ) {
                g[center.x() + i][center.y() + i / 2] = 500 - std::abs( i ) * 5;
            }
            break;
        case scent_pattern::sparse:
            for( int i = 0; i < 60; ++i ) {
                g[coord( rng )][coord( rng )] = val( rng );
            }
            break;
        case scent_pattern::dense:
            for( auto &col : g ) {
                for( int &v : col ) {
                    v = val( rng ) % 700;
                }
            }
            break;
        case scent_pattern::negative: {
            // Not produced by the game, but update() must agree for any input it can be given.
            std::uniform_int_distribution<int> sv( -2000, 2000 );
            for( auto &col : g ) {
                for( int &v : col ) {
                    v = sv( rng ) / 3;
                }
            }
            break;
        }
        case scent_pattern::edge: {
            // Scent only just outside / on the border of the 81x81 window.
            const int r = 40;
            for( int i = -r - 1; i <= r + 1; ++i ) {
                g[center.x() - r - 1][center.y() + i] = 300;
                g[center.x() + r + 1][center.y() + i] = 200;
                g[center.x() + i][center.y() - r - 1] = 100;
                g[center.x() + i][center.y() + r] = 50;
            }
            if( center.x() - r - 2 >= 0 ) {
                g[center.x() - r - 2][center.y()] = 999; // never read by either path
            }
            break;
        }
    }
}

int count_mismatches( const scent_map_probe &a, const scent_map_probe &b, std::string &first )
{
    int bad = 0;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            if( a.grid()[x][y] != b.grid()[x][y] ) {
                if( bad == 0 ) {
                    first = "(" + std::to_string( x ) + "," + std::to_string( y ) + ") reference " +
                            std::to_string( a.grid()[x][y] ) + " fast " + std::to_string( b.grid()[x][y] );
                }
                ++bad;
            }
        }
    }
    return bad;
}

} // namespace

TEST_CASE( "scent_update_fast_matches_reference", "[scent]" )
{
    map &here = get_map();
    clear_map( -2, 2 );
    const on_out_of_scope restore_z( [&here]() {
        here.vertical_shift( 0 );
        clear_map( -2, 2 );
    } );

    const palette pal = make_palette();
    REQUIRE( ter_str_id( "t_wall" )->has_flag( ter_furn_flag::TFLAG_NO_SCENT ) );
    REQUIRE( pal.ters[pal.ters.size() - 3] != ter_id() );
    REQUIRE( pal.ters[pal.ters.size() - 2] != ter_id() );
    REQUIRE( pal.reduce_furn );

    std::mt19937 rng( 0x5ce47 );
    // Different terrain on each z-level so a z mix-up would show.
    for( int z = -1; z <= 1; ++z ) {
        paint_level( here, pal, rng, z, 8 + 10 * ( z + 1 ) );
    }

    // Vehicles: one with doors open, one closed, on z 0; one on z 1 (scent_blockers looks at
    // vehicles on every z-level, and the fast path must reproduce whatever it does).
    std::vector<vehicle *> vehs;
    for( const tripoint_bub_ms &vp : {
             tripoint_bub_ms( 60, 60, 0 ), tripoint_bub_ms( 75, 50, 0 ), tripoint_bub_ms( 50, 75, 1 )
         } ) {
        for( int dx = -8; dx <= 8; ++dx ) {
            for( int dy = -8; dy <= 8; ++dy ) {
                here.ter_set( vp + point( dx, dy ), ter_str_id( "t_pavement" ) );
                here.furn_set( vp + point( dx, dy ), furn_str_id::NULL_ID() );
            }
        }
        vehicle *v = here.add_vehicle( vehicle_prototype_car, vp, 0_degrees, 0, veh_spawn_status::UNDAMAGED );
        REQUIRE( v != nullptr );
        vehs.push_back( v );
    }
    for( const vpart_reference &vp : vehs[0]->get_avail_parts( "OPENABLE" ) ) {
        vehs[0]->open( here, vp.part_index() );
    }

    const std::array<scent_pattern, 7> patterns = { {
            scent_pattern::zero, scent_pattern::point, scent_pattern::trail, scent_pattern::sparse,
            scent_pattern::dense, scent_pattern::negative, scent_pattern::edge
        }
    };

    int compared_cells = 0;
    int compared_turns = 0;
    for( int z : {
             0, 1, -1
         } ) {
        here.vertical_shift( z );
        REQUIRE( here.get_abs_sub().z() == z );
        for( const point &c : {
                 point( MAPSIZE_X / 2, MAPSIZE_Y / 2 ), point( 45, 70 ), point( 80, 41 ), point( 41, 41 ),
                 point( MAPSIZE_X - 42, MAPSIZE_Y - 42 )
             } ) {
            const tripoint_bub_ms center( c.x, c.y, z );
            for( scent_pattern pat : patterns ) {
                CAPTURE( z, c.x, c.y, static_cast<int>( pat ) );
                scent_map_probe ref( *g );
                scent_map_probe fast( *g );
                fill_scent( ref.grid(), pat, rng, center );
                fast.grid() = ref.grid();
                for( int turn = 0; turn < 60; ++turn ) {
                    CAPTURE( turn );
                    // Player-like scent source that wanders, so the non-zero box moves and grows.
                    if( pat != scent_pattern::zero && turn % 3 == 0 ) {
                        const tripoint_bub_ms src = center + point( ( turn * 7 ) % 21 - 10, ( turn * 5 ) % 15 - 7 );
                        ref.set_unsafe( src, 500, turn % 2 ? scent_sc_human : scent_sc_fetid );
                        fast.set_unsafe( src, 500, turn % 2 ? scent_sc_human : scent_sc_fetid );
                    }
                    if( turn == 30 ) {
                        // Terrain changes between turns: a wall is knocked down, a door opens.
                        here.ter_set( center + point( 1, 0 ), ter_str_id( "t_floor" ) );
                        here.ter_set( center + point( -2, 1 ), ter_str_id( "t_door_o" ) );
                        here.ter_set( center + point( 3, 3 ), ter_str_id( "t_wall" ) );
                    }
                    ref.run_reference( center, here );
                    fast.run_fast( center, here );
                    std::string first;
                    const int bad = count_mismatches( ref, fast, first );
                    CAPTURE( first );
                    REQUIRE( bad == 0 );
                    REQUIRE( ref.get_type() == fast.get_type() );
                    compared_cells += MAPSIZE_X * MAPSIZE_Y;
                    ++compared_turns;
                }
            }
        }
    }
    CHECK( compared_turns == 3 * 5 * 7 * 60 );
    CHECK( compared_cells > 0 );
}

TEST_CASE( "scent_blockers_fast_matches_reference", "[scent]" )
{
    // map::scent_blockers memoises flag lookups per terrain/furniture type unless the kill
    // switch is set; both must produce the same flags for every tile on every z-level.
    map &here = get_map();
    clear_map( -2, 2 );
    const on_out_of_scope cleanup( [&here]() {
        here.vertical_shift( 0 );
        clear_map( -2, 2 );
    } );
    const kill_switch_guard guard;
    const palette pal = make_palette();
    std::mt19937 rng( 777 );
    for( int z = -1; z <= 1; ++z ) {
        paint_level( here, pal, rng, z, 40 );
    }
    const tripoint_bub_ms vp( 66, 66, 0 );
    for( int dx = -8; dx <= 8; ++dx ) {
        for( int dy = -8; dy <= 8; ++dy ) {
            here.ter_set( vp + point( dx, dy ), ter_str_id( "t_pavement" ) );
            here.furn_set( vp + point( dx, dy ), furn_str_id::NULL_ID() );
        }
    }
    REQUIRE( here.add_vehicle( vehicle_prototype_car, vp, 0_degrees, 0,
                               veh_spawn_status::UNDAMAGED ) != nullptr );

    using flags = std::array<std::array<bool, MAPSIZE_X>, MAPSIZE_Y>;
    int blocked = 0;
    int reduced = 0;
    for( int z = -1; z <= 1; ++z ) {
        here.vertical_shift( z );
        for( const half_open_rectangle<point> &r : {
                 half_open_rectangle<point>( point( 0, 0 ), point( MAPSIZE_X, MAPSIZE_Y ) ),
                 half_open_rectangle<point>( point( 25, 31 ), point( 107, 113 ) ),
                 half_open_rectangle<point>( point( 60, 60 ), point( 61, 75 ) )
             } ) {
            flags blk_ref;
            flags red_ref;
            flags blk_fast;
            flags red_fast;
            for( flags *f : {
                     &blk_ref, &red_ref, &blk_fast, &red_fast
                 } ) {
                for( auto &col : *f ) {
                    col.fill( false );
                }
            }
            const point_bub_ms lo( r.p_min );
            const point_bub_ms hi( r.p_max - point( 1, 1 ) );
            scent_map::use_reference_update = true;
            here.scent_blockers( blk_ref, red_ref, lo, hi );
            scent_map::use_reference_update = false;
            here.scent_blockers( blk_fast, red_fast, lo, hi );
            CAPTURE( z, r.p_min, r.p_max );
            CHECK( blk_ref == blk_fast );
            CHECK( red_ref == red_fast );
            for( int x = 0; x < MAPSIZE_X; ++x ) {
                for( int y = 0; y < MAPSIZE_Y; ++y ) {
                    blocked += blk_ref[x][y];
                    reduced += red_ref[x][y];
                }
            }
        }
    }
    // The map must actually exercise both flags.
    CHECK( blocked > 1000 );
    CHECK( reduced > 100 );
}

TEST_CASE( "scent_update_kill_switch_matches", "[scent]" )
{
    // Same comparison through the public update(), including its "player has not moved for
    // 1000 turns" early-out, toggling the kill switch.
    map &here = get_map();
    clear_map( -2, 2 );
    const on_out_of_scope cleanup( []() {
        clear_map( -2, 2 );
    } );
    const kill_switch_guard guard;
    const palette pal = make_palette();
    std::mt19937 rng( 1234 );
    paint_level( here, pal, rng, 0, 15 );

    const time_point start = calendar::turn;
    const on_out_of_scope restore_turn( [start]() {
        calendar::turn = start;
    } );

    scent_map_probe ref( *g );
    scent_map_probe fast( *g );
    const tripoint_bub_ms center( MAPSIZE_X / 2, MAPSIZE_Y / 2, 0 );
    for( int turn = 0; turn < 1100; ++turn ) {
        const tripoint_bub_ms pos = turn < 50 ? center + point( turn % 9 - 4, turn % 5 - 2 ) : center;
        ref.set( pos, 500, scent_sc_human );
        fast.set( pos, 500, scent_sc_human );
        scent_map::use_reference_update = true;
        ref.update( pos, here );
        scent_map::use_reference_update = false;
        fast.update( pos, here );
        if( turn % 50 == 0 || turn > 1040 ) {
            std::string first;
            CAPTURE( turn );
            const int bad = count_mismatches( ref, fast, first );
            CAPTURE( first );
            REQUIRE( bad == 0 );
        }
        calendar::turn += 1_turns;
    }
    std::string first;
    CHECK( count_mismatches( ref, fast, first ) == 0 );
    CHECK( ref.serialize() == fast.serialize() );
}

// Timing of scent_map::update, reference vs fast path, on synthetic maps.
// ./tests/cata_test "[perf][scent]"   (hidden; CATA_PERF_SCENT_ITERS to change the count)
TEST_CASE( "perf_scent_update", "[.][perf][scent]" )
{
    map &here = get_map();
    clear_map( -2, 2 );
    const on_out_of_scope cleanup( []() {
        clear_map( -2, 2 );
    } );
    const palette pal = make_palette();
    int iters = 2000;
    if( const char *v = std::getenv( "CATA_PERF_SCENT_ITERS" ) ) {
        iters = std::max( 1, std::atoi( v ) );
    }
    const tripoint_bub_ms center( MAPSIZE_X / 2, MAPSIZE_Y / 2, 0 );

    struct scenario {
        const char *name;
        int wall_pct;
        int cars;
        int warmup;      // turns of diffusion with a wandering player before timing
        bool saturate;   // fill the whole window with scent (long stay / many sources)
    };
    const std::array<scenario, 5> scenarios = { {
            { "open_field_fresh", 0, 0, 0, false },
            { "open_field_walked_300", 0, 0, 300, false },
            { "walled_base_walked_300", 15, 0, 300, false },
            { "walled_base_cars_saturated", 15, 12, 50, true },
            { "open_field_saturated", 0, 0, 50, true },
        }
    };
    std::mt19937 rng( 42 );
    for( const scenario &sc : scenarios ) {
        clear_map( -2, 2 );
        paint_level( here, pal, rng, 0, sc.wall_pct );
        for( int i = 0; i < sc.cars; ++i ) {
            const tripoint_bub_ms vp( 30 + ( i % 4 ) * 20, 30 + ( i / 4 ) * 25, 0 );
            for( int dx = -8; dx <= 8; ++dx ) {
                for( int dy = -8; dy <= 8; ++dy ) {
                    here.ter_set( vp + point( dx, dy ), ter_str_id( "t_pavement" ) );
                    here.furn_set( vp + point( dx, dy ), furn_str_id::NULL_ID() );
                }
            }
            here.add_vehicle( vehicle_prototype_car, vp, 0_degrees, 0, veh_spawn_status::UNDAMAGED );
        }
        scent_map_probe base( *g );
        if( sc.saturate ) {
            for( auto &col : base.grid() ) {
                col.fill( 400 );
            }
        }
        auto walk = [&]( int turn ) {
            return center + point( ( turn / 4 ) % 21 - 10, ( turn / 6 ) % 11 - 5 );
        };
        for( int t = 0; t < sc.warmup; ++t ) {
            base.set_unsafe( walk( t ), 500 );
            base.run_reference( walk( t ), here );
        }
        for( int pass = 0; pass < 2; ++pass ) {
            const bool fast_path = pass == 1;
            scent_map_probe sm( *g );
            sm.grid() = base.grid();
            const auto t0 = std::chrono::steady_clock::now();
            for( int t = 0; t < iters; ++t ) {
                const tripoint_bub_ms p = walk( sc.warmup + t );
                sm.set_unsafe( p, 500 );
                if( fast_path ) {
                    sm.run_fast( p, here );
                } else {
                    sm.run_reference( p, here );
                }
            }
            const auto t1 = std::chrono::steady_clock::now();
            const double us = std::chrono::duration<double, std::micro>( t1 - t0 ).count() / iters;
            printf( "scent.update %-28s %-9s %8.2f us/turn\n", sc.name, fast_path ? "fast" : "reference",
                    us );
        }
    }
}
