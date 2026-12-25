#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "cata_catch.h"
#include "rng.h"
#include "test_statistics.h"

static void check_remainder( float proportion )
{
    statistics<float> stats;
    const epsilon_threshold target_range{ proportion, 0.05 };
    do {
        stats.add( roll_remainder( proportion ) );
    } while( stats.n() < 200 || stats.uncertain_about( target_range ) );
    INFO( "Goal: " << proportion );
    INFO( "Result: " << stats.avg() );
    INFO( "Samples: " << stats.n() );
    CHECK( stats.test_threshold( target_range ) );
}

TEST_CASE( "roll_remainder_distribution", "[rng]" )
{
    check_remainder( 0.0 );
    check_remainder( 0.01 );
    check_remainder( -0.01 );
    check_remainder( 1.5 );
    check_remainder( -1.5 );
    check_remainder( 1.75 );
    check_remainder( -1.75 );
    check_remainder( 1.1 );
    check_remainder( -1.1 );
    check_remainder( 1.0 );
    check_remainder( -1.0 );
    check_remainder( 10.0 );
    check_remainder( -10.0 );
    check_remainder( 10.5 );
    check_remainder( -10.5 );
}

static void check_x_in_y( double x, double y )
{
    statistics<bool> stats( Z99_999_9 );
    const epsilon_threshold target_range{ x / y, 0.05 };
    do {
        stats.add( x_in_y( x, y ) );
    } while( stats.n() < 500 || stats.uncertain_about( target_range ) );
    INFO( "Goal: " << x << " / " << y << " ( " << x / y << " )" );
    INFO( "Result: " << stats.avg() );
    INFO( "Samples: " << stats.n() );
    CHECK( stats.test_threshold( target_range ) );
}

TEST_CASE( "x_in_y_distribution", "[rng]" )
{
    float y_increment = 0.01f;
    // NOLINTNEXTLINE(clang-analyzer-security.FloatLoopCounter,cert-flp30-c,bugprone-float-loop-counter)
    for( float y = 0.1f; y < 500.0f; y += y_increment ) {
        y_increment *= 1.1f;
        float x_increment = 0.1f;
        // NOLINTNEXTLINE(clang-analyzer-security.FloatLoopCounter,cert-flp30-c,bugprone-float-loop-counter)
        for( float x = 0.1f; x < y; x += x_increment ) {
            check_x_in_y( x, y );
            x_increment *= 1.1f;
        }
    }
}

TEST_CASE( "random_entry_preserves_constness", "[rng]" )
{
    const std::vector<int> v0{ 4321 };
    int i0 = *random_entry_opt( v0 );
    CHECK( i0 == 4321 );

    std::vector<int> v1{ 1234 };
    int &i1 = *random_entry_opt( v1 );
    CHECK( i1 == 1234 );
    i1 = 5678;
    CHECK( v1[0] == 5678 );
}

// ---- one_in_by_gaps: the same odds as rolling one_in() per item ----------------------
//
// A chi-square test against the exact odds, at a threshold a correct generator passes
// all but about once in a million runs (df + 6 * sqrt( 2 * df )).

namespace
{
// Pearson's chi-square of observed counts against expected probabilities (summing to 1),
// with the buckets that expect fewer than 20 merged into the last one.
double chi_square( const std::vector<int> &observed, const std::vector<double> &expected,
                   const int n, int &df )
{
    double chi = 0.0;
    double tail_obs = 0.0;
    double tail_exp = 0.0;
    df = -1;
    for( size_t i = 0; i < observed.size(); ++i ) {
        const double e = expected[i] * n;
        if( e < 20.0 ) {
            tail_obs += observed[i];
            tail_exp += e;
            continue;
        }
        chi += ( observed[i] - e ) * ( observed[i] - e ) / e;
        ++df;
    }
    if( tail_exp > 0.0 ) {
        chi += ( tail_obs - tail_exp ) * ( tail_obs - tail_exp ) / tail_exp;
        ++df;
    }
    return chi;
}

bool odds_match( const std::vector<int> &observed, const std::vector<double> &expected,
                 const int n )
{
    int df = 0;
    const double chi = chi_square( observed, expected, n, df );
    const double limit = df + 6.0 * std::sqrt( 2.0 * df );
    INFO( "chi-square " << chi << " with " << df << " degrees of freedom, limit " << limit );
    return df > 0 && chi < limit;
}

// misses before the first hit: odds q^k / c, the last bucket holding the rest
std::vector<double> gap_odds( const int chance, const int buckets )
{
    const double q = 1.0 - 1.0 / chance;
    std::vector<double> p( buckets );
    double left = 1.0;
    for( int k = 0; k + 1 < buckets; ++k ) {
        p[k] = std::pow( q, k ) / chance;
        left -= p[k];
    }
    p.back() = left;
    return p;
}

std::vector<int> count_gaps( const std::function<int()> &gap, const int n, const int buckets )
{
    std::vector<int> counts( buckets );
    for( int i = 0; i < n; ++i ) {
        ++counts[std::min( gap(), buckets - 1 )];
    }
    return counts;
}

// One danger scan over a list of creatures: each non-hallucination rolls, and the scan
// stops at the first threat whose roll hits.  Returns that threat's index or -1, and
// counts the rolls that hit (the threat checks made).
struct scan_creature {
    bool hallucination;
    bool threat;
};
int scan( const std::vector<scan_creature> &list, const std::function<bool()> &roll,
          int &threat_checks )
{
    for( size_t i = 0; i < list.size(); ++i ) {
        if( !list[i].hallucination && roll() ) {
            ++threat_checks;
            if( list[i].threat ) {
                return static_cast<int>( i );
            }
        }
    }
    return -1;
}
} // namespace

TEST_CASE( "one_in_gaps_have_the_odds_of_one_in", "[rng]" )
{
    const int n = 300000;
    for( const int chance : {
             2, 7, 20
         } ) {
        CAPTURE( chance );
        const int buckets = 12 * chance;
        const std::vector<double> exact = gap_odds( chance, buckets );
        // the rolls the gaps replace: misses until one_in() hits
        const std::vector<int> by_rolls = count_gaps( [chance]() {
            int misses = 0;
            while( !one_in( chance ) ) {
                ++misses;
            }
            return misses;
        }, n, buckets );
        const one_in_gaps gaps( chance );
        const std::vector<int> by_gaps = count_gaps( [&gaps]() {
            return gaps.draw();
        }, n, buckets );
        CHECK( odds_match( by_rolls, exact, n ) );
        CHECK( odds_match( by_gaps, exact, n ) );
    }
    // the test can tell: gaps for 1 in 19 don't pass as 1 in 20
    const one_in_gaps wrong( 19 );
    CHECK_FALSE( odds_match( count_gaps( [&wrong]() {
        return wrong.draw();
    }, n, 240 ), gap_odds( 20, 240 ), n ) );
    // chance 1 always hits, as one_in( 1 ) does
    const one_in_gaps always( 1 );
    for( int i = 0; i < 100; ++i ) {
        CHECK( always.draw() == 0 );
    }
}

TEST_CASE( "danger_scan_by_gaps_has_the_odds_of_rolling_per_creature", "[rng]" )
{
    // 150 creatures, every 7th a hallucination (no roll), threats at 10, 80 and 149
    std::vector<scan_creature> list( 150, scan_creature{ false, false } );
    for( size_t i = 0; i < list.size(); i += 7 ) {
        list[i].hallucination = true;
    }
    for( const int t : {
             10, 80, 149
         } ) {
        list[t].threat = true;
    }
    // exact odds: a threat sets it off when its roll hits and no threat before it did;
    // a roll is reached when no threat before it hit
    const double q = 19.0 / 20.0;
    std::vector<int> outcome_of( list.size() + 1, -1 );
    std::vector<double> exact;
    double reach = 1.0;
    double expected_checks = 0.0;
    for( size_t i = 0; i < list.size(); ++i ) {
        if( list[i].hallucination ) {
            continue;
        }
        expected_checks += reach / 20.0;
        if( list[i].threat ) {
            outcome_of[i] = static_cast<int>( exact.size() );
            exact.push_back( reach / 20.0 );
            reach *= q;
        }
    }
    outcome_of[list.size()] = static_cast<int>( exact.size() );
    exact.push_back( reach );

    const int n = 200000;
    const one_in_gaps gaps( 20 );
    const auto run = [&]( bool by_gaps ) {
        std::vector<int> outcomes( exact.size() );
        long long checks = 0;
        for( int i = 0; i < n; ++i ) {
            one_in_by_gaps gap_rolls( gaps );
            int threat_checks = 0;
            const int hit = scan( list, [&]() {
                return by_gaps ? gap_rolls.roll() : one_in( 20 );
            }, threat_checks );
            ++outcomes[outcome_of[hit < 0 ? list.size() : hit]];
            checks += threat_checks;
        }
        return std::make_pair( outcomes, static_cast<double>( checks ) / n );
    };
    for( const bool by_gaps : {
             false, true
         } ) {
        CAPTURE( by_gaps );
        const auto [outcomes, mean_checks] = run( by_gaps );
        // which threat set it off, or none
        CHECK( odds_match( outcomes, exact, n ) );
        // threat checks per scan, against the exact mean (its spread is under 0.01 here)
        CHECK( mean_checks == Approx( expected_checks ).margin( 0.03 ) );
    }
}
