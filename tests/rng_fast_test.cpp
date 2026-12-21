#include <climits>
#include <cstdint>
#include <random>
#include <sstream>
#include <vector>

#include "cata_catch.h"
#include "rng.h"
#include "rng_snapshot.h"

// Personal fork: CATA_NO_FAST_RNG (tools/perf/SWITCHES.md, "Random numbers").

TEST_CASE( "fast_rng_self_check_passes_here", "[rng]" )
{
    // If this fails, the fast path is switched off at startup on this platform:
    // the game is still right, only slower.
    CHECK( rng_perf_fast_path_matches_std_for_test() );
}

TEST_CASE( "fast_rng_engine_same_as_std_minstd_rand0", "[rng]" )
{
    const bool was = rng_perf::fast;
    for( const bool fast : { true, false } ) {
        CAPTURE( fast );
        rng_perf::fast = fast;
        for( const unsigned long s : {
                 0UL, 1UL, 2UL, 3UL, 16807UL, 2147483646UL, 2147483647UL, 2147483648UL,
                 4294967295UL, 4242UL, 123456789UL
             } ) {
            CAPTURE( s );
            // NOLINTNEXTLINE(cata-determinism)
            std::minstd_rand0 reference( static_cast<std::minstd_rand0::result_type>( s ) );
            // NOLINTNEXTLINE(cata-determinism)
            cata_minstd_rand0 ours( static_cast<cata_minstd_rand0::result_type>( s ) );
            int differing = 0;
            for( int i = 0; i < 100000; ++i ) {
                if( ours() != reference() ) {
                    ++differing;
                }
            }
            CHECK( differing == 0 );
            reference.seed( static_cast<std::minstd_rand0::result_type>( s + 5 ) );
            ours.seed( static_cast<cata_minstd_rand0::result_type>( s + 5 ) );
            reference.discard( 37 );
            ours.discard( 37 );
            CHECK( ours() == reference() );
            std::ostringstream ours_text;
            std::ostringstream reference_text;
            ours_text << ours;
            reference_text << reference;
            CHECK( ours_text.str() == reference_text.str() );
            cata_minstd_rand0 read_back;
            std::istringstream in( reference_text.str() );
            in >> read_back;
            CHECK( read_back == ours );
        }
    }
    rng_perf::fast = was;
}

namespace
{
struct draws {
    std::vector<int> ints;
    std::vector<double> reals;
    unsigned int bits = 0;
};

draws draw_mixed()
{
    draws out;
    for( int i = 0; i < 20000; ++i ) {
        out.ints.push_back( rng( 0, i % 50 ) );
        out.ints.push_back( rng( -( i % 7 ), i % 1000 ) );
        out.ints.push_back( one_in( 20 ) ? 1 : 0 );
        out.ints.push_back( one_in( 1 + i % 300 ) ? 1 : 0 );
        out.ints.push_back( x_in_y( 3, 7 ) ? 1 : 0 );
        out.ints.push_back( dice( 3, 6 ) );
        out.ints.push_back( rng( 5, -5 ) );
        out.ints.push_back( rng( INT_MIN / 2, INT_MAX / 2 ) );
        out.ints.push_back( rng( 0, ( 1 << 30 ) + i ) );
        out.ints.push_back( rng( 9, 9 ) );
        out.reals.push_back( rng_float( -1.0, 3.0 ) );
        out.reals.push_back( normal_roll( 10.0, 2.0 ) );
        out.bits ^= rng_bits();
    }
    return out;
}
} // namespace

TEST_CASE( "fast_rng_same_numbers", "[rng][load_equivalence]" )
{
    // The game's own draws, from the same engine state, with the fast path on and off.
    const bool was = rng_perf::fast;
    const rng_engines_snapshot start = rng_snapshot_engines();
    rng_set_engine_seed( 4242 );
    const rng_engines_snapshot seeded = rng_snapshot_engines();

    rng_perf::fast = false;
    const draws slow = draw_mixed();
    const rng_state_snapshot slow_end = rng_snapshot_state();

    rng_restore_engines( seeded );
    rng_perf::fast = true;
    const draws fast = draw_mixed();
    const rng_state_snapshot fast_end = rng_snapshot_state();

    rng_perf::fast = was;
    rng_restore_engines( start );

    REQUIRE( fast.ints.size() == slow.ints.size() );
    int differing = 0;
    for( size_t i = 0; i < slow.ints.size(); ++i ) {
        if( fast.ints[i] != slow.ints[i] ) {
            ++differing;
        }
    }
    CHECK( differing == 0 );
    CHECK( fast.reals == slow.reals );
    CHECK( fast.bits == slow.bits );
    CHECK( fast_end == slow_end );
}
