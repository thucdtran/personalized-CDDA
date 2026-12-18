// Tests for the FUNGAL_TERRAIN_SPREAD and FUNGAL_SPAWNING external options
// (used by the Contained Fungus mod).
//
// A fungal scene (tower, queen, seeder, fungaloids, a fungal spider, blossoms and
// some haze) runs for a number of turns on dirt, trees, shrubs and flammable
// walls. With both options false nothing turns fungal and no fungal monster
// appears; with the defaults the fungus spreads and multiplies as before.
//
// scene_digest() is a hash of the terrain, furniture, fields, monsters and the
// next RNG draw after the run. Running fungal_options_default_spread_and_spawn
// with the same --rng-seed on a build without the options gave the same digests
// as with them: the gates add no RNG draws on the default path.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "avatar.h"
#include "character.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_iterator.h"
#include "mapdata.h"
#include "mongroup.h"
#include "monster.h"
#include "mtype.h"
#include "options.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "sounds.h"
#include "string_formatter.h"
#include "type_id.h"
#include "worldfactory.h"

static const furn_str_id furn_f_flower_tulip( "f_flower_tulip" );

static const mtype_id mon_fungal_blossom( "mon_fungal_blossom" );
static const mtype_id mon_fungaloid( "mon_fungaloid" );
static const mtype_id mon_fungaloid_queen( "mon_fungaloid_queen" );
static const mtype_id mon_fungaloid_seeder( "mon_fungaloid_seeder" );
static const mtype_id mon_fungaloid_tower( "mon_fungaloid_tower" );
static const mtype_id mon_spider_fungus( "mon_spider_fungus" );
static const mtype_id mon_spore( "mon_spore" );

static const ter_str_id ter_t_dirt( "t_dirt" );
static const ter_str_id ter_t_fungus( "t_fungus" );
static const ter_str_id ter_t_shrub( "t_shrub" );
static const ter_str_id ter_t_tree( "t_tree" );
static const ter_str_id ter_t_tree_young( "t_tree_young" );
static const ter_str_id ter_t_wall_wood( "t_wall_wood" );

namespace
{

const tripoint_bub_ms center{ 60, 60, 0 };
constexpr int scene_radius = 14;

struct scene_result {
    int converted_tiles = 0;      // tiles whose terrain or furniture became FUNGUS
    int max_monsters = 0;         // most monsters alive at once
    int initial_monsters = 0;
    bool monster_count_grew = false;
    uint64_t digest = 0;
};

void hash_in( uint64_t &h, const std::string &s )
{
    for( const char c : s ) {
        h ^= static_cast<unsigned char>( c );
        h *= 1099511628211ULL;
    }
    h ^= 0xff;
    h *= 1099511628211ULL;
}

bool is_fungal( const map &here, const tripoint_bub_ms &p )
{
    return here.has_flag_ter( ter_furn_flag::TFLAG_FUNGUS, p ) ||
           here.has_flag_furn( ter_furn_flag::TFLAG_FUNGUS, p );
}

void build_scene( bool with_haze )
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    sounds::reset_sounds();
    // Keep the avatar well out of the fungi's reach.
    g->place_player( center );
    clear_creatures();
    map &here = get_map();
    get_avatar().setpos( here, center + tripoint( -40, -40, 0 ) );
    for( const tripoint_bub_ms &p : here.points_in_radius( center, scene_radius ) ) {
        const tripoint d = ( p - center ).raw();
        ter_str_id t = ter_t_dirt;
        if( d.x == 7 && d.y >= -6 && d.y <= 6 ) {
            t = ter_t_wall_wood;
        } else if( ( d.x + 3 * d.y ) % 7 == 0 ) {
            t = ter_t_tree;
        } else if( ( 2 * d.x - d.y ) % 9 == 0 ) {
            t = ter_t_tree_young;
        } else if( ( d.x * d.y ) % 11 == 5 ) {
            t = ter_t_shrub;
        }
        if( std::abs( d.x ) <= 1 && std::abs( d.y ) <= 1 ) {
            t = ter_t_fungus;
        }
        here.ter_set( p, t );
        if( t == ter_t_dirt && ( d.x - d.y ) % 6 == 0 ) {
            here.furn_set( p, furn_f_flower_tulip );
        }
    }
    const auto place = [&here]( const mtype_id & id, const point & offset ) {
        if( offset != point::zero ) {
            here.ter_set( center + offset, ter_t_dirt );
            here.furn_set( center + offset, furn_str_id::NULL_ID() );
        }
        monster *m = g->place_critter_at( id, center + offset );
        REQUIRE( m != nullptr );
    };
    place( mon_fungaloid_tower, point::zero );
    place( mon_fungaloid_queen, point( -5, 4 ) );
    if( with_haze ) {
        place( mon_fungaloid_seeder, point( 4, -5 ) );
    }
    place( mon_fungaloid, point( -3, -3 ) );
    place( mon_fungaloid, point( 3, 3 ) );
    place( mon_fungaloid, point( -6, 0 ) );
    place( mon_spider_fungus, point( 5, 2 ) );
    if( with_haze ) {
        place( mon_fungal_blossom, point( 0, 6 ) );
        for( const tripoint_bub_ms &p : here.points_in_radius( center + point( -2, -8 ), 1 ) ) {
            here.add_field( p, fd_fungal_haze, 3 );
        }
    }
    here.build_map_cache( 0, true );
}

uint64_t scene_digest()
{
    map &here = get_map();
    uint64_t h = 1469598103934665603ULL;
    for( const tripoint_bub_ms &p : here.points_in_radius( center, scene_radius + 6 ) ) {
        hash_in( h, here.ter( p ).id().str() );
        hash_in( h, here.furn( p ).id().str() );
        for( const auto &fd : here.field_at( p ) ) {
            hash_in( h, fd.first.id().str() + std::to_string( fd.second.get_field_intensity() ) );
        }
    }
    for( const monster &critter : g->all_monsters() ) {
        hash_in( h, critter.type->id.str() + critter.pos_bub().to_string() +
                 std::to_string( critter.get_hp() ) );
    }
    hash_in( h, std::to_string( rng( 0, INT_MAX ) ) );
    return h;
}

int count_monsters()
{
    int n = 0;
    for( const monster &critter : g->all_monsters() ) {
        if( !critter.is_dead() ) {
            n++;
        }
    }
    return n;
}

scene_result run_scene( unsigned seed, int turns, bool with_haze = true )
{
    calendar::turn = calendar::turn_zero + 1_days;
    build_scene( with_haze );
    rng_set_engine_seed( seed );
    // FUNGAL_RNG_TRACE=pfx writes this scene's RNG draw trace to pfx[.haze].<seed>
    // (see tools/perf/rng-trace-diff.sh).
    const char *trace_env = std::getenv( "FUNGAL_RNG_TRACE" );
    const std::string trace_file = trace_env ? std::string( trace_env ) + ( with_haze ? ".haze." : "." ) + std::to_string( seed ) :
                                   std::string();
    rng_trace().clear();
    rng_trace_enable( !trace_file.empty() );
    map &here = get_map();
    std::vector<bool> fungal_before;
    for( const tripoint_bub_ms &p : here.points_in_radius( center, scene_radius + 6 ) ) {
        fungal_before.push_back( is_fungal( here, p ) );
    }
    scene_result res;
    res.initial_monsters = count_monsters();
    res.max_monsters = res.initial_monsters;
    int last_count = res.initial_monsters;
    for( int turn = 0; turn < turns; ++turn ) {
        calendar::turn += 1_turns;
        std::vector<monster *> mons;
        for( monster &critter : g->all_monsters() ) {
            mons.push_back( &critter );
        }
        for( monster *critter : mons ) {
            if( !critter->is_dead() ) {
                critter->process_turn();
            }
            while( critter->get_moves() > 0 && !critter->is_dead() ) {
                critter->plan( false );
                critter->move();
                critter->process_triggers();
            }
        }
        here.process_fields();
        g->cleanup_dead();
        // A count may grow only by new monsters appearing (deaths only lower it).
        const int count = count_monsters();
        if( count > last_count ) {
            res.monster_count_grew = true;
        }
        last_count = count;
        res.max_monsters = std::max( res.max_monsters, count );
    }
    size_t i = 0;
    for( const tripoint_bub_ms &p : here.points_in_radius( center, scene_radius + 6 ) ) {
        if( !fungal_before[i++] && is_fungal( here, p ) ) {
            res.converted_tiles++;
        }
    }
    res.digest = scene_digest();
    rng_trace_enable( false );
    if( !trace_file.empty() ) {
        std::ofstream o( trace_file );
        o << "base " << rng_trace_base_offset() << "\n";
        for( const rng_trace_entry &e : rng_trace() ) {
            o << e.turn << " " << e.state;
            for( const std::ptrdiff_t fr : e.frames ) {
                o << " " << std::hex << fr << std::dec;
            }
            o << "\n";
        }
        rng_trace().clear();
    }
    clear_creatures();
    return res;
}

// A mod that blacklists fungal monsters (e.g. a "no fungus" mod) leaves nothing
// to test: the scene can't be built and fungus can't spawn.
bool fungus_blacklisted()
{
    for( const mtype_id &id : {
             mon_fungaloid_tower, mon_fungaloid_queen, mon_fungaloid_seeder, mon_fungaloid,
             mon_spider_fungus, mon_spore, mon_fungal_blossom
         } ) {
        if( MonsterGroupManager::monster_is_blacklisted( id ) ) {
            // No SKIP() before Catch 3.3: warn and pass.
            WARN( "fungal monsters are blacklisted by a loaded mod; nothing to test" );
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE( "fungal_options_default_spread_and_spawn", "[fungal_containment]" )
{
    if( fungus_blacklisted() ) {
        return;
    }
    // Both default to true; the Contained Fungus mod turns them off.
    override_option spread( "FUNGAL_TERRAIN_SPREAD", "true" );
    override_option spawn( "FUNGAL_SPAWNING", "true" );
    // Warm up lazily-initialized state so the digests don't depend on what ran before.
    run_scene( 1, 5, false );
    // Digests are only comparable between processes running the same sequence of
    // scenes (state left behind by one scene can perturb the next), e.g.
    // `cata_test --rng-seed 1 fungal_options_default_spread_and_spawn` on two builds.
    for( const bool with_haze : {
             false, true
         } ) {
        for( unsigned seed : {
                 12345u, 777u, 4242u
             } ) {
            CAPTURE( with_haze, seed );
            const scene_result res = run_scene( seed, 150, with_haze );
            WARN( string_format( "default-options fungal scene haze %d seed %u digest %016llx converted %d monsters %d -> max %d",
                                 with_haze ? 1 : 0, seed, static_cast<unsigned long long>( res.digest ),
                                 res.converted_tiles, res.initial_monsters, res.max_monsters ) );
            CHECK( res.converted_tiles > 0 );
            CHECK( res.monster_count_grew );
        }
    }
}

TEST_CASE( "fungal_options_off_contain_fungus", "[fungal_containment]" )
{
    if( fungus_blacklisted() ) {
        return;
    }
    override_option spread( "FUNGAL_TERRAIN_SPREAD", "false" );
    override_option spawn( "FUNGAL_SPAWNING", "false" );
    for( unsigned seed : {
             1u, 12345u, 777u
         } ) {
        CAPTURE( seed );
        const scene_result res = run_scene( seed, 150 );
        CHECK( res.converted_tiles == 0 );
        CHECK_FALSE( res.monster_count_grew );
        CHECK( res.max_monsters == res.initial_monsters );
    }
}

// Both options are on unless the Contained Fungus mod is loaded, which turns them off.
TEST_CASE( "contained_fungus_mod_sets_options", "[fungal_containment]" )
{
    const std::vector<mod_id> &mods = world_generator->active_world->active_mod_order;
    const bool contained = std::find( mods.begin(), mods.end(),
                                      mod_id( "contained_fungus" ) ) != mods.end();
    CAPTURE( contained );
    CHECK( get_option<bool>( "FUNGAL_TERRAIN_SPREAD" ) == !contained );
    CHECK( get_option<bool>( "FUNGAL_SPAWNING" ) == !contained );
}

TEST_CASE( "fungal_options_independent", "[fungal_containment]" )
{
    if( fungus_blacklisted() ) {
        return;
    }
    SECTION( "spawning off, terrain spread on" ) {
        override_option spread( "FUNGAL_TERRAIN_SPREAD", "true" );
        override_option spawn( "FUNGAL_SPAWNING", "false" );
        const scene_result res = run_scene( 12345, 150 );
        CHECK( res.converted_tiles > 0 );
        CHECK_FALSE( res.monster_count_grew );
    }
    SECTION( "terrain spread off, spawning on" ) {
        override_option spread( "FUNGAL_TERRAIN_SPREAD", "false" );
        override_option spawn( "FUNGAL_SPAWNING", "true" );
        const scene_result res = run_scene( 12345, 150 );
        CHECK( res.converted_tiles == 0 );
        CHECK( res.monster_count_grew );
    }
}
