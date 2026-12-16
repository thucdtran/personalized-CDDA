// The NPC-next-to-a-stockpile fast paths (src/npc_craft_cache.h) against the original code:
// same scan results, in the same order; and whole runs of NPCs crafting, eating and drinking next
// to a stockpile end in the same state with the same messages and the same next random number.

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "item.h"
#include "item_location.h"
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
#include "string_formatter.h"
#include "type_id.h"
#include "units.h"
#include "vehicle.h"
#include "vpart_position.h"

static const itype_id itype_apple( "apple" );
static const itype_id itype_bread( "bread" );
static const itype_id itype_coat_winter( "coat_winter" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_stick( "stick" );
static const itype_id itype_tshirt( "tshirt" );

static const recipe_id recipe_cudgel_test_perf_npc_quality( "cudgel_test_perf_npc_quality" );

static const ter_str_id ter_t_wall( "t_wall" );
static const ter_str_id ter_t_water_sh( "t_water_sh" );

static const vproto_id vehicle_prototype_shopping_cart( "shopping_cart" );

namespace
{

struct switch_guard {
    bool saved = npc_craft_cache::enabled;
    ~switch_guard() {
        npc_craft_cache::enabled = saved;
    }
};

std::string describe( const std::vector<npc::scored_item> &v )
{
    std::string out;
    for( const npc::scored_item &s : v ) {
        out += string_format( "%s@%s#%p:%.4f\n", s.loc->typeId().str(), s.loc.pos_bub( get_map() ).to_string(),
                              static_cast<const void *>( s.loc.get_item() ), s.score );
    }
    return out;
}

std::string describe( const std::vector<npc::scored_water_source> &v )
{
    std::string out;
    for( const npc::scored_water_source &s : v ) {
        out += string_format( "%s:%d\n", s.pos.to_string(), s.dist );
    }
    return out;
}

std::string all_scans( npc &guy )
{
    std::string out;
    out += "food any\n" + describe( guy.find_nearby_food( npc::consume_filter::any ) );
    out += "food only\n" + describe( guy.find_nearby_food( npc::consume_filter::food_only ) );
    out += "drink only\n" + describe( guy.find_nearby_food( npc::consume_filter::drink_only ) );
    out += "clothing\n" + describe( guy.find_nearby_warm_clothing() );
    out += "water\n" + describe( guy.find_nearby_water_sources() );
    return out;
}

} // namespace

TEST_CASE( "npc_nearby_scans_match_original", "[npc][npc_craft_cache]" )
{
    switch_guard guard;
    override_option food_on( "NO_NPC_FOOD", "false" );
    clear_map_without_vision();
    clear_avatar();
    set_time( calendar::turn_zero + 12_hours );
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub() + point( 0, 10 );
    npc &guy = spawn_npc( c.xy(), "test_talker" );
    clear_character( guy, true );
    guy.setpos( here, c );
    REQUIRE( guy.pos_bub() == c );
    guy.set_hunger( 300 );
    guy.set_thirst( 300 );
    guy.set_stored_kcal( guy.get_healthy_kcal() / 2 );

    // a stockpile of mostly non-food, food and clothing scattered through it, some of it behind
    // a wall, a pool, and a shopping cart with food and a coat in it
    const std::vector<itype_id> filler = { itype_rock, itype_scrap, itype_stick };
    int i = 0;
    for( const tripoint_bub_ms &p : here.points_in_radius( c, 6 ) ) {
        if( p == c ) {
            continue;
        }
        const int n = ( i * 7 ) % 13;
        for( int k = 0; k < n; ++k ) {
            here.add_item( p, item( filler[( i + k ) % filler.size()], calendar::turn ) );
        }
        if( i % 9 == 0 ) {
            here.add_item( p, item( i % 2 ? itype_apple : itype_bread, calendar::turn ) );
        }
        if( i % 11 == 0 ) {
            here.add_item( p, item( i % 2 ? itype_tshirt : itype_jeans, calendar::turn ) );
        }
        ++i;
    }
    for( int dy = -6; dy <= 6; ++dy ) {
        here.ter_set( c + point( 3, dy ), dy == 0 ? ter_t_water_sh : ter_t_wall );
    }
    here.ter_set( c + point( -4, -2 ), ter_t_water_sh );
    here.ter_set( c + point( 2, 5 ), ter_t_water_sh );
    // behind the wall
    here.ter_set( c + point( 5, 1 ), ter_t_water_sh );
    here.add_item( c + point( 5, 2 ), item( itype_bread, calendar::turn ) );
    vehicle *cart = here.add_vehicle( vehicle_prototype_shopping_cart, c + point( -2, 3 ), 0_degrees,
                                      0, veh_spawn_status::UNDAMAGED );
    REQUIRE( cart != nullptr );
    const std::optional<vpart_reference> cargo = here.veh_at( c + point( -2, 3 ) ).cargo();
    REQUIRE( cargo );
    cart->add_item( here, cargo->part(), item( itype_apple, calendar::turn ) );
    cart->add_item( here, cargo->part(), item( itype_coat_winter, calendar::turn ) );
    cart->add_item( here, cargo->part(), item( itype_rock, calendar::turn ) );
    here.invalidate_map_cache( c.z() );
    here.build_map_cache( c.z() );

    if( std::getenv( "CATA_NPC_SCAN_DEBUG" ) ) {
        printf( "npc at %s c %s\n", guy.pos_bub().to_string().c_str(), c.to_string().c_str() );
        for( int dy = -6; dy <= 6; ++dy ) {
            for( int dx = -6; dx <= 6; ++dx ) {
                const tripoint_bub_ms p = guy.pos_bub() + point( dx, dy );
                printf( "%c", guy.sees( here, p ) ? ( here.has_items( p ) ? 'I' : '.' ) : '#' );
            }
            printf( "\n" );
        }
    }
    npc_craft_cache::enabled = false;
    rng_set_engine_seed( 9001 );
    const std::string reference = all_scans( guy );
    const int reference_roll = rng( 0, INT_MAX - 1 );
    npc_craft_cache::enabled = true;
    rng_set_engine_seed( 9001 );
    const std::string fast = all_scans( guy );
    const int fast_roll = rng( 0, INT_MAX - 1 );

    // the scene must exercise every branch: food on the ground and in the cart, clothing,
    // water, and tiles out of sight
    CAPTURE( reference );
    REQUIRE( reference.find( "apple@" + ( c + point( -2, 3 ) ).to_string() ) != std::string::npos );
    REQUIRE( reference.find( "bread@" ) != std::string::npos );
    REQUIRE( reference.find( "coat_winter@" ) != std::string::npos );
    REQUIRE( reference.find( "tshirt@" ) != std::string::npos );
    REQUIRE( reference.find( ( c + point( -4, -2 ) ).to_string() + ":" ) != std::string::npos );
    REQUIRE( reference.find( ( c + point( 3, 0 ) ).to_string() + ":" ) != std::string::npos );
    REQUIRE( reference.find( ( c + point( 2, 5 ) ).to_string() + ":" ) != std::string::npos );
    // the pool and the bread behind the wall are out of sight
    REQUIRE( reference.find( ( c + point( 5, 1 ) ).to_string() + ":" ) == std::string::npos );
    REQUIRE( reference.find( "bread@" + ( c + point( 5, 2 ) ).to_string() ) == std::string::npos );
    CHECK( fast == reference );
    CHECK( fast_roll == reference_roll );
}

namespace
{

struct run_trace {
    std::string state;
    int next_roll = 0;
};

run_trace run_scene( const npc_craft_fixture::options &opt, int food, int turns, bool fast )
{
    npc_craft_cache::enabled = fast;
    rng_set_engine_seed( 4711 );
    npc_craft_fixture::scene s = npc_craft_fixture::build( opt );
    map &here = get_map();
    // food in the pile, near its far end
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( int i = 0; i < food; ++i ) {
        here.add_item( c + point( 2 - i % 5, 5 + i % 2 ), item( i % 2 ? itype_apple : itype_bread,
                       calendar::turn ) );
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

TEST_CASE( "npc_craft_near_stockpile_matches_original", "[npc][crafting][npc_craft_cache]" )
{
    switch_guard guard;
    override_option food_on( "NO_NPC_FOOD", "false" );
    npc_craft_fixture::options opt;
    opt.recipe = recipe_cudgel_test_perf_npc_quality;
    opt.items = 600;
    int food = 0;
    SECTION( "fed NPCs crafting" ) {
        opt.npcs = 3;
    }
    SECTION( "hungry NPCs crafting, food in the pile" ) {
        opt.npcs = 3;
        opt.hungry = true;
        food = 6;
    }
    SECTION( "hungry NPCs crafting, no food" ) {
        opt.npcs = 2;
        opt.hungry = true;
    }
    SECTION( "components in the pile" ) {
        opt.npcs = 2;
        opt.hungry = true;
        opt.components_in_pile = true;
        food = 2;
    }
    SECTION( "avatar crafts, hungry NPC helpers" ) {
        opt.npcs = 3;
        opt.hungry = true;
        opt.avatar_crafts = true;
        food = 4;
    }
    const int turns = 150;
    const run_trace reference = run_scene( opt, food, turns, false );
    const run_trace fast = run_scene( opt, food, turns, true );
    if( std::getenv( "CATA_NPC_SCAN_DEBUG" ) ) {
        printf( "%s\n", reference.state.c_str() );
    }
    CHECK( fast.state == reference.state );
    CHECK( fast.next_roll == reference.next_roll );
}
