// Checks that creature_tracker's reachability zones (creature_tracker::flood_fill_zone)
// give exactly what the original implementation gave: the same creatures, in the
// same order, grouped by faction in the same order. Monster planning draws random
// numbers per creature while walking these lists, so any change in membership or
// order would change the game, not just the speed.
//
// The original flood is kept below as a reference. It walks the same span fill
// with the original predicate and calls creature_at() on every tile it visits.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "avatar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature.h"
#include "creature_tracker.h"
#include "flood_fill.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mapdata.h"
#include "maptile_fwd.h"
#include "memory_fast.h"
#include "monster.h"
#include "npc.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "submap.h"
#include "type_id.h"

// Defined in creature_tracker.cpp.
extern bool reachability_sky_shortcut;
extern int reachability_sky_shortcut_floods;

namespace
{

using faction_lists =
    std::unordered_map<mfaction_id, std::vector<shared_ptr_fast<Creature>>>;

// The original creature_tracker::flood_fill_zone, minus the zone bookkeeping:
// returns the per-faction lists for the zone containing origin, built in the
// order the original built them.
faction_lists reference_zone( const Creature &origin )
{
    map &here = get_map();
    creature_tracker &tracker = get_creature_tracker();
    faction_lists result;
    ff::flood_fill_visit_10_connected( origin.pos_bub(),
    [&here]( const tripoint_bub_ms & loc, int direction ) {
        if( direction == 0 ) {
            return here.inbounds( loc ) && ( here.is_transparent_wo_fields( loc ) ||
                                             here.passable( loc ) );
        }

        auto check_location_passable_down = [loc, &here]( const maptile & mt, const ter_t & ter ) {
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
            if( check_location_passable_down( up, up_ter ) ) {
                return true;
            }
        }
        if( direction == -1 ) {
            const maptile &up = here.maptile_at( loc + tripoint::above );
            const ter_t &up_ter = up.get_ter_t();
            if( up_ter.id.is_null() ) {
                return false;
            }
            const maptile &down = here.maptile_at( loc );
            const ter_t &down_ter = up.get_ter_t();
            if( down_ter.id.is_null() ) {
                return false;
            }
            if( check_location_passable_down( down, down_ter ) ) {
                return true;
            }
        }
        return false;
    },
    [&tracker, &result]( const tripoint_bub_ms & loc ) {
        if( Creature *creature = tracker.creature_at<Creature>( loc, true ) ) {
            if( shared_ptr_fast<Creature> ptr = g->shared_from( *creature ) ) {
                result[creature->get_monster_faction()].emplace_back( std::move( ptr ) );
            }
        }
    } );
    return result;
}

std::vector<const Creature *> flatten( const faction_lists &lists )
{
    std::vector<const Creature *> out;
    for( const auto &entry : lists ) {
        for( const shared_ptr_fast<Creature> &c : entry.second ) {
            out.push_back( c.get() );
        }
    }
    return out;
}

std::vector<const Creature *> tracker_zone( const Creature &origin )
{
    std::vector<const Creature *> out;
    get_creature_tracker().for_each_reachable( origin, [&out]( Creature * c ) {
        out.push_back( c );
    } );
    return out;
}

void rebuild_caches()
{
    map &here = get_map();
    for( int z = OVERMAP_HEIGHT; z >= -OVERMAP_DEPTH; --z ) {
        here.invalidate_map_cache( z );
        here.build_map_cache( z, true );
    }
}

// A box of wall with a floor inside, on one z-level.
void build_room( const tripoint_bub_ms &corner, int size )
{
    map &here = get_map();
    for( int x = 0; x < size; ++x ) {
        for( int y = 0; y < size; ++y ) {
            const bool edge = x == 0 || y == 0 || x == size - 1 || y == size - 1;
            here.ter_set( corner + tripoint_rel_ms( x, y, 0 ),
                          edge ? ter_id( "t_concrete_wall" ) : ter_id( "t_floor" ) );
            // Roofed, so the room does not connect to the rest through the sky.
            here.ter_set( corner + tripoint_rel_ms( x, y, 1 ), ter_id( "t_flat_roof" ) );
        }
    }
}

struct layout {
    tripoint_bub_ms closed_door;
    tripoint_bub_ms window;
    tripoint_bub_ms wall_gap;
};

layout build_layout()
{
    map &here = get_map();
    layout l;
    // Room sealed by a closed door.
    build_room( { 30, 30, 0 }, 7 );
    l.closed_door = { 32, 30, 0 };
    here.ter_set( l.closed_door, ter_id( "t_door_c" ) );
    // Room with an open door.
    build_room( { 40, 30, 0 }, 7 );
    here.ter_set( tripoint_bub_ms( 42, 30, 0 ), ter_id( "t_door_o" ) );
    // Room with a window (see-through, not passable).
    build_room( { 50, 30, 0 }, 7 );
    l.window = { 52, 36, 0 };
    here.ter_set( l.window, ter_id( "t_window" ) );
    // Sealed room whose wall gets knocked out later.
    build_room( { 60, 30, 0 }, 7 );
    l.wall_gap = { 60, 33, 0 };
    // Cave rooms below ground, one with stairs to the surface.
    build_room( { 30, 50, -1 }, 7 );
    build_room( { 40, 50, -1 }, 7 );
    here.ter_set( tripoint_bub_ms( 43, 53, -1 ), ter_id( "t_wood_stairs_up" ) );
    here.ter_set( tripoint_bub_ms( 43, 53, 0 ), ter_id( "t_wood_stairs_down" ) );
    // Raised platform reachable by stairs.
    build_room( { 50, 50, 1 }, 7 );
    here.ter_set( tripoint_bub_ms( 53, 53, 1 ), ter_id( "t_wood_stairs_down" ) );
    here.ter_set( tripoint_bub_ms( 53, 53, 0 ), ter_id( "t_wood_stairs_up" ) );
    // A strip of open air above the surface.
    for( int x = 70; x < 80; ++x ) {
        for( int y = 30; y < 40; ++y ) {
            here.ter_set( tripoint_bub_ms( x, y, 1 ), ter_id( "t_open_air" ) );
        }
    }
    return l;
}

const std::vector<tripoint_bub_ms> room_corners = {
    { 30, 30, 0 }, { 40, 30, 0 }, { 50, 30, 0 }, { 60, 30, 0 },
    { 30, 50, -1 }, { 40, 50, -1 }, { 50, 50, 1 }
};

void spawn_population( std::vector<Creature *> &creatures )
{
    map &here = get_map();
    const std::vector<std::string> kinds = { "mon_zombie", "mon_dog", "mon_chicken", "mon_deer" };
    int placed = 0;
    avatar &you = get_avatar();
    you.setpos( here, tripoint_bub_ms( 33, 33, 0 ) );
    creatures.push_back( &you );
    // A few in every room, so every zone has members.
    for( const tripoint_bub_ms &corner : room_corners ) {
        for( const tripoint_rel_ms &offset : {
                 tripoint_rel_ms( 2, 2, 0 ), tripoint_rel_ms( 4, 4, 0 ), tripoint_rel_ms( 2, 5, 0 )
             } ) {
            const tripoint_bub_ms p = corner + offset;
            if( here.passable( p ) && !get_creature_tracker().creature_at<Creature>( p, true ) ) {
                creatures.push_back( &spawn_test_monster( kinds[placed % kinds.size()], p ) );
                ++placed;
            }
        }
    }
    for( int attempt = 0; attempt < 2000 && placed < 140; ++attempt ) {
        const tripoint_bub_ms p( rng( 20, 90 ), rng( 20, 70 ), rng( -1, 1 ) );
        if( !here.passable( p ) || get_creature_tracker().creature_at<Creature>( p, true ) ) {
            continue;
        }
        if( p.z() != 0 && here.ter( p ) != ter_id( "t_floor" ) ) {
            continue;
        }
        monster &mon = spawn_test_monster( kinds[placed % kinds.size()], p );
        if( placed % 17 == 0 ) {
            mon.hallucination = true;
        }
        creatures.push_back( &mon );
        ++placed;
    }
    npc &guy = spawn_npc( { 44, 33 }, "test_talker" );
    creatures.push_back( &guy );
    npc &outside = spawn_npc( { 25, 25 }, "test_talker" );
    creatures.push_back( &outside );
}

// Queries every creature's zone in order, as monsters planning in turn would,
// and checks each result against the original algorithm replayed with the
// reference flood: the first creature asking from a not-yet-flooded zone floods
// it from where it stands, every creature the flood reaches is assigned that
// zone, and later creatures in the zone get the list built by that first flood.
void check_all_zones( const std::vector<Creature *> &creatures )
{
    get_creature_tracker().invalidate_reachability_cache();
    std::vector<std::vector<const Creature *>> zone_lists;
    std::unordered_map<const Creature *, std::size_t> zone_of;
    for( Creature *c : creatures ) {
        if( zone_of.count( c ) ) {
            continue;
        }
        zone_lists.push_back( flatten( reference_zone( *c ) ) );
        for( const Creature *member : zone_lists.back() ) {
            zone_of[member] = zone_lists.size() - 1;
        }
        // An origin its own flood does not reach keeps re-flooding.
        zone_of.emplace( c, zone_lists.size() - 1 );
    }
    for( Creature *c : creatures ) {
        CAPTURE( c->pos_bub() );
        CAPTURE( c->disp_name() );
        CHECK( tracker_zone( *c ) == zone_lists[zone_of[c]] );
    }
    // Same partition: two creatures share a zone number exactly when the
    // replayed original put them in the same zone.
    std::size_t mismatches = 0;
    for( Creature *a : creatures ) {
        for( Creature *b : creatures ) {
            if( ( zone_of[a] == zone_of[b] ) != ( a->get_reachable_zone() == b->get_reachable_zone() ) ) {
                ++mismatches;
            }
        }
    }
    CHECK( mismatches == 0 );
    // The layouts must actually produce several zones for this to mean much.
    CHECK( zone_lists.size() >= 3 );
}

std::vector<const Creature *> sorted( std::vector<const Creature *> v )
{
    std::sort( v.begin(), v.end() );
    return v;
}

// Like check_all_zones, but only compares who is in each zone, not the order:
// with the sky shortcut the flood visits the sky in one step, so creatures are
// found in a different order while the zones stay exactly the same.
void check_all_zone_members( const std::vector<Creature *> &creatures )
{
    get_creature_tracker().invalidate_reachability_cache();
    std::vector<std::vector<const Creature *>> zone_lists;
    std::unordered_map<const Creature *, std::size_t> zone_of;
    for( Creature *c : creatures ) {
        if( zone_of.count( c ) ) {
            continue;
        }
        zone_lists.push_back( sorted( flatten( reference_zone( *c ) ) ) );
        for( const Creature *member : zone_lists.back() ) {
            zone_of[member] = zone_lists.size() - 1;
        }
        zone_of.emplace( c, zone_lists.size() - 1 );
    }
    for( Creature *c : creatures ) {
        CAPTURE( c->pos_bub() );
        CAPTURE( c->disp_name() );
        CHECK( sorted( tracker_zone( *c ) ) == zone_lists[zone_of[c]] );
    }
    std::size_t mismatches = 0;
    for( Creature *a : creatures ) {
        for( Creature *b : creatures ) {
            if( ( zone_of[a] == zone_of[b] ) != ( a->get_reachable_zone() == b->get_reachable_zone() ) ) {
                ++mismatches;
            }
        }
    }
    CHECK( mismatches == 0 );
    // Opening the sealed rooms merges most zones; at least the roofed
    // rooms and the outdoors must still be apart.
    CHECK( zone_lists.size() >= 2 );
}

// Two yards walled up to z=1 and open above: they only connect through the sky
// (z=2 and up), so a shortcut that skipped the sky would split them.
void build_open_yards( std::vector<Creature *> &creatures )
{
    map &here = get_map();
    for( const point_bub_ms &corner : {
             point_bub_ms( 70, 50 ), point_bub_ms( 82, 50 )
         } ) {
        for( int x = 0; x < 9; ++x ) {
            for( int y = 0; y < 9; ++y ) {
                const bool edge = x == 0 || y == 0 || x == 8 || y == 8;
                const tripoint_bub_ms p0( corner + point( x, y ), 0 );
                const tripoint_bub_ms p1( corner + point( x, y ), 1 );
                here.ter_set( p0, edge ? ter_id( "t_concrete_wall" ) : ter_id( "t_floor" ) );
                here.ter_set( p1, edge ? ter_id( "t_concrete_wall" ) : ter_id( "t_open_air" ) );
            }
        }
        creatures.push_back( &spawn_test_monster( "mon_zombie",
                             tripoint_bub_ms( corner + point( 3, 3 ), 0 ) ) );
        creatures.push_back( &spawn_test_monster( "mon_dog",
                             tripoint_bub_ms( corner + point( 5, 4 ), 0 ) ) );
    }
}

} // namespace

TEST_CASE( "flood_fill_zone_sky_shortcut_same_members", "[creature][monster][vision]" )
{
    const bool was = reachability_sky_shortcut;
    clear_map_without_vision( -2, 1 );
    clear_npcs();
    map &here = get_map();
    const layout l = build_layout();
    std::vector<Creature *> creatures;
    build_open_yards( creatures );
    rebuild_caches();
    spawn_population( creatures );
    // Flying creatures up in the open sky, low and high.
    creatures.push_back( &spawn_test_monster( "mon_crow", tripoint_bub_ms( 66, 66, 2 ) ) );
    creatures.push_back( &spawn_test_monster( "mon_crow", tripoint_bub_ms( 20, 90, 6 ) ) );
    REQUIRE( creatures.size() > 50 );

    reachability_sky_shortcut = true;
    const int floods_before = reachability_sky_shortcut_floods;

    SECTION( "open sky above everything" ) {
        check_all_zone_members( creatures );
    }
    SECTION( "a tower reaching z=4 keeps the lower sky levels on the slow path" ) {
        for( int z = 0; z <= 4; ++z ) {
            here.ter_set( tripoint_bub_ms( 100, 100, z ), ter_id( "t_concrete_wall" ) );
        }
        rebuild_caches();
        check_all_zone_members( creatures );
    }
    SECTION( "after opening doors, breaking walls and moving creatures" ) {
        here.ter_set( l.closed_door, ter_id( "t_door_o" ) );
        here.ter_set( l.wall_gap, ter_id( "t_floor" ) );
        here.ter_set( tripoint_bub_ms( 74, 50, 1 ), ter_id( "t_open_air" ) );
        rebuild_caches();
        check_all_zone_members( creatures );
        for( Creature *c : creatures ) {
            monster *mon = c->as_monster();
            if( mon == nullptr || mon->posz() > 1 ) {
                continue;
            }
            const tripoint_bub_ms dest = mon->pos_bub() + tripoint_rel_ms( rng( -1, 1 ), rng( -1, 1 ), 0 );
            if( here.passable( dest ) && !get_creature_tracker().creature_at<Creature>( dest, true ) ) {
                mon->setpos( here, dest );
            }
        }
        check_all_zone_members( creatures );
    }
    // The shortcut must actually have been taken.
    CHECK( reachability_sky_shortcut_floods > floods_before );
    reachability_sky_shortcut = was;
}

TEST_CASE( "flood_fill_zone_matches_reference", "[creature][monster][vision]" )
{
    clear_map_without_vision( -2, 1 );
    clear_npcs();
    map &here = get_map();
    const layout l = build_layout();
    rebuild_caches();

    std::vector<Creature *> creatures;
    spawn_population( creatures );
    REQUIRE( creatures.size() > 50 );

    SECTION( "initial layout" ) {
        check_all_zones( creatures );
    }
    SECTION( "after opening doors, breaking walls and moving creatures" ) {
        check_all_zones( creatures );
        here.ter_set( l.closed_door, ter_id( "t_door_o" ) );
        here.ter_set( l.wall_gap, ter_id( "t_floor" ) );
        here.ter_set( l.window, ter_id( "t_concrete_wall" ) );
        rebuild_caches();
        check_all_zones( creatures );

        for( Creature *c : creatures ) {
            monster *mon = c->as_monster();
            if( mon == nullptr ) {
                continue;
            }
            const tripoint_bub_ms dest = mon->pos_bub() + tripoint_rel_ms( rng( -1, 1 ), rng( -1, 1 ), 0 );
            if( here.passable( dest ) && !get_creature_tracker().creature_at<Creature>( dest, true ) ) {
                mon->setpos( here, dest );
            }
        }
        check_all_zones( creatures );
    }
}

// Times one full re-flood of a large open map, the case that dominates a turn on
// big outdoor saves: every terrain change invalidates the zones, and the first
// monster to plan re-floods the whole open area. Compares the reference flood
// above (the original code) with the tracker's.
// ./tests/cata_test "flood_fill_zone_perf" -d yes
TEST_CASE( "flood_fill_zone_perf", "[.][perf][creature]" )
{
    clear_map_without_vision( -2, 1 );
    clear_npcs();
    build_layout();
    rebuild_caches();
    std::vector<Creature *> creatures;
    spawn_population( creatures );
    // Flood from whoever is in the biggest zone: the open outdoors.
    Creature *biggest = creatures.front();
    std::size_t biggest_size = 0;
    for( Creature *c : creatures ) {
        const std::size_t size = flatten( reference_zone( *c ) ).size();
        if( size > biggest_size ) {
            biggest = c;
            biggest_size = size;
        }
    }
    Creature &origin = *biggest;
    creature_tracker &tracker = get_creature_tracker();
    constexpr int reps = 200;

    using clock = std::chrono::steady_clock;
    std::size_t sink = 0;
    const clock::time_point t0 = clock::now();
    for( int i = 0; i < reps; ++i ) {
        sink += flatten( reference_zone( origin ) ).size();
    }
    const clock::time_point t1 = clock::now();
    for( int i = 0; i < reps; ++i ) {
        tracker.invalidate_reachability_cache();
        sink += tracker_zone( origin ).size();
    }
    const clock::time_point t2 = clock::now();
    const bool was = reachability_sky_shortcut;
    reachability_sky_shortcut = true;
    for( int i = 0; i < reps; ++i ) {
        tracker.invalidate_reachability_cache();
        sink += tracker_zone( origin ).size();
    }
    reachability_sky_shortcut = was;
    const clock::time_point t3 = clock::now();
    const double ref_ms = std::chrono::duration<double, std::milli>( t1 - t0 ).count() / reps;
    const double new_ms = std::chrono::duration<double, std::milli>( t2 - t1 ).count() / reps;
    const double sky_ms = std::chrono::duration<double, std::milli>( t3 - t2 ).count() / reps;
    printf( "flood_fill_zone_perf: %zu creatures, %zu in zone, reference %.3f ms/flood, tracker %.3f ms/flood, "
            "tracker with sky shortcut %.3f ms/flood\n",
            creatures.size(), biggest_size, ref_ms, new_ms, sky_ms );
    CHECK( sink > 0 );
}
