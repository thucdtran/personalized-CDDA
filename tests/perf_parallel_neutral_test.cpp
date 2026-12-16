// Scenes for tools/perf/PARALLEL_NEUTRAL.md: where behaviour-neutral parallel
// (or GPU) work could pay, and checks that it changes nothing.
//
//   ./tests/cata_test "perf_parallel_city_turn"   burning city + monsters, whole turns
//   ./tests/cata_test "perf_parallel_fight_turn"  avatar surrounded, animation frames
//   ./tests/cata_test "perf_curses_hit_frame"     cost of one curses animation frame
//
// CATA_PERF_PAR_HOUSES=8 CATA_PERF_PAR_MONSTERS=200 CATA_PERF_PAR_TURNS=10
// CATA_PARALLEL_THREADS=N (worker pool size, calling thread included)

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "cached_options.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "cursesdef.h"
#include "do_turn.h"
#include "field.h"
#include "game.h"
#include "game_ui.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "monster.h"
#include "options_helpers.h"
#include "output.h"
#include "panels.h"
#include "parallel_neutral.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "type_id.h"


// tests/perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );
// tests/curses_test_terminal.cpp
bool curses_devnull_open( int cols, int rows );
void curses_devnull_close();
// src/animation.cpp
extern int animation_frames_requested;

namespace
{

int env_or( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v != nullptr ? std::atoi( v ) : def;
}

double median( std::vector<double> v )
{
    if( v.empty() ) {
        return 0.0;
    }
    std::sort( v.begin(), v.end() );
    return v[v.size() / 2];
}

uint64_t mix( uint64_t h, uint64_t v )
{
    h ^= v + 0x9e3779b97f4a7c15ULL + ( h << 6 ) + ( h >> 2 );
    return h;
}

// Everything a monster turn can change that is cheap to read, plus the RNG.
uint64_t world_digest()
{
    uint64_t h = 0;
    // sorted, so only the world counts, not the tracker's list order
    std::vector<std::array<int, 5>> mons;
    for( const monster &m : g->all_monsters() ) {
        mons.push_back( { m.pos_bub().x(), m.pos_bub().y(), m.pos_bub().z(), m.get_hp(), m.get_moves() } );
    }
    std::sort( mons.begin(), mons.end() );
    for( const std::array<int, 5> &m : mons ) {
        for( const int v : m ) {
            h = mix( h, static_cast<uint64_t>( static_cast<int64_t>( v ) + 1000000 ) );
        }
    }
    const avatar &u = get_avatar();
    h = mix( h, static_cast<uint64_t>( u.get_hp() ) );
    h = mix( h, static_cast<uint64_t>( rng( 0, 1 << 30 ) ) );
    return h;
}

// Monsters on street tiles without fields, spread by a fixed hash.
int populate_city( int n )
{
    map &here = get_map();
    const tripoint_bub_ms u = get_avatar().pos_bub();
    const tripoint_bub_ms door( 3, 3, 0 );
    const std::vector<std::string> kinds = { "mon_zombie", "mon_zombie", "mon_dog", "mon_zombie_fat" };
    int placed = 0;
    for( int pass = 0; pass < 4 && placed < n; ++pass ) {
        for( int x = 2; x < MAPSIZE_X - 2 && placed < n; ++x ) {
            for( int y = 2; y < MAPSIZE_Y - 2 && placed < n; ++y ) {
                if( ( x * 37 + y * 101 + pass * 13 ) % 23 != 0 ) {
                    continue;
                }
                const tripoint_bub_ms p( x, y, 0 );
                if( ( std::abs( x - u.x() ) < 6 && std::abs( y - u.y() ) < 6 ) ||
                    ( std::abs( x - door.x() ) < 3 && std::abs( y - door.y() ) < 3 ) ) {
                    continue;
                }
                if( !here.passable( p ) || here.field_at( p ).field_count() > 0 ||
                    get_creature_tracker().creature_at<Creature>( p, true ) ) {
                    continue;
                }
                spawn_test_monster( kinds[placed % kinds.size()], p );
                ++placed;
            }
        }
    }
    return placed;
}

// Open field around the avatar, a few fires, n monsters on a ring 15-40 tiles out.
int build_monster_scene( int n, bool fire, bool /*walls*/ )
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    const tripoint_bub_ms center( 60, 60, 0 );
    g->place_player( center );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    map &here = get_map();
    if( fire ) {
        for( int k = 0; k < 8; ++k ) {
            here.add_field( center + point( ( k * 7 ) % 50 - 25, ( k * 13 ) % 50 - 25 ),
                            field_type_str_id( "fd_fire" ), 3 );
        }
    }
    here.build_map_cache( 0, true );
    const std::vector<std::string> kinds = { "mon_zombie", "mon_dog", "mon_zombie_fat" };
    int placed = 0;
    for( int i = 0; placed < n && i < 4000; ++i ) {
        const int dx = ( i * 37 ) % 81 - 40;
        const int dy = ( i * 53 ) % 81 - 40;
        if( std::max( std::abs( dx ), std::abs( dy ) ) < 15 ) {
            continue;
        }
        const tripoint_bub_ms p = center + point( dx, dy );
        if( !here.passable( p ) || get_creature_tracker().creature_at<Creature>( p, true ) ) {
            continue;
        }
        spawn_test_monster( kinds[placed % kinds.size()], p );
        ++placed;
    }
    return placed;
}

struct run_result {
    std::vector<double> turn_ms;
    double flood_ms = 0;
    double mask_ms = 0;
    int64_t floods = 0;
    int64_t switches = 0;
    int frames = 0;
    uint64_t digest = 0;
};

void keep_avatar_alive()
{
    avatar &u = get_avatar();
    u.set_all_parts_hp_to_max();
    u.clear_effects();
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    if( !u.activity ) {
        u.assign_activity( wait_activity_actor( 100_turns ) );
    }
}

// In a burning town walls and doors burn every turn; each such change
// invalidates the reachability zones. Stand-in: a door far from everything
// opens or closes every turn.
bool toggle_door = false;

run_result run_turns( int warmup, int turns )
{
    run_result r;
    for( int t = 0; t < warmup + turns; ++t ) {
        keep_avatar_alive();
        if( toggle_door ) {
            map &here = get_map();
            const tripoint_bub_ms door( 3, 3, 0 );
            // walled in, so nothing can stand on it
            for( const tripoint_bub_ms &w : here.points_in_radius( door, 1 ) ) {
                if( w != door && here.ter( w ) != ter_str_id( "t_brick_wall" ) ) {
                    here.ter_set( w, ter_str_id( "t_brick_wall" ) );
                }
            }
            here.ter_set( door, t % 2 ? ter_str_id( "t_door_c" ) : ter_str_id( "t_door_o" ) );
        }
        const reachability_flood_stats before = reachability_stats;
        const int frames_before = animation_frames_requested;
        const auto t0 = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        const double ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                          t0 ).count();
        if( t < warmup ) {
            continue;
        }
        r.turn_ms.push_back( ms );
        r.flood_ms += ( reachability_stats.ns - before.ns ) / 1e6;
        r.mask_ms += ( reachability_stats.mask_ns - before.mask_ns ) / 1e6;
        r.floods += reachability_stats.floods - before.floods;
        r.switches += reachability_stats.parallel_switches - before.parallel_switches;
        r.frames += animation_frames_requested - frames_before;
    }
    r.digest = world_digest();
    return r;
}

void print_result( const char *label, const run_result &r, int turns )
{
    printf( "  %-22s turn median %8.3f ms | floods/turn %5.1f, flood ms/turn %7.3f "
            "(mask build %6.3f, switches %4.1f) | anim frames/turn %5.1f | digest %016llx\n",
            label, median( r.turn_ms ), static_cast<double>( r.floods ) / turns, r.flood_ms / turns,
            r.mask_ms / turns, static_cast<double>( r.switches ) / turns,
            static_cast<double>( r.frames ) / turns, static_cast<unsigned long long>( r.digest ) );
}

} // namespace

TEST_CASE( "perf_parallel_city_turn", "[.][perf][parallel]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int houses = env_or( "CATA_PERF_PAR_HOUSES", 8 );
    const int n = env_or( "CATA_PERF_PAR_MONSTERS", 200 );
    const int turns = env_or( "CATA_PERF_PAR_TURNS", 10 );
    const bool was = reachability_parallel;
    printf( "\nburning city %dx%d houses, %d monsters, %d turns (after 3 warm-up)\n", houses, houses, n,
            turns );
    std::vector<uint64_t> digests;
    toggle_door = std::getenv( "CATA_PERF_PAR_STATIC" ) == nullptr;
    // the first run is a warm-up (state the harness can't reset; see
    // tools/perf/DETERMINISM.md), the rest are compared
    for( const int threads : { 0, 0, 1, 2, 4, 0 } ) {
        build_burning_city( houses, 0 );
        rng_set_engine_seed( 4242 );
        const int placed = populate_city( n );
        get_creature_tracker().invalidate_reachability_cache();
        reachability_parallel = threads > 0;
        parallel_neutral::set_threads( std::max( threads, 1 ) );
        const run_result r = run_turns( 3, turns );
        char label[64];
        snprintf( label, sizeof( label ), "%s, %d thr (%d mon)", threads ? "parallel" : "serial",
                  std::max( threads, 1 ), placed );
        print_result( label, r, turns );
        digests.push_back( r.digest );
        fflush( stdout );
    }
    reachability_parallel = was;
    parallel_neutral::set_threads( 0 );
    // Timing only. Rebuilding this scene in one process is not repeatable
    // (digests differ between two serial runs too), so equivalence is checked
    // by same_seed_runs_identical_with_parallel_reachability and
    // flood_fill_zone_parallel_matches_reference instead.
    CHECK( digests.size() == 6 );
}

TEST_CASE( "perf_parallel_fight_turn", "[.][perf][parallel]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    override_option anim( "ANIMATIONS", "true" );
    override_option delay( "ANIMATION_DELAY", "0" );
    const int turns = env_or( "CATA_PERF_PAR_TURNS", 10 );
    const bool was = reachability_parallel;
    printf( "\nfight: avatar surrounded by 8 zombies, 60 more around, %d turns\n", turns );
    std::vector<uint64_t> digests;
    toggle_door = true;
    for( const int threads : { 0, 0, 4 } ) {
        rng_set_engine_seed( 4242 );
        build_monster_scene( 60, false, false );
        const tripoint_bub_ms c = get_avatar().pos_bub();
        for( const tripoint_bub_ms &p : get_map().points_in_radius( c, 1 ) ) {
            if( p != c && !get_creature_tracker().creature_at<Creature>( p, true ) ) {
                spawn_test_monster( "mon_zombie", p );
            }
        }
        reachability_parallel = threads > 0;
        parallel_neutral::set_threads( std::max( threads, 1 ) );
        const run_result r = run_turns( 2, turns );
        print_result( threads ? "parallel, 4 thr" : "serial", r, turns );
        digests.push_back( r.digest );
    }
    reachability_parallel = was;
    parallel_neutral::set_threads( 0 );
    CHECK( digests.size() == 3 ); // timing only, see perf_parallel_city_turn
}

#if !defined(TILES)
// One curses animation frame as game::draw does it (map caches, map, creatures,
// panels, doupdate) against a /dev/null terminal, with and without the
// sidebar panels. Needs a terminfo entry for xterm-256color.
TEST_CASE( "perf_curses_hit_frame", "[.][perf][parallel]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int reps = env_or( "CATA_PERF_PAR_FRAMES", 200 );
    REQUIRE( curses_devnull_open( 200, 60 ) );
    const bool was_test_mode = test_mode;
    game_ui::init_ui();
    panel_manager::get_manager().init();

    for( const int scene : { 0, 1 } ) {
        if( scene == 0 ) {
            build_monster_scene( 60, true, false );
        } else {
            build_burning_city( 8, 0 );
            rng_set_engine_seed( 4242 );
            populate_city( 200 );
        }
        for( int t = 0; t < 3; ++t ) {
            keep_avatar_alive();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
        }
        map &here = get_map();
        avatar &u = get_avatar();
        const int z = u.posz();
        std::vector<double> caches_ms;
        std::vector<double> map_ms;
        std::vector<double> panels_ms;
        std::vector<double> update_ms;
        using clock = std::chrono::steady_clock;
        const auto ms_since = []( clock::time_point t ) {
            return std::chrono::duration<double, std::milli>( clock::now() - t ).count();
        };
        for( int i = 0; i < reps; ++i ) {
            auto t = clock::now();
            here.build_map_cache( z );
            here.update_visibility_cache( z );
            caches_ms.push_back( ms_since( t ) );
            t = clock::now();
            werase( g->w_terrain );
            g->draw_ter();
            wnoutrefresh( g->w_terrain );
            map_ms.push_back( ms_since( t ) );
            t = clock::now();
            g->draw_panels( true );
            panels_ms.push_back( ms_since( t ) );
            t = clock::now();
            catacurses::doupdate();
            update_ms.push_back( ms_since( t ) );
        }
        const double total = median( caches_ms ) + median( map_ms ) + median( panels_ms ) + median(
                                 update_ms );
        printf( "\ncurses frame, %s (%dx%d terminal), median ms: caches %.3f, map+creatures %.3f, "
                "panels %.3f, doupdate %.3f; total %.3f, panels share %.0f%%\n",
                scene == 0 ? "open field, 60 monsters, fires" : "burning city 8x8, 200 monsters",
                TERMX, TERMY, median( caches_ms ), median( map_ms ), median( panels_ms ), median( update_ms ),
                total, 100.0 * median( panels_ms ) / std::max( total, 1e-9 ) );
    }
    test_mode = was_test_mode;
    curses_devnull_close();
}
#endif
