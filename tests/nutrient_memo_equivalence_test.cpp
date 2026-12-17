// The food nutrient memo (npc_craft_cache::nutrient_memo_scope, kill switch
// CATA_NO_NUTRIENT_MEMO=1) against the original code: the same nutrients and the same
// will_eat answers for every comestible, fresh, cooked, rotten and crafted from components,
// for characters with different diets in one scope; and whole runs of hungry NPCs crafting
// next to a stockpile with food end in the same state with the same next random number.

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "flag.h"
#include "game.h"
#include "item.h"
#include "item_factory.h"
#include "itype.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "npc.h"
#include "npc_craft_cache.h"
#include "npc_craft_fixture.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "stomach.h"
#include "string_formatter.h"
#include "type_id.h"
#include "weather.h"

static const itype_id itype_apple( "apple" );
static const itype_id itype_bread( "bread" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_meat( "meat" );
static const itype_id itype_meat_cooked( "meat_cooked" );

static const recipe_id recipe_cudgel_test_perf_npc_quality( "cudgel_test_perf_npc_quality" );

static const trait_id trait_CARNIVORE( "CARNIVORE" );
static const trait_id trait_SAPROPHAGE( "SAPROPHAGE" );
static const trait_id trait_VEGAN( "VEGAN" );

namespace
{

struct memo_switch_guard {
    bool saved = npc_craft_cache::nutrient_memo_enabled;
    bool saved_npc = npc_craft_cache::enabled;
    ~memo_switch_guard() {
        npc_craft_cache::nutrient_memo_enabled = saved;
        npc_craft_cache::enabled = saved_npc;
    }
};

std::string describe( const nutrients &n )
{
    std::string out = string_format( "kcal %d cal %lld", n.kcal(), static_cast<long long>( n.calories ) );
    for( const auto &[vit, amount] : n.vitamins() ) {
        out += string_format( " %s=%d", vit.str(), amount );
    }
    return out;
}

std::string describe( const ret_val<edible_rating> &r )
{
    return string_format( "%d %d %s", r.success() ? 1 : 0, static_cast<int>( r.value() ), r.str() );
}

// what the memo could change: the nutrients for this character and for the default
// character, the stomach volume ratio, and will_eat
std::string ask( const Character &who, const item &food )
{
    return describe( who.compute_effective_nutrients( food ) ) + " | " +
           describe( default_character_compute_effective_nutrients( food ) ) + " | " +
           string_format( "%.6f", who.compute_effective_food_volume_ratio( food ) ) + " | " +
           describe( who.will_eat( food ) ) + "\n";
}

// one item of each kind the key must tell apart
std::vector<item> variants( const itype *t )
{
    std::vector<item> out;
    out.emplace_back( t, calendar::turn );
    item cooked( t, calendar::turn );
    cooked.set_flag( flag_COOKED );
    out.push_back( cooked );
    item frozen( t, calendar::turn );
    frozen.set_flag( flag_FROZEN );
    out.push_back( frozen );
    item rotten( t, calendar::turn );
    rotten.set_relative_rot( 1.6 );
    out.push_back( rotten );
    item crafted( t, calendar::turn );
    item part( itype_meat, calendar::turn );
    crafted.components.add( part );
    out.push_back( crafted );
    return out;
}

} // namespace

TEST_CASE( "nutrient_memo_matches_original_for_every_comestible", "[npc][consumption][nutrient_memo]" )
{
    memo_switch_guard guard;
    npc_craft_fixture::stable_conditions conditions;
    clear_map_without_vision();
    clear_avatar();
    set_time( calendar::turn_zero + 12_hours );
    npc &plain = spawn_npc( get_avatar().pos_bub().xy() + point( 3, 3 ), "test_talker" );
    clear_character( plain, true );
    npc &carnivore = spawn_npc( get_avatar().pos_bub().xy() + point( -3, 3 ), "test_talker" );
    clear_character( carnivore, true );
    carnivore.set_mutation( trait_CARNIVORE );
    carnivore.set_mutation( trait_SAPROPHAGE );
    npc &vegan = spawn_npc( get_avatar().pos_bub().xy() + point( 3, -3 ), "test_talker" );
    clear_character( vegan, true );
    vegan.set_mutation( trait_VEGAN );
    const std::vector<const Character *> who = { &plain, &carnivore, &vegan, &get_avatar() };

    std::vector<item> foods;
    for( const itype *t : item_controller->all() ) {
        if( t->comestible ) {
            for( item &it : variants( t ) ) {
                foods.push_back( it );
            }
        }
    }
    REQUIRE( foods.size() > 1500 );

    npc_craft_cache::enabled = true;
    npc_craft_cache::nutrient_memo_enabled = false;
    std::string reference;
    for( const Character *c : who ) {
        for( const item &f : foods ) {
            reference += ask( *c, f );
        }
    }
    {
        // the original code even inside a scope, when switched off
        npc_craft_cache::nutrient_memo_scope scope;
        CHECK( npc_craft_cache::active_nutrient_memo == nullptr );
    }

    npc_craft_cache::nutrient_memo_enabled = true;
    std::string memoised;
    std::string memoised_again;
    {
        // one scope for every character and item: entries for one must not answer another
        npc_craft_cache::nutrient_memo_scope scope;
        REQUIRE( npc_craft_cache::active_nutrient_memo != nullptr );
        for( const Character *c : who ) {
            for( const item &f : foods ) {
                memoised += ask( *c, f );
            }
        }
        // now everything is answered from the memo
        for( const Character *c : who ) {
            for( const item &f : foods ) {
                memoised_again += ask( *c, f );
            }
        }
    }
    CHECK( npc_craft_cache::active_nutrient_memo == nullptr );
    // compare line by line, so a failure names the item
    const auto lines = []( const std::string & s ) {
        std::vector<std::string> out;
        size_t start = 0;
        for( size_t i = s.find( '\n' ); i != std::string::npos; i = s.find( '\n', start ) ) {
            out.push_back( s.substr( start, i - start ) );
            start = i + 1;
        }
        return out;
    };
    const std::vector<std::string> ref_lines = lines( reference );
    const std::vector<std::string> memo_lines = lines( memoised );
    const std::vector<std::string> again_lines = lines( memoised_again );
    REQUIRE( ref_lines.size() == memo_lines.size() );
    REQUIRE( ref_lines.size() == again_lines.size() );
    int differ = 0;
    for( size_t i = 0; i < ref_lines.size() && differ < 5; ++i ) {
        if( ref_lines[i] != memo_lines[i] || ref_lines[i] != again_lines[i] ) {
            const item &f = foods[i % foods.size()];
            CAPTURE( i, f.typeId().str(), ref_lines[i], memo_lines[i], again_lines[i] );
            CHECK( ref_lines[i] == memo_lines[i] );
            CHECK( ref_lines[i] == again_lines[i] );
            ++differ;
        }
    }
    CHECK( differ == 0 );
    // the variants must matter somewhere, or the key is not being tested
    int distinct_cooked = 0;
    for( size_t i = 0; i + 1 < foods.size() / 5; ++i ) {
        distinct_cooked += ref_lines[5 * i] != ref_lines[5 * i + 1] ? 1 : 0;
    }
    CHECK( distinct_cooked > 10 );
}

namespace
{

struct run_trace {
    std::string state;
    int next_roll = 0;
};

run_trace run_scene( const npc_craft_fixture::options &opt, int food, int turns, bool memo )
{
    npc_craft_cache::enabled = true;
    npc_craft_cache::nutrient_memo_enabled = memo;
    // the harness of determinism_test.cpp: seed, reset what outlives a scene, seed again
    rng_set_engine_seed( 4711 );
    npc_craft_fixture::scene s = npc_craft_fixture::build( opt );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    rng_set_engine_seed( 4711 );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( int i = 0; i < food; ++i ) {
        const int k = i % 5;
        item it( k == 0 ? itype_apple : k == 1 ? itype_bread : k == 2 ? itype_can_beans :
                 k == 3 ? itype_meat_cooked : itype_meat, calendar::turn );
        if( i % 7 == 0 ) {
            it.set_flag( flag_COOKED );
        }
        if( i % 11 == 0 ) {
            it.set_relative_rot( 1.5 );
        }
        here.add_item( c + point( 2 - i % 5, 2 + i % 5 ), it );
    }
    std::string state;
    for( int t = 0; t < turns; ++t ) {
        npc_craft_fixture::run_turn( s, opt.avatar_crafts );
        if( t % 25 == 24 ) {
            state += string_format( "--- turn %d\n", t ) + npc_craft_fixture::snapshot( s );
        }
    }
    run_trace r;
    r.state = state + "--- end\n" + npc_craft_fixture::snapshot( s );
    r.next_roll = rng( 0, INT_MAX - 1 );
    return r;
}

} // namespace

TEST_CASE( "nutrient_memo_npc_craft_runs_match_original", "[npc][crafting][nutrient_memo]" )
{
    memo_switch_guard guard;
    npc_craft_fixture::stable_conditions conditions;
    override_option food_on( "NO_NPC_FOOD", "false" );
    npc_craft_fixture::options opt;
    opt.recipe = recipe_cudgel_test_perf_npc_quality;
    opt.items = 600;
    int food = 0;
    SECTION( "hungry NPCs crafting, 400 mixed food items in the pile" ) {
        opt.npcs = 3;
        opt.hungry = true;
        food = 400;
    }
    SECTION( "avatar crafts, hungry NPC helpers, food in the pile" ) {
        opt.npcs = 2;
        opt.hungry = true;
        opt.avatar_crafts = true;
        food = 60;
    }
    const int turns = 150;
    // warm-up: state a test process carries between scenes that no harness resets (timed
    // events at absolute turns, lazily built caches); afterwards both runs start alike.
    // Without it the two runs can differ even with the memo off in both (seen in a sharded
    // suite: CATA_NUTRIENT_MEMO_DET=1 below failed the same way)
    run_scene( opt, food, turns, false );
    const run_trace reference = run_scene( opt, food, turns, false );
    // CATA_NUTRIENT_MEMO_DET=1: both runs without the memo (tells setup leaks from the memo)
    const bool det = std::getenv( "CATA_NUTRIENT_MEMO_DET" ) != nullptr;
    const run_trace fast = run_scene( opt, food, turns, !det );
    CHECK( fast.state == reference.state );
    CHECK( fast.next_roll == reference.next_roll );
}
