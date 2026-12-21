#pragma GCC diagnostic ignored "-Wunused-macros"
#define CATCH_CONFIG_ENABLE_PAIR_STRINGMAKER
#include <algorithm>
#include <cstddef>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cata_algo.h"
#include "cata_catch.h"

static void check_cycle_finding( std::unordered_map<int, std::vector<int>> &g,
                                 std::vector<std::vector<int>> &expected )
{
    CAPTURE( g );
    std::vector<std::vector<int>> loops = cata::find_cycles( g );
    // Canonicalize the list of loops by rotating each to be lexicographically
    // least and then sorting.
    for( std::vector<int> &loop : loops ) {
        auto min = std::min_element( loop.begin(), loop.end() );
        std::rotate( loop.begin(), min, loop.end() );
    }
    std::sort( loops.begin(), loops.end() );
    CHECK( loops == expected );
}

TEST_CASE( "find_cycles_small", "[nogame]" )
{
    std::unordered_map<int, std::vector<int>> g = {
        { 0, { 1 } },
        { 1, { 0 } },
    };
    std::vector<std::vector<int>> expected = {
        { 0, 1 },
    };
    check_cycle_finding( g, expected );
}
TEST_CASE( "find_cycles", "[nogame]" )
{
    std::unordered_map<int, std::vector<int>> g = {
        { 0, { 0, 1 } },
        { 1, { 0, 2, 3, 17 } },
        { 2, { 1 } },
        { 3, {} },
    };
    std::vector<std::vector<int>> expected = {
        { 0 },
        { 0, 1 },
        { 1, 2 },
    };
    check_cycle_finding( g, expected );
}

TEST_CASE( "stable_bucket_sort_matches_stable_sort", "[algo]" )
{
    std::mt19937 gen( 4242 );
    for( const size_t n : { 0, 1, 2, 7, 100, 5000 } ) {
        for( const size_t num_keys : { 1, 3, 9 } ) {
            CAPTURE( n, num_keys );
            std::uniform_int_distribution<size_t> pick( 0, num_keys - 1 );
            // (key, original position): stability shows in the second member
            std::vector<std::pair<size_t, size_t>> v;
            for( size_t i = 0; i < n; ++i ) {
                v.emplace_back( pick( gen ), i );
            }
            std::vector<std::pair<size_t, size_t>> expected = v;
            std::stable_sort( expected.begin(), expected.end(), []( const auto & l, const auto & r ) {
                return l.first < r.first;
            } );
            cata::stable_bucket_sort( v, num_keys, []( const auto & e ) {
                return e.first;
            } );
            CHECK( v == expected );
            // already in order: unchanged
            cata::stable_bucket_sort( v, num_keys, []( const auto & e ) {
                return e.first;
            } );
            CHECK( v == expected );
        }
    }
}
