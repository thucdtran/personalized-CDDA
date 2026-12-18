#pragma once
#ifndef CATA_SRC_FLOOD_FILL_ROWS_H
#define CATA_SRC_FLOOD_FILL_ROWS_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "coordinates.h"
#include "flood_fill.h"
#include "map_scale_constants.h"

// Personal fork, batch E (tools/perf/MONMOVE_E.md): ff::flood_fill_visit_10_connected
// with its predicate given as rows of bits, so each run of tiles is found
// with a few word operations instead of one call per tile.
//
// It is the same algorithm, step for step: the same span stacks, the same
// spans pushed in the same order with the same clamping (ff::add_span), the
// same choice of level when a stack runs dry, and the visitor called for the
// same tiles in the same order (leftward runs right to left, rightward runs
// left to right). The only difference is that the visitor is called only on
// tiles marked in `occupied`; for the reachability flood every other call
// returns at once. tests/flood_fill_rows_test.cpp compares the two on random
// grids, every visited tile in order.
// The switch's default (creature_tracker.cpp: reachability_rows,
// CATA_REACHABILITY_ROWS). EXPERIMENTAL: off on this branch.
constexpr bool reachability_rows_default = false;

namespace ff
{
constexpr int row_words = ( MAPSIZE_X + 63 ) / 64;
// bit x of a row is tile x; bits from MAPSIZE_X up are always 0
using row_bits = std::array<std::uint64_t, row_words>;

inline bool row_test( const row_bits &r, int x )
{
    return x >= 0 && x < MAPSIZE_X && ( ( r[x >> 6] >> ( x & 63 ) ) & 1 );
}

inline void row_set( row_bits &r, int x )
{
    r[x >> 6] |= std::uint64_t( 1 ) << ( x & 63 );
}

// bits [a, b] set (0 <= a <= b < MAPSIZE_X)
inline void row_set_range( row_bits &r, int a, int b )
{
    for( int w = a >> 6; w <= ( b >> 6 ); ++w ) {
        const int lo = std::max( a, w * 64 ) - w * 64;
        const int hi = std::min( b, w * 64 + 63 ) - w * 64;
        const std::uint64_t m = ( hi == 63 ? ~std::uint64_t( 0 ) : ( ( std::uint64_t( 1 ) << ( hi + 1 ) ) - 1 ) ) &
                                ~( ( std::uint64_t( 1 ) << lo ) - 1 );
        r[w] |= m;
    }
}

// The first x >= from (from >= 0) whose bit in `pass & ~block` is 0, or
// MAPSIZE_X when there is none below it.
inline int row_first_stop( const row_bits &pass, const row_bits &block, int from )
{
    if( from >= MAPSIZE_X ) {
        return from;
    }
    int w = from >> 6;
    std::uint64_t zeros = ~( pass[w] & ~block[w] ) & ~( ( std::uint64_t( 1 ) << ( from & 63 ) ) - 1 );
    while( zeros == 0 ) {
        if( ++w == row_words ) {
            return MAPSIZE_X;
        }
        zeros = ~( pass[w] & ~block[w] );
    }
    return std::min( w * 64 + __builtin_ctzll( zeros ), MAPSIZE_X );
}

// The last x < before (before <= MAPSIZE_X) whose bit in `pass & ~block` is
// 0, or -1.
inline int row_last_stop( const row_bits &pass, const row_bits &block, int before )
{
    int x = before - 1;
    if( x < 0 ) {
        return -1;
    }
    int w = x >> 6;
    const int b = x & 63;
    std::uint64_t zeros = ~( pass[w] & ~block[w] ) & ( b == 63 ? ~std::uint64_t( 0 ) :
                          ( ( std::uint64_t( 1 ) << ( b + 1 ) ) - 1 ) );
    while( zeros == 0 ) {
        if( --w < 0 ) {
            return -1;
        }
        zeros = ~( pass[w] & ~block[w] );
    }
    return w * 64 + 63 - __builtin_clzll( zeros );
}

// The first x >= from whose bit in `pass & ~block` is 1, or MAPSIZE_X.
inline int row_first_pass( const row_bits &pass, const row_bits &block, int from )
{
    if( from >= MAPSIZE_X ) {
        return MAPSIZE_X;
    }
    int w = from >> 6;
    std::uint64_t ones = pass[w] & ~block[w] & ~( ( std::uint64_t( 1 ) << ( from & 63 ) ) - 1 );
    while( ones == 0 ) {
        if( ++w == row_words ) {
            return MAPSIZE_X;
        }
        ones = pass[w] & ~block[w];
    }
    return std::min( w * 64 + __builtin_ctzll( ones ), MAPSIZE_X );
}

// The first x >= from whose bit is 1, or MAPSIZE_X.
inline int row_first_one( const row_bits &r, int from )
{
    if( from >= MAPSIZE_X ) {
        return MAPSIZE_X;
    }
    int w = from >> 6;
    std::uint64_t ones = r[w] & ~( ( std::uint64_t( 1 ) << ( from & 63 ) ) - 1 );
    while( ones == 0 ) {
        if( ++w == row_words ) {
            return MAPSIZE_X;
        }
        ones = r[w];
    }
    return std::min( w * 64 + __builtin_ctzll( ones ), MAPSIZE_X );
}

// Rows: an object with
//   const row_bits &horizontal( int z, int y );  // predicate( loc, 0 )
//   const row_bits &up( int z, int y );          // predicate( loc, 1 )
//   const row_bits &down( int z, int y );        // predicate( loc, -1 )
//   const row_bits &occupied( int z, int y );    // where visitor() matters
// z is the level (-OVERMAP_DEPTH..OVERMAP_HEIGHT).
template<typename Rows, typename UnaryVisitor>
void flood_fill_visit_10_connected_rows( const tripoint_bub_ms &starting_point, Rows &rows,
        UnaryVisitor visitor )
{
    // [z][y], bits over x, as visited[z][y][x] in the original
    std::vector<std::array<row_bits, MAPSIZE_Y>> visited( OVERMAP_LAYERS );
    std::vector<std::array<row_bits, MAPSIZE_Y>> visited_vertically( OVERMAP_LAYERS );
    for( int z = 0; z < OVERMAP_LAYERS; ++z ) {
        for( row_bits &r : visited[z] ) {
            r.fill( 0 );
        }
        for( row_bits &r : visited_vertically[z] ) {
            r.fill( 0 );
        }
    }
    std::array<std::vector<span>, OVERMAP_LAYERS> spans_to_process;
    int current_z = starting_point.z();
    add_span( spans_to_process[current_z + OVERMAP_DEPTH], starting_point.x(), starting_point.x(),
              starting_point.y(), 1, starting_point.z(), 0 );
    add_span( spans_to_process[current_z + OVERMAP_DEPTH], starting_point.x(), starting_point.x(),
              starting_point.y() - 1, -1, starting_point.z(), 0 );
    // visitor() on the occupied tiles of [a, b], left to right or right to left
    const auto visit_range = [&]( int z, int y, int a, int b, bool leftward ) {
        const row_bits &occ = rows.occupied( z, y );
        if( leftward ) {
            for( int x = b; x >= a; ) {
                // the last occupied bit <= x
                const int w = x >> 6;
                const int bit = x & 63;
                std::uint64_t m = occ[w] & ( bit == 63 ? ~std::uint64_t( 0 ) : ( ( std::uint64_t( 1 ) << ( bit + 1 ) ) - 1 ) );
                if( m == 0 ) {
                    x = w * 64 - 1;
                    continue;
                }
                const int found = w * 64 + 63 - __builtin_clzll( m );
                if( found < a ) {
                    break;
                }
                visitor( tripoint_bub_ms( found, y, z ) );
                x = found - 1;
            }
        } else {
            for( int x = row_first_one( occ, a ); x <= b; x = row_first_one( occ, x + 1 ) ) {
                visitor( tripoint_bub_ms( x, y, z ) );
            }
        }
    };
    while( true ) {
        span current_span;
        if( !spans_to_process[current_z + OVERMAP_DEPTH].empty() ) {
            current_span = spans_to_process[current_z + OVERMAP_DEPTH].back();
            spans_to_process[current_z + OVERMAP_DEPTH].pop_back();
        } else {
            for( current_z = OVERMAP_HEIGHT; current_z >= -OVERMAP_DEPTH; current_z-- ) {
                if( !spans_to_process[current_z + OVERMAP_DEPTH].empty() ) {
                    current_span = spans_to_process[current_z + OVERMAP_DEPTH].back();
                    spans_to_process[current_z + OVERMAP_DEPTH].pop_back();
                    break;
                }
            }
            if( current_z < -OVERMAP_DEPTH ) {
                break;
            }
        }
        const int sz = current_span.z;
        const int sy = current_span.y;
        const int start_x = current_span.startX;
        const int end_x = current_span.endX;
        if( current_span.dz != 0 ) {
            // the tiles of [startX, endX] passing the vertical check, not yet
            // visited vertically; each maximal run becomes two spans
            row_bits &done = visited_vertically[sz + OVERMAP_DEPTH][sy];
            const row_bits &pass = current_span.dz > 0 ? rows.up( sz, sy ) : rows.down( sz, sy );
            int x = start_x;
            while( x <= end_x ) {
                // the next tile that passes, then the end of its run
                const int a = row_first_pass( pass, done, x );
                if( a > end_x ) {
                    break;
                }
                const int b = std::min( row_first_stop( pass, done, a ), end_x + 1 ) - 1;
                row_set_range( done, a, b );
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], a, b, sy, 1, sz, 0 );
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], a, b, sy - 1, -1, sz, 0 );
                x = b + 1;
            }
            continue;
        }

        row_bits &seen = visited[sz + OVERMAP_DEPTH][sy];
        const row_bits &pass = rows.horizontal( sz, sy );
        const int dy = current_span.dy;
        int furthest_x = start_x;
        // Scan to the left of the leftmost point in the current span.
        if( row_test( pass, start_x ) && !row_test( seen, start_x ) ) {
            const int left = row_last_stop( pass, seen, start_x ) + 1;
            if( left < start_x ) {
                visit_range( sz, sy, left, start_x - 1, true );
                row_set_range( seen, left, start_x - 1 );
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], left - 1, start_x - 1,
                          sy - dy, -dy, sz, 0 );
            }
            furthest_x = left;
        }
        int x = start_x;
        // Scan the span itself, running off the edge to the right if possible.
        while( x <= end_x ) {
            if( x == furthest_x && !( row_test( pass, x ) && !row_test( seen, x ) ) ) {
                // The original steps on one tile at a time here (past tiles that
                // fail the test, then past visited ones), pushing nothing, until
                // a tile it can visit or the end of the span: go there at once.
                const int next = row_first_pass( pass, seen, x + 1 );
                if( next > end_x ) {
                    break;
                }
                x = next;
                furthest_x = next;
            }
            const int stop = row_first_stop( pass, seen, x );
            if( stop > x ) {
                visit_range( sz, sy, x, stop - 1, false );
                row_set_range( seen, x, stop - 1 );
                x = stop;
            }
            if( x > furthest_x ) {
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], furthest_x - 1, x,
                          sy + dy, dy, sz, 0 );
                if( current_z + 1 < OVERMAP_HEIGHT ) {
                    add_span( spans_to_process[current_z + OVERMAP_DEPTH + 1], furthest_x, x - 1,
                              sy, 0, sz + 1, 1 );
                }
                if( current_z - 1 >= -OVERMAP_DEPTH ) {
                    add_span( spans_to_process[current_z + OVERMAP_DEPTH - 1], furthest_x, x - 1,
                              sy, 0, sz - 1, -1 );
                }
            }
            if( x - 1 > end_x ) {
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], end_x + 1, x,
                          sy - dy, -dy, sz, 0 );
            }
            ++x;
            // Scan past any unvisitable tiles up to the end of the current span.
            if( x < end_x ) {
                x = std::min( row_first_one( pass, x ), end_x );
            }
            furthest_x = x;
        }
    }
}
} // namespace ff

#endif // CATA_SRC_FLOOD_FILL_ROWS_H
