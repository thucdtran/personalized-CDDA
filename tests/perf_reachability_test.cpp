// Personal fork: where the reachability flood (creature_tracker::flood_fill_zone)
// spends its time, and what it costs per turn. Hidden; run explicitly:
//
//   ./tests/cata_test "perf_reachability_breakdown"
//   ./tests/cata_test "perf_reachability_turns"
//
// CATA_PERF_RF_HOUSES=10   burning city size
// CATA_PERF_RF_MONSTERS=150
// CATA_PERF_RF_TURNS=20    game turns timed in perf_reachability_turns

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature.h"
#include "creature_tracker.h"
#include "field.h"
#include "flood_fill.h"
#include "game.h"
#include "level_cache.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mapdata.h"
#include "maptile_fwd.h"
#include "monster.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "submap.h"
#include "type_id.h"

// creature_tracker.cpp
extern int reachability_floods;
extern long long reachability_flood_ns;
extern bool reachability_sky_shortcut;
// perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );

namespace
{

int env_int( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : def;
}

double ms_since( const std::chrono::steady_clock::time_point &t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

// creature_tracker's predicate, with counters
struct counting_predicate {
    map &here;
    std::array<long long, 3> calls{};
    std::array<const level_cache *, OVERMAP_LAYERS> caches{};
    bool operator()( const tripoint_bub_ms &loc, int direction ) {
        ++calls[direction + 1];
        if( direction == 0 ) {
            if( !here.inbounds( loc ) ) {
                return false;
            }
            const level_cache *&cache = caches[loc.z() + OVERMAP_DEPTH];
            if( cache == nullptr ) {
                cache = &here.get_cache_ref( loc.z() );
            }
            return cache->transparent_cache_wo_fields[loc.x()][loc.y()] || here.passable( loc );
        }
        auto check_location_passable_down = [&]( const maptile & mt, const ter_t & ter ) {
            return ( ( ter.movecost != 0 && mt.get_furn_t().movecost >= 0 ) ||
                     here.is_transparent_wo_fields( loc ) ) &&
                   ( ter.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ||
                     ter.has_flag( ter_furn_flag::TFLAG_GOES_DOWN ) );
        };
        if( direction == 1 ) {
            const maptile &up = here.maptile_at( loc );
            const ter_t &up_ter = up.get_ter_t();
            if( up_ter.id.is_null() ) {
                return false;
            }
            return check_location_passable_down( up, up_ter );
        }
        const maptile &up = here.maptile_at( loc + tripoint::above );
        const ter_t &up_ter = up.get_ter_t();
        if( up_ter.id.is_null() ) {
            return false;
        }
        const maptile &down = here.maptile_at( loc );
        return check_location_passable_down( down, up.get_ter_t() );
    }
};

using level_bits = std::array<std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X>, OVERMAP_LAYERS>;

void spawn_monsters( int n )
{
    map &here = get_map();
    const std::vector<std::string> kinds = { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat",
                                             "mon_dog", "mon_zombie_tough"
                                           };
    int placed = 0;
    for( int i = 0; i < n * 40 && placed < n; ++i ) {
        const tripoint_bub_ms p( rng( 5, MAPSIZE_X - 6 ), rng( 5, MAPSIZE_Y - 6 ), 0 );
        if( !here.passable( p ) || here.field_at( p ).field_count() != 0 ||
            get_creature_tracker().creature_at( p ) != nullptr ||
            rl_dist( p, get_avatar().pos_bub() ) < 12 ) {
            continue;
        }
        const monster probe{ mtype_id( kinds[placed % kinds.size()] ) };
        if( !probe.will_move_to( p ) || !probe.know_danger_at( p ) ) {
            continue;
        }
        spawn_test_monster( kinds[placed % kinds.size()], p );
        ++placed;
    }
}

void quiet_scene( int monsters )
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    map &here = get_map();
    // a few closed buildings, so there are several zones
    for( int b = 0; b < 6; ++b ) {
        const tripoint_bub_ms c( 20 + ( b % 3 ) * 30, 25 + ( b / 3 ) * 50, 0 );
        for( int x = 0; x < 9; ++x ) {
            for( int y = 0; y < 9; ++y ) {
                const bool edge = x == 0 || y == 0 || x == 8 || y == 8;
                here.ter_set( c + point( x, y ), edge ? ter_str_id( "t_wall" ) : ter_str_id( "t_floor" ) );
                here.ter_set( c + tripoint( x, y, 1 ), ter_str_id( "t_flat_roof" ) );
            }
        }
    }
    for( int z = OVERMAP_HEIGHT; z >= -OVERMAP_DEPTH; --z ) {
        here.invalidate_map_cache( z );
        here.build_map_cache( z, true );
    }
    spawn_monsters( monsters );
}

void burning_scene( int houses, int monsters )
{
    build_burning_city( houses, 0 );
    rng_set_engine_seed( 4242 );
    for( int t = 0; t < 30; ++t ) {
        get_map().process_fields();
        calendar::turn += 1_turns;
    }
    map &here = get_map();
    for( int z = OVERMAP_HEIGHT; z >= -OVERMAP_DEPTH; --z ) {
        here.invalidate_map_cache( z );
        here.build_map_cache( z, true );
    }
    spawn_monsters( monsters );
}

void breakdown( const char *name )
{
    map &here = get_map();
    creature_tracker &tracker = get_creature_tracker();
    std::vector<monster *> mons;
    for( monster &m : g->all_monsters() ) {
        mons.push_back( &m );
    }
    REQUIRE( !mons.empty() );
    // as the game does it: invalidate, then every monster asks in turn
    std::vector<double> game_ms;
    int floods = 0;
    for( int rep = 0; rep < 5; ++rep ) {
        tracker.invalidate_reachability_cache();
        reachability_floods = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for( monster *m : mons ) {
            tracker.for_each_reachable( *m, []( Creature * ) {} );
        }
        game_ms.push_back( ms_since( t0 ) );
        floods = reachability_floods;
    }
    std::sort( game_ms.begin(), game_ms.end() );
    // the walk over the lists alone (zones already built)
    const auto t1 = std::chrono::steady_clock::now();
    long long listed = 0;
    for( monster *m : mons ) {
        tracker.for_each_reachable( *m, [&listed]( Creature * ) {
            ++listed;
        } );
    }
    const double walk_ms = ms_since( t1 );

    // one flood from the first monster with a counting predicate
    counting_predicate pred{ here };
    long long visited = 0;
    auto t2 = std::chrono::steady_clock::now();
    ff::flood_fill_visit_10_connected( mons.front()->pos_bub(), std::ref( pred ),
    [&visited]( const tripoint_bub_ms & ) {
        ++visited;
    } );
    const double flood_ms = ms_since( t2 );

    // the same flood, each (tile, direction) evaluated once
    static level_bits known[3];
    static level_bits value[3];
    for( level_bits &k : known ) {
        for( auto &lv : k ) {
            for( auto &row : lv ) {
                row.reset();
            }
        }
    }
    counting_predicate inner{ here };
    long long visited_m = 0;
    auto tm = std::chrono::steady_clock::now();
    ff::flood_fill_visit_10_connected( mons.front()->pos_bub(),
    [&]( const tripoint_bub_ms & p, int dir ) {
        const int zi = p.z() + OVERMAP_DEPTH;
        if( !known[dir + 1][zi][p.y()][p.x()] ) {
            known[dir + 1][zi][p.y()].set( p.x() );
            value[dir + 1][zi][p.y()][p.x()] = inner( p, dir );
        }
        return static_cast<bool>( value[dir + 1][zi][p.y()][p.x()] );
    },
    [&visited_m]( const tripoint_bub_ms & ) {
        ++visited_m;
    } );
    const double memo_ms = ms_since( tm );
    CHECK( visited == visited_m );
    printf( "  memoised flood: %.3f ms; distinct evaluations horizontal %lld, up %lld, down %lld\n",
            memo_ms, inner.calls[1], inner.calls[2], inner.calls[0] );

    // the predicate for every tile, three directions, into bitmaps
    static level_bits horiz;
    static level_bits up;
    static level_bits down;
    counting_predicate bulk{ here };
    auto t3 = std::chrono::steady_clock::now();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, z );
                horiz[z + OVERMAP_DEPTH][y][x] = bulk( p, 0 );
                up[z + OVERMAP_DEPTH][y][x] = z < OVERMAP_HEIGHT && bulk( p, 1 );
                down[z + OVERMAP_DEPTH][y][x] = z < OVERMAP_HEIGHT && bulk( p, -1 );
            }
        }
    }
    const double bulk_ms = ms_since( t3 );
    // the same flood reading the bitmaps: traversal alone
    long long visited2 = 0;
    auto t4 = std::chrono::steady_clock::now();
    ff::flood_fill_visit_10_connected( mons.front()->pos_bub(),
    [&]( const tripoint_bub_ms & p, int dir ) {
        const int zi = p.z() + OVERMAP_DEPTH;
        return dir == 0 ? horiz[zi][p.y()][p.x()] : dir > 0 ? up[zi][p.y()][p.x()] :
               down[zi][p.y()][p.x()];
    },
    [&visited2]( const tripoint_bub_ms & ) {
        ++visited2;
    } );
    const double trav_ms = ms_since( t4 );
    CHECK( visited == visited2 );

    std::set<int> zones;
    for( monster *m : mons ) {
        zones.insert( m->get_reachable_zone() );
    }
    printf( "\n%s: %zu monsters, %zu zones, %d floods per rebuild\n", name, mons.size(),
            zones.size(), floods );
    printf( "  all monsters ask once after invalidation: %.3f ms (median of 5)\n",
            game_ms[game_ms.size() / 2] );
    printf( "  walking the built lists again: %.3f ms (%lld list entries)\n", walk_ms, listed );
    printf( "  one flood from the first monster: %.3f ms, %lld tiles visited; predicate calls: "
            "horizontal %lld, up %lld, down %lld\n", flood_ms, visited, pred.calls[1], pred.calls[2],
            pred.calls[0] );
    printf( "  the same flood on precomputed bitmaps: %.3f ms (traversal alone)\n", trav_ms );
    printf( "  precomputing all bitmaps tile by tile with the same predicate: %.3f ms\n", bulk_ms );
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_reachability_breakdown", "[.][perf][monsters]" )
{
    // CATA_PERF_RF_SKY=1: the open-sky shortcut (changes the order; option, off)
    reachability_sky_shortcut = std::getenv( "CATA_PERF_RF_SKY" ) != nullptr;
    override_option no_autosave( "AUTOSAVE", "false" );
    const int monsters = env_int( "CATA_PERF_RF_MONSTERS", 150 );
    burning_scene( env_int( "CATA_PERF_RF_HOUSES", 10 ), monsters );
    breakdown( "burning city" );
    quiet_scene( monsters );
    breakdown( "quiet, six closed buildings" );
    clear_creatures();
}

// Real game turns: time inside flood_fill_zone per turn.
TEST_CASE( "perf_reachability_turns", "[.][perf][monsters]" )
{
    // CATA_PERF_RF_SKY=1: the open-sky shortcut (changes the order; option, off)
    reachability_sky_shortcut = std::getenv( "CATA_PERF_RF_SKY" ) != nullptr;
    override_option no_autosave( "AUTOSAVE", "false" );
    const int monsters = env_int( "CATA_PERF_RF_MONSTERS", 150 );
    const int turns = env_int( "CATA_PERF_RF_TURNS", 20 );
    for( const int scene : { 0, 1, 2, 3 } ) {
        const bool burning = scene < 2;
        // as when a wall burns down or a door opens every turn
        const bool force = scene % 2 == 1;
        if( burning ) {
            burning_scene( env_int( "CATA_PERF_RF_HOUSES", 10 ), monsters );
        } else {
            quiet_scene( monsters );
        }
        avatar &u = get_avatar();
        std::vector<double> turn_ms;
        std::vector<double> flood_ms;
        std::vector<int> floods;
        for( int t = 0; t < turns; ++t ) {
            if( !u.activity ) {
                u.assign_activity( wait_activity_actor( time_duration::from_turns( turns + 5 ) ) );
            }
            reachability_floods = 0;
            reachability_flood_ns = 0;
            if( force ) {
                get_creature_tracker().invalidate_reachability_cache();
            }
            const auto t0 = std::chrono::steady_clock::now();
            g->do_turn();
            turn_ms.push_back( ms_since( t0 ) );
            flood_ms.push_back( reachability_flood_ns / 1e6 );
            floods.push_back( reachability_floods );
        }
        double sum_turn = 0;
        double sum_flood = 0;
        int sum_floods = 0;
        for( int t = 0; t < turns; ++t ) {
            sum_turn += turn_ms[t];
            sum_flood += flood_ms[t];
            sum_floods += floods[t];
        }
        printf( "\n%s%s, %d monsters: %d turns, mean turn %.3f ms, mean flood time %.3f ms/turn "
                "(%.1f floods/turn)\n", burning ? "burning city" : "quiet",
                force ? ", zones invalidated every turn" : "", monsters, turns,
                sum_turn / turns, sum_flood / turns, static_cast<double>( sum_floods ) / turns );
        fflush( stdout );
        clear_creatures();
    }
}
