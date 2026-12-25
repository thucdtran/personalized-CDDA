#pragma once
#ifndef CATA_SRC_RNG_H
#define CATA_SRC_RNG_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "coords_fwd.h"
#include "units.h"

class map;
class time_duration;
template<typename Tripoint>
class tripoint_range;

// All PRNG functions use an engine, see the C++11 <random> header
// By default, that engine is seeded by time on first call to such a function.
// If this function is called with a non-zero seed then the engine will be
// seeded (or re-seeded) with the given seed.
void rng_set_engine_seed( unsigned int seed );

// Personal fork (tools/perf/SWITCHES.md): the engine below steps without a
// division, and rng() maps its output to a range inline, the way this platform's
// std::uniform_int_distribution does; same numbers in the same order. false
// (CATA_NO_FAST_RNG set at startup, or the startup self-check failing on this
// platform): the plain formula and the standard distribution.
namespace rng_perf
{
extern bool fast;
} // namespace rng_perf
// Tests only: runs the startup self-check again.
bool rng_perf_fast_path_matches_std_for_test();

// The same generator as std::minstd_rand0 (x = x * 16807 mod 2^31 - 1, same seeding,
// same outputs), with the step computed without a division.
class cata_minstd_rand0
{
    public:
        using result_type = std::minstd_rand0::result_type;
        static constexpr result_type multiplier = 16807;
        static constexpr result_type increment = 0;
        static constexpr result_type modulus = 2147483647;
        static constexpr result_type default_seed = 1;
        static constexpr result_type min() {
            return 1;
        }
        static constexpr result_type max() {
            return modulus - 1;
        }
        cata_minstd_rand0() = default;
        explicit cata_minstd_rand0( result_type s ) {
            seed( s );
        }
        void seed( result_type s = default_seed ) {
            const result_type r = s % modulus;
            x_ = r == 0 ? default_seed : r;
        }
        result_type operator()() {
            x_ = rng_perf::fast ? step_fast( x_ ) : step_plain( x_ );
            return x_;
        }
        static result_type step_plain( result_type x ) {
            return static_cast<result_type>( static_cast<uint64_t>( x ) * multiplier % modulus );
        }
        static result_type step_fast( result_type x ) {
            // 2^31 is 1 mod (2^31 - 1), so t = hi * 2^31 + lo is hi + lo mod it.
            const uint64_t t = static_cast<uint64_t>( x ) * multiplier;
            uint64_t r = ( t & modulus ) + ( t >> 31 );
            if( r >= modulus ) {
                r -= modulus;
            }
            return static_cast<result_type>( r );
        }
        void discard( unsigned long long n ) {
            for( ; n > 0; --n ) {
                ( *this )();
            }
        }
        friend bool operator==( const cata_minstd_rand0 &a, const cata_minstd_rand0 &b ) {
            return a.x_ == b.x_;
        }
        friend bool operator!=( const cata_minstd_rand0 &a, const cata_minstd_rand0 &b ) {
            return a.x_ != b.x_;
        }
        // Written and read as std::minstd_rand0 is: its state as one decimal number.
        template<class CharT, class Traits>
        friend std::basic_ostream<CharT, Traits> &operator<<( std::basic_ostream<CharT, Traits> &os,
                const cata_minstd_rand0 &e ) {
            const typename std::basic_ostream<CharT, Traits>::fmtflags flags = os.flags();
            const CharT fill = os.fill();
            os.flags( std::ios_base::dec | std::ios_base::left );
            os.fill( os.widen( ' ' ) );
            os << e.x_;
            os.flags( flags );
            os.fill( fill );
            return os;
        }
        template<class CharT, class Traits>
        friend std::basic_istream<CharT, Traits> &operator>>( std::basic_istream<CharT, Traits> &is,
                cata_minstd_rand0 &e ) {
            const typename std::basic_istream<CharT, Traits>::fmtflags flags = is.flags();
            is.flags( std::ios_base::dec );
            result_type x;
            if( is >> x ) {
                e.x_ = x;
            }
            is.flags( flags );
            return is;
        }
    private:
        result_type x_ = default_seed;
};

using cata_default_random_engine = cata_minstd_rand0;
cata_default_random_engine::result_type rng_get_first_seed();
cata_default_random_engine &rng_get_engine();
unsigned int rng_bits();

// Copies of the world and item-seed engines, taken without drawing from or tracing
// them.  Comparing two snapshots tells whether any simulation randomness was drawn
// in between (cosmetic randomness is not included).
struct rng_state_snapshot {
    cata_default_random_engine world;
    cata_default_random_engine item_seed;
    bool operator==( const rng_state_snapshot &o ) const {
        return world == o.world && item_seed == o.item_seed;
    }
};
rng_state_snapshot rng_snapshot_state();

// Per-item random seed (item::seed: tile layering variety, weather noise in
// temperature catch-up). Drawn from its own engine, re-seeded with the world
// engine, so that constructing an item (including temporaries made by UI and
// cache code) does not consume numbers from the world simulation's stream.
int rng_item_seed();

// Presentation-only randomness (sprite variants, popup placement, map colours,
// sound playback). Own engine per thread, never re-seeded: whether and how
// often the UI draws must not change the world simulation's random stream
// (replays, equivalence checks).
int rng_cosmetic( int lo, int hi );
unsigned int rng_cosmetic_bits();
double rng_cosmetic_float( double lo, double hi );
inline bool one_in_cosmetic( int chance )
{
    return chance <= 1 || rng_cosmetic( 0, chance - 1 ) == 0;
}

// Determinism debugging (off by default). While enabled, every access to the
// global engine records the engine state and the caller's stack, as offsets
// into the executable, so the draw sequences of two runs from one seed can be
// diffed to the first differing draw. tools/perf/rng-trace-diff.sh symbolises.
struct rng_trace_entry {
    unsigned int state;
    int turn;
    std::array<std::ptrdiff_t, 10> frames;
};
void rng_trace_enable( bool enable );
std::vector<rng_trace_entry> &rng_trace();
// load address of the executable; the frames above are relative to it
std::ptrdiff_t rng_trace_base_offset();

int rng( int lo, int hi );
double rng_float( double lo, double hi );

template<typename U>
units::quantity<double, U> rng_float( units::quantity<double, U> lo,
                                      units::quantity<double, U> hi )
{
    return { rng_float( lo.value(), hi.value() ), U{} };
}

units::angle random_direction();

bool one_in( int chance );

// A run of one_in( chance ) rolls, for loops that roll once per item
// (tools/perf/PARALLEL_MONSTERS.md).  Each roll() gives exactly what
// one_in( chance ) would give at that point and steps the world engine the
// same way; the run fetches the engine once instead of once per roll.  While
// draws are recorded or traced, while a background load watches draws, or
// with the fast dice off, every roll goes through one_in(), so those tools see
// each draw as before.
class one_in_run
{
    public:
        explicit one_in_run( int chance );
        bool roll();
    private:
        int chance_;
        // nullptr: roll through one_in()
        cata_default_random_engine *eng_ = nullptr;
};
// A run of one_in( chance ) rolls drawn by gaps: for a loop that rolls once per item and
// only acts on a hit.  Each roll() still hits with 1 in chance, independently of the
// others, but one draw (two engine steps) gives the number of misses before the next
// hit, so a long run of misses costs one draw.  Same odds as one_in_run, other draws:
// a seed gives a different game than rolling per item.  Integer arithmetic only, so
// the same on every platform.
class one_in_gaps
{
    public:
        // The gap table for one chance; build it once (it is about 900 numbers for 20).
        explicit one_in_gaps( int chance );
        // The number of misses before the next hit: n with odds (1 - 1/chance)^n / chance.
        int draw() const;
    private:
        // a draw u in [0, R^2) gives more than n misses when u < more_than_[n]
        std::vector<std::uint64_t> more_than_;
};
class one_in_by_gaps
{
    public:
        explicit one_in_by_gaps( const one_in_gaps &gaps ) : gaps_( gaps ) {}
        bool roll() {
            if( misses_ < 0 ) {
                misses_ = gaps_.draw();
            }
            if( misses_ > 0 ) {
                --misses_;
                return false;
            }
            misses_ = -1;
            return true;
        }
    private:
        const one_in_gaps &gaps_;
        // misses left before the next hit; -1: not drawn yet
        int misses_ = -1;
};
bool one_turn_in( const time_duration &duration );
bool x_in_y( double x, double y );
int dice( int number, int sides );

// Returns x + x_in_y( x-int(x), 1 )
int roll_remainder( double value );
inline int roll_remainder( float value )
{
    return roll_remainder( static_cast<double>( value ) );
}

int djb2_hash( const unsigned char *input );

// Generates a deterministic sequence of uniform ints.
// Note that this doesn't use or modify the global rng state but uses the seed given as parameter.
// @param count length of sequence to generate
// @param lo minimum value in sequence
// @param hi maximum value in sequence
// @param seed seed to use
// @returns deterministic vector of uniform ints
std::vector<int> rng_sequence( size_t count, int lo, int hi, int seed = 42 );

double rng_normal( double lo, double hi );

inline double rng_normal( double hi )
{
    return rng_normal( 0.0, hi );
}

float normal_roll_chance( float center, float stddev, float difficulty );

double normal_roll( double mean, double stddev );

double chi_squared_roll( double trial_num );

double rng_exponential( double min, double mean );

inline double rng_exponential( double mean )
{
    return rng_exponential( 0.0, mean );
}

double exponential_roll( double lambda );

// Return a random string of [A-Za-z] characters of the given length
std::string random_string( size_t length );

/**
 * Returns a random entry in the container.
 * The container must have a `size()` function and must support iterators as usual.
 * For empty containers it returns the given default object.
 * `C` is the container type,
 * `D` is the type of the default value (which may differ from the return type)
 * `V` is the type of the elements in the container.
 * Note that this function does not return a reference because the default value could be
 * a temporary object that is not valid after this function has left:
 * \code random_entry( vect, std::string("default") ); \endcode
 */
template<typename C, typename D, typename V = typename C::value_type>
inline V random_entry( const C &container, D default_value )
{
    if( container.empty() ) {
        return default_value;
    }
    auto iter = container.begin();
    std::advance( iter, rng( 0, container.size() - 1 ) );
    return *iter;
}
/**
 * Same as above but returns a reference to the chosen entry (if the container
 * is not empty) or an empty `optional` object (if the container is empty).
 * This function handles empty containers without requiring an instance of the
 * contained type when container is empty.
 */
template<typename C>
inline auto random_entry_opt( C &container ) ->
std::optional<decltype( std::ref( *container.begin() ) )>
{
    if( container.empty() ) {
        return std::nullopt;
    }
    auto iter = container.begin();
    std::advance( iter, rng( 0, container.size() - 1 ) );
    return std::ref( *iter );
}
/**
 * Same as above, but returns a default constructed value if the container
 * is empty.
 */
template<typename C, typename V = typename C::value_type>
inline V random_entry( const C &container )
{
    if( container.empty() ) {
        return V();
    }
    typename C::const_iterator iter = container.begin();
    std::advance( iter, rng( 0, container.size() - 1 ) );
    return *iter;
}

template<typename ...T>
class is_std_array_helper : public std::false_type
{
};
template<typename T, std::size_t N>
class is_std_array_helper<std::array<T, N>> : public std::true_type
{
};
template<typename T>
class is_std_array : public is_std_array_helper<std::decay_t<T>>
{
};

/**
 * Same as above, but with a statically allocated default value (using the default
 * constructor). This allows to return a reference, either into the given container
 * or to the default value.
 */
template<typename C, typename V = typename C::value_type>
inline std::enable_if_t < !is_std_array<C>::value,
       const V & > random_entry_ref( const C &container )
{
    if( container.empty() ) {
        static const V default_value = V();
        return default_value;
    }
    auto iter = container.begin();
    std::advance( iter, rng( 0, container.size() - 1 ) );
    return *iter;
}
template<typename V, std::size_t N>
inline const V &random_entry_ref( const std::array<V, N> &container )
{
    static_assert( N > 0, "Need a non-empty array to get a random value from it" );
    return container[rng( 0, N - 1 )];
}
/**
 * Returns a random entry in the container and removes it from the container.
 * The container must not be empty!
 */
template<typename C, typename V = typename C::value_type>
inline V random_entry_removed( C &container )
{
    auto iter = container.begin();
    std::advance( iter, rng( 0, container.size() - 1 ) );
    V result = std::move( *iter ); // Copy because the original is removed and thereby destroyed
    container.erase( iter );
    return result;
}

/// Returns a range enclosing all valid points of the map.
tripoint_range<tripoint_bub_ms> points_in_range_bub( const map &m );
// Restricts the points to the specified Z level.
tripoint_range<tripoint_bub_ms> points_in_level_range( const map &m, int z );
/// Returns a random point in the given range that satisfies the given predicate ( if any ).
std::optional<tripoint_bub_ms> random_point( const tripoint_range<tripoint_bub_ms> &range,
        const std::function<bool( const tripoint_bub_ms & )> &predicate );
/// Same as other random_point with a range enclosing all valid points of the map.
std::optional<tripoint_bub_ms> random_point( const map &m,
        const std::function<bool( const tripoint_bub_ms & )> &predicate );
std::optional<tripoint_bub_ms> random_point_on_level( const map &m, int z,
        const std::function<bool( const tripoint_bub_ms & )> &predicate );

// A random coordinate within a map, excluding a border
int rng_map_coord( int border );
template<typename Point>
// A random point within a map, excluding a border
Point rng_map_point( int border = 0 )
{
    return { rng_map_coord( border ), rng_map_coord( border ) };
}
// A random tripoint within a map, with a given z coordinate, excluding a border
template<typename Tripoint>
Tripoint rng_map_point( int border, int z )
{
    return { rng_map_coord( border ), rng_map_coord( border ), z };
}


#endif // CATA_SRC_RNG_H
