#include <array>
#include <bitset>
#include <string>
#include <vector>

#include "cata_catch.h"
#include "coordinates.h"
#include "flood_fill.h"
#include "map_scale_constants.h"
#include "rng.h"

namespace
{

using grid = std::vector<std::array<std::bitset<MAPSIZE_X>, MAPSIZE_Y>>;

struct random_tiles {
    grid open_tiles = grid( OVERMAP_LAYERS );
    grid enterable_up = grid( OVERMAP_LAYERS );
    grid enterable_down = grid( OVERMAP_LAYERS );
    grid interesting = grid( OVERMAP_LAYERS );
    using rows = std::vector<std::array<ff::tile_row, MAPSIZE_Y>>;
    rows open_rows = rows( OVERMAP_LAYERS );
    rows interesting_rows = rows( OVERMAP_LAYERS );

    random_tiles( const int open_percent, const int enterable_percent ) {
        for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                for( int x = 0; x < MAPSIZE_X; ++x ) {
                    open_tiles[z][y][x] = x_in_y( open_percent, 100 );
                    enterable_up[z][y][x] = x_in_y( enterable_percent, 100 );
                    enterable_down[z][y][x] = x_in_y( enterable_percent, 100 );
                    interesting[z][y][x] = one_in( 3 );
                }
                open_rows[z][y] = to_row( open_tiles[z][y] );
                interesting_rows[z][y] = to_row( interesting[z][y] );
            }
        }
    }

    static ff::tile_row to_row( const std::bitset<MAPSIZE_X> &bits ) {
        ff::tile_row ret;
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            if( bits[x] ) {
                ret.set( x );
            }
        }
        return ret;
    }
    bool operator()( const tripoint_bub_ms &p, const int dz ) const {
        const grid &g = dz == 0 ? open_tiles : dz > 0 ? enterable_up : enterable_down;
        return g[p.z() + OVERMAP_DEPTH][p.y()][p.x()];
    }
    const ff::tile_row &open( const int y, const int z ) const {
        return open_rows[z + OVERMAP_DEPTH][y];
    }
    ff::tile_row enterable( const int y, const int z, const int dz ) const {
        return to_row( ( dz > 0 ? enterable_up : enterable_down )[z + OVERMAP_DEPTH][y] );
    }
    const ff::tile_row &of_interest( const int y, const int z ) const {
        return interesting_rows[z + OVERMAP_DEPTH][y];
    }
};

} // namespace

// Monsters choose among equals by the order in which the fill finds them.
TEST_CASE( "flood_fill_by_rows_visits_the_same_tiles_in_the_same_order", "[flood_fill]" )
{
    const int open_percent = GENERATE( 35, 60, 75, 90, 99, 100 );
    const int enterable_percent = GENERATE( 0, 2, 50 );
    CAPTURE( open_percent, enterable_percent );
    random_tiles tiles( open_percent, enterable_percent );
    const std::vector<tripoint_bub_ms> origins = {
        { 66, 66, 0 }, { 0, 0, 0 }, { MAPSIZE_X - 1, MAPSIZE_Y - 1, OVERMAP_HEIGHT },
        { 64, 0, -OVERMAP_DEPTH }, { 63, MAPSIZE_Y - 1, 3 }
    };
    for( const tripoint_bub_ms &origin : origins ) {
        CAPTURE( origin );
        std::vector<tripoint_bub_ms> expected;
        ff::flood_fill_visit_10_connected( origin, tiles, [&]( const tripoint_bub_ms & p ) {
            if( tiles.interesting[p.z() + OVERMAP_DEPTH][p.y()][p.x()] ) {
                expected.push_back( p );
            }
        } );
        std::vector<tripoint_bub_ms> found;
        ff::flood_fill_visit_10_connected_rows( origin, tiles, [&]( const tripoint_bub_ms & p ) {
            found.push_back( p );
        } );
        CHECK( found.size() == expected.size() );
        CHECK( ( found == expected ) );
    }
}
