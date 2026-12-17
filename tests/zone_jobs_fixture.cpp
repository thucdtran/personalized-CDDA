#include "zone_jobs_fixture.h"

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "character.h"
#include "clzones.h"
#include "construction.h"
#include "faction.h"
#include "item.h"
#include "map.h"
#include "memory_fast.h"
#include "npc.h"
#include "npctalk.h"
#include "player_helpers.h"
#include "point.h"
#include "skill.h"
#include "type_id.h"
#include "zone_base_fixture.h"

static const construction_str_id construction_constr_wall_wood( "constr_wall_wood" );

static const faction_id faction_your_followers( "your_followers" );

static const itype_id itype_ax( "ax" );
static const itype_id itype_bow_saw( "bow_saw" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_hoe( "hoe" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_nail( "nail" );
static const itype_id itype_wood_panel( "wood_panel" );

static const mtype_id mon_chicken( "mon_chicken" );

static const skill_id skill_fabrication( "fabrication" );

static const ter_str_id ter_t_dirt( "t_dirt" );
static const ter_str_id ter_t_tree( "t_tree" );
static const ter_str_id ter_t_wall_half( "t_wall_half" );
static const ter_str_id ter_t_wall_wood( "t_wall_wood" );

static const zone_type_id zone_type_CHOP_TREES( "CHOP_TREES" );
static const zone_type_id zone_type_CONSTRUCTION_BLUEPRINT( "CONSTRUCTION_BLUEPRINT" );
static const zone_type_id zone_type_FARM_PLOT( "FARM_PLOT" );
static const zone_type_id zone_type_LOOT_CORPSE( "LOOT_CORPSE" );

namespace zone_jobs_fixture
{

std::string job_name( job j )
{
    switch( j ) {
        case job::construct_missing:
            return "construct, materials missing";
        case job::construct_fetch:
            return "construct, materials in stockpile";
        case job::farm:
            return "farm (till)";
        case job::chop_trees:
            return "chop trees";
        case job::butcher:
            return "butcher";
    }
    return "?";
}

namespace
{

void equip( Character &who )
{
    who.set_skill_level( skill_fabrication, 4 );
    who.i_add( item( itype_hammer ) );
    who.i_add( item( itype_bow_saw ) );
}

npc &spawn_follower( const tripoint_bub_ms &pos )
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

} // namespace

scene build( job kind, int items, int sites, bool use_npc )
{
    const zone_base_fixture::layout lay = zone_base_fixture::build( 20, items, true );
    map &here = get_map();
    zone_manager &mgr = zone_manager::get_manager();
    scene s;
    s.kind = kind;
    s.pile = lay.unsorted_tiles;
    const tripoint_bub_ms stock = s.pile.front();
    // work tiles: a row 3 south of the pile, 2 apart: those in the middle are within
    // reach (PICKUP_RANGE) of the pile
    for( int i = 0; i < sites; ++i ) {
        s.sites.emplace_back( 30 + 2 * ( i % 35 ), 79 + 3 * ( i / 35 ), 0 );
    }
    switch( kind ) {
        case job::construct_missing:
        case job::construct_fetch: {
            const construction &wall = construction_constr_wall_wood.obj();
            for( const tripoint_bub_ms &p : s.sites ) {
                here.ter_set( p, ter_t_wall_half );
                mgr.add( "wall", zone_type_CONSTRUCTION_BLUEPRINT, faction_your_followers, false, true,
                         here.get_abs( p ), here.get_abs( p ),
                         make_shared_fast<blueprint_options>( ter_t_wall_wood.str(), wall.group, wall.id ),
                         true );
            }
            if( kind == job::construct_fetch ) {
                for( int i = 0; i < 2 * sites; ++i ) {
                    here.add_item_or_charges( stock, item( itype_wood_panel ) );
                }
                here.add_item_or_charges( stock, item( itype_nail, calendar::turn, 20 * sites ) );
            }
            break;
        }
        case job::farm:
            for( const tripoint_bub_ms &p : s.sites ) {
                here.ter_set( p, ter_t_dirt );
                mgr.add( "plot", zone_type_FARM_PLOT, faction_your_followers, false, true,
                         here.get_abs( p ), here.get_abs( p ), nullptr, true );
            }
            here.add_item( stock, item( itype_hoe ) );
            break;
        case job::chop_trees:
            for( const tripoint_bub_ms &p : s.sites ) {
                here.ter_set( p, ter_t_tree );
                mgr.add( "chop", zone_type_CHOP_TREES, faction_your_followers, false, true,
                         here.get_abs( p ), here.get_abs( p ), nullptr, true );
            }
            here.add_item( stock, item( itype_ax ) );
            break;
        case job::butcher:
            for( const tripoint_bub_ms &p : s.sites ) {
                here.add_item( p, item::make_corpse( mon_chicken ) );
                mgr.add( "corpse", zone_type_LOOT_CORPSE, faction_your_followers, false, true,
                         here.get_abs( p ), here.get_abs( p ), nullptr, true );
            }
            here.add_item( stock, item( itype_knife_hunting ) );
            break;
    }
    mgr.cache_data();
    avatar &u = get_avatar();
    if( use_npc ) {
        s.worker = &spawn_follower( u.pos_bub() + tripoint::east );
        equip( *s.worker );
        // out of the way
        u.setpos( here, u.pos_bub() + tripoint( -10, 0, 0 ) );
    } else {
        equip( u );
    }
    here.build_map_cache( 0, true );
    return s;
}

Character &worker( scene &s )
{
    return s.worker != nullptr ? static_cast<Character &>( *s.worker ) : get_avatar();
}

void start( scene &s )
{
    if( s.worker != nullptr ) {
        npc &guy = *s.worker;
        switch( s.kind ) {
            case job::construct_missing:
            case job::construct_fetch:
                talk_function::do_construction( guy );
                break;
            case job::farm:
                talk_function::do_farming( guy );
                break;
            case job::chop_trees:
                talk_function::do_chop_trees( guy );
                break;
            case job::butcher:
                talk_function::do_butcher( guy );
                break;
        }
        return;
    }
    avatar &u = get_avatar();
    switch( s.kind ) {
        case job::construct_missing:
        case job::construct_fetch:
            u.assign_activity( multi_build_construction_activity_actor() );
            break;
        case job::farm:
            u.assign_activity( multi_farm_activity_actor() );
            break;
        case job::chop_trees:
            u.assign_activity( multi_chop_trees_activity_actor() );
            break;
        case job::butcher:
            u.assign_activity( multi_butchery_activity_actor() );
            break;
    }
}

int done( const scene &s )
{
    map &here = get_map();
    int n = 0;
    for( const tripoint_bub_ms &p : s.sites ) {
        switch( s.kind ) {
            case job::construct_missing:
            case job::construct_fetch:
                n += here.ter( p ) == ter_t_wall_wood ? 1 : 0;
                break;
            case job::farm:
                n += here.ter( p ) != ter_t_dirt ? 1 : 0;
                break;
            case job::chop_trees:
                n += here.ter( p ) != ter_t_tree ? 1 : 0;
                break;
            case job::butcher: {
                bool corpse = false;
                for( const item &it : here.i_at( p ) ) {
                    corpse = corpse || it.is_corpse();
                }
                n += corpse ? 0 : 1;
                break;
            }
        }
    }
    return n;
}

} // namespace zone_jobs_fixture
