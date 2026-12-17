// Scenes for tools/perf/SOUNDS_HORDES.md: sound processing and per-turn overmap work.
//
//   ./tests/cata_test "perf_sounds_fight"     30 monsters + gunfire around the avatar
//   ./tests/cata_test "perf_sounds_city"      burning city with monsters (fires make noise)
//   ./tests/cata_test "perf_hordes_wait"      many hordes and travelling overmap NPCs, 8 h wait
//
// Prints ms per turn (wall clock, no profiler) and the cata_timer phase breakdown.
// Env: CATA_PERF_SH_TURNS (fight/city turns), CATA_PERF_SH_HOURS (wait), CATA_PERF_SH_HORDES,
//      CATA_PERF_SH_NPCS, CATA_PERF_SH_MONSTERS, CATA_PERF_SH_SPREAD, CATA_PERF_SH_NOISE,
//      CATA_PERF_MIN_PCT (breakdown cutoff).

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
#include "coordinates.h"
#include "creature_tracker.h"
#include "field.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "monster.h"
#include "npc.h"
#include "options_helpers.h"
#include "overmapbuffer.h"
#include "perf.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "sounds.h"
#include "type_id.h"

// tests/perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );

namespace
{

int env_or( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v != nullptr ? std::atoi( v ) : def;
}

struct turn_stats {
    std::vector<double> ms;
    double mean() const {
        double s = 0;
        for( double v : ms ) {
            s += v;
        }
        return ms.empty() ? 0 : s / ms.size();
    }
    double pct( double p ) const {
        if( ms.empty() ) {
            return 0;
        }
        std::vector<double> v = ms;
        std::sort( v.begin(), v.end() );
        return v[std::min( v.size() - 1, static_cast<size_t>( p * v.size() ) )];
    }
};

void keep_avatar_alive()
{
    avatar &u = get_avatar();
    u.set_all_parts_hp_to_max();
    u.clear_effects();
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    u.set_stamina( u.get_stamina_max() );
    if( !u.activity ) {
        u.assign_activity( wait_activity_actor( 100_turns ) );
    }
}

template<typename PerTurn>
turn_stats run_turns( int warmup, int turns, PerTurn per_turn )
{
    turn_stats r;
    for( int t = 0; t < warmup + turns; ++t ) {
        if( t == warmup ) {
            cata_timer::reset_stats();
        }
        keep_avatar_alive();
        per_turn( t );
        const auto t0 = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        const double ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                          t0 ).count();
        if( t >= warmup ) {
            r.ms.push_back( ms );
        }
    }
    return r;
}

void report( const char *label, const turn_stats &r )
{
    printf( "\n== %s: %zu turns, mean %.3f ms/turn, p50 %.3f, p95 %.3f, max %.3f\n", label,
            r.ms.size(), r.mean(), r.pct( 0.5 ), r.pct( 0.95 ), r.pct( 1.0 ) );
    const char *pct = std::getenv( "CATA_PERF_MIN_PCT" );
    printf( "%s", cata_timer::stats_report( pct ? std::atof( pct ) : 1.0 ).c_str() );
    fflush( stdout );
}

void base_scene()
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    get_map().build_map_cache( 0, true );
}

int place_monsters( int n, int min_r, int max_r )
{
    map &here = get_map();
    const tripoint_bub_ms center = get_avatar().pos_bub();
    const std::vector<std::string> kinds = { "mon_zombie", "mon_dog", "mon_zombie_fat", "mon_zombie_tough" };
    int placed = 0;
    for( int i = 0; placed < n && i < 20000; ++i ) {
        const int dx = ( i * 37 ) % ( 2 * max_r + 1 ) - max_r;
        const int dy = ( i * 53 ) % ( 2 * max_r + 1 ) - max_r;
        if( std::max( std::abs( dx ), std::abs( dy ) ) < min_r ) {
            continue;
        }
        const tripoint_bub_ms p = center + point( dx, dy );
        if( !here.inbounds( p ) || !here.passable( p ) || here.field_at( p ).field_count() > 0 ||
            get_creature_tracker().creature_at<Creature>( p, true ) ) {
            continue;
        }
        spawn_test_monster( kinds[placed % kinds.size()], p );
        ++placed;
    }
    return placed;
}

// Gunfire and fight noise, as ranged combat and melee emit them, at fixed spots.
void fight_noise( int t )
{
    const tripoint_bub_ms u = get_avatar().pos_bub();
    sounds::sound( u, 80, sounds::sound_t::combat, "Bang!", false, "fire_gun", "default" );
    sounds::sound( u, 80, sounds::sound_t::combat, "Bang!", false, "fire_gun", "default" );
    for( int k = 0; k < 6; ++k ) {
        const tripoint_bub_ms p = u + point( ( k * 11 + t ) % 30 - 15, ( k * 7 + 2 * t ) % 30 - 15 );
        sounds::sound( p, 8 + k, sounds::sound_t::combat, "Thud", false, "melee_hit", "default" );
        sounds::sound( p, 4, sounds::sound_t::movement, "shuffle", false, "", "" );
    }
}

} // namespace

TEST_CASE( "perf_sounds_fight", "[.][perf][sounds]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = env_or( "CATA_PERF_SH_TURNS", 200 );
    const int n = env_or( "CATA_PERF_SH_MONSTERS", 30 );
    base_scene();
    rng_set_engine_seed( 4242 );
    const int placed = place_monsters( n, 6, 35 );
    printf( "\nfight: %d monsters, gunfire twice per turn plus 12 other sounds, %d turns\n", placed,
            turns );
    const turn_stats r = run_turns( 3, turns, []( int t ) {
        fight_noise( t );
    } );
    report( "fight", r );
    CHECK( r.ms.size() == static_cast<size_t>( turns ) );
}

TEST_CASE( "perf_sounds_city", "[.][perf][sounds]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = env_or( "CATA_PERF_SH_TURNS", 30 );
    const int n = env_or( "CATA_PERF_SH_MONSTERS", 200 );
    build_burning_city( 8, 0 );
    rng_set_engine_seed( 4242 );
    const int placed = place_monsters( n, 6, 60 );
    printf( "\nburning city 8x8 houses, %d monsters, %d turns\n", placed, turns );
    const turn_stats r = run_turns( 3, turns, []( int ) {} );
    report( "burning city", r );
    CHECK( r.ms.size() == static_cast<size_t>( turns ) );
}

TEST_CASE( "perf_hordes_wait", "[.][perf][hordes]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int hours = env_or( "CATA_PERF_SH_HOURS", 8 );
    const int n_hordes = env_or( "CATA_PERF_SH_HORDES", 3000 );
    const int n_groups = env_or( "CATA_PERF_SH_GROUPS", 200 );
    const int n_npcs = env_or( "CATA_PERF_SH_NPCS", 40 );
    base_scene();
    rng_set_engine_seed( 777 );
    const tripoint_abs_ms u_abs = get_avatar().pos_abs();
    // Horde entities spread over the surrounding overmaps (+-2 overmaps).
    const std::vector<mtype_id> kinds = { mtype_id( "mon_zombie" ), mtype_id( "mon_zombie_fat" ), mtype_id( "mon_dog" ) };
    // Within CATA_PERF_SH_SPREAD tiles of the avatar but outside the reality bubble, so the
    // half-hourly noise wakes them and they walk in.
    const int span = 2 * env_or( "CATA_PERF_SH_SPREAD", 300 );
    for( int i = 0; i < n_hordes; ++i ) {
        const tripoint_abs_ms p = u_abs + point( ( i * 7919 ) % span - span / 2,
                                  ( i * 104729 ) % span - span / 2 );
        if( std::abs( p.x() - u_abs.x() ) < 70 && std::abs( p.y() - u_abs.y() ) < 70 ) {
            continue;
        }
        overmap_buffer.spawn_monster( p, kinds[i % kinds.size()] );
    }
    // Old-style horde mongroups.
    for( int i = 0; i < n_groups; ++i ) {
        const tripoint_abs_sm p = project_to<coords::sm>( u_abs ) + point( ( i * 31 ) % 400 - 200,
                                  ( i * 47 ) % 400 - 200 );
        overmap_buffer.spawn_mongroup( p, mongroup_id( "GROUP_ZOMBIE" ), 20 );
    }
    // Travelling NPCs, off the reality bubble, with destinations.
    for( int i = 0; i < n_npcs; ++i ) {
        shared_ptr_fast<npc> guy = make_shared_fast<npc>();
        guy->normalize();
        guy->randomize();
        const tripoint_abs_omt start = project_to<coords::omt>( u_abs ) + point( ( i * 13 ) % 60 - 30,
                                       ( i * 29 ) % 60 - 30 );
        guy->spawn_at_omt( start + point( i % 2 ? 40 : -40, 0 ) );
        guy->mission = NPC_MISSION_TRAVELLING;
        guy->goal = start + point( ( i * 7 ) % 50 - 25, ( i * 11 ) % 50 - 25 );
        overmap_buffer.insert_npc( guy );
    }
    printf( "\nhordes: %d horde entities, %d horde groups, %d travelling NPCs, wait %d h\n",
            n_hordes, n_groups, n_npcs, hours );
    const int turns = to_turns<int>( time_duration::from_hours( hours ) );
    // CATA_PERF_SH_NOISE: volume of the half-hourly noise (150 reaches ~13 submaps; 2000 reaches
    // the 180-submap cap, so far hordes walk across the overmap the whole time).
    const int noise = env_or( "CATA_PERF_SH_NOISE", 150 );
    const turn_stats r = run_turns( 3, turns, [noise]( int t ) {
        // A loud noise every half hour keeps hordes tracking.
        if( t % 300 == 0 ) {
            sounds::sound( get_avatar().pos_bub(), noise, sounds::sound_t::combat, "BOOM", false, "explosion",
                           "default" );
        }
    } );
    report( "hordes wait", r );
    CHECK( r.ms.size() == static_cast<size_t>( turns ) );
}
