// Personal fork, batch E (tools/perf/MAPCACHE_E.md): per-turn map cache cost in a
// real generated town (mapgen buildings over several levels, parked vehicles,
// spawned monsters), standing still and walking one tile per turn.
// Hidden ("[.]"); run explicitly:
//   ./tests/cata_test "mapcache_e_bench"
// Env: CATA_MCE_TURNS (default 300), CATA_MCE_SCENE=stand,stand_smoke,walk (default all)
// Prints, per scene, ms per turn of game::do_turn and of its build_map_cache
// phase: mean, p50, p95, p99, max. CATA_MCE_AB=1: the batch E caches off and
// on in alternating blocks of 20 turns, reported apart (CATA_MCE_AB_PHASE=1:
// starting with them on). CATA_MCE_SLOW=1 prints turns over 20 ms.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

#include "avatar.h"
#include "activity_actor_definitions.h"
#include "avatar_action.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "field.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_scale_constants.h"
#include "overmapbuffer.h"
#include "perf.h"
#include "perf_switches.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "seen_cast_memo.h"
#include "options_helpers.h"

static const field_type_str_id field_fd_smoke( "fd_smoke" );
static const trait_id trait_DEBUG_NODMG( "DEBUG_NODMG" );

namespace
{

double pct( std::vector<double> v, double q )
{
    if( v.empty() ) {
        return 0.0;
    }
    std::sort( v.begin(), v.end() );
    return v[std::min( v.size() - 1, static_cast<size_t>( q * ( v.size() - 1 ) + 0.5 ) )];
}

void print_row( const char *scene, const char *what, const std::vector<double> &v )
{
    const double mean = v.empty() ? 0.0 : std::accumulate( v.begin(), v.end(), 0.0 ) / v.size();
    printf( "MCE|%s|%s|mean %.4f|p50 %.4f|p95 %.4f|p99 %.4f|max %.4f\n", scene, what, mean,
            pct( v, 0.5 ), pct( v, 0.95 ), pct( v, 0.99 ), v.empty() ? 0.0 : *std::max_element( v.begin(),
                    v.end() ) );
    fflush( stdout );
}

// what the sight cast memo did (CATA_SEEN_CAST_MEMO), since the last call
void print_memo( const char *scene )
{
    static long last[4] = {};
    const seen_cast_memo *m = get_map().seen_cast_memo_state();
    if( m == nullptr ) {
        printf( "MCE|%s|sight cast memo|off\n", scene );
        return;
    }
    const long now[4] = { m->plain_casts, m->logged_casts, m->incremental_casts, m->segments_recast };
    printf( "MCE|%s|sight cast memo|plain %ld|logged %ld|incremental %ld|segments redone %ld\n", scene,
            now[0] - last[0], now[1] - last[1], now[2] - last[2], now[3] - last[3] );
    std::copy( std::begin( now ), std::end( now ), std::begin( last ) );
    size_t writes = 0;
    for( const std::vector<zlight_write> &l : m->logs ) {
        writes += l.size();
    }
    printf( "MCE|%s|sight cast memo|logged writes %zu\n", scene, writes );
    fflush( stdout );
}

bool wanted( const char *scene )
{
    const char *only = std::getenv( "CATA_MCE_SCENE" );
    if( only == nullptr ) {
        return true;
    }
    const std::string list = std::string( "," ) + only + ",";
    return list.find( std::string( "," ) + scene + "," ) != std::string::npos;
}

void keep_alive()
{
    avatar &u = get_avatar();
    u.set_all_parts_hp_to_max();
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    u.set_stamina( u.get_stamina_max() );
}

// a town centre at ground level, the same one every run
void go_to_town()
{
    g->ensure_gamemode();
    clear_avatar();
    rng_set_engine_seed( 4711 );
    avatar &u = get_avatar();
    static std::optional<tripoint_abs_sm> centre;
    if( !centre ) {
        const city_reference town = overmap_buffer.closest_city( u.pos_abs_sm() );
        REQUIRE( town );
        centre = tripoint_abs_sm( town.abs_sm_pos.xy(), 0 );
    }
    g->place_player_overmap( project_to<coords::omt>( *centre ) );
    printf( "MCE|town at %s, avatar at %s\n", centre->to_string().c_str(),
            u.pos_abs().to_string().c_str() );
    // no damage: bodypart::add_or_worsen_wound reads a wound it removed when a
    // wound progresses twice in one hit (upstream bug, crashes the scene)
    if( !u.has_trait( trait_DEBUG_NODMG ) ) {
        u.toggle_trait( trait_DEBUG_NODMG );
    }
    calendar::turn = calendar::turn_zero + 2_days + 10_hours;
    rng_set_engine_seed( 4242 );
}

// one turn; walk: try to step in dir (or another direction when blocked)
void turn( std::vector<double> &all, std::vector<double> &bmc, int walk_dir )
{
    keep_alive();
    avatar &u = get_avatar();
    map &here = get_map();
    if( walk_dir != 0 ) {
        static const tripoint_rel_ms dirs[] = { tripoint_rel_ms::east, tripoint_rel_ms::south,
                                                tripoint_rel_ms::north, tripoint_rel_ms::west,
                                                tripoint_rel_ms::south_east, tripoint_rel_ms::north_east
                                              };
        u.cancel_activity();
        for( int i = 0; i < 6; ++i ) {
            tripoint_rel_ms d = dirs[i];
            if( walk_dir < 0 ) {
                d = tripoint_rel_ms( -d.x(), -d.y(), 0 );
            }
            const tripoint_bub_ms dest = u.pos_bub( here ) + d;
            if( here.passable( dest ) && !get_creature_tracker().creature_at<Creature>( dest, true ) &&
                !here.veh_at( dest ) ) {
                // a step without avatar_action::move, whose queries ask for
                // input (throws in test mode); the map follows as on a walk
                u.setpos( here, dest );
                g->update_map( u );
                break;
            }
        }
    }
    // the avatar has acted (or waits): the world takes its turn, no input asked
    u.cancel_activity();
    u.set_moves( 0 );
    const uint64_t b0 = cata_timer::compute_time_us_path( { "Game Turn", "build_map_cache" } );
    const auto t0 = std::chrono::steady_clock::now();
    try {
        g->do_turn();
    } catch( const std::exception & ) {
    }
    all.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                   t0 ).count() );
    if( std::getenv( "CATA_MCE_TRACE" ) ) {
        printf( "turn pos %s moves %d\n", u.pos_abs().to_string().c_str(), u.get_moves() );
    }
    bmc.push_back( ( cata_timer::compute_time_us_path( { "Game Turn", "build_map_cache" } ) - b0 ) / 1000.0 );
}

// CATA_MCE_AB=1: the batch E switches alternate every 20 turns within a run
// (they don't change the simulation), and each turn's times go to the list of
// the mode it ran in
bool ab_mode()
{
    return std::getenv( "CATA_MCE_AB" ) != nullptr;
}

void set_batch_e( const bool on )
{
    for( perf_switches::entry &e : perf_switches::all() ) {
        if( e.kind_of == perf_switches::role::experimental ) {
            perf_switches::set( e, on ? 1 : 0 );
        }
    }
}

struct ab_times {
    std::vector<double> all[2];
    std::vector<double> bmc[2];
};

// one turn, in mode t / 20 % 2 when A/B
void ab_turn( ab_times &ab, const int t, const int walk_dir, std::vector<double> &all,
              std::vector<double> &bmc )
{
    // CATA_MCE_AB_PHASE=1 starts with the caches on
    const int phase = std::getenv( "CATA_MCE_AB_PHASE" ) ? 1 : 0;
    const int mode = ab_mode() ? ( t / 20 + phase ) % 2 : -1;
    if( mode >= 0 ) {
        set_batch_e( mode == 1 );
    }
    const seen_cast_memo *m0 = get_map().seen_cast_memo_state();
    const long before[4] = { m0 ? m0->plain_casts : 0, m0 ? m0->logged_casts : 0, m0 ? m0->incremental_casts : 0, m0 ? m0->backed_off : 0 };
    turn( all, bmc, walk_dir );
    if( bmc.back() > 20.0 && std::getenv( "CATA_MCE_SLOW" ) ) {
        const seen_cast_memo *m = get_map().seen_cast_memo_state();
        printf( "MCE|slow turn %d mode %d: build_map_cache %.1f ms; casts plain %ld logged %ld incremental %ld backed off %ld\n",
                t, mode, bmc.back(), m ? m->plain_casts - before[0] : 0, m ? m->logged_casts - before[1] : 0,
                m ? m->incremental_casts - before[2] : 0, m ? m->backed_off - before[3] : 0 );
    }
    if( mode >= 0 && t >= 10 ) {
        ab.all[mode].push_back( all.back() );
        ab.bmc[mode].push_back( bmc.back() );
    }
}

void print_ab( const char *scene, const ab_times &ab )
{
    if( !ab_mode() ) {
        return;
    }
    const std::string off = std::string( scene ) + " off";
    const std::string on = std::string( scene ) + " on";
    print_row( off.c_str(), "do_turn", ab.all[0] );
    print_row( on.c_str(), "do_turn", ab.all[1] );
    print_row( off.c_str(), "build_map_cache", ab.bmc[0] );
    print_row( on.c_str(), "build_map_cache", ab.bmc[1] );
}

} // namespace

TEST_CASE( "mapcache_e_bench", "[.][mapcache_e_bench]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = std::getenv( "CATA_MCE_TURNS" ) ? std::max( 10,
                      std::atoi( std::getenv( "CATA_MCE_TURNS" ) ) ) : 300;
    if( wanted( "stand" ) ) {
        go_to_town();
        std::vector<double> all;
        std::vector<double> bmc;
        ab_times ab;
        for( int t = 0; t < turns + 10; ++t ) {
            ab_turn( ab, t, 0, all, bmc );
        }
        print_ab( "stand", ab );
        all.erase( all.begin(), all.begin() + 10 );
        bmc.erase( bmc.begin(), bmc.begin() + 10 );
        print_row( "stand", "do_turn", all );
        print_row( "stand", "build_map_cache", bmc );
        print_memo( "stand" );
    }
    if( wanted( "stand_smoke" ) ) {
        // standing, with a small change near the avatar every third turn (a
        // puff of smoke coming and going, as over a chimney): the view is cast
        // again from the same tile
        go_to_town();
        std::vector<double> all;
        std::vector<double> bmc;
        map &here = get_map();
        ab_times ab;
        for( int t = 0; t < turns + 10; ++t ) {
            const tripoint_bub_ms puff = get_avatar().pos_bub( here ) + tripoint( 4, 3, 0 );
            if( t % 3 == 0 ) {
                if( here.get_field( puff, field_fd_smoke ) ) {
                    here.remove_field( puff, field_fd_smoke );
                } else {
                    here.add_field( puff, field_fd_smoke, 3 );
                }
            }
            ab_turn( ab, t, 0, all, bmc );
        }
        print_ab( "stand_smoke", ab );
        all.erase( all.begin(), all.begin() + 10 );
        bmc.erase( bmc.begin(), bmc.begin() + 10 );
        print_row( "stand_smoke", "do_turn", all );
        print_row( "stand_smoke", "build_map_cache", bmc );
        print_memo( "stand_smoke" );
    }
    if( wanted( "walk" ) ) {
        go_to_town();
        std::vector<double> all;
        std::vector<double> bmc;
        ab_times ab;
        for( int t = 0; t < turns + 10; ++t ) {
            // 60 tiles out, 60 back
            ab_turn( ab, t, ( t / 60 ) % 2 == 0 ? 1 : -1, all, bmc );
        }
        print_ab( "walk", ab );
        all.erase( all.begin(), all.begin() + 10 );
        bmc.erase( bmc.begin(), bmc.begin() + 10 );
        print_row( "walk", "do_turn", all );
        print_row( "walk", "build_map_cache", bmc );
        print_memo( "walk" );
    }
}
