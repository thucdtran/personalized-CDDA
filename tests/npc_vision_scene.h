#pragma once
#ifndef CATA_TESTS_NPC_VISION_SCENE_H
#define CATA_TESTS_NPC_VISION_SCENE_H

// A refugee-center-like hall for the NPC vision memo (src/npc_vision_memo.h):
// NPCs standing about in a walled hall, monsters wandering outside. Used by
// tests/npc_vision_memo_test.cpp (equivalence) and perf_scenarios_test.cpp
// (perf_npc_refugee_hall).

#include <algorithm>
#include <cstdlib>
#include <string>

#include "avatar.h"
#include "bodypart.h"
#include "calendar.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "npc.h"
#include "perf_bench_compat.h"
#include "player_helpers.h"
#include "point.h"
#include "type_id.h"

namespace npc_vision_scene
{

struct options {
    int npcs = 30;
    int monsters = 40;
    // a gap in the south wall: monsters come in, NPCs fight and flee
    bool open_door = false;
    // night vision traits, goggles, damaged eyes, relation mutations, hostile NPCs
    bool variety = false;
    // one hound of Tindalos (ignores the NPC with TINDALOS_IGNORE). Only for
    // scenes that play no turns: a game with one in it does not replay the same
    // from the same seed (on main too).
    bool tindalos = false;
};

// Hall: x -12..12, y -9..9 around the avatar, brick walls.
inline void build( const options &o )
{
    static const ter_str_id t_brick_wall( "t_brick_wall" );
    static const ter_str_id t_floor( "t_floor" );
    static const trait_id trait_NIGHTVISION3( "NIGHTVISION3" );
    static const trait_id trait_NIGHTVISION( "NIGHTVISION" );
    static const trait_id trait_ELFA_NV( "ELFA_NV" );
    static const trait_id trait_EXODII_WRATH( "EXODII_WRATH" );
    static const trait_id trait_TINDALOS_IGNORE( "TINDALOS_IGNORE" );
    static const itype_id itype_robofac_head_rig_nv( "robofac_head_rig_nv" );
    static const itype_id itype_crowbar( "crowbar" );

    bench_compat::ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    clear_creatures();
    clear_npcs();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( int x = -12; x <= 12; ++x ) {
        for( int y = -9; y <= 9; ++y ) {
            const bool wall = x == -12 || x == 12 || y == -9 || y == 9;
            const bool door = o.open_door && y == 9 && std::abs( x ) <= 2;
            here.ter_set( c + point( x, y ), wall && !door ? t_brick_wall : t_floor );
        }
    }
    for( int i = 0; i < o.npcs; ++i ) {
        // a grid inside the hall, the avatar's tile left free
        const point at( -10 + 2 * ( i % 10 ), -7 + 3 * ( i / 10 ) + ( i % 2 ) );
        npc &guy = spawn_npc( ( c + at ).xy(), "test_talker" );
        clear_character( guy, true );
        guy.setpos( here, c + at );
        guy.set_fac( faction_id( "free_merchants" ) );
        guy.set_attitude( NPCATT_NULL );
        guy.set_mission( NPC_MISSION_GUARD );
        guy.set_hunger( 0 );
        guy.set_thirst( 0 );
        guy.set_stored_kcal( guy.get_healthy_kcal() );
        if( o.variety ) {
            switch( i % 8 ) {
                case 0:
                    guy.set_mutation( trait_NIGHTVISION3 );
                    break;
                case 1:
                    guy.wear_item( item( itype_robofac_head_rig_nv ), false );
                    break;
                case 2:
                    guy.set_part_hp_cur( bodypart_id( "eyes" ), 4 );
                    break;
                case 3:
                    guy.set_mutation( trait_ELFA_NV );
                    guy.set_mutation( trait_EXODII_WRATH );
                    break;
                case 4:
                    guy.set_mutation( trait_TINDALOS_IGNORE );
                    guy.set_mutation( trait_NIGHTVISION );
                    break;
                case 5:
                    // raiders, out in the yard south of the gap: they come
                    // into sight later (NPC melee hits can reach an upstream
                    // crash in bodypart::add_or_worsen_wound, so not at once)
                    guy.set_fac( faction_id( "hells_raiders" ) );
                    guy.set_attitude( NPCATT_KILL );
                    guy.setpos( here, c + point( -6 + 4 * ( i / 8 ), 22 ) );
                    break;
                default:
                    guy.set_wielded_item( item( itype_crowbar ) );
                    break;
            }
        }
    }
    const char *kinds_plain[] = { "mon_zombie", "mon_zombie_fat", "mon_zombie_tough" };
    const char *kinds_variety[] = { "mon_zombie", "mon_zombie_fat", "mon_dog", "mon_prototype_cyborg", "mon_zombie_tough" };
    int placed = 0;
    for( int i = 0; placed < o.monsters && i < 8000; ++i ) {
        const int dx = ( i * 37 ) % 81 - 40;
        const int dy = ( i * 53 ) % 81 - 40;
        if( std::abs( dx ) <= 14 && std::abs( dy ) <= 11 ) {
            continue;
        }
        const tripoint_bub_ms p = c + point( dx, dy );
        if( !here.inbounds( p ) || !here.passable( p ) ||
            get_creature_tracker().creature_at<Creature>( p, true ) ) {
            continue;
        }
        const std::string kind = o.variety ? kinds_variety[placed % 5] : kinds_plain[placed % 3];
        spawn_test_monster( kind, p );
        ++placed;
    }
    if( o.tindalos ) {
        spawn_test_monster( "mon_tindalos", c + point( 0, 30 ) );
    }
    here.build_map_cache( 0, true );
}

// A wait the avatar keeps doing (as while reading): the world runs every turn.
inline void keep_avatar()
{
    avatar &u = get_avatar();
    u.set_moves( 0 );
    u.set_all_parts_hp_to_max();
    u.set_stamina( u.get_stamina_max() );
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
}

} // namespace npc_vision_scene

#endif // CATA_TESTS_NPC_VISION_SCENE_H
