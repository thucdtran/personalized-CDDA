#pragma once
#ifndef CATA_SRC_FLOOD_FILL_H
#define CATA_SRC_FLOOD_FILL_H

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <queue>
#include <vector>
#include <unordered_set>

#include "cata_utility.h"
#include "coordinates.h"
#include "coords_fwd.h"
#include "map_scale_constants.h"
#include "point.h"

namespace ff
{
/**
* Given a starting point, flood fill out to the 4-connected points, applying the provided predicate
* to determine if a given point should be added to the collection of flood-filled points, and then
* return that collection.
* @param starting_point starting point of the flood fill. No assumptions made about if it will satisfy
* the predicate.
* @param visited externally provided set of points that have already been designated as visited which
* will be updated by this call.
* @param predicate UnaryPredicate that will be provided with a point for evaluation as to whether or
* not the point should be filled.
*/
template<template <typename...> typename Container, typename Point, typename UnaryPredicate>
Container<Point> point_flood_fill_4_connected( const Point &starting_point,
        std::unordered_set<Point> &visited, UnaryPredicate predicate )
{
    Container<Point> filled_points;
    std::queue<Point> to_check;
    to_check.push( starting_point );
    while( !to_check.empty() ) {
        const Point current_point = to_check.front();
        to_check.pop();

        if( visited.find( current_point ) != visited.end() ) {
            continue;
        }

        visited.emplace( current_point );

        if( predicate( current_point ) ) {
            if constexpr( std::is_same_v<Container<Point>, std::vector<Point>> ) {
                filled_points.emplace_back( current_point );
            } else {
                filled_points.emplace( current_point );
            }
            to_check.push( current_point + point::south );
            to_check.push( current_point + point::north );
            to_check.push( current_point + point::east );
            to_check.push( current_point + point::west );
        }
    }

    return filled_points;
}

struct span {
    span() : startX( 0 ), endX( 0 ), y( 0 ), dy( 0 ), z( 0 ),
        dz( 0 ) {}
    span( uint8_t p_startX, uint8_t p_endX, uint8_t p_y, int8_t p_dy, int8_t p_z,
          int8_t p_dz ) : startX( p_startX ), endX( p_endX ), y( p_y ), dy( p_dy ), z( p_z ),
        dz( p_dz ) {}

    uint8_t startX;
    uint8_t endX;
    uint8_t y;
    int8_t dy;
    int8_t z;
    int8_t dz;
};

inline void add_span( std::vector<span> &spans, int startX, int endX,
                      int y, int dy, int z, int dz )
{
    const int clamped_z = clamp<int8_t>( z, -OVERMAP_DEPTH, OVERMAP_HEIGHT );
    spans.emplace_back( std::max( startX, 0 ), std::min( endX, MAPSIZE_X - 1 ),
                        clamp( y, 0, MAPSIZE_Y - 1 ), dy, clamped_z, dz );
}


template<typename UnaryPredicate, typename UnaryVisitor>
void flood_fill_visit_10_connected( const tripoint_bub_ms &starting_point, UnaryPredicate predicate,
                                    UnaryVisitor visitor )
{
    std::array<std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X>, OVERMAP_LAYERS> visited;
    std::array<std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X>, OVERMAP_LAYERS> visited_vertically;
    std::array<std::vector<span>, OVERMAP_LAYERS> spans_to_process;
    int current_z = starting_point.z();
    add_span( spans_to_process[current_z + OVERMAP_DEPTH], starting_point.x(), starting_point.x(),
              starting_point.y(), 1, starting_point.z(), 0 );
    add_span( spans_to_process[current_z + OVERMAP_DEPTH], starting_point.x(), starting_point.x(),
              starting_point.y() - 1, -1, starting_point.z(), 0 );
    auto check = [&predicate, &visited]( const tripoint_bub_ms loc, int dir ) {
        return loc.z() >= -OVERMAP_DEPTH && loc.z() <= OVERMAP_HEIGHT &&
               loc.y() >= 0 && loc.y() < MAPSIZE_Y &&
               loc.x() >= 0 && loc.x() < MAPSIZE_X &&
               !visited[loc.z() + OVERMAP_DEPTH][loc.y()][loc.x()] && predicate( loc, dir );
    };
    auto check_vertical = [&predicate, &visited_vertically]( const tripoint_bub_ms loc,
    int dir ) {
        return loc.z() >= -OVERMAP_DEPTH && loc.z() <= OVERMAP_HEIGHT &&
               loc.y() >= 0 && loc.y() < MAPSIZE_Y &&
               loc.x() >= 0 && loc.x() < MAPSIZE_X &&
               !visited_vertically[loc.z() + OVERMAP_DEPTH][loc.y()][loc.x()] && predicate( loc, dir );
    };
    while( true ) {
        struct span current_span;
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
        tripoint_bub_ms current_point{ static_cast<int>( current_span.startX ), static_cast <int>( current_span.y ), static_cast<int>( current_span.z ) };
        // Special handling for spans with a vertical offset.
        if( current_span.dz != 0 ) {
            bool span_found = false;
            struct span new_span {
                current_span.startX, current_span.endX, current_span.y, current_span.dy, current_span.z, 0
            };
            // Iterate over tiles in the span, adding to new span as long as check passes.
            while( current_point.x() <= current_span.endX ) {
                if( check_vertical( current_point, current_span.dz ) ) {
                    span_found = true;
                    new_span.endX = current_point.x();
                    visited_vertically[current_point.z() + OVERMAP_DEPTH][current_point.y()].set( current_point.x() );
                } else {
                    if( span_found ) {
                        add_span( spans_to_process[current_z + OVERMAP_DEPTH], new_span.startX, new_span.endX,
                                  new_span.y, 1, current_point.z(), 0 );
                        add_span( spans_to_process[current_z + OVERMAP_DEPTH], new_span.startX, new_span.endX,
                                  new_span.y - 1, -1, current_point.z(), 0 );
                    }
                    new_span.startX = current_point.x() + 1;
                    span_found = false;
                }
                current_point.x()++;
            }
            if( span_found ) {
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], new_span.startX, new_span.endX,
                          new_span.y, 1, current_point.z(), 0 );
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], new_span.startX, new_span.endX,
                          new_span.y - 1, -1, current_point.z(), 0 );
            }
            continue;
        }

        // Scan to the left of the leftmost point in the current span.
        if( check( current_point, 0 ) ) {
            // This decrements before visiting because the next loop will visit the current value of startX
            current_point.x()--;
            while( check( current_point, 0 ) ) {
                visitor( current_point );
                visited[current_point.z() + OVERMAP_DEPTH][current_point.y()].set( current_point.x() );
                current_point.x()--;
            }
            current_point.x()++;
            // If we found visitable tiles to the left of the span, emit a new span going in the other y direction to go around corners.
            if( current_point.x() < current_span.startX ) {
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], current_point.x() - 1,
                          current_span.startX - 1, current_span.y - current_span.dy, -current_span.dy,
                          current_point.z(), 0 );
            }
        }
        int furthestX = current_point.x();
        current_point.x() = current_span.startX;
        // Scan the span itself, running off the edge to the right if possible.
        while( current_point.x() <= current_span.endX ) {
            while( check( current_point, 0 ) ) {
                visitor( current_point );
                visited[current_point.z() + OVERMAP_DEPTH][current_point.y()].set( current_point.x() );
                current_point.x()++;
            }
            // If we have made any progress in the above loops, emit a span going in our initial y direction as well as in both vertical directions.
            if( current_point.x() > furthestX ) {
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], furthestX - 1, current_point.x(),
                          current_span.y + current_span.dy, current_span.dy,
                          current_span.z, 0 );
                if( current_z + 1 < OVERMAP_HEIGHT ) {
                    add_span( spans_to_process[current_z + OVERMAP_DEPTH + 1], furthestX, current_point.x() - 1,
                              current_span.y, 0, current_span.z + 1, 1 );
                }
                if( current_z - 1 >= -OVERMAP_DEPTH ) {
                    add_span( spans_to_process[current_z + OVERMAP_DEPTH - 1], furthestX, current_point.x() - 1,
                              current_span.y, 0, current_span.z - 1, -1 );
                }
            }
            // If we found visitable tiles to the right of the span, emit a new span going in the other y direction to go around corners.
            if( current_point.x() - 1 > current_span.endX ) {
                add_span( spans_to_process[current_z + OVERMAP_DEPTH], current_span.endX + 1, current_point.x(),
                          current_span.y - current_span.dy, -current_span.dy, current_span.z, 0 );
            }
            // This is pointing to a tile that faied the predicate, so advance to the next tile.
            current_point.x()++;
            // Scan past any unvisitable tiles up to the end of the current span.
            while( current_point.x() < current_span.endX && !predicate( current_point, 0 ) ) {
                current_point.x()++;
            }
            // We either found a new visitable tile or ran off the end of the span, record our new scan start point regardless.
            furthestX = current_point.x();
        }
    }
}

// One row of the reality bubble along x, a bit per tile.
class tile_row
{
    public:
        bool operator[]( const int x ) const {
            return ( words[x / 64] >> ( x % 64 ) ) & 1;
        }
        void set( const int x ) {
            words[x / 64] |= uint64_t{ 1 } << ( x % 64 );
        }
        // the tiles of [from, to], which has to be within the row
        static tile_row range( const int from, const int to ) {
            tile_row ret = starts()[to + 1];
            const tile_row &excluded = starts()[from];
            for( int i = 0; i < num_words; ++i ) {
                ret.words[i] &= ~excluded.words[i];
            }
            return ret;
        }
        // first tile at or after x that is set, MAPSIZE_X if none is
        int next( const int x ) const {
            for( int i = x / 64; i < num_words; ++i ) {
                const uint64_t word = i == x / 64 ? words[i] & ( ~uint64_t{ 0 } << ( x % 64 ) ) : words[i];
                if( word != 0 ) {
                    return i * 64 + lowest_bit( word );
                }
            }
            return MAPSIZE_X;
        }
        // last tile at or before x that is set, -1 if none is
        int previous( const int x ) const {
            for( int i = x < 0 ? -1 : x / 64; i >= 0; --i ) {
                const uint64_t word = i == x / 64 ? words[i] & ( ~uint64_t{ 0 } >> ( 63 - x % 64 ) ) : words[i];
                if( word != 0 ) {
                    return i * 64 + highest_bit( word );
                }
            }
            return -1;
        }
        tile_row operator~() const {
            // bits past the edge stay clear, so none is ever found there
            tile_row ret = starts()[MAPSIZE_X];
            for( int i = 0; i < num_words; ++i ) {
                ret.words[i] &= ~words[i];
            }
            return ret;
        }
        tile_row &operator&=( const tile_row &rhs ) {
            for( int i = 0; i < num_words; ++i ) {
                words[i] &= rhs.words[i];
            }
            return *this;
        }
        tile_row &operator|=( const tile_row &rhs ) {
            for( int i = 0; i < num_words; ++i ) {
                words[i] |= rhs.words[i];
            }
            return *this;
        }
        friend tile_row operator&( tile_row lhs, const tile_row &rhs ) {
            return lhs &= rhs;
        }
        friend tile_row operator|( tile_row lhs, const tile_row &rhs ) {
            return lhs |= rhs;
        }

    private:
        static constexpr int num_words = ( MAPSIZE_X + 63 ) / 64;

        // by n: the first n tiles of a row
        static const std::array < tile_row, MAPSIZE_X + 1 > &starts() {
            static const std::array < tile_row, MAPSIZE_X + 1 > rows = []() {
                std::array < tile_row, MAPSIZE_X + 1 > ret;
                for( int n = 0; n < MAPSIZE_X; ++n ) {
                    ret[n + 1] = ret[n];
                    ret[n + 1].set( n );
                }
                return ret;
            }
            ();
            return rows;
        }

        // of a word that is not 0
        static int highest_bit( uint64_t word ) {
#if defined(__GNUC__)
            return 63 - __builtin_clzll( word );
#else
            int ret = 0;
            for( int step = 32; step > 0; step /= 2 ) {
                if( word >> step ) {
                    word >>= step;
                    ret += step;
                }
            }
            return ret;
#endif
        }
        static int lowest_bit( const uint64_t word ) {
#if defined(__GNUC__)
            return __builtin_ctzll( word );
#else
            return highest_bit( word & ( ~word + 1 ) );
#endif
        }

        std::array<uint64_t, num_words> words = {};
};

/**
 * flood_fill_visit_10_connected on whole rows of tiles.  Calls the visitor for
 * the same tiles in the same order, except that it skips tiles not of interest.
 *
 * Rows has to provide, each answer constant during the fill,
 *   const tile_row &open( int y, int z ): tiles where predicate( tile, 0 ) holds
 *   tile_row enterable( int y, int z, int dz ): where predicate( tile, dz ) holds
 *   const tile_row &of_interest( int y, int z ): the tiles to call the visitor for
 */
template<typename Rows, typename UnaryVisitor>
void flood_fill_visit_10_connected_rows( const tripoint_bub_ms &starting_point, Rows &rows,
        UnaryVisitor visitor )
{
    std::array<std::array<tile_row, MAPSIZE_Y>, OVERMAP_LAYERS> visited;
    std::array<std::array<tile_row, MAPSIZE_Y>, OVERMAP_LAYERS> visited_vertically;
    std::array<std::vector<span>, OVERMAP_LAYERS> spans_to_process;
    int current_z = starting_point.z();
    add_span( spans_to_process[current_z + OVERMAP_DEPTH], starting_point.x(), starting_point.x(),
              starting_point.y(), 1, starting_point.z(), 0 );
    add_span( spans_to_process[current_z + OVERMAP_DEPTH], starting_point.x(), starting_point.x(),
              starting_point.y() - 1, -1, starting_point.z(), 0 );
    while( true ) {
        if( spans_to_process[current_z + OVERMAP_DEPTH].empty() ) {
            current_z = OVERMAP_HEIGHT;
            while( current_z >= -OVERMAP_DEPTH && spans_to_process[current_z + OVERMAP_DEPTH].empty() ) {
                current_z--;
            }
            if( current_z < -OVERMAP_DEPTH ) {
                break;
            }
        }
        std::vector<span> &spans = spans_to_process[current_z + OVERMAP_DEPTH];
        const span current_span = spans.back();
        spans.pop_back();
        const int y = current_span.y;
        const int z = current_span.z;
        const int start_x = current_span.startX;
        const int end_x = current_span.endX;

        // Spans with a vertical offset: each run of tiles the fill can enter
        // becomes a span on this level.
        if( current_span.dz != 0 ) {
            tile_row &seen = visited_vertically[z + OVERMAP_DEPTH][y];
            tile_row fresh = tile_row::range( start_x, end_x ) & ~seen;
            if( fresh.next( 0 ) == MAPSIZE_X ) {
                continue;
            }
            fresh &= rows.enterable( y, z, current_span.dz );
            seen |= fresh;
            const tile_row gaps = ~fresh;
            for( int x = fresh.next( start_x ); x < MAPSIZE_X; ) {
                const int run_end = gaps.next( x );
                add_span( spans, x, run_end - 1, y, 1, z, 0 );
                add_span( spans, x, run_end - 1, y - 1, -1, z, 0 );
                x = run_end < MAPSIZE_X ? fresh.next( run_end ) : MAPSIZE_X;
            }
            continue;
        }

        const tile_row &open = rows.open( y, z );
        const tile_row &interesting = rows.of_interest( y, z );
        tile_row &seen = visited[z + OVERMAP_DEPTH][y];
        int x = start_x;
        // Scan to the left of the leftmost point in the current span.
        const tile_row blocked = ~( open & ~seen );
        if( !blocked[start_x] ) {
            x = blocked.previous( start_x - 1 ) + 1;
            if( x < start_x ) {
                const tile_row run = tile_row::range( x, start_x - 1 );
                const tile_row to_visit = run & interesting;
                for( int i = to_visit.previous( start_x - 1 ); i >= 0; i = to_visit.previous( i - 1 ) ) {
                    visitor( tripoint_bub_ms( i, y, z ) );
                }
                seen |= run;
                // Tiles to the left of the span: go around corners.
                add_span( spans, x - 1, start_x - 1, y - current_span.dy, -current_span.dy, z, 0 );
            }
        }
        int furthest_x = x;
        x = start_x;
        // Scan the span itself, running off the edge to the right if possible.
        while( x <= end_x ) {
            const int run_end = blocked.next( x );
            if( run_end > x ) {
                const tile_row run = tile_row::range( x, run_end - 1 );
                const tile_row to_visit = run & interesting;
                for( int i = to_visit.next( x ); i < MAPSIZE_X; i = to_visit.next( i + 1 ) ) {
                    visitor( tripoint_bub_ms( i, y, z ) );
                }
                seen |= run;
                x = run_end;
            }
            // Progress: continue in the initial y direction and in both vertical ones.
            if( x > furthest_x ) {
                add_span( spans, furthest_x - 1, x, y + current_span.dy, current_span.dy, z, 0 );
                if( current_z + 1 < OVERMAP_HEIGHT ) {
                    add_span( spans_to_process[current_z + OVERMAP_DEPTH + 1], furthest_x, x - 1, y, 0, z + 1, 1 );
                }
                if( current_z - 1 >= -OVERMAP_DEPTH ) {
                    add_span( spans_to_process[current_z + OVERMAP_DEPTH - 1], furthest_x, x - 1, y, 0, z - 1, -1 );
                }
            }
            // Tiles to the right of the span: go around corners.
            if( x - 1 > end_x ) {
                add_span( spans, end_x + 1, x, y - current_span.dy, -current_span.dy, z, 0 );
            }
            // The tile at x is not visitable, nor are those up to the next open one.
            x++;
            if( x < end_x ) {
                x = std::min( open.next( x ), end_x );
            }
            furthest_x = x;
        }
    }
}
} // namespace ff

#endif // CATA_SRC_FLOOD_FILL_H
