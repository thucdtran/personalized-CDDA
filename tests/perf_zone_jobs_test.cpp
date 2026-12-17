// Zone jobs (construction, farming, chopping, butchering) next to a big
// stockpile, for the avatar and for an NPC follower. Hidden ([.][perf]).
//
//   ./tests/cata_test "perf_zone_jobs"
//
// Env: CATA_PERF_JOB_TURNS   turns to run each scene (default 400)
//      CATA_PERF_JOB_ONLY    "<job 0-4>,<items>,<npc 0/1>": one scene, every turn printed
//      CATA_PERF_JOB_SITES   work sites per scene (default 20)
// Old code paths: the CATA_ZONE_LEGACY_* switches in src/zone_perf.h.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "do_turn.h"
#include "map.h"
#include "npc.h"
#include "player_activity.h"
#include "point.h"
#include "zone_jobs_fixture.h"
#include "zone_perf.h"

namespace
{

using zone_jobs_fixture::job;

struct job_run {
    std::vector<double> turn_ms;
    int done = 0;
    bool finished = false;
};

double ms_since( const std::chrono::steady_clock::time_point &start )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

int env_int( const char *name, int fallback )
{
    if( const char *v = std::getenv( name ) ) {
        return std::max( 1, std::atoi( v ) );
    }
    return fallback;
}

// Avatar: walking is a teleport and not timed. NPC: the whole NPC turn is
// timed, walking included, since that is what the game runs.
job_run run_job( zone_jobs_fixture::scene &s, int turns, bool verbose )
{
    map &here = get_map();
    job_run r;
    zone_jobs_fixture::start( s );
    Character &who = zone_jobs_fixture::worker( s );
    for( int t = 0; t < turns; ++t ) {
        double ms = 0;
        if( s.worker != nullptr ) {
            npc &guy = *s.worker;
            const auto start = std::chrono::steady_clock::now();
            process_npc_turn( here, guy );
            ms = ms_since( start );
            if( !guy.activity && guy.backlog.empty() && !guy.has_destination() ) {
                r.finished = true;
            }
        } else {
            if( who.activity.is_null() && !who.is_auto_moving() ) {
                r.finished = true;
            } else {
                who.set_moves( who.get_speed() );
                if( who.is_auto_moving() ) {
                    who.setpos( here, here.get_bub( *who.destination_point ) );
                    here.build_map_cache( who.posz() );
                    who.start_destination_activity();
                }
                const auto start = std::chrono::steady_clock::now();
                while( who.get_moves() > 0 && who.activity ) {
                    who.activity.do_turn( who );
                }
                ms = ms_since( start );
            }
        }
        calendar::turn += 1_turns;
        if( r.finished && s.worker == nullptr ) {
            // nothing ran this turn
            break;
        }
        r.turn_ms.push_back( ms );
        if( verbose ) {
            printf( "   turn %4d %9.3f ms  act %s  done %d\n", t, ms, who.activity.id().c_str(),
                    zone_jobs_fixture::done( s ) );
        }
        if( r.finished ) {
            break;
        }
    }
    r.done = zone_jobs_fixture::done( s );
    return r;
}

struct summary {
    double mean = 0;
    double p95 = 0;
    double max = 0;
    double total = 0;
};

summary summarize( std::vector<double> v )
{
    summary s;
    if( v.empty() ) {
        return s;
    }
    for( double x : v ) {
        s.total += x;
    }
    s.mean = s.total / v.size();
    std::sort( v.begin(), v.end() );
    s.p95 = v[std::min( v.size() - 1, static_cast<size_t>( v.size() * 0.95 ) )];
    s.max = v.back();
    return s;
}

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

void print_row( job j, bool use_npc, int items, const job_run &r )
{
    const summary s = summarize( r.turn_ms );
    printf( "  %-34s %-6s N=%-6d turns %4zu  mean %8.3f  p95 %8.3f  max %9.3f ms  total %9.1f ms"
            "  done %2d  %s%s\n",
            zone_jobs_fixture::job_name( j ).c_str(), use_npc ? "NPC" : "avatar", items,
            r.turn_ms.size(), s.mean, s.p95, s.max, s.total, r.done,
            r.done > 0 ? "ms/job " : "", r.done > 0 ? std::to_string( s.total / r.done ).c_str() : "" );
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_zone_jobs", "[.][perf][zones]" )
{
    zone_perf::read_env();
    printf( "\nZone jobs next to a stockpile (%s)\n", zone_perf::describe().c_str() );
    const int turns = env_int( "CATA_PERF_JOB_TURNS", 400 );
    const int sites = env_int( "CATA_PERF_JOB_SITES", 20 );
    if( const char *only = std::getenv( "CATA_PERF_JOB_ONLY" ) ) {
        int j = 0;
        int n = 0;
        int use_npc = 0;
        if( std::sscanf( only, "%d,%d,%d", &j, &n, &use_npc ) == 3 ) {
            zone_jobs_fixture::scene s = zone_jobs_fixture::build( static_cast<job>( j ), n, sites,
                                         use_npc != 0 );
            const job_run r = run_job( s, turns, true );
            print_row( static_cast<job>( j ), use_npc != 0, n, r );
            return;
        }
    }
    for( const job j : {
             job::construct_missing, job::construct_fetch, job::farm, job::chop_trees, job::butcher
         } ) {
        for( const bool use_npc : { false, true } ) {
            std::vector<std::pair<double, double>> pts;
            for( const int n : { 1000, 5000, 20000 } ) {
                zone_jobs_fixture::scene s = zone_jobs_fixture::build( j, n, sites, use_npc );
                const job_run r = run_job( s, turns, false );
                print_row( j, use_npc, n, r );
                pts.emplace_back( n, summarize( r.turn_ms ).total );
            }
            printf( "    total time vs N: k = %.2f\n", fit_k( pts ) );
        }
    }
}
