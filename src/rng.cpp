#include "rng.h"
#include "rng_snapshot.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#if defined(__linux__) || defined(__APPLE__)
#include <dlfcn.h>
#include <execinfo.h>
#endif

#include "background_load.h"
#include "calendar.h"
#include "cata_assert.h"
#include "cata_utility.h"
#include "debug.h"
#include "units.h"

namespace
{
// The value std::uniform_int_distribution<int>( lo, hi )( eng ) gives for a
// minstd_rand0 engine on this platform's standard library, computed inline.
// Returns false (eng untouched) for a range it doesn't cover; then use std.
template<class Eng>
bool fast_uniform_int( Eng &eng, const int lo, const int hi, int &out )
{
#if defined(__GLIBCXX__)
    // libstdc++'s downscaling path.  For this engine every value fits in 32 bits,
    // so 32-bit arithmetic gives the same numbers as its common_type arithmetic.
    using uctype = std::common_type_t<typename Eng::result_type, unsigned int>;
    constexpr uctype urngmin = Eng::min();
    constexpr uctype urngrange = static_cast<uctype>( Eng::max() ) - urngmin;
    static_assert( urngrange <= UINT32_MAX, "engine range must fit in 32 bits" );
    const uctype urange = static_cast<uctype>( hi ) - static_cast<uctype>( lo );
    if( !( urngrange > urange ) ) {
        return false;
    }
    const uint32_t uerange = static_cast<uint32_t>( urange ) + 1;
    const uint32_t scaling = static_cast<uint32_t>( urngrange ) / uerange;
    const uint32_t past = uerange * scaling;
    uint32_t ret;
    do {
        ret = static_cast<uint32_t>( eng() - urngmin );
    } while( ret >= past );
    out = static_cast<int>( static_cast<uctype>( ret / scaling ) + static_cast<uctype>( lo ) );
    return true;
#elif defined(_LIBCPP_VERSION)
    // libc++: the fewest bits w covering the range, taken by __independent_bits_engine
    // from one engine call (rejecting the top of the engine's range), and the value
    // rejected if not below the range.  Ranges needing more than 30 bits take more
    // than one engine call per value; those go to std.
    using utype = uint32_t;
    using eresult = typename Eng::result_type;
    const utype rp = static_cast<utype>( hi ) - static_cast<utype>( lo ) + 1U;
    if( rp == 1 ) {
        out = lo;
        return true;
    }
    if( rp == 0 ) {
        return false;
    }
    size_t w = 32 - __builtin_clz( rp ) - 1;
    if( ( rp & ( UINT32_MAX >> ( 32 - w ) ) ) != 0 ) {
        ++w;
    }
    if( w > 30 ) {
        return false;
    }
    using wtype = std::conditional_t < sizeof( eresult ) <= sizeof( utype ), utype, eresult >;
    constexpr wtype engine_range = static_cast<wtype>( Eng::max() ) - static_cast<wtype>
                                   ( Eng::min() ) + 1;
    const wtype y0 = ( engine_range >> w ) << w;
    const eresult mask0 = static_cast<eresult>( ~0U ) >> ( 32 - w );
    utype u;
    do {
        eresult e;
        do {
            e = eng() - Eng::min();
        } while( e >= y0 );
        u = static_cast<utype>( e & mask0 );
    } while( u >= rp );
    out = static_cast<int>( u + static_cast<utype>( lo ) );
    return true;
#else
    ( void )eng;
    ( void )lo;
    ( void )hi;
    ( void )out;
    return false;
#endif
}

// Whether the fast generator step and fast_uniform_int give exactly what
// std::minstd_rand0 and std::uniform_int_distribution give on this platform.
bool fast_path_matches_std()
{
    for( const unsigned long s : {
             0UL, 1UL, 2UL, 16807UL, 2147483646UL, 2147483647UL, 2147483648UL, 4294967295UL, 4242UL
         } ) {
        // NOLINTNEXTLINE(cata-determinism)
        std::minstd_rand0 reference( static_cast<std::minstd_rand0::result_type>( s ) );
        // NOLINTNEXTLINE(cata-determinism)
        cata_minstd_rand0 plain( static_cast<cata_minstd_rand0::result_type>( s ) );
        cata_minstd_rand0::result_type x = plain();
        if( x != reference() ) {
            return false;
        }
        for( int i = 0; i < 2000; ++i ) {
            x = cata_minstd_rand0::step_fast( x );
            if( x != reference() ) {
                return false;
            }
        }
    }
    static const int los[] = { 0, 0, 0, 0, 1, -5, -100, 0, INT_MIN / 2, -1, 0, 0, 10, 7 };
    static const int his[] = { 0, 1, 19, 99, 6, 5, 100, 1 << 20, 0, 1, ( 1 << 30 ) - 1, 1 << 30, 10000000, 7 };
    // NOLINTNEXTLINE(cata-determinism)
    std::minstd_rand0 a( 4242 );
    // NOLINTNEXTLINE(cata-determinism)
    std::minstd_rand0 b( 4242 );
    std::uniform_int_distribution<int> dist;
    for( int round = 0; round < 300; ++round ) {
        for( size_t k = 0; k < std::size( los ); ++k ) {
            const int lo = los[k];
            const int hi = his[k] + round % 37;
            const std::uniform_int_distribution<int>::param_type param( lo, hi );
            const int expected = dist( a, param );
            int got;
            if( !fast_uniform_int( b, lo, hi, got ) ) {
                got = dist( b, param );
            }
            if( got != expected || a != b ) {
                return false;
            }
        }
    }
    return true;
}
} // namespace

bool rng_perf::fast = std::getenv( "CATA_NO_FAST_RNG" ) == nullptr && fast_path_matches_std();

bool rng_perf_fast_path_matches_std_for_test()
{
    return fast_path_matches_std();
}

static rng_draw_log *rng_recording = nullptr;

unsigned int rng_bits()
{
    if( rng_recording ) {
        rng_recording->draws.push_back( { true, 0, 0 } );
    }
    // Whole uint range.
    static std::uniform_int_distribution<unsigned int> rng_uint_dist;
    return rng_uint_dist( rng_get_engine() );
}

int rng( int lo, int hi )
{
    if( rng_recording ) {
        rng_recording->draws.push_back( { false, lo, hi } );
    }
    static std::uniform_int_distribution<int> rng_int_dist;
    if( lo > hi ) {
        std::swap( lo, hi );
    }
    cata_default_random_engine &eng = rng_get_engine();
    if( rng_perf::fast ) {
        int out;
        if( fast_uniform_int( eng, lo, hi, out ) ) {
            return out;
        }
    }
    return rng_int_dist( eng, std::uniform_int_distribution<>::param_type( lo, hi ) );
}

double rng_float( double lo, double hi )
{
    static std::uniform_real_distribution<double> rng_real_dist;
    if( lo > hi ) {
        std::swap( lo, hi );
    }
    if( std::isfinite( lo ) && std::isfinite( hi ) ) {
        return rng_real_dist( rng_get_engine(), std::uniform_real_distribution<>::param_type( lo, hi ) );
    }
    debugmsg( "rng_float called with nan/inf" );
    return 0;
}

units::angle random_direction()
{
    return rng_float( 0_pi_radians, 2_pi_radians );
}

// Returns the area under a curve with provided standard deviation and center
// from difficulty to positive infinity. That is, the chance that a normal roll on
// said curve will return a value of difficulty or greater.
float normal_roll_chance( float center, float stddev, float difficulty )
{
    cata_assert( stddev >= 0.f );
    // We're going to be using them a lot, so let's name our variables.
    // M = the given "center" of the curve
    // S = the given standard deviation of the curve
    // A = the difficulty
    // So, the equation of the normal curve is...
    // y = (1.f/(S*std::sqrt(2 * M_PI))) * exp(-(std::pow(x - M, 2))/(2 * std::pow(S, 2)))
    // Thanks to wolfram alpha, we know the integral of that from A to B to be
    // 0.5 * (erf((M-A)/(std::sqrt(2) * S)) - erf((M-B)/(std::sqrt(2) * S)))
    // And since we know B to be infinity, we can simplify that to
    // 0.5 * (erfc((A-m)/(std::sqrt(2)* S))+sgn(S)-1) (as long as S != 0)
    // Wait a second, what are erf, erfc and sgn?
    // Oh, those are the error function, complementary error function, and sign function
    // Luckily, erf() is provided to us in math.h, and erfc is just 1 - erf
    // Sign is pretty obvious x > 0 ? x == 0 ? 0 : 1 : -1;
    // Since we know S will always be > 0, that term vanishes.

    // With no standard deviation, we will always return center
    if( stddev == 0.f ) {
        return ( center > difficulty ) ? 1.f : 0.f;
    }

    float numerator = difficulty - center;
    float denominator = std::sqrt( 2 ) * stddev;
    float compl_erf = 1.f - std::erf( numerator / denominator );
    return 0.5 * compl_erf;
}

double normal_roll( double mean, double stddev )
{
    static std::normal_distribution<double> rng_normal_dist;
    // Clear cached state -- some implementations (Box-Muller) generate pairs
    // and cache the spare, which survives engine re-seeding.
    rng_normal_dist.reset();
    return rng_normal_dist( rng_get_engine(), std::normal_distribution<>::param_type( mean, stddev ) );
}

double exponential_roll( double lambda )
{
    static std::exponential_distribution<double> rng_exponential_dist;
    rng_exponential_dist.reset();
    return rng_exponential_dist( rng_get_engine(),
                                 std::exponential_distribution<>::param_type( lambda ) );
}

double chi_squared_roll( double trial_num )
{
    static std::chi_squared_distribution<double> rng_chi_squared_dist;
    // chi_squared internally uses gamma_distribution which may cache state.
    rng_chi_squared_dist.reset();
    return rng_chi_squared_dist( rng_get_engine(),
                                 std::chi_squared_distribution<>::param_type( trial_num ) );
}

double rng_exponential( double min, double mean )
{
    const double adjusted_mean = mean - min;
    if( adjusted_mean <= 0.0 ) {
        return 0.0;
    }
    // lambda = 1 / mean
    return min + exponential_roll( 1.0 / adjusted_mean );
}

bool one_in( int chance )
{
    return chance <= 1 || rng( 0, chance - 1 ) == 0;
}

bool one_turn_in( const time_duration &duration )
{
    return one_in( to_turns<int>( duration ) );
}

bool x_in_y( double x, double y )
{
    return rng_float( 0.0, 1.0 ) <= x / y;
}

int dice( int number, int sides )
{
    int ret = 0;
    for( int i = 0; i < number; i++ ) {
        ret += rng( 1, sides );
    }
    return ret;
}

// probabilistically round a double to an int
// 1.3 has a 70% chance of rounding to 1, 30% chance to 2.
int roll_remainder( double value )
{
    double integ;
    double frac = modf( value, &integ );
    if( value > 0.0 && value > integ && x_in_y( frac, 1.0 ) ) {
        integ++;
    } else if( value < 0.0 && value < integ && x_in_y( -frac, 1.0 ) ) {
        integ--;
    }

    return integ;
}

// http://www.cse.yorku.ca/~oz/hash.html
// for world seeding.
int djb2_hash( const unsigned char *input )
{
    unsigned int hash = 5381;
    unsigned char c = *input++;
    while( c != '\0' ) {
        hash = ( ( hash << 5 ) + hash ) + c; /* hash * 33 + c */
        c = *input++;
    }
    return hash;
}

std::vector<int> rng_sequence( size_t count, int lo, int hi, int seed )
{
    if( lo > hi ) {
        std::swap( lo, hi );
    }
    std::vector<int> result;
    result.reserve( count );

    // NOLINTNEXTLINE(cata-determinism)
    cata_default_random_engine eng( seed );
    std::uniform_int_distribution<int> rng_int_dist;
    const std::uniform_int_distribution<int>::param_type param( lo, hi );
    for( size_t i = 0; i < count; i++ ) {
        result.push_back( rng_int_dist( eng, param ) );
    }
    return result;
}

double rng_normal( double lo, double hi )
{
    if( lo > hi ) {
        std::swap( lo, hi );
    }

    const double range = ( hi - lo ) / 4;
    if( range == 0.0 ) {
        return hi;
    }
    double val = normal_roll( ( hi + lo ) / 2, range );
    return clamp( val, lo, hi );
}

cata_default_random_engine::result_type rng_get_first_seed()
{
    using rep = std::chrono::high_resolution_clock::rep;
    static rep seed = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    return static_cast<cata_default_random_engine::result_type>( seed );
}

namespace
{
bool rng_tracing = false;
} // namespace

std::vector<rng_trace_entry> &rng_trace()
{
    static std::vector<rng_trace_entry> trace;
    return trace;
}

void rng_trace_enable( bool enable )
{
    rng_tracing = enable;
}

std::ptrdiff_t rng_trace_base_offset()
{
#if defined(__linux__) || defined(__APPLE__)
    Dl_info info;
    if( dladdr( reinterpret_cast<void *>( &rng_trace_enable ), &info ) != 0 ) {
        return reinterpret_cast<std::ptrdiff_t>( info.dli_fbase );
    }
#endif
    return 0;
}

static void rng_trace_record( const cata_default_random_engine &eng )
{
    rng_trace_entry e{};
    cata_default_random_engine copy = eng;
    // the next value is a function of the state alone
    e.state = static_cast<unsigned int>( copy() );
    e.turn = to_turns<int>( calendar::turn - calendar::turn_zero );
#if defined(__linux__) || defined(__APPLE__)
    static const std::ptrdiff_t base = rng_trace_base_offset();
    std::array<void *, 12> raw{};
    const int n = backtrace( raw.data(), static_cast<int>( raw.size() ) );
    // skip this function and rng_get_engine
    for( int i = 2; i < n && i - 2 < static_cast<int>( e.frames.size() ); ++i ) {
        e.frames[i - 2] = reinterpret_cast<std::ptrdiff_t>( raw[i] ) - base;
    }
#endif
    rng_trace().push_back( e );
}

static cata_default_random_engine &rng_world_engine()
{
    // NOLINTNEXTLINE(cata-determinism)
    static cata_default_random_engine eng( rng_get_first_seed() );
    return eng;
}

// While a background data load's result is pending, a draw on the main thread would
// give the load different numbers than loading in order; the result is then not used.
static void watch_background_load_draw()
{
    if( background_load::watching_rng() && !background_load::on_worker() ) {
        background_load::note_main_thread_rng_draw();
    }
}

cata_default_random_engine &rng_get_engine()
{
    watch_background_load_draw();
    cata_default_random_engine &eng = rng_world_engine();
    if( rng_recording ) {
        ++rng_recording->engine_accesses;
    }
    if( rng_tracing ) {
        rng_trace_record( eng );
    }
    return eng;
}

one_in_run::one_in_run( const int chance ) : chance_( chance )
{
    if( chance > 1 && rng_perf::fast && rng_recording == nullptr && !rng_tracing &&
        !background_load::watching_rng() ) {
        eng_ = &rng_world_engine();
    }
}

bool one_in_run::roll()
{
    int out;
    if( eng_ != nullptr && fast_uniform_int( *eng_, 0, chance_ - 1, out ) ) {
        return out == 0;
    }
    return one_in( chance_ );
}

namespace
{
// the number of values one engine step gives (R)
constexpr std::uint64_t engine_span = static_cast<std::uint64_t>( cata_default_random_engine::max() ) -
                                      cata_default_random_engine::min() + 1;
static_assert( engine_span <= ( std::uint64_t( 1 ) << 31 ), "two steps must fit in 62 bits" );
} // namespace

one_in_gaps::one_in_gaps( const int chance )
{
    // more_than_[n] = floor( R^2 * ( 1 - 1/chance )^( n + 1 ) ), step by step:
    // floor( t * ( c - 1 ) / c ) without overflow is t / c * ( c - 1 ) + t % c * ( c - 1 ) / c.
    if( chance <= 1 ) {
        return;
    }
    const std::uint64_t c = chance;
    std::uint64_t t = engine_span * engine_span;
    while( true ) {
        t = t / c * ( c - 1 ) + t % c * ( c - 1 ) / c;
        if( t == 0 ) {
            break;
        }
        more_than_.push_back( t );
    }
}

int one_in_gaps::draw() const
{
    const std::uint64_t hi = rng_get_engine()() - cata_default_random_engine::min();
    const std::uint64_t lo = rng_get_engine()() - cata_default_random_engine::min();
    const std::uint64_t u = hi * engine_span + lo;
    // the thresholds fall, so the misses are the leading ones above u
    return static_cast<int>( std::partition_point( more_than_.begin(), more_than_.end(),
    [u]( std::uint64_t t ) {
        return u < t;
    } ) - more_than_.begin() );
}

static cata_default_random_engine &rng_item_seed_engine()
{
    // NOLINTNEXTLINE(cata-determinism)
    static cata_default_random_engine eng( rng_get_first_seed() ^ 0x5eed17e3U );
    return eng;
}

rng_state_snapshot rng_snapshot_state()
{
    return { rng_world_engine(), rng_item_seed_engine() };
}

int rng_item_seed()
{
    watch_background_load_draw();
    if( rng_recording ) {
        ++rng_recording->item_seeds;
    }
    static std::uniform_int_distribution<int> dist( 0, INT_MAX );
    return dist( rng_item_seed_engine() );
}

rng_engines_snapshot rng_snapshot_engines()
{
    return { rng_world_engine(), rng_item_seed_engine() };
}

void rng_restore_engines( const rng_engines_snapshot &s )
{
    rng_world_engine() = s.world;
    rng_item_seed_engine() = s.item_seed;
}

void rng_record_draws( rng_draw_log *log )
{
    rng_recording = log;
}

void rng_replay_draws( const rng_draw_log &log )
{
    for( int i = 0; i < log.item_seeds; ++i ) {
        ( void )rng_item_seed();
    }
    for( const rng_draw_log::draw &d : log.draws ) {
        if( d.bits ) {
            ( void )rng_bits();
        } else {
            ( void )rng( d.lo, d.hi );
        }
    }
}

static cata_default_random_engine &rng_cosmetic_engine()
{
    // thread_local: the sound effect thread uses it too
    // NOLINTNEXTLINE(cata-determinism)
    thread_local cata_default_random_engine eng( rng_get_first_seed() ^ 0xc05e71c5U );
    return eng;
}

double rng_cosmetic_float( double lo, double hi )
{
    if( lo > hi ) {
        std::swap( lo, hi );
    }
    std::uniform_real_distribution<double> dist( lo, hi );
    return dist( rng_cosmetic_engine() );
}

int rng_cosmetic( int lo, int hi )
{
    if( lo > hi ) {
        std::swap( lo, hi );
    }
    std::uniform_int_distribution<int> dist( lo, hi );
    return dist( rng_cosmetic_engine() );
}

unsigned int rng_cosmetic_bits()
{
    std::uniform_int_distribution<unsigned int> dist;
    return dist( rng_cosmetic_engine() );
}

void rng_set_engine_seed( unsigned int seed )
{
    if( seed != 0 ) {
        rng_get_engine().seed( seed );
        rng_item_seed_engine().seed( seed ^ 0x5eed17e3U );
    }
}

std::string random_string( size_t length )
{
    auto randchar = []() -> char {
        // NOLINTNEXTLINE(modernize-avoid-c-arrays)
        static constexpr char charset[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "abcdefghijklmnopqrstuvwxyz";
        static constexpr size_t num_chars = sizeof( charset ) - 1;
        return charset[rng( 0, num_chars - 1 )];
    };
    std::string str( length, 0 );
    std::generate_n( str.begin(), length, randchar );
    return str;
}
