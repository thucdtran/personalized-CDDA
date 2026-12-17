// The hourly random NPC spawn (game::perhaps_add_random_npc) spends its time in
// npc::randomize(), which learns recipes and asks knows_recipe() about every recipe.
// Times randomize() calls with recipe_subset::keep_ids_enabled() on and off,
// interleaved in blocks. Hidden; run e.g.
//   ./tests/cata_test "perf_npc_randomize"
// CATA_PERF_RANDOMIZE_REPS (blocks per variant, default 5), CATA_PERF_RANDOMIZE_N
// (calls per block, default 10).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "cata_catch.h"
#include "npc.h"
#include "player_helpers.h"
#include "recipe_dictionary.h"
#include "rng.h"

namespace
{
double pct( std::vector<double> v, double p )
{
    std::sort( v.begin(), v.end() );
    const size_t i = std::min( v.size() - 1, static_cast<size_t>( p * ( v.size() - 1 ) + 0.5 ) );
    return v[i];
}
} // namespace

TEST_CASE( "perf_npc_randomize", "[.][perf][npc]" )
{
    const char *r = std::getenv( "CATA_PERF_RANDOMIZE_REPS" );
    const char *n = std::getenv( "CATA_PERF_RANDOMIZE_N" );
    const int reps = r ? std::max( 1, std::atoi( r ) ) : 5;
    const int per = n ? std::max( 1, std::atoi( n ) ) : 10;
    clear_avatar();
    const bool was = recipe_subset::keep_ids_enabled();
    std::vector<double> ms[2];
    for( int rep = 0; rep < reps; ++rep ) {
        // alternate which variant goes first
        for( int k = 0; k < 2; ++k ) {
            const bool keep = ( k + rep ) % 2 == 0;
            recipe_subset::keep_ids_enabled() = keep;
            rng_set_engine_seed( 1000 + rep );
            for( int i = 0; i < per; ++i ) {
                std::shared_ptr<npc> guy = std::make_shared<npc>();
                const auto t0 = std::chrono::steady_clock::now();
                guy->randomize();
                ms[keep ? 1 : 0].push_back( std::chrono::duration<double, std::milli>(
                                                std::chrono::steady_clock::now() - t0 ).count() );
            }
        }
    }
    recipe_subset::keep_ids_enabled() = was;
    printf( "\nnpc::randomize(), %d blocks x %d calls per variant (ms)\n", reps, per );
    for( int v = 0; v < 2; ++v ) {
        printf( "  %-34s p50 %7.2f  p95 %7.2f  max %7.2f\n",
                v ? "ids kept across include()" : "ids dropped (CATA_NO_KEEP_RECIPE_IDS)",
                pct( ms[v], 0.5 ), pct( ms[v], 0.95 ), *std::max_element( ms[v].begin(), ms[v].end() ) );
    }
}
