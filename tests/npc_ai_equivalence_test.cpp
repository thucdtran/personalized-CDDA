// Personal fork: the NPC AI fast paths (src/npc_ai_perf.h) must give exactly
// what the original code gives. See tools/perf/NPC_AI.md.
//   npc_ai_perf::memo_avoid        kill switch CATA_NO_NPC_ROUTE_MEMO=1
//   npc_ai_perf::dark_prune_hoist  kill switch CATA_NO_DARK_PRUNE_HOIST=1
//
// 1. Routes: every NPC's route to every monster, every other NPC and a ring of
//    offsets, mid-fight, with the memo and without, compared tile by tile.
// 2. Light test: fine_detail_vision_mod_for_tiles() against
//    fine_detail_vision_mod() on every tile, for the avatar and NPCs, by day,
//    by night, carrying a light, blinded.
// 3. Game: the scenes of the npc_* bench lines (armed followers fighting
//    zombies, tree-chopping followers loaded back after 6 hours, tired
//    followers settling while the avatar sleeps) are played from the same seed
//    with every fast path on and with every one off. Every NPC's position, hp, moves, activity,
//    goal, path, carried weight and volume, every monster's position and hp,
//    after every turn, and the next random numbers at the end, must match. A
//    second original run checks the scene replays at all.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "clzones.h"
#include "coordinates.h"
#include "creature.h"
#include "creature_tracker.h"
#include "faction.h"
#include "game.h"
#include "item.h"
#include "lightmap.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "npc.h"
#include "npc_ai_perf.h"
#include "npctalk.h"
#include "options_helpers.h"
#include "pathfinding.h"
#include "perf_bench_compat.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "skill.h"
#include "sounds.h"
#include "type_id.h"
#include "units.h"
#include "weather.h"

static const efftype_id effect_blind( "blind" );
static const efftype_id effect_lying_down( "lying_down" );
static const efftype_id effect_sleep( "sleep" );

static const faction_id faction_your_followers( "your_followers" );

static const furn_str_id furn_f_bed( "f_bed" );

static const itype_id itype_ax( "ax" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_blanket( "blanket" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_flashlight_on( "flashlight_on" );
static const itype_id itype_hammer_sledge( "hammer_sledge" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_pillow( "pillow" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_socks( "socks" );

static const skill_id skill_fabrication( "fabrication" );
static const skill_id skill_melee( "melee" );

static const ter_str_id ter_t_brick_wall( "t_brick_wall" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_tree( "t_tree" );

static const zone_type_id zone_type_CHOP_TREES( "CHOP_TREES" );

namespace
{

struct memo_mode {
    explicit memo_mode( bool on ) : old( npc_ai_perf::memo_avoid ) {
        npc_ai_perf::memo_avoid = on;
    }
    ~memo_mode() {
        npc_ai_perf::memo_avoid = old;
    }
    memo_mode( const memo_mode & ) = delete;
    memo_mode &operator=( const memo_mode & ) = delete;
    bool old;
};

// every fast path on or off
struct fast_mode {
    explicit fast_mode( bool on ) : memo( on ), old_hoist( npc_ai_perf::dark_prune_hoist ) {
        npc_ai_perf::dark_prune_hoist = on;
    }
    ~fast_mode() {
        npc_ai_perf::dark_prune_hoist = old_hoist;
    }
    fast_mode( const fast_mode & ) = delete;
    fast_mode &operator=( const fast_mode & ) = delete;
    memo_mode memo;
    bool old_hoist;
};

npc &follower( const tripoint_bub_ms &spot )
{
    npc &guy = spawn_npc( spot.xy(), "test_talker" );
    clear_character( guy, true );
    guy.setpos( get_map(), spot );
    guy.set_fac( faction_your_followers );
    guy.set_attitude( NPCATT_FOLLOW );
    guy.set_mission( NPC_MISSION_NULL );
    guy.set_hunger( 0 );
    guy.set_thirst( 0 );
    guy.set_stored_kcal( guy.get_healthy_kcal() );
    guy.worn.wear_item( guy, item( itype_backpack ), false, false );
    return guy;
}

// the overmap tile a fresh test process starts on
const tripoint_abs_omt scene_omt( 2, 2, 0 );

void base_scene()
{
    bench_compat::ensure_gamemode();
    // Every scene plays on the tile a fresh test process starts on, whichever
    // test ran before. dormant_monsters_materialize_correctly leaves the avatar
    // at (93,90), where the catchup scene's two reference runs disagreed. Only
    // move when elsewhere: the move itself does not replay identically, and the
    // warm-up run in compare_games absorbs it.
    if( get_avatar().pos_abs_omt() != scene_omt ) {
        clear_creatures();
        clear_npcs();
        get_avatar().setpos( get_map(), tripoint_bub_ms( HALF_MAPSIZE_X, HALF_MAPSIZE_Y, 0 ), false );
        g->place_player_overmap( scene_omt );
    }
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    clear_creatures();
    clear_npcs();
    zone_manager::get_manager().clear();
    set_time( calendar::turn_zero + 3_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    g->set_safe_mode( SAFE_MODE_OFF );
}

// bench npc_fight_turn, with a few walls so some routes go round or fail
void fight_scene()
{
    base_scene();
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( int i = -6; i <= 6; ++i ) {
        here.ter_set( c + point( 10, i ), ter_t_brick_wall );
        here.ter_set( c + point( -i, -11 ), ter_t_brick_wall );
    }
    const point offs[] = { { 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 }, { 2, 2 }, { -2, -2 } };
    for( const point &o : offs ) {
        npc &guy = follower( c + o );
        guy.set_skill_level( skill_melee, 4 );
        guy.set_wielded_item( item( itype_crowbar ) );
        guy.i_add( item( itype_knife_hunting ) );
        guy.i_add( item( itype_hammer_sledge ) );
    }
    int placed = 0;
    for( int i = 0; placed < 30 && i < 4000; ++i ) {
        const int dx = ( i * 37 ) % 61 - 30;
        const int dy = ( i * 53 ) % 61 - 30;
        if( std::max( std::abs( dx ), std::abs( dy ) ) < 8 ) {
            continue;
        }
        const tripoint_bub_ms p = c + point( dx, dy );
        if( !here.passable( p ) || get_creature_tracker().creature_at<Creature>( p, true ) ) {
            continue;
        }
        spawn_test_monster( placed % 3 ? "mon_zombie" : "mon_zombie_fat", p );
        ++placed;
    }
    here.build_map_cache( 0, true );
}

// one row east of the crew: a chopper never has two trees left at the same
// distance. The job breaks distance ties in unordered_set order, which this
// harness doesn't keep the same from one scene to the next.
const tripoint_bub_ms tree_at( int i )
{
    return get_avatar().pos_bub() + point( 8 + 3 * i, 1 );
}

constexpr int trees = 16;

// bench npc_catchup_load, smaller: 4 followers, 16 trees in a row, 6 hours away
void catchup_scene()
{
    base_scene();
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    zone_manager &mgr = zone_manager::get_manager();
    for( int i = 0; i < trees; ++i ) {
        const tripoint_bub_ms p = tree_at( i );
        here.ter_set( p, ter_t_tree );
        mgr.add( "chop", zone_type_CHOP_TREES, faction_your_followers, false, true,
                 here.get_abs( p ), here.get_abs( p ), nullptr, true );
    }
    mgr.cache_data();
    for( int i = 0; i < 4; ++i ) {
        npc &guy = follower( c + point( 2 + i, 1 ) );
        guy.set_skill_level( skill_fabrication, 4 );
        guy.i_add( item( itype_ax ) );
        guy.i_add( item( itype_can_beans ) );
        guy.i_add( item( itype_bottle_plastic ) );
        talk_function::do_chop_trees( guy );
    }
    here.build_map_cache( 0, true );
}

// bench npc_sleep_turn
void sleep_scene()
{
    base_scene();
    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub();
    for( int i = 0; i < 3; ++i ) {
        here.furn_set( c + point( -6 + 3 * i, 6 ), furn_f_bed );
    }
    for( int i = 0; i < 400; ++i ) {
        here.add_item( c + point( 8 + i % 5, -8 + ( i / 5 ) % 5 ), item( i % 2 ? itype_rock : itype_socks ) );
    }
    here.add_item( c + point( 4, 6 ), item( itype_pillow ) );
    here.add_item( c + point( 5, 6 ), item( itype_blanket ) );
    for( int i = 0; i < 6; ++i ) {
        npc &guy = follower( c + point( -3 + i, 2 ) );
        guy.rules.set_flag( ally_rule::allow_sleep );
        guy.set_sleepiness( 350 + 20 * i );
    }
    here.build_map_cache( 0, true );
    u.add_effect( effect_lying_down, 1_hours );
    u.add_effect( effect_sleep, 1_hours );
}

struct game_trace {
    std::vector<uint64_t> per_turn;
    std::vector<int> next_rolls;
    int npcs = 0;
    int moved = 0;
};

uint64_t mix( uint64_t h, int64_t v )
{
    return ( h ^ static_cast<uint64_t>( v ) ) * 1099511628211ULL;
}

uint64_t mix_point( uint64_t h, const tripoint_abs_ms &p )
{
    return mix( mix( mix( h, p.x() ), p.y() ), p.z() );
}

uint64_t mix_str( uint64_t h, const std::string &s )
{
    for( const char ch : s ) {
        h = mix( h, ch );
    }
    return mix( h, -7 );
}

enum class scene { fight, catchup, sleep };

void keep_avatar( bool asleep )
{
    avatar &u = get_avatar();
    u.set_moves( 0 );
    u.set_all_parts_hp_to_max();
    u.set_stamina( u.get_stamina_max() );
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    if( asleep && !u.has_effect( effect_sleep ) ) {
        u.add_effect( effect_lying_down, 1_hours );
        u.add_effect( effect_sleep, 1_hours );
    }
}

game_trace play( scene which, const int turns, const bool fast, const unsigned seed )
{
    const fast_mode mode( fast );
    // as determinism_test.cpp: state the harness carries between scenes
    rng_set_engine_seed( seed );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    switch( which ) {
        case scene::fight:
            fight_scene();
            break;
        case scene::catchup:
            catchup_scene();
            break;
        case scene::sleep:
            sleep_scene();
            break;
    }
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    rng_set_engine_seed( seed );
    const bool asleep = which == scene::sleep;
    game_trace tr;
    const auto step = [&]() {
        keep_avatar( asleep );
        for( npc &guy : g->all_npcs() ) {
            if( which == scene::fight ) {
                guy.set_all_parts_hp_to_max();
                guy.set_stamina( guy.get_stamina_max() );
            }
        }
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        uint64_t h = 14695981039346656037ULL;
        for( npc &guy : g->all_npcs() ) {
            h = mix( mix_point( h, guy.pos_abs() ), guy.get_hp() );
            h = mix( mix( h, guy.get_moves() ), guy.get_stamina() );
            h = mix_str( h, guy.activity.id().str() );
            h = mix_str( h, guy.get_intention().goal );
            h = mix( h, static_cast<int64_t>( guy.path.size() ) );
            if( !guy.path.empty() ) {
                h = mix_point( h, get_map().get_abs( guy.path.back() ) );
            }
            h = mix( h, units::to_gram( guy.weight_carried() ) );
            h = mix( h, units::to_milliliter( guy.volume_carried() ) );
            h = mix( mix( h, guy.get_sleepiness() ), guy.has_effect( effect_sleep ) ? 1 : 0 );
            h = mix( h, static_cast<int64_t>( guy.get_attitude() ) );
        }
        for( monster &m : g->all_monsters() ) {
            h = mix( mix_point( h, m.pos_abs() ), m.get_hp() );
        }
        h = mix( mix( h, get_avatar().get_hp() ), static_cast<int64_t>( g->num_creatures() ) );
        tr.per_turn.push_back( h );
    };
    if( which == scene::catchup ) {
        for( int t = 0; t < 3; ++t ) {
            step();
        }
        // leave and come back: on_load hands them the missed moves
        bench_compat::unload_npcs();
        calendar::turn += 6_hours;
        g->load_npcs();
        for( npc &guy : g->all_npcs() ) {
            guy.set_hunger( 0 );
            guy.set_thirst( 0 );
            guy.set_sleepiness( 0 );
        }
    }
    for( int t = 0; t < turns; ++t ) {
        step();
    }
    for( int i = 0; i < 8; ++i ) {
        tr.next_rolls.push_back( rng( 0, 1 << 30 ) );
    }
    for( const npc &guy : g->all_npcs() ) {
        tr.npcs += guy.is_dead() ? 0 : 1;
    }
    if( which == scene::catchup ) {
        for( int i = 0; i < trees; ++i ) {
            tr.moved += get_map().ter( tree_at( i ) ) == ter_t_tree ? 0 : 1;
        }
    } else {
        tr.moved = static_cast<int>( g->num_creatures() );
    }
    if( asleep ) {
        get_avatar().remove_effect( effect_sleep );
        get_avatar().remove_effect( effect_lying_down );
    }
    zone_manager::get_manager().clear();
    return tr;
}

void compare_games( scene which, const int turns, const unsigned seed )
{
    // warm-up: the first scene of a process carries lazily built state
    play( which, turns, false, seed );
    const game_trace ref = play( which, turns, false, seed );
    const game_trace ref2 = play( which, turns, false, seed );
    const game_trace fast = play( which, turns, true, seed );
    CAPTURE( ref.npcs );
    CAPTURE( ref.moved );
    // the scene must replay identically, or the comparison means nothing
    size_t first_diff = 0;
    while( first_diff < ref.per_turn.size() && first_diff < ref2.per_turn.size() &&
           ref.per_turn[first_diff] == ref2.per_turn[first_diff] ) {
        ++first_diff;
    }
    CAPTURE( first_diff );
    REQUIRE( ref.per_turn == ref2.per_turn );
    REQUIRE( ref.next_rolls == ref2.next_rolls );
    REQUIRE( ref.per_turn.size() == fast.per_turn.size() );
    for( size_t t = 0; t < ref.per_turn.size(); ++t ) {
        CAPTURE( t );
        CHECK( ref.per_turn[t] == fast.per_turn[t] );
    }
    CHECK( ref.next_rolls == fast.next_rolls );
    CHECK( ref.moved == fast.moved );
    CHECK( ref.npcs > 0 );
    if( which == scene::catchup ) {
        // the pile was spent on the job
        CHECK( ref.moved > 0 );
    }
}

} // namespace

TEST_CASE( "npc_route_memo_routes_match", "[npc][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    rng_set_engine_seed( 77 );
    fight_scene();
    // let the fight start: monsters next to NPCs, NPCs off their spots
    for( int t = 0; t < 40; ++t ) {
        keep_avatar( false );
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
    }
    map &here = get_map();
    std::vector<tripoint_bub_ms> targets;
    for( monster &m : g->all_monsters() ) {
        targets.push_back( m.pos_bub() );
    }
    for( npc &guy : g->all_npcs() ) {
        targets.push_back( guy.pos_bub() );
    }
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( int i = 0; i < 24; ++i ) {
        targets.push_back( c + point( ( i * 7 ) % 41 - 20, ( i * 11 ) % 37 - 18 ) );
    }
    int compared = 0;
    int nonempty = 0;
    for( npc &guy : g->all_npcs() ) {
        for( const tripoint_bub_ms &t : targets ) {
            for( const bool no_bashing : { false, true } ) {
                std::vector<tripoint_bub_ms> ref;
                std::vector<tripoint_bub_ms> fast;
                {
                    const memo_mode off( false );
                    ref = here.route( guy.pos_bub(), pathfinding_target::point( t ),
                                      guy.get_pathfinding_settings( no_bashing ),
                                      memoized_avoid( guy.get_path_avoid() ) );
                }
                {
                    const memo_mode on( true );
                    fast = here.route( guy.pos_bub(), pathfinding_target::point( t ),
                                       guy.get_pathfinding_settings( no_bashing ),
                                       memoized_avoid( guy.get_path_avoid() ) );
                }
                CAPTURE( guy.pos_bub() );
                CAPTURE( t );
                CHECK( ref == fast );
                ++compared;
                nonempty += ref.empty() ? 0 : 1;
            }
            std::vector<tripoint_bub_ms> ref;
            std::vector<tripoint_bub_ms> fast;
            {
                const memo_mode off( false );
                ref = here.route( guy, pathfinding_target::adjacent( t ) );
            }
            {
                const memo_mode on( true );
                fast = here.route( guy, pathfinding_target::adjacent( t ) );
            }
            CHECK( ref == fast );
        }
    }
    CAPTURE( compared );
    CHECK( nonempty > 100 );
    // some targets must be out of reach, so whole searches are compared too
    CHECK( nonempty < compared );
    clear_creatures();
    clear_npcs();
}

TEST_CASE( "npc_dark_prune_hoist_matches", "[npc][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    base_scene();
    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub();
    // a dark room to the east, so lit and dark tiles sit side by side
    for( int x = 8; x <= 20; ++x ) {
        for( int y = -6; y <= 6; ++y ) {
            const bool wall = x == 8 || x == 20 || y == -6 || y == 6;
            here.ter_set( c + point( x, y ), wall ? ter_t_brick_wall : ter_t_floor );
        }
    }
    npc &plain = follower( c + point( 2, 0 ) );
    npc &lit = follower( c + point( 12, 0 ) );
    lit.i_add( item( itype_flashlight_on ) );
    npc &blind = follower( c + point( -2, 0 ) );
    blind.add_effect( effect_blind, 1_hours );
    int compared = 0;
    int dark = 0;
    for( const time_point &when : {
             calendar::turn_zero + 3_days + 12_hours, calendar::turn_zero + 3_days + 23_hours
         } ) {
        set_time( when );
        here.build_map_cache( 0, true );
        for( const Character *who : std::vector<const Character *> { &u, &plain, &lit, &blind } ) {
            const std::function<float( const tripoint_bub_ms & )> fast =
                who->fine_detail_vision_mod_for_tiles();
            for( const tripoint_bub_ms &p : here.points_in_radius( c, 40 ) ) {
                const float ref = who->fine_detail_vision_mod( p );
                CAPTURE( p );
                CHECK( fast( p ) == ref );
                dark += ref > LIGHT_AMBIENT_DIM ? 1 : 0;
                ++compared;
            }
            CHECK( fast( tripoint_bub_ms::invalid ) == who->fine_detail_vision_mod() );
            // another z-level: NPCs read it as lit
            CHECK( fast( c + tripoint::above ) == who->fine_detail_vision_mod( c + tripoint::above ) );
        }
    }
    CAPTURE( compared );
    // some answers on each side of the activity threshold
    CHECK( dark > 0 );
    CHECK( dark < compared );
    clear_npcs();
}

TEST_CASE( "npc_ai_fast_same_game", "[npc][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    SECTION( "armed followers fighting zombies" ) {
        compare_games( scene::fight, 60, 4242 );
    }
    SECTION( "tree-chopping followers loaded back after 6 hours" ) {
        compare_games( scene::catchup, 8, 4243 );
    }
    SECTION( "tired followers settling while the avatar sleeps" ) {
        compare_games( scene::sleep, 120, 4244 );
    }
    clear_creatures();
    clear_npcs();
}
