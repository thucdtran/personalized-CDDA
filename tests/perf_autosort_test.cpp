// Auto-sort ("sort out loot") in a large base: an unsorted pile of N items, Z
// destination zones (optionally already holding items), sorted by the avatar or
// an NPC. Hidden ([.][perf]).
//
//   ./tests/cata_test "perf_autosort"
//
// Env: CATA_PERF_SORT_TURNS  turns per scene (default 600)
//      CATA_PERF_SORT_ONLY   "<N>,<Z>,<dest_fill>,<npc 0/1>": one scene, every turn printed
//      CATA_PERF_SORT_REPS   repetitions of each scene (default 1)
// Old code paths: CATA_ZONE_LEGACY / CATA_ZONE_LEGACY_<NAME> (src/zone_perf.h).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "do_turn.h"
#include "item.h"
#include "map.h"
#include "npc.h"
#include "npctalk.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "type_id.h"
#include "zone_base_fixture.h"
#include "zone_perf.h"

static const faction_id faction_your_followers( "your_followers" );

namespace
{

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

npc &sorter_npc( const tripoint_bub_ms &pos )
{
    map &here = get_map();
    npc &guy = spawn_npc( pos.xy(), "test_talker" );
    clear_character( guy, true );
    guy.setpos( here, pos );
    guy.set_fac( faction_your_followers );
    guy.set_attitude( NPCATT_FOLLOW );
    guy.set_mission( NPC_MISSION_NULL );
    guy.set_hunger( 0 );
    guy.set_thirst( 0 );
    guy.set_stored_kcal( guy.get_healthy_kcal() );
    guy.wear_item( item( itype_id( "backpack" ) ), false, false );
    return guy;
}

struct sort_run {
    std::vector<double> turn_ms;
    int moved = 0;
};

sort_run run_scene( int n, int z, int fill, bool use_npc, int turns, bool verbose )
{
    calendar::turn = calendar::turn_zero;
    // repeatable runs: the same items, NPC and choices every time
    rng_set_engine_seed( 2026 );
    const zone_base_fixture::layout lay = zone_base_fixture::build( z, n, true, false, fill );
    map &here = get_map();
    avatar &u = get_avatar();
    npc *guy = nullptr;
    if( use_npc ) {
        guy = &sorter_npc( u.pos_bub() + tripoint::east );
        u.setpos( here, u.pos_bub() + tripoint( -10, 0, 0 ) );
        here.build_map_cache( 0, true );
        rng_set_engine_seed( 2027 );
        talk_function::sort_loot( *guy );
    } else {
        u.assign_activity( zone_sort_activity_actor() );
    }
    const int before = zone_base_fixture::items_on( lay.unsorted_tiles );
    sort_run r;
    for( int t = 0; t < turns; ++t ) {
        double ms = 0;
        if( guy != nullptr ) {
            const auto start = std::chrono::steady_clock::now();
            process_npc_turn( here, *guy );
            ms = ms_since( start );
        } else {
            if( u.activity.is_null() && !u.is_auto_moving() ) {
                break;
            }
            u.set_moves( u.get_speed() );
            if( u.is_auto_moving() ) {
                // walking is not timed: teleport to the end of the route
                u.setpos( here, here.get_bub( *u.destination_point ) );
                here.build_map_cache( u.posz() );
                u.start_destination_activity();
            }
            const auto start = std::chrono::steady_clock::now();
            while( u.get_moves() > 0 && u.activity ) {
                u.activity.do_turn( u );
            }
            ms = ms_since( start );
        }
        calendar::turn += 1_turns;
        r.turn_ms.push_back( ms );
        if( verbose ) {
            printf( "   turn %4d %9.3f ms  moved %d\n", t, ms,
                    before - zone_base_fixture::items_on( lay.unsorted_tiles ) );
        }
    }
    r.moved = before - zone_base_fixture::items_on( lay.unsorted_tiles );
    if( guy != nullptr ) {
        guy->cancel_activity();
        guy->backlog.clear();
    }
    u.cancel_activity();
    u.clear_destination();
    return r;
}

double pct( std::vector<double> v, double p )
{
    if( v.empty() ) {
        return 0;
    }
    std::sort( v.begin(), v.end() );
    const size_t i = std::min( v.size() - 1, static_cast<size_t>( p * ( v.size() - 1 ) + 0.5 ) );
    return v[i];
}

void print_row( int n, int z, int fill, bool use_npc, const sort_run &r )
{
    double total = 0;
    for( double x : r.turn_ms ) {
        total += x;
    }
    printf( "  N=%-6d Z=%-3d fill=%-4d %-6s turns %4zu  p50 %7.3f  p95 %7.3f  p99 %8.3f  max %8.3f"
            "  total %8.1f ms  moved %4d  ms/item %6.3f\n",
            n, z, fill, use_npc ? "NPC" : "avatar", r.turn_ms.size(), pct( r.turn_ms, 0.5 ),
            pct( r.turn_ms, 0.95 ), pct( r.turn_ms, 0.99 ), pct( r.turn_ms, 1.0 ), total, r.moved,
            r.moved > 0 ? total / r.moved : 0.0 );
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_autosort", "[.][perf][zones]" )
{
    zone_perf::read_env();
    printf( "\nAuto-sort in a large base (%s)\n", zone_perf::describe().c_str() );
    const int turns = env_int( "CATA_PERF_SORT_TURNS", 600 );
    const int reps = env_int( "CATA_PERF_SORT_REPS", 1 );
    if( const char *only = std::getenv( "CATA_PERF_SORT_ONLY" ) ) {
        int n = 0;
        int z = 0;
        int fill = 0;
        int use_npc = 0;
        if( std::sscanf( only, "%d,%d,%d,%d", &n, &z, &fill, &use_npc ) == 4 ) {
            for( int rep = 0; rep < reps; ++rep ) {
                print_row( n, z, fill, use_npc != 0, run_scene( n, z, fill, use_npc != 0, turns,
                           reps == 1 && std::getenv( "CATA_PERF_SORT_VERBOSE" ) != nullptr ) );
            }
            return;
        }
    }
    for( const bool use_npc : { false, true } ) {
        for( const int fill : { 0, 300 } ) {
            for( const int z : { 20, 50 } ) {
                for( const int n : { 5000, 20000 } ) {
                    for( int rep = 0; rep < reps; ++rep ) {
                        print_row( n, z, fill, use_npc, run_scene( n, z, fill, use_npc, turns, false ) );
                    }
                }
            }
        }
    }
}
