#include "shadowcasting.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <type_traits>
#include <vector>

#include "coordinates.h"
#include "cuboid_rectangle.h"
#include "fragment_cloud.h" // IWYU pragma: keep
#include "line.h"
#include "list.h"
#include "map_scale_constants.h"
#include "point.h"

// historically 8 bits is enough for rise and run, as a shadowcasting radius of 60
// readily fits within that space. larger shadowcasting volumes may require larger
// storage units; a radius of 120 definitely will not fit.
namespace
{
struct slope {
    slope( int_least8_t rise, int_least8_t run ) {
        // Ensure run is always positive for the inequality operators
        this->run = std::abs( run );
        if( run < 0 ) {
            this->rise = -rise;
        } else {
            this->rise = rise;
        }
    }

    // see above for commentary on types.
    int_least8_t rise;
    int_least8_t run;
};

bool operator<( const slope &lhs, const slope &rhs )
{
    // a/b < c/d <=> a*d < c*b if b and d have the same sign.
    return lhs.rise * rhs.run < rhs.rise * lhs.run;
}
bool operator>( const slope &lhs, const slope &rhs )
{
    return rhs < lhs;
}
bool operator==( const slope &lhs, const slope &rhs )
{
    // a/b == c/d <=> a*d == c*b
    return lhs.rise * rhs.run == rhs.rise * lhs.run;
}

template<typename T>
struct span {
    span( const slope &s_major, const slope &e_major,
          const slope &s_minor, const slope &e_minor,
          const T &value, bool skip_first_row = false, bool skip_first_column = false ) :
        start_major( s_major ), end_major( e_major ), start_minor( s_minor ), end_minor( e_minor ),
        cumulative_value( value ), skip_first_row( skip_first_row ),
        skip_first_column( skip_first_column ) {}
    slope start_major;
    slope end_major;
    slope start_minor;
    slope end_minor;
    T cumulative_value;
    bool skip_first_row;
    bool skip_first_column;
};

/**
 * Exact shortcuts for the 3D cast (personal fork). Each skips work whose result
 * the loops would discard, so every tile gets the value the plain loops give;
 * tests/perf_fov_fields_test.cpp compares the cast with a frozen copy of the
 * plain one (src/shadowcasting_reference.cpp) on every tile of every level.
 */
// first index i >= 0 whose tile does not lie before start, i.e. for which
// !( start > slope( 2i + 1, 2 * distance - 1 ) ); the loops skip every smaller
// index with no other effect. distance + 1 if there is none up to distance.
inline int first_not_before( const slope &start, const int distance )
{
    const int run = 2 * distance - 1;
    // start > slope( 2i + 1, run ) <=> ( 2i + 1 ) * start.run < start.rise * run,
    // as operator< computes it (run is positive, so the slope keeps its sign)
    const int sr = start.run;
    const int k = start.rise * run;
    const auto before = [&]( const int i ) {
        return ( 2 * i + 1 ) * sr < k;
    };
    int i = k > sr ? ( k + sr - 1 ) / ( 2 * sr ) : 0;
    i = std::min( i, distance + 1 );
    // settle on the exact answer (the estimate already is it)
    while( i > 0 && !before( i - 1 ) ) {
        --i;
    }
    while( i <= distance && before( i ) ) {
        ++i;
    }
    return i;
}

// narrows [first, last] to the indices i for which base + step * i lies in
// [lo, hi], step being -1, 0 or 1; the loops skip any other index unchanged
void clip_to_bounds( const int base, const int step, const int lo, const int hi, int &first,
                     int &last )
{
    if( step == 0 ) {
        if( base < lo || base > hi ) {
            first = 1;
            last = 0;
        }
    } else if( step > 0 ) {
        first = std::max( first, lo - base );
        last = std::min( last, hi - base );
    } else {
        first = std::max( first, base - hi );
        last = std::min( last, base - lo );
    }
}

// int( trig_dist ) from the origin to a delta whose components are, in any
// order, ( d, o, x ), each 0..MAX_VIEW_DISTANCE; the sum of squares is exact in
// double whatever the order, so this is the rl_dist the plain loops compute with
// circular distances. Laid out with x, the inner loop's index, innermost.
constexpr int dist_side = MAX_VIEW_DISTANCE + 1;
const std::vector<std::uint8_t> &trig_dist_table()
{
    static const std::vector<std::uint8_t> table = []() {
        std::vector<std::uint8_t> t( static_cast<size_t>( dist_side ) * dist_side * dist_side );
        for( int d = 0; d < dist_side; ++d ) {
            for( int o = 0; o < dist_side; ++o ) {
                for( int x = 0; x < dist_side; ++x ) {
                    const int dist = trig_dist( tripoint::zero, tripoint( x, d, o ) );
                    t[( d * dist_side + o ) * dist_side + x] = static_cast<std::uint8_t>( dist );
                }
            }
        }
        return t;
    }
    ();
    return table;
}

// rl_dist( tripoint_rel_ms::zero, delta ) for a cast delta whose components are
// all >= 0: d is the cast distance, o the other index of the row, x the inner one
struct cast_distance {
    const std::uint8_t *trig = trigdist ? trig_dist_table().data() : nullptr;
    int operator()( const tripoint_rel_ms &delta, const int d, const int o, const int x ) const {
        if( trig != nullptr && d < dist_side && o < dist_side && x < dist_side ) {
            return trig[( d * dist_side + o ) * dist_side + x];
        }
        return rl_dist( tripoint_rel_ms::zero, delta );
    }
};

// calc( numerator, cumulative, dist ) for one cast, by dist. calc depends on
// nothing else, and spans split from one another carry the same cumulative
// value, so an entry whose cumulative value matches bit for bit holds exactly
// what calc would return.
template<typename T, T( *calc )( const T &, const T &, const int & )>
class calc_cache
{
    public:
        static_assert( std::is_trivially_copyable_v<T> );
        explicit calc_cache( const T &numerator ) : numerator( numerator ) {}
        T operator()( const T &cumulative, const int dist ) {
            if( dist < 0 || dist >= size ) {
                return calc( numerator, cumulative, dist );
            }
            entry &e = entries[dist];
            if( !e.valid || std::memcmp( &e.cumulative, &cumulative, sizeof( T ) ) != 0 ) {
                e.value = calc( numerator, cumulative, dist );
                e.cumulative = cumulative;
                e.valid = true;
            }
            return e.value;
        }
    private:
        static constexpr int size = 256;
        struct entry {
            T cumulative;
            T value;
            bool valid = false;
        };
        const T numerator;
        std::array<entry, size> entries;
};
} // namespace

/**
 * Handle splitting the current span in cast_horizontal_zlight_segment and
 * cast_vertical_zlight_segment to avoid as much code duplication as possible
 */
template<typename T, bool( *is_transparent )( const T &, const T & ), T( *accumulate )( const T &, const T &, const int & )>
static void split_span( cata::list<span<T>> &spans,
                        typename cata::list<span<T>>::iterator &this_span,
                        T &current_transparency, const T &new_transparency, const T &last_intensity,
                        const int distance, slope &new_start_minor,
                        const slope &trailing_edge_major, const slope &leading_edge_major,
                        const slope &trailing_edge_minor, const slope &leading_edge_minor )
{
    const T next_cumulative_transparency = accumulate( this_span->cumulative_value,
                                           current_transparency, distance );
    // We split the span into up to 4 sub-blocks (sub-frustums actually,
    // this is the view from the origin looking out):
    // +-------+ <- end major
    // |   D   |
    // +---+---+ <- leading edge major
    // | B | C |
    // +---+---+ <- trailing edge major
    // |   A   |
    // +-------+ <- start major
    // ^       ^
    // |       end minor
    // start minor
    // A is previously processed row(s). This might be empty.
    // B is already-processed tiles from current row. This must exist.
    // C is remainder of current row. This must exist.
    // D is not yet processed row(s). Might be empty.
    // A, B and D have the previous transparency, C has the new transparency,
    //   which might be opaque.
    // One we processed fully in 2D and only need to extend in last D
    // Only emit a new span horizontally if previous span was not opaque.
    // If end_minor is <= trailing_edge_minor, A, B, C remain one span and
    //  D becomes a new span if present.
    // If this is the first row processed in the current span, there is no A span.
    // If this is the last row processed, there is no D span.
    // If check returns false, A and B are opaque and have no spans.
    if( is_transparent( current_transparency, last_intensity ) ) {
        // Emit the A span if present, placing it before the current span in the list
        // If the parent span is to skip the first column, inherit it.
        if( trailing_edge_major > this_span->start_major ) {
            spans.emplace( this_span,
                           this_span->start_major, trailing_edge_major,
                           this_span->start_minor, this_span->end_minor,
                           next_cumulative_transparency, false, this_span->skip_first_column );
        }

        // Emit the B span if present, placing it before the current span in the list
        // If the parent span is to skip the first column, inherit it.
        if( trailing_edge_minor > this_span->start_minor ) {
            spans.emplace( this_span,
                           std::max( this_span->start_major, trailing_edge_major ),
                           std::min( this_span->end_major, leading_edge_major ),
                           this_span->start_minor, trailing_edge_minor,
                           next_cumulative_transparency, false, this_span->skip_first_column );
        }

        // Overwrite new_start_minor since previous tile is transparent.
        new_start_minor = trailing_edge_minor;
    }

    // Emit the D span if present, placing it after the current span in the list
    // If the parent span is to skip the first column, inherit it.
    if( leading_edge_major < this_span->end_major ) {
        // Pass true to the span constructor to set skip_first_row to true
        // This prevents the same row we are currently checking being checked by the
        // new D span
        spans.emplace( std::next( this_span ),
                       leading_edge_major, this_span->end_major,
                       this_span->start_minor, this_span->end_minor,
                       this_span->cumulative_value, true, this_span->skip_first_column );
    }
    // If the split is due to two transparent squares with different transparency, set skip_first_column to true
    // This prevents the last column of B span being checked by the new C span
    if( is_transparent( current_transparency, last_intensity ) &&
        is_transparent( new_transparency, last_intensity ) ) {
        this_span->skip_first_column = true;
    } else {
        this_span->skip_first_column = false;

    }

    // Truncate this_span to the current block.
    this_span->start_major = std::max( this_span->start_major, trailing_edge_major );
    this_span->end_major = std::min( this_span->end_major, leading_edge_major );

    // The new span starts at the leading edge of the previous square if it is opaque,
    // and at the trailing edge of the current square if it is transparent.
    this_span->start_minor = new_start_minor;

    new_start_minor = leading_edge_minor;
    current_transparency = new_transparency;
}

template<int xx_transform, int xy_transform, int yx_transform, int yy_transform, int z_transform, typename T,
         T( *calc )( const T &, const T &, const int & ),
         bool( *is_transparent )( const T &, const T & ),
         T( *accumulate )( const T &, const T &, const int & ), bool Log = false>
static void cast_horizontal_zlight_segment(
    const array_of_grids_of<T> &output_caches,
    const array_of_grids_of<const T> &input_arrays,
    const array_of_grids_of<const bool> &floor_caches,
    const tripoint_bub_ms &offset, const int offset_distance,
    calc_cache<T, calc> &intensity_of, cata::list<span<T>> &spans,
    std::vector<zlight_write> *log = nullptr )
{
    const int radius = MAX_VIEW_DISTANCE - offset_distance;

    constexpr int min_z = -OVERMAP_DEPTH;
    constexpr int max_z = OVERMAP_HEIGHT;
    static half_open_rectangle<point_bub_ms> bounds( point_bub_ms::zero, point_bub_ms( MAPSIZE_X,
            MAPSIZE_Y ) );

    slope new_start_minor( 1, 1 );

    T last_intensity( 0.0 );
    tripoint_rel_ms delta;
    tripoint_bub_ms current;
    const cast_distance distance_to;
    // calc of the last tile, reused while its span and distance stay the same
    int memo_dist = -1;
    T memo_intensity( 0.0 );

    // We start out with one span covering the entire horizontal and vertical space
    // we are interested in.  Then as changes in transparency are encountered, we truncate
    // that initial span and insert new spans before/after it in the list, removing any that
    // are no longer needed as we go.
    // the caller's list, so its memory serves every segment of the cast
    spans.clear();
    spans.emplace_back( slope( 0, 1 ), slope( 1, 1 ),
                        slope( 0, 1 ), slope( 1, 1 ),
                        T( LIGHT_TRANSPARENCY_OPEN_AIR ) );
    // At each "depth", a.k.a. distance from the origin, we iterate once over the list of spans,
    // possibly splitting them.
    for( int distance = 1; distance <= radius; distance++ ) {
        delta.y() = distance;
        T current_transparency( 0.0f );

        for( auto this_span = spans.begin(); this_span != spans.end(); ) {
            bool started_block = false;
            // the span's cumulative value only changes after its loops
            memo_dist = -1;
            // rows before the span or off the map would only be skipped
            int z_first = first_not_before( this_span->start_major, distance );
            int z_last = distance;
            clip_to_bounds( offset.z(), z_transform, min_z, max_z, z_first, z_last );
            for( delta.z() = z_first; delta.z() <= z_last; delta.z()++ ) {
                // Shadowcasting sweeps from the cardinal to the most extreme edge of the octant
                // XXXX
                // --->
                // XXX
                // -->
                // XX
                // ->
                // X
                // @
                //
                // Trailing edge -> +-
                //                  |+| <- Center of tile
                //                   -+ <- Leading Edge
                //  Direction of sweep --->
                // Use corners of given tile as above to determine angles of
                // leading and trailing edges being considered.
                const slope trailing_edge_major( delta.z() * 2 - 1, delta.y() * 2 + 1 );
                const slope leading_edge_major( delta.z() * 2 + 1, delta.y() * 2 - 1 );
                current.z() = offset.z() + delta.z() * z_transform;
                if( current.z() > max_z || current.z() < min_z ) {
                    // Current tile is out of bounds, advance to the next tile.
                    continue;
                }
                if( this_span->start_major > leading_edge_major ) {
                    // Current span has a higher z-value,
                    // jump to next iteration to catch up.
                    continue;
                }
                if( this_span->skip_first_row && this_span->start_major == leading_edge_major ) {
                    // Prevents an infinite loop in some cases after splitting off the D span.
                    // We don't want to recheck the row that just caused the D span to be split off,
                    // since that can lead to an identical span being split off again, hence the
                    // infinite loop.
                    //
                    // This could also be accomplished by adding a small epsilon to the start_major
                    // of the D span but that causes artifacts.
                    continue;
                }
                if( this_span->end_major < trailing_edge_major ) {
                    // We've escaped the bounds of the current span we're considering,
                    // So continue to the next span.
                    break;
                }

                bool started_span = false;
                const int z_index = current.z() + OVERMAP_DEPTH;
                int x_first = first_not_before( this_span->start_minor, distance );
                int x_last = distance;
                clip_to_bounds( offset.x() + delta.y() * xy_transform, xx_transform, 0, MAPSIZE_X - 1,
                                x_first, x_last );
                clip_to_bounds( offset.y() + delta.y() * yy_transform, yx_transform, 0, MAPSIZE_Y - 1,
                                x_first, x_last );
                for( delta.x() = x_first; delta.x() <= x_last; delta.x()++ ) {
                    current.x() = offset.x() + delta.x() * xx_transform + delta.y() * xy_transform;
                    current.y() = offset.y() + delta.x() * yx_transform + delta.y() * yy_transform;
                    // See definition of trailing_edge_major and leading_edge_major for clarification.
                    const slope trailing_edge_minor( delta.x() * 2 - 1, delta.y() * 2 + 1 );
                    const slope leading_edge_minor( delta.x() * 2 + 1, delta.y() * 2 - 1 );

                    if( !bounds.contains( current.xy() ) ) {
                        // Current tile is out of bounds, advance to the next tile.
                        continue;
                    }
                    if( this_span->start_minor > leading_edge_minor ) {
                        // Current tile comes before the span we're considering, advance to the next tile.
                        continue;
                    }
                    if( this_span->skip_first_column && this_span->start_minor == leading_edge_minor ) {
                        // If the split is due to two transparent squares with different transparency,
                        // We want to check the blocks that are likely to cause split only in B,
                        // rather than in B & C, which can lead to performance hit.
                        continue;
                    }

                    if( this_span->end_minor < trailing_edge_minor ) {
                        // Current tile is after the span we're considering, continue to next row.
                        break;
                    }

                    T new_transparency = ( *input_arrays[z_index] )[current.x()][current.y()];

                    // If we're looking at a tile with floor or roof from the floor/roof side,
                    // that tile is actually invisible to us.
                    // TODO: Revisit this logic and differentiate between "can see bottom of tile"
                    // and "can see majority of tile".
                    bool floor_block = false;
                    if( current.z() < offset.z() ) {
                        if( ( *floor_caches[z_index + 1] )[current.x()][current.y()] ) {
                            floor_block = true;
                            new_transparency = LIGHT_TRANSPARENCY_SOLID;
                        }
                    } else if( current.z() > offset.z() ) {
                        if( ( *floor_caches[z_index] )[current.x()][current.y()] ) {
                            floor_block = true;
                            new_transparency = LIGHT_TRANSPARENCY_SOLID;
                        }
                    }

                    if( !started_block ) {
                        started_block = true;
                        current_transparency = new_transparency;
                    }

                    const int dist = distance_to( delta, distance, delta.z(), delta.x() ) + offset_distance;
                    if( dist != memo_dist ) {
                        memo_intensity = intensity_of( this_span->cumulative_value, dist );
                        memo_dist = dist;
                    }
                    last_intensity = memo_intensity;

                    if( !floor_block ) {
                        ( *output_caches[z_index] )[current.x()][current.y()] =
                            std::max( ( *output_caches[z_index] )[current.x()][current.y()], last_intensity );
                        if constexpr( Log ) {
                            log->push_back( { last_intensity, static_cast<uint8_t>( z_index ), static_cast<uint8_t>( current.x() ), static_cast<uint8_t>( current.y() ) } );
                        }
                    } else if constexpr( Log ) {
                        // read but not written: logged as a read (a negative value
                        // changes nothing when replayed)
                        log->push_back( { -1.0f, static_cast<uint8_t>( z_index ), static_cast<uint8_t>( current.x() ), static_cast<uint8_t>( current.y() ) } );
                    }

                    if( !started_span ) {
                        // Need to reset minor slope, because we're starting a new line
                        new_start_minor = leading_edge_minor;
                        started_span = true;
                    }

                    if( new_transparency == current_transparency ) {
                        // All in order, no need to split the span.
                        new_start_minor = leading_edge_minor;
                        continue;
                    }

                    // Handle splitting the span into up to 4 separate spans
                    split_span<T, is_transparent, accumulate>( spans, this_span, current_transparency,
                            new_transparency, last_intensity,
                            distance, new_start_minor,
                            trailing_edge_major, leading_edge_major,
                            trailing_edge_minor, leading_edge_minor );
                }

                // If we end the row with an opaque tile, set the span to start at the next row
                // since we don't need to process the current one any more.
                if( !is_transparent( current_transparency, last_intensity ) ) {
                    this_span->start_major = leading_edge_major;
                }
            }

            if( // If we didn't scan at least 1 z-level, don't iterate further
                // Otherwise we may "phase" through tiles without checking them or waste time
                // checking spans that are out of bounds.
                !started_block ||
                // If we reach the end of the span with terrain being opaque, we don't iterate
                // further.
                // This means that any encountered transparent tiles from the current span have been
                // split off into new spans
                !is_transparent( current_transparency, last_intensity )
            ) {
                this_span = spans.erase( this_span );
            } else {
                // Cumulative average of the values encountered.
                this_span->cumulative_value = accumulate( this_span->cumulative_value,
                                              current_transparency, distance );
                ++this_span;
            }
        }
    }
}

template<int x_transform, int y_transform, int z_transform, typename T,
         T( *calc )( const T &, const T &, const int & ),
         bool( *is_transparent )( const T &, const T & ),
         T( *accumulate )( const T &, const T &, const int & ), bool Log = false>
static void cast_vertical_zlight_segment(
    const array_of_grids_of<T> &output_caches,
    const array_of_grids_of<const T> &input_arrays,
    const array_of_grids_of<const bool> &floor_caches,
    const tripoint_bub_ms &offset, const int offset_distance,
    calc_cache<T, calc> &intensity_of, cata::list<span<T>> &spans,
    std::vector<zlight_write> *log = nullptr )
{
    const int radius = MAX_VIEW_DISTANCE - offset_distance;

    constexpr int min_z = -OVERMAP_DEPTH;
    constexpr int max_z = OVERMAP_HEIGHT;

    slope new_start_minor( 1, 1 );

    T last_intensity( 0.0 );
    tripoint_rel_ms delta;
    tripoint_bub_ms current;
    const cast_distance distance_to;
    // calc of the last tile, reused while its span and distance stay the same
    int memo_dist = -1;
    T memo_intensity( 0.0 );

    // We start out with one span covering the entire horizontal and vertical space
    // we are interested in.  Then as changes in transparency are encountered, we truncate
    // that initial span and insert new spans before/after it in the list, removing any that
    // are no longer needed as we go.
    // the caller's list, so its memory serves every segment of the cast
    spans.clear();
    spans.emplace_back( slope( 0, 1 ), slope( 1, 1 ),
                        slope( 0, 1 ), slope( 1, 1 ),
                        T( LIGHT_TRANSPARENCY_OPEN_AIR ) );
    // At each "depth", a.k.a. distance from the origin, we iterate once over the list of spans,
    // possibly splitting them.
    for( int distance = 1; distance <= radius; distance++ ) {
        delta.z() = distance;
        T current_transparency( 0.0f );

        for( auto this_span = spans.begin(); this_span != spans.end(); ) {
            bool started_block = false;
            // the span's cumulative value only changes after its loops
            memo_dist = -1;
            int y_first = first_not_before( this_span->start_major, distance );
            int y_last = distance;
            clip_to_bounds( offset.y(), y_transform, 0, MAPSIZE_Y - 1, y_first, y_last );
            for( delta.y() = y_first; delta.y() <= y_last; delta.y()++ ) {
                // See comment above trailing_edge_major and leading_edge_major in above function.
                const slope trailing_edge_major( delta.y() * 2 - 1, delta.z() * 2 + 1 );
                const slope leading_edge_major( delta.y() * 2 + 1, delta.z() * 2 - 1 );
                current.y() = offset.y() + delta.y() * y_transform;
                if( current.y() < 0 || current.y() >= MAPSIZE_Y ) {
                    // Current tile is out of bounds, advance to the next tile.
                    continue;
                }
                if( this_span->start_major > leading_edge_major ) {
                    // Current span has a higher z-value,
                    // jump to next iteration to catch up.
                    continue;
                }
                if( this_span->skip_first_row && this_span->start_major == leading_edge_major ) {
                    // Prevents an infinite loop in some cases after splitting off the D span.
                    // We don't want to recheck the row that just caused the D span to be split off,
                    // since that can lead to an identical span being split off again, hence the
                    // infinite loop.
                    //
                    // This could also be accomplished by adding a small epsilon to the start_major
                    // of the D span but that causes artifacts.
                    continue;
                }
                if( this_span->end_major < trailing_edge_major ) {
                    // We've escaped the bounds of the current span we're considering,
                    // So continue to the next span.
                    break;
                }

                bool started_span = false;
                int x_first = first_not_before( this_span->start_minor, distance );
                int x_last = distance;
                clip_to_bounds( offset.x(), x_transform, 0, MAPSIZE_X - 1, x_first, x_last );
                clip_to_bounds( offset.z() + delta.z() * z_transform, 0, min_z, max_z, x_first, x_last );
                for( delta.x() = x_first; delta.x() <= x_last; delta.x()++ ) {
                    current.x() = offset.x() + delta.x() * x_transform;
                    current.z() = offset.z() + delta.z() * z_transform;
                    // See comment above trailing_edge_major and leading_edge_major in above function.
                    const slope trailing_edge_minor( delta.x() * 2 - 1, delta.z() * 2 + 1 );
                    const slope leading_edge_minor( delta.x() * 2 + 1, delta.z() * 2 - 1 );

                    if( current.x() < 0 || current.x() >= MAPSIZE_X ||
                        current.z() > max_z || current.z() < min_z ) {
                        // Current tile is out of bounds, advance to the next tile.
                        continue;
                    }
                    if( this_span->start_minor > leading_edge_minor ) {
                        // Current tile comes before the span we're considering, advance to the next tile.
                        continue;
                    }
                    if( this_span->end_minor < trailing_edge_minor ) {
                        // Current tile is after the span we're considering, continue to next row.
                        break;
                    }

                    const int z_index = current.z() + OVERMAP_DEPTH;

                    T new_transparency = ( *input_arrays[z_index] )[current.x()][current.y()];

                    // If we're looking at a tile with floor or roof from the floor/roof side,
                    // that tile is actually invisible to us.
                    bool floor_block = false;
                    if( current.z() < offset.z() ) {
                        if( ( *floor_caches[z_index + 1] )[current.x()][current.y()] ) {
                            floor_block = true;
                            new_transparency = LIGHT_TRANSPARENCY_SOLID;
                        }
                    } else if( current.z() > offset.z() ) {
                        if( ( *floor_caches[z_index] )[current.x()][current.y()] ) {
                            floor_block = true;
                            new_transparency = LIGHT_TRANSPARENCY_SOLID;
                        }
                    }

                    if( !started_block ) {
                        started_block = true;
                        current_transparency = new_transparency;
                    }

                    const int dist = distance_to( delta, distance, delta.y(), delta.x() ) + offset_distance;
                    if( dist != memo_dist ) {
                        memo_intensity = intensity_of( this_span->cumulative_value, dist );
                        memo_dist = dist;
                    }
                    last_intensity = memo_intensity;

                    if( !floor_block ) {
                        ( *output_caches[z_index] )[current.x()][current.y()] =
                            std::max( ( *output_caches[z_index] )[current.x()][current.y()], last_intensity );
                        if constexpr( Log ) {
                            log->push_back( { last_intensity, static_cast<uint8_t>( z_index ), static_cast<uint8_t>( current.x() ), static_cast<uint8_t>( current.y() ) } );
                        }
                    } else if constexpr( Log ) {
                        // read but not written: logged as a read (a negative value
                        // changes nothing when replayed)
                        log->push_back( { -1.0f, static_cast<uint8_t>( z_index ), static_cast<uint8_t>( current.x() ), static_cast<uint8_t>( current.y() ) } );
                    }

                    if( !started_span ) {
                        // Need to reset minor slope, because we're starting a new line
                        new_start_minor = leading_edge_minor;
                        started_span = true;
                    }

                    if( new_transparency == current_transparency ) {
                        // All in order, no need to split the span.
                        new_start_minor = leading_edge_minor;
                        continue;
                    }

                    // Handle splitting the span into up to 4 separate spans
                    split_span<T, is_transparent, accumulate>( spans, this_span, current_transparency,
                            new_transparency, last_intensity,
                            distance, new_start_minor,
                            trailing_edge_major, leading_edge_major,
                            trailing_edge_minor, leading_edge_minor );
                }

                // If we end the row with an opaque tile, set the span to start at the next row
                // since we don't need to process the current one any more.
                if( !is_transparent( current_transparency, last_intensity ) ) {
                    this_span->start_major = leading_edge_major;
                }
            }

            if( // If we didn't scan at least 1 z-level, don't iterate further
                // Otherwise we may "phase" through tiles without checking them or waste time
                // checking spans that are out of bounds.
                !started_block ||
                // If we reach the end of the span with terrain being opaque, we don't iterate
                // further.
                // This means that any encountered transparent tiles from the current span have been
                // split off into new spans
                !is_transparent( current_transparency, last_intensity )
            ) {
                this_span = spans.erase( this_span );
            } else {
                // Cumulative average of the values encountered.
                this_span->cumulative_value = accumulate( this_span->cumulative_value,
                                              current_transparency, distance );
                ++this_span;
            }
        }
    }
}

template<typename T, T( *calc )( const T &, const T &, const int & ),
         bool( *is_transparent )( const T &, const T & ),
         T( *accumulate )( const T &, const T &, const int & )>
void cast_zlight(
    const array_of_grids_of<T> &output_caches,
    const array_of_grids_of<const T> &input_arrays,
    const array_of_grids_of<const bool> &floor_caches,
    const tripoint_bub_ms &origin, const int offset_distance, const T numerator,
    vertical_direction dir )
{
    calc_cache<T, calc> intensity_of( numerator );
    cata::list<span<T>> spans;
    if( dir == vertical_direction::DOWN || dir == vertical_direction::BOTH ) {
        // Down lateral
        // @..
        //  ..
        //   .
        cast_horizontal_zlight_segment < 0, 1, 1, 0, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // @
        // ..
        // ...
        cast_horizontal_zlight_segment < 1, 0, 0, 1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        //   .
        //  ..
        // @..
        cast_horizontal_zlight_segment < 0, -1, 1, 0, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ...
        // ..
        // @
        cast_horizontal_zlight_segment < -1, 0, 0, 1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ..@
        // ..
        // .
        cast_horizontal_zlight_segment < 0, 1, -1, 0, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        //   @
        //  ..
        // ...
        cast_horizontal_zlight_segment < 1, 0, 0, -1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // .
        // ..
        // ..@
        cast_horizontal_zlight_segment < 0, -1, -1, 0, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ...
        //  ..
        //   @
        cast_horizontal_zlight_segment < -1, 0, 0, -1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );

        // Straight down
        // @.
        // ..
        cast_vertical_zlight_segment < 1, 1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ..
        // @.
        cast_vertical_zlight_segment < 1, -1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // .@
        // ..
        cast_vertical_zlight_segment < -1, 1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ..
        // .@
        cast_vertical_zlight_segment < -1, -1, -1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
    }

    if( dir == vertical_direction::UP || dir == vertical_direction::BOTH ) {
        // Up lateral
        // @..
        //  ..
        //   .
        cast_horizontal_zlight_segment < 0, 1, 1, 0, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // @
        // ..
        // ...
        cast_horizontal_zlight_segment < 1, 0, 0, 1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ..@
        // ..
        // .
        cast_horizontal_zlight_segment < 0, -1, 1, 0, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        //   @
        //  ..
        // ...
        cast_horizontal_zlight_segment < -1, 0, 0, 1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        //   .
        //  ..
        // @..
        cast_horizontal_zlight_segment < 0, 1, -1, 0, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ...
        // ..
        // @
        cast_horizontal_zlight_segment < 1, 0, 0, -1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // .
        // ..
        // ..@
        cast_horizontal_zlight_segment < 0, -1, -1, 0, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ...
        //  ..
        //   @
        cast_horizontal_zlight_segment < -1, 0, 0, -1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );

        // Straight up
        // @.
        // ..
        cast_vertical_zlight_segment < 1, 1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ..
        // @.
        cast_vertical_zlight_segment < 1, -1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // .@
        // ..
        cast_vertical_zlight_segment < -1, 1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
        // ..
        // .@
        cast_vertical_zlight_segment < -1, -1, 1, T, calc, is_transparent, accumulate > (
            output_caches, input_arrays, floor_caches, origin, offset_distance,
            intensity_of, spans );
    }
}

// Personal fork, batch E (tools/perf/MAPCACHE_E.md): the segments of
// cast_zlight, by index in the order it runs them (0-7 down lateral, 8-11
// straight down, 12-19 up lateral, 20-23 straight up), for the sight cast.
// Each segment's writes depend only on the origin, the offset distance and the
// inputs inside its own region, and the segments merge by max, so a segment
// whose region holds no changed input writes what it wrote before.
namespace
{
struct segment_geometry {
    bool vertical;
    // lateral: xx, xy, yx, yy, z transforms; straight: x, y, z (a, b, z)
    int a;
    int b;
    int c;
    int d;
    int z;
};
constexpr std::array<segment_geometry, zlight_segments> segment_geometries = { {
        { false, 0, 1, 1, 0, -1 }, { false, 1, 0, 0, 1, -1 }, { false, 0, -1, 1, 0, -1 }, { false, -1, 0, 0, 1, -1 },
        { false, 0, 1, -1, 0, -1 }, { false, 1, 0, 0, -1, -1 }, { false, 0, -1, -1, 0, -1 }, { false, -1, 0, 0, -1, -1 },
        { true, 1, 1, 0, 0, -1 }, { true, 1, -1, 0, 0, -1 }, { true, -1, 1, 0, 0, -1 }, { true, -1, -1, 0, 0, -1 },
        { false, 0, 1, 1, 0, 1 }, { false, 1, 0, 0, 1, 1 }, { false, 0, -1, 1, 0, 1 }, { false, -1, 0, 0, 1, 1 },
        { false, 0, 1, -1, 0, 1 }, { false, 1, 0, 0, -1, 1 }, { false, 0, -1, -1, 0, 1 }, { false, -1, 0, 0, -1, 1 },
        { true, 1, 1, 0, 0, 1 }, { true, 1, -1, 0, 0, 1 }, { true, -1, 1, 0, 0, 1 }, { true, -1, -1, 0, 0, 1 },
    }
};
} // namespace

bool zlight_segment_reads( const int segment, const tripoint_rel_ms &rel )
{
    const segment_geometry &g = segment_geometries[segment];
    if( g.vertical ) {
        // x = ox + dx * a, y = oy + dy * b, z = oz + dz * z; 0 <= dx, dy <= dz, dz >= 1
        const int dx = rel.x() * g.a;
        const int dy = rel.y() * g.b;
        const int dz = rel.z() * g.z;
        return dz >= 1 && dx >= 0 && dx <= dz && dy >= 0 && dy <= dz;
    }
    // x = ox + dx * xx + dy * xy, y = oy + dx * yx + dy * yy, z = oz + dz * z;
    // dy >= 1, 0 <= dx <= dy, 0 <= dz <= dy (each transform pair has one non-zero)
    const int dy = g.b != 0 ? rel.x() * g.b : rel.y() * g.d;
    const int dx = g.a != 0 ? rel.x() * g.a : rel.y() * g.c;
    const int dz = rel.z() * g.z;
    return dy >= 1 && dx >= 0 && dx <= dy && dz >= 0 && dz <= dy;
}

void cast_zlight_segments_logged(
    const array_of_grids_of<float> &output_caches,
    const array_of_grids_of<const float> &input_arrays,
    const array_of_grids_of<const bool> &floor_caches,
    const tripoint_bub_ms &origin, const int offset_distance, const float numerator,
    const uint32_t mask, std::array<std::vector<zlight_write>, zlight_segments> &logs )
{
    calc_cache<float, sight_calc> intensity_of( numerator );
    cata::list<span<float>> spans;
#define CATA_ZLIGHT_LATERAL( I, XX, XY, YX, YY, Z ) \
    if( mask & ( 1u << ( I ) ) ) { \
        logs[I].clear(); \
        cast_horizontal_zlight_segment<XX, XY, YX, YY, Z, float, sight_calc, sight_check, \
                                       accumulate_transparency, true>( output_caches, input_arrays, floor_caches, \
                                               origin, offset_distance, intensity_of, spans, &logs[I] ); \
    }
#define CATA_ZLIGHT_STRAIGHT( I, X, Y, Z ) \
    if( mask & ( 1u << ( I ) ) ) { \
        logs[I].clear(); \
        cast_vertical_zlight_segment<X, Y, Z, float, sight_calc, sight_check, \
                                     accumulate_transparency, true>( output_caches, input_arrays, floor_caches, \
                                             origin, offset_distance, intensity_of, spans, &logs[I] ); \
    }
    CATA_ZLIGHT_LATERAL( 0, 0, 1, 1, 0, -1 )
    CATA_ZLIGHT_LATERAL( 1, 1, 0, 0, 1, -1 )
    CATA_ZLIGHT_LATERAL( 2, 0, -1, 1, 0, -1 )
    CATA_ZLIGHT_LATERAL( 3, -1, 0, 0, 1, -1 )
    CATA_ZLIGHT_LATERAL( 4, 0, 1, -1, 0, -1 )
    CATA_ZLIGHT_LATERAL( 5, 1, 0, 0, -1, -1 )
    CATA_ZLIGHT_LATERAL( 6, 0, -1, -1, 0, -1 )
    CATA_ZLIGHT_LATERAL( 7, -1, 0, 0, -1, -1 )
    CATA_ZLIGHT_STRAIGHT( 8, 1, 1, -1 )
    CATA_ZLIGHT_STRAIGHT( 9, 1, -1, -1 )
    CATA_ZLIGHT_STRAIGHT( 10, -1, 1, -1 )
    CATA_ZLIGHT_STRAIGHT( 11, -1, -1, -1 )
    CATA_ZLIGHT_LATERAL( 12, 0, 1, 1, 0, 1 )
    CATA_ZLIGHT_LATERAL( 13, 1, 0, 0, 1, 1 )
    CATA_ZLIGHT_LATERAL( 14, 0, -1, 1, 0, 1 )
    CATA_ZLIGHT_LATERAL( 15, -1, 0, 0, 1, 1 )
    CATA_ZLIGHT_LATERAL( 16, 0, 1, -1, 0, 1 )
    CATA_ZLIGHT_LATERAL( 17, 1, 0, 0, -1, 1 )
    CATA_ZLIGHT_LATERAL( 18, 0, -1, -1, 0, 1 )
    CATA_ZLIGHT_LATERAL( 19, -1, 0, 0, -1, 1 )
    CATA_ZLIGHT_STRAIGHT( 20, 1, 1, 1 )
    CATA_ZLIGHT_STRAIGHT( 21, 1, -1, 1 )
    CATA_ZLIGHT_STRAIGHT( 22, -1, 1, 1 )
    CATA_ZLIGHT_STRAIGHT( 23, -1, -1, 1 )
#undef CATA_ZLIGHT_LATERAL
#undef CATA_ZLIGHT_STRAIGHT
}

uint32_t zlight_segments_of( const vertical_direction dir )
{
    uint32_t mask = 0;
    if( dir == vertical_direction::DOWN || dir == vertical_direction::BOTH ) {
        mask |= 0x000fffu;
    }
    if( dir == vertical_direction::UP || dir == vertical_direction::BOTH ) {
        mask |= 0xfff000u;
    }
    return mask;
}

// I can't figure out how to make implicit instantiation work when the parameters of
// the template-supplied function pointers are involved, so I'm explicitly instantiating instead.
template void cast_zlight<float, sight_calc, sight_check, accumulate_transparency>(
    const array_of_grids_of<float> &output_caches,
    const array_of_grids_of<const float> &input_arrays,
    const array_of_grids_of<const bool> &floor_caches,
    const tripoint_bub_ms &origin, int offset_distance, float numerator,
    vertical_direction dir );

template void cast_zlight<fragment_cloud, shrapnel_calc, shrapnel_check, accumulate_fragment_cloud>(
    const array_of_grids_of<fragment_cloud> &output_caches,
    const array_of_grids_of<const fragment_cloud> &input_arrays,
    const array_of_grids_of<const bool> &floor_caches,
    const tripoint_bub_ms &origin, int offset_distance, fragment_cloud numerator,
    vertical_direction dir );
