#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "cata_catch.h"
#include "coordinates.h"
#include "flood_fill.h"
#include "flood_fill_rows.h"
#include "map_scale_constants.h"

// Batch E (tools/perf/MONMOVE_E.md): the word-at-a-time span fill must visit
// exactly what ff::flood_fill_visit_10_connected visits, in the same order.

namespace
{

struct grid {
    // [z][y] rows over x, one per predicate direction
    std::vector<std::array<ff::row_bits, MAPSIZE_Y>> horizontal;
    std::vector<std::array<ff::row_bits, MAPSIZE_Y>> up;
    std::vector<std::array<ff::row_bits, MAPSIZE_Y>> down;
    std::vector<std::array<ff::row_bits, MAPSIZE_Y>> occupied;

    grid() : horizontal( OVERMAP_LAYERS ), up( OVERMAP_LAYERS ), down( OVERMAP_LAYERS ),
        occupied( OVERMAP_LAYERS ) {
        for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                horizontal[z][y].fill( 0 );
                up[z][y].fill( 0 );
                down[z][y].fill( 0 );
                occupied[z][y].fill( 0 );
            }
        }
    }
    bool get( const std::vector<std::array<ff::row_bits, MAPSIZE_Y>> &g,
              const tripoint_bub_ms &p ) const {
        return ff::row_test( g[p.z() + OVERMAP_DEPTH][p.y()], p.x() );
    }
};

struct rows_view {
    const grid &g;
    const ff::row_bits &horizontal( int z, int y ) {
        return g.horizontal[z + OVERMAP_DEPTH][y];
    }
    const ff::row_bits &up( int z, int y ) {
        return g.up[z + OVERMAP_DEPTH][y];
    }
    const ff::row_bits &down( int z, int y ) {
        return g.down[z + OVERMAP_DEPTH][y];
    }
    const ff::row_bits &occupied( int z, int y ) {
        return g.occupied[z + OVERMAP_DEPTH][y];
    }
};

// Levels from mostly open (sky) to mostly solid (rock); walls drawn as lines
// and rectangles so runs, corners and enclosed rooms happen; vertical passage
// in patches.
grid random_grid( std::mt19937 &rng, double occupied_share )
{
    grid g;
    std::uniform_real_distribution<double> u( 0.0, 1.0 );
    std::uniform_int_distribution<int> coord( 0, MAPSIZE_X - 1 );
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        const int zi = z + OVERMAP_DEPTH;
        const double open = z > 0 ? 0.97 : z == 0 ? 0.7 : 0.15;
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            for( int x = 0; x < MAPSIZE_X; ++x ) {
                if( u( rng ) < open ) {
                    ff::row_set( g.horizontal[zi][y], x );
                }
                if( u( rng ) < ( z > 0 ? 0.9 : 0.08 ) ) {
                    ff::row_set( g.up[zi][y], x );
                }
                if( u( rng ) < ( z > 0 ? 0.9 : 0.08 ) ) {
                    ff::row_set( g.down[zi][y], x );
                }
                if( u( rng ) < occupied_share ) {
                    ff::row_set( g.occupied[zi][y], x );
                }
            }
        }
        // walls and rooms
        const int walls = z == 0 ? 60 : z > 0 ? 4 : 10;
        for( int w = 0; w < walls; ++w ) {
            const int x0 = coord( rng );
            const int y0 = coord( rng );
            const int len = 3 + coord( rng ) % 25;
            const bool horiz = u( rng ) < 0.5;
            for( int i = 0; i < len; ++i ) {
                const int x = horiz ? x0 + i : x0;
                const int y = horiz ? y0 : y0 + i;
                if( x < MAPSIZE_X && y < MAPSIZE_Y ) {
                    g.horizontal[zi][y][x >> 6] &= ~( std::uint64_t( 1 ) << ( x & 63 ) );
                }
            }
        }
    }
    return g;
}

std::vector<tripoint_bub_ms> original_order( const grid &g, const tripoint_bub_ms &start,
        bool only_occupied )
{
    std::vector<tripoint_bub_ms> out;
    ff::flood_fill_visit_10_connected( start,
    [&g]( const tripoint_bub_ms & p, int dir ) {
        return dir == 0 ? g.get( g.horizontal, p ) : dir > 0 ? g.get( g.up, p ) : g.get( g.down, p );
    },
    [&]( const tripoint_bub_ms & p ) {
        if( !only_occupied || g.get( g.occupied, p ) ) {
            out.push_back( p );
        }
    } );
    return out;
}

std::vector<tripoint_bub_ms> rows_order( const grid &g, const tripoint_bub_ms &start )
{
    std::vector<tripoint_bub_ms> out;
    rows_view view{ g };
    ff::flood_fill_visit_10_connected_rows( start, view, [&]( const tripoint_bub_ms & p ) {
        out.push_back( p );
    } );
    return out;
}

std::string first_difference( const std::vector<tripoint_bub_ms> &a,
                              const std::vector<tripoint_bub_ms> &b )
{
    for( size_t i = 0; i < std::min( a.size(), b.size() ); ++i ) {
        if( a[i] != b[i] ) {
            return "at " + std::to_string( i ) + ": " + a[i].to_string() + " vs " + b[i].to_string();
        }
    }
    return "lengths " + std::to_string( a.size() ) + " vs " + std::to_string( b.size() );
}

} // namespace

TEST_CASE( "flood_fill_rows_visits_like_the_span_fill", "[monmove_e][reachability]" )
{
    int compared = 0;
    for( unsigned seed = 1; seed <= 12; ++seed ) {
        CAPTURE( seed );
        std::mt19937 rng( seed );
        // every tile occupied: the whole visit order must match
        const grid all = random_grid( rng, 1.0 );
        std::uniform_int_distribution<int> coord( 0, MAPSIZE_X - 1 );
        std::uniform_int_distribution<int> level( -OVERMAP_DEPTH, OVERMAP_HEIGHT );
        for( int s = 0; s < 3; ++s ) {
            const tripoint_bub_ms start( coord( rng ), coord( rng ), s == 0 ? 0 : level( rng ) );
            CAPTURE( start.to_string() );
            const std::vector<tripoint_bub_ms> a = original_order( all, start, false );
            const std::vector<tripoint_bub_ms> b = rows_order( all, start );
            INFO( first_difference( a, b ) );
            CHECK( a == b );
            ++compared;
        }
        // a few occupied tiles, as in the game
        const grid sparse = random_grid( rng, 0.01 );
        for( int s = 0; s < 3; ++s ) {
            const tripoint_bub_ms start( coord( rng ), coord( rng ), s == 0 ? 0 : level( rng ) );
            CAPTURE( start.to_string() );
            const std::vector<tripoint_bub_ms> a = original_order( sparse, start, true );
            const std::vector<tripoint_bub_ms> b = rows_order( sparse, start );
            INFO( first_difference( a, b ) );
            CHECK( a == b );
            ++compared;
        }
    }
    CHECK( compared == 72 );
}

TEST_CASE( "flood_fill_rows_edges", "[monmove_e][reachability]" )
{
    // all open: runs reach both map edges and every level
    std::mt19937 rng( 7 );
    grid g = random_grid( rng, 1.0 );
    for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            ff::row_set_range( g.horizontal[z][y], 0, MAPSIZE_X - 1 );
            ff::row_set_range( g.up[z][y], 0, MAPSIZE_X - 1 );
            ff::row_set_range( g.down[z][y], 0, MAPSIZE_X - 1 );
        }
    }
    for( const tripoint_bub_ms &start : {
             tripoint_bub_ms( 0, 0, 0 ), tripoint_bub_ms( MAPSIZE_X - 1, MAPSIZE_Y - 1, 0 ),
             tripoint_bub_ms( 63, 64, OVERMAP_HEIGHT ), tripoint_bub_ms( 64, 0, -OVERMAP_DEPTH ),
             tripoint_bub_ms( 127, 128, 3 )
         } ) {
        CAPTURE( start.to_string() );
        const std::vector<tripoint_bub_ms> a = original_order( g, start, false );
        const std::vector<tripoint_bub_ms> b = rows_order( g, start );
        INFO( first_difference( a, b ) );
        CHECK( a == b );
    }
}
