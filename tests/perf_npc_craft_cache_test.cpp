// NPC crafting next to a big stockpile: time per game turn while K follower NPCs craft
// (or the avatar crafts with K NPC helpers) next to N discrete items. Hidden ([.][perf]).
//
//   ./tests/cata_test "perf_npc_craft_cache_scaling"
//
// Env: CATA_PERF_NPC_CRAFT_TURNS  timed turns per configuration (default 30)
//      CATA_PERF_NPC_CRAFT_ONLY=N,K   run one configuration (for perf record)
//      CATA_PERF_NPC_CRAFT_SCENARIO=0|1|2  fed NPCs / hungry NPCs / avatar with NPC helpers only
//      CATA_NO_NPC_CRAFT_CACHE=1  run the original code paths (npc_craft_cache.h kill switch)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "cata_catch.h"
#include "npc.h"
#include "npc_craft_fixture.h"
#include "player_activity.h"
#include "type_id.h"

static const activity_id ACT_CRAFT( "ACT_CRAFT" );

static const recipe_id recipe_cudgel_test_perf_npc_quality( "cudgel_test_perf_npc_quality" );

namespace
{

double fit_k( const std::vector<std::pair<double, double>> &pts )
{
    double sx = 0;
    double sy = 0;
    double sxx = 0;
    double sxy = 0;
    int n = 0;
    for( const auto &[x, y] : pts ) {
        if( x <= 0 || y <= 0 ) {
            continue;
        }
        sx += std::log( x );
        sy += std::log( y );
        sxx += std::log( x ) * std::log( x );
        sxy += std::log( x ) * std::log( y );
        ++n;
    }
    const double d = n * sxx - sx * sx;
    return n < 2 || d == 0 ? 0 : ( n * sxy - sx * sy ) / d;
}

int env_int( const char *name, int def )
{
    if( const char *v = std::getenv( name ) ) {
        return std::max( 1, std::atoi( v ) );
    }
    return def;
}

struct run_result {
    double ms_per_turn = 0;
    double make_craft_ms = 0;
    int crafting = 0; // NPCs (or avatar) still in ACT_CRAFT at the end
};

run_result run_one( int items, int npcs, bool avatar_crafts, bool hungry, int turns )
{
    npc_craft_fixture::options opt;
    opt.items = items;
    opt.npcs = npcs;
    opt.recipe = recipe_cudgel_test_perf_npc_quality;
    opt.avatar_crafts = avatar_crafts;
    opt.hungry = hungry;
    const auto b0 = std::chrono::steady_clock::now();
    npc_craft_fixture::scene s = npc_craft_fixture::build( opt );
    if( std::getenv( "CATA_PERF_NPC_CRAFT_DEBUG" ) ) {
        printf( "\n    build: %.3f ms, of which make_craft %.3f ms", std::chrono::duration<double, std::milli>
                ( std::chrono::steady_clock::now() - b0 ).count(), s.make_craft_ms );
    }
    // warm-up: dispatch, first requirement checks, start of the craft
    for( int t = 0; t < 5; ++t ) {
        const auto t0 = std::chrono::steady_clock::now();
        npc_craft_fixture::run_turn( s, avatar_crafts );
        if( std::getenv( "CATA_PERF_NPC_CRAFT_DEBUG" ) ) {
            printf( "\n    warm-up turn %d: %.3f ms", t,
                    std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count() );
        }
    }
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::string> trace( s.npcs.size() );
    for( int t = 0; t < turns; ++t ) {
        npc_craft_fixture::run_turn( s, avatar_crafts );
        if( std::getenv( "CATA_PERF_NPC_CRAFT_TRACE" ) ) {
            for( size_t i = 0; i < s.npcs.size(); ++i ) {
                const std::string a = s.npcs[i]->activity.id().str();
                trace[i] += a == "ACT_CRAFT" ? "c" : a == "ACT_MULTIPLE_CRAFT" ? "M" : a == "ACT_NULL" ? "_" :
                            a.substr( 4, 2 );
            }
        }
    }
    if( std::getenv( "CATA_PERF_NPC_CRAFT_TRACE" ) ) {
        for( const std::string &tr : trace ) {
            printf( "\n    %s", tr.c_str() );
        }
    }
    const double ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                      start ).count();
    run_result r;
    r.ms_per_turn = ms / turns;
    r.make_craft_ms = s.make_craft_ms;
    for( const npc *guy : s.npcs ) {
        r.crafting += guy->activity.id() == ACT_CRAFT ? 1 : 0;
        if( std::getenv( "CATA_PERF_NPC_CRAFT_DEBUG" ) ) {
            printf( "\n    %s: %s backlog %zu", guy->get_name().c_str(), guy->activity.id().c_str(),
                    guy->backlog.size() );
        }
    }
    return r;
}

} // namespace

TEST_CASE( "perf_npc_craft_cache_scaling", "[.][perf][npc_craft_cache]" )
{
    const int turns = env_int( "CATA_PERF_NPC_CRAFT_TURNS", 30 );
    std::vector<int> ns = { 1000, 5000, 20000 };
    std::vector<int> ks = { 1, 2, 4, 8 };
    if( const char *only = std::getenv( "CATA_PERF_NPC_CRAFT_ONLY" ) ) {
        int n = 0;
        int k = 0;
        if( std::sscanf( only, "%d,%d", &n, &k ) == 2 ) {
            ns = { n };
            ks = { k };
        }
    }
    printf( "\nNPC crafting next to a stockpile (%s), ms per game turn over %d turns\n",
            std::getenv( "CATA_NO_NPC_CRAFT_CACHE" ) ? "original code" : "cached", turns );
    for( const int scenario : {
             0, 1, 2
         } ) {
        if( const char *only = std::getenv( "CATA_PERF_NPC_CRAFT_SCENARIO" ) ) {
            if( std::atoi( only ) != scenario ) {
                continue;
            }
        }
        const bool avatar_crafts = scenario == 2;
        const bool hungry = scenario == 1;
        printf( "%s\n", scenario == 0 ? "K fed NPCs crafting" : scenario == 1 ?
                "K hungry NPCs crafting (they look for food every few turns)" :
                "avatar crafts, K idle NPC helpers next to it" );
        std::vector<std::vector<std::pair<double, double>>> by_k( ks.size() );
        for( size_t ki = 0; ki < ks.size(); ++ki ) {
            printf( "  K=%d", ks[ki] );
            std::vector<std::pair<double, double>> starts;
            for( const int n : ns ) {
                const run_result r = run_one( n, ks[ki], avatar_crafts, hungry, turns );
                by_k[ki].emplace_back( n, r.ms_per_turn );
                starts.emplace_back( n, r.make_craft_ms );
                printf( "  N=%-6d %7.3f ms/turn %8.2f ms start (crafting %d)", n, r.ms_per_turn,
                        r.make_craft_ms, r.crafting );
                fflush( stdout );
            }
            printf( "   k(N) = %.2f turn, %.2f start\n", fit_k( by_k[ki] ), fit_k( starts ) );
        }
        if( ks.size() > 1 ) {
            for( size_t ni = 0; ni < ns.size(); ++ni ) {
                std::vector<std::pair<double, double>> pts;
                for( size_t ki = 0; ki < ks.size(); ++ki ) {
                    pts.emplace_back( ks[ki], by_k[ki][ni].second );
                }
                printf( "  N=%d: k(K) = %.2f\n", ns[ni], fit_k( pts ) );
            }
        }
    }
    CHECK( true );
}
