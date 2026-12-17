// Several follower NPCs crafting at once next to a large stockpile. Hidden ("[.]");
// run explicitly, e.g.
//   ./tests/cata_test "[npc_craft]"
//   CATA_PERF_NPC_NS=20000 CATA_PERF_NPC_KS=8 ./tests/cata_test "perf_npc_craft_turns"
//
// NPC crafting goes through the zone multi-activity (ACT_MULTIPLE_CRAFT): each
// time the NPC (re)starts it, multi_craft_activity_actor::multi_activity_can_do
// builds the NPC's crafting inventory around the craft spot and checks the
// craft's requirements; when a tool is missing, fetch_required_activity_actor
// plans a fetch over every loot-zone tile (requirements_map). While crafting,
// craft_activity_actor checks the continuation requirements every turn.
//
// perf_npc_craft_turns   K NPCs (1, 2, 4, 8) each crafting a cudgel (CUT 1 + a
//                        2x4), knives lying in an N-item stockpile around them;
//                        ms per real game turn (game::do_turn), K = 0 is the
//                        same scene with nobody crafting.
// perf_npc_craft_fetch   the same, but every knife lies in a loot zone 12 tiles
//                        away among the N items: ms per turn while the NPCs plan
//                        and fetch.
// perf_craft_with_helpers the avatar crafting with K follower helpers nearby.
// perf_npc_craft_probes  the single calls: multi_activity_can_do, NPC crafting
//                        inventory rebuild, fetch requirements_map.
//
// Item counts: CATA_PERF_NPC_NS (default 1000,5000,20000); NPC counts:
// CATA_PERF_NPC_KS (default 0,1,2,4,8); turns timed: CATA_PERF_NPC_TURNS (60).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <list>
#include <numeric>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "activity_actor_definitions.h"
#include "activity_item_handling.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "clzones.h"
#include "coordinates.h"
#include "faction.h"
#include "game.h"
#include "game_constants.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "messages.h"
#include "npc.h"
#include "options_helpers.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "recipe.h"
#include "requirements.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"

static const faction_id faction_your_followers( "your_followers" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_socks( "socks" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

static const quality_id qual_CUT( "CUT" );

static const recipe_id recipe_cudgel( "cudgel" );

static const skill_id skill_fabrication( "fabrication" );
static const skill_id skill_melee( "melee" );

static const zone_type_id zone_type_LOOT_UNSORTED( "LOOT_UNSORTED" );

namespace
{

const tripoint_bub_ms craft_center( 60, 60, 0 );
// stockpile half-size: tiles within PICKUP_RANGE of the NPCs
constexpr int pile_r = 6;
// fetch scene: loot zone this far east of the work spot
constexpr int fetch_dx = 12;

std::vector<int> ints_from_env( const char *name, std::vector<int> fallback )
{
    const char *v = std::getenv( name );
    if( !v || !*v ) {
        return fallback;
    }
    std::vector<int> out;
    std::stringstream ss( v );
    std::string tok;
    while( std::getline( ss, tok, ',' ) ) {
        out.push_back( std::atoi( tok.c_str() ) );
    }
    return out;
}

int turns_from_env()
{
    const char *v = std::getenv( "CATA_PERF_NPC_TURNS" );
    return v ? std::max( 1, std::atoi( v ) ) : 60;
}

double ms_since( std::chrono::steady_clock::time_point start )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

double median( std::vector<double> v )
{
    if( v.empty() ) {
        return 0;
    }
    std::sort( v.begin(), v.end() );
    return v[v.size() / 2];
}

double mean( const std::vector<double> &v )
{
    return v.empty() ? 0 : std::accumulate( v.begin(), v.end(), 0.0 ) / v.size();
}

void setup_scene()
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    zone_manager::get_manager().clear();
    set_time_to_day();
    g->place_player( craft_center );
    clear_creatures();
    clear_npcs();
    g->set_safe_mode( SAFE_MODE_OFF );
}

// n mundane items (nothing with a CUT quality, nothing usable for a cudgel)
// spread over the square of radius r around c
void stockpile( const tripoint_bub_ms &c, int n, int r )
{
    map &here = get_map();
    const itype_id kinds[] = { itype_welding_rod_steel, itype_rock, itype_socks, itype_can_beans,
                               itype_tshirt, itype_bottle_plastic
                             };
    const int side = 2 * r + 1;
    for( int i = 0; i < n; ++i ) {
        const tripoint_bub_ms p = c + tripoint( i % side - r, ( i / side ) % side - r, 0 );
        here.add_item( p, item( kinds[i % 6] ) );
    }
}

bool hungry_npcs()
{
    const char *v = std::getenv( "CATA_PERF_NPC_HUNGRY" );
    return v && *v && *v != '0';
}

npc &spawn_crafter( const tripoint_bub_ms &pos )
{
    map &here = get_map();
    npc &guy = spawn_npc( pos.xy(), "test_talker" );
    // fed: a meal in the stomach. CATA_PERF_NPC_HUNGRY=1 leaves it empty, and
    // a hungry NPC looks over every item within 6 tiles for food (see notes)
    clear_character( guy, hungry_npcs() );
    guy.setpos( here, pos );
    guy.set_fac( faction_your_followers );
    guy.set_attitude( NPCATT_FOLLOW );
    guy.set_mission( NPC_MISSION_NULL );
    guy.set_hunger( 0 );
    guy.set_thirst( 0 );
    guy.set_stored_kcal( guy.get_healthy_kcal() );
    guy.set_skill_level( skill_fabrication, 4 );
    guy.set_skill_level( skill_melee, 2 );
    guy.learn_recipe( &recipe_cudgel.obj() );
    // room to carry a fetched tool
    guy.worn.wear_item( guy, item( itype_backpack ), false, false );
    return guy;
}

// K spots around the craft_center, two tiles out, none on the avatar
tripoint_bub_ms crafter_spot( const tripoint_bub_ms &c, int i )
{
    const point offs[] = { { 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 }, { 2, 2 }, { -2, -2 }, { 2, -2 }, { -2, 2 } };
    return c + offs[i % 8] + point( 0, 4 * ( i / 8 ) );
}

// CATA_PERF_NPC_DEBUG=1: what each NPC is doing
void debug_npcs( const std::vector<npc *> &crafters, const char *when )
{
    if( !std::getenv( "CATA_PERF_NPC_DEBUG" ) ) {
        return;
    }
    for( npc *guy : crafters ) {
        const item_location craft = guy->get_item_to_craft();
        printf( "  [%s] %s act=%s dest_act=%s backlog=%zu knife=%d cut_self=%d cut_inv=%d progress=%d pos=%d,%d hunger=%d thirst=%d\n", when,
                guy->get_name().c_str(), guy->activity.id().c_str(),
                guy->get_destination_activity().id().c_str(), guy->backlog.size(),
                guy->has_amount( itype_knife_hunting, 1 ) ? 1 : 0, guy->max_quality( qual_CUT ),
                guy->crafting_inventory( guy->pos_bub(), PICKUP_RANGE, false ).max_quality( qual_CUT ),
                craft ? craft->item_counter : -1, guy->pos_bub().x(), guy->pos_bub().y(), guy->get_hunger(),
                guy->get_thirst() );
        for( const tripoint_bub_ms &p : get_map().points_in_radius( guy->pos_bub(), PICKUP_RANGE ) ) {
            for( const item &it : get_map().i_at( p ) ) {
                if( it.get_quality( qual_CUT ) > 0 ) {
                    printf( "    CUT on map at %d,%d: %s\n", p.x(), p.y(), it.tname().c_str() );
                }
            }
        }
        guy->visit_items( []( const item_location & loc ) {
            if( loc->get_quality( qual_CUT ) > 0 ) {
                printf( "    CUT carried: %s\n", loc->tname().c_str() );
            }
            return VisitResponse::NEXT;
        } );
    }
}

int crafts_in_progress( const std::vector<npc *> &crafters )
{
    int n = 0;
    for( npc *guy : crafters ) {
        const item_location craft = guy->get_item_to_craft();
        n += craft && craft->item_counter > 0 ? 1 : 0;
    }
    return n;
}

// avatar waits; returns ms per game::do_turn
std::vector<double> run_turns( int turns )
{
    avatar &u = get_avatar();
    u.assign_activity( wait_activity_actor( time_duration::from_turns( turns + 10 ) ) );
    std::vector<double> ms;
    for( int t = 0; t < turns && u.activity; ++t ) {
        u.set_stamina( u.get_stamina_max() );
        const auto start = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
            ms.push_back( ms_since( start ) );
            break;
        }
        ms.push_back( ms_since( start ) );
    }
    return ms;
}

void print_row( const char *what, int n, int k, const std::vector<double> &ms, double start_ms,
                int progressed )
{
    const std::vector<double> first( ms.begin(), ms.begin() + std::min<size_t>( 15, ms.size() ) );
    printf( "%-28s N=%-6d K=%d  turns %3zu  start %9.2f ms  per turn: median %8.3f  mean %8.3f  first15 %8.3f  max %8.3f ms  crafting %d/%d\n",
            what, n, k, ms.size(), start_ms, median( ms ), mean( ms ), mean( first ),
            ms.empty() ? 0.0 : *std::max_element( ms.begin(), ms.end() ), progressed, k );
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_npc_craft_turns", "[.][perf][npc_craft]" )
{
    // autosave is a separate, real-time-gated hitch
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = turns_from_env();
    printf( "\nK NPCs crafting next to an N-item stockpile (knives in the pile)\n" );
    for( int n : ints_from_env( "CATA_PERF_NPC_NS", { 1000, 5000, 20000 } ) ) {
        for( int k : ints_from_env( "CATA_PERF_NPC_KS", { 0, 1, 2, 4, 8 } ) ) {
            setup_scene();
            map &here = get_map();
            stockpile( craft_center, n, pile_r );
            std::vector<npc *> crafters;
            for( int i = 0; i < k; ++i ) {
                const tripoint_bub_ms spot = crafter_spot( craft_center, i );
                npc &guy = spawn_crafter( spot );
                guy.i_add( item( itype_2x4 ) );
                here.add_item( spot + point::north, item( itype_knife_hunting ) );
                crafters.push_back( &guy );
            }
            here.build_map_cache( 0, true );
            const auto start = std::chrono::steady_clock::now();
            for( npc *guy : crafters ) {
                guy->make_craft( recipe_cudgel, 1 );
            }
            const double start_ms = k ? ms_since( start ) / k : 0.0;
            for( npc *guy : crafters ) {
                CHECK( guy->get_item_to_craft() );
            }
            const std::vector<double> ms = run_turns( turns );
            debug_npcs( crafters, "after" );
            print_row( "craft (tools in pile)", n, k, ms, start_ms, crafts_in_progress( crafters ) );
        }
    }
}

TEST_CASE( "perf_npc_craft_fetch", "[.][perf][npc_craft]" )
{
    // autosave is a separate, real-time-gated hitch
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = turns_from_env();
    printf( "\nK NPCs crafting, knives in a loot zone %d tiles away among N items\n", fetch_dx );
    for( int n : ints_from_env( "CATA_PERF_NPC_NS", { 1000, 5000, 20000 } ) ) {
        for( int k : ints_from_env( "CATA_PERF_NPC_KS", { 0, 1, 2, 4, 8 } ) ) {
            setup_scene();
            map &here = get_map();
            const tripoint_bub_ms loot_c = craft_center + point( fetch_dx, 0 );
            stockpile( loot_c, n, 3 );
            zone_manager::get_manager().add( "stockpile", zone_type_LOOT_UNSORTED, faction_your_followers,
                                             false, true, here.get_abs( loot_c + point( -3, -3 ) ),
                                             here.get_abs( loot_c + point( 3, 3 ) ) );
            std::vector<npc *> crafters;
            for( int i = 0; i < k; ++i ) {
                npc &guy = spawn_crafter( crafter_spot( craft_center, i ) );
                guy.i_add( item( itype_2x4 ) );
                guy.i_add( item( itype_knife_hunting ) );
                crafters.push_back( &guy );
            }
            here.build_map_cache( 0, true );
            const auto start = std::chrono::steady_clock::now();
            for( npc *guy : crafters ) {
                guy->make_craft( recipe_cudgel, 1 );
                REQUIRE( guy->get_item_to_craft() );
            }
            const double start_ms = k ? ms_since( start ) / k : 0.0;
            // the knives go back to the stockpile: continuing needs a fetch
            for( int i = 0; i < k; ++i ) {
                std::list<item> taken = crafters[i]->remove_items_with( []( const item & it ) {
                    return it.typeId() == itype_knife_hunting;
                } );
                // wielding the craft may have dropped the knife at the NPC's feet
                for( const tripoint_bub_ms &p : here.points_in_radius( crafters[i]->pos_bub(), 1 ) ) {
                    std::vector<item *> knives;
                    for( item &it : here.i_at( p ) ) {
                        if( it.typeId() == itype_knife_hunting ) {
                            knives.push_back( &it );
                        }
                    }
                    for( item *it : knives ) {
                        taken.push_back( *it );
                        here.i_rem( p, it );
                    }
                }
                REQUIRE( taken.size() == 1 );
                for( item &it : taken ) {
                    here.add_item( loot_c + point( i % 7 - 3, 0 ), it );
                }
                // in the game the knife would be gone by a later turn; the
                // crafting inventory cache only lasts one turn
                crafters[i]->invalidate_crafting_inventory();
            }
            debug_npcs( crafters, "before" );
            if( std::getenv( "CATA_PERF_NPC_DEBUG" ) ) {
                for( int t = 0; t < turns; t += 3 ) {
                    run_turns( 3 );
                    debug_npcs( crafters, std::to_string( t + 3 ).c_str() );
                }
            }
            const std::vector<double> ms = run_turns( turns );
            debug_npcs( crafters, "after" );
            if( std::getenv( "CATA_PERF_NPC_DEBUG" ) ) {
                for( const std::pair<std::string, std::string> &msg : Messages::recent_messages( 0 ) ) {
                    printf( "    msg: %s\n", msg.second.c_str() );
                }
            }
            print_row( "craft (fetch knife)", n, k, ms, start_ms, crafts_in_progress( crafters ) );
        }
    }
}

TEST_CASE( "perf_craft_with_helpers", "[.][perf][npc_craft]" )
{
    // autosave is a separate, real-time-gated hitch
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = turns_from_env();
    printf( "\nAvatar crafting with K follower helpers next to an N-item stockpile\n" );
    for( int n : ints_from_env( "CATA_PERF_NPC_NS", { 1000, 5000, 20000 } ) ) {
        for( int k : ints_from_env( "CATA_PERF_NPC_KS", { 0, 1, 2, 4, 8 } ) ) {
            setup_scene();
            map &here = get_map();
            stockpile( craft_center, n, pile_r );
            avatar &u = get_avatar();
            u.set_skill_level( skill_fabrication, 4 );
            u.set_skill_level( skill_melee, 2 );
            u.learn_recipe( &recipe_cudgel.obj() );
            u.i_add( item( itype_2x4 ) );
            here.add_item( craft_center + point::north, item( itype_knife_hunting ) );
            for( int i = 0; i < k; ++i ) {
                spawn_crafter( crafter_spot( craft_center, i ) );
            }
            here.build_map_cache( 0, true );
            const auto start = std::chrono::steady_clock::now();
            u.make_craft( recipe_cudgel, 1 );
            const double start_ms = ms_since( start );
            REQUIRE( u.activity );
            CHECK( u.get_num_crafting_helpers( 3 ) == std::min( k, 3 ) );
            std::vector<double> ms;
            for( int t = 0; t < turns && u.activity; ++t ) {
                u.set_stamina( u.get_stamina_max() );
                const auto t0 = std::chrono::steady_clock::now();
                try {
                    g->do_turn();
                } catch( const std::runtime_error & ) {
                    ms.push_back( ms_since( t0 ) );
                    break;
                }
                ms.push_back( ms_since( t0 ) );
            }
            print_row( "avatar craft + helpers", n, k, ms, start_ms, k );
        }
    }
}

TEST_CASE( "perf_npc_craft_probes", "[.][perf][npc_craft]" )
{
    // autosave is a separate, real-time-gated hitch
    override_option no_autosave( "AUTOSAVE", "false" );
    printf( "\nSingle calls behind NPC crafting, N items around the craft spot or in the loot zone\n" );
    for( int n : ints_from_env( "CATA_PERF_NPC_NS", { 1000, 5000, 20000 } ) ) {
        setup_scene();
        map &here = get_map();
        stockpile( craft_center, n, pile_r );
        npc &guy = spawn_crafter( crafter_spot( craft_center, 0 ) );
        guy.i_add( item( itype_2x4 ) );
        here.add_item( guy.pos_bub() + point::north, item( itype_knife_hunting ) );
        here.build_map_cache( 0, true );
        guy.make_craft( recipe_cudgel, 1 );
        REQUIRE( guy.get_item_to_craft() );

        const auto time_it = []( const std::function<void()> &fn ) {
            std::vector<double> ms;
            const auto begin = std::chrono::steady_clock::now();
            while( ms.size() < 5 || ( ms_since( begin ) < 300 && ms.size() < 200 ) ) {
                const auto t0 = std::chrono::steady_clock::now();
                fn();
                ms.push_back( ms_since( t0 ) );
            }
            return median( ms );
        };
        multi_craft_activity_actor actor;
        const double can_do = time_it( [&]() {
            guy.invalidate_crafting_inventory();
            const activity_reason_info r = actor.multi_activity_can_do( guy, guy.pos_bub() );
            CHECK( r.can_do );
        } );
        const double inv = time_it( [&]() {
            guy.invalidate_crafting_inventory();
            ( void )guy.crafting_inventory( guy.pos_bub(), PICKUP_RANGE, false );
        } );
        const double can_do_cached = time_it( [&]() {
            ( void )actor.multi_activity_can_do( guy, guy.pos_bub() );
        } );
        item_location craft = guy.get_item_to_craft();
        const double cont = time_it( [&]() {
            guy.invalidate_crafting_inventory();
            ( void )guy.can_continue_craft( *craft, craft->get_continue_reqs() );
        } );

        // fetch planning: the same items in a loot zone, knife among them,
        // nothing at the work spot
        setup_scene();
        const tripoint_bub_ms loot_c = craft_center + point( fetch_dx, 0 );
        stockpile( loot_c, n, 3 );
        here.add_item( loot_c, item( itype_knife_hunting ) );
        zone_manager::get_manager().add( "stockpile", zone_type_LOOT_UNSORTED, faction_your_followers,
                                         false, true, here.get_abs( loot_c + point( -3, -3 ) ),
                                         here.get_abs( loot_c + point( 3, 3 ) ) );
        npc &fetcher = spawn_crafter( crafter_spot( craft_center, 0 ) );
        fetcher.backlog.emplace_front( multi_craft_activity_actor() );
        here.build_map_cache( 0, true );
        const requirement_data &cudgel_reqs = recipe_cudgel->simple_requirements();
        const requirement_id needed = multi_activity_actor::synthesize_requirements(
                                          requirement_data::alter_item_comp_vector(), cudgel_reqs.get_qualities(),
                                          cudgel_reqs.get_tools() );
        size_t plan_size = 0;
        const double plan = time_it( [&]() {
            fetch_required_activity_actor fetch( needed, do_activity_reason::NEEDS_CRAFT,
                                                 here.get_abs( fetcher.pos_bub() ), here.get_abs( fetcher.pos_bub() ) );
            plan_size = fetch.requirements_map( fetcher ).size();
        } );
        CHECK( plan_size > 0 );
        printf( "N=%-6d can_do (fresh inv) %8.3f  can_do (cached inv) %8.3f  crafting_inventory rebuild %8.3f  can_continue_craft %8.3f  fetch requirements_map %8.3f ms\n",
                n, can_do, can_do_cached, inv, cont, plan );
        fflush( stdout );
    }
}

// Starting a craft and the batch-time figures the crafting menu shows, with N
// items lying around the avatar (crafting group of the benchmark).
TEST_CASE( "perf_craft_start_and_batch", "[.][perf][crafting]" )
{
    // autosave is a separate, real-time-gated hitch
    override_option no_autosave( "AUTOSAVE", "false" );
    printf( "\nStarting a craft / batch time, N items around the avatar\n" );
    for( int n : ints_from_env( "CATA_PERF_NPC_NS", { 1000, 5000, 20000 } ) ) {
        setup_scene();
        map &here = get_map();
        stockpile( craft_center, n, pile_r );
        avatar &u = get_avatar();
        u.set_skill_level( skill_fabrication, 4 );
        u.set_skill_level( skill_melee, 2 );
        u.learn_recipe( &recipe_cudgel.obj() );
        here.add_item( craft_center + point::north, item( itype_knife_hunting ) );
        here.build_map_cache( 0, true );
        std::vector<double> start_ms;
        for( int rep = 0; rep < 7; ++rep ) {
            u.i_add( item( itype_2x4 ) );
            const auto t0 = std::chrono::steady_clock::now();
            u.make_craft( recipe_cudgel, 1 );
            start_ms.push_back( ms_since( t0 ) );
            REQUIRE( u.activity );
            u.cancel_activity();
            u.remove_items_with( []( const item & it ) {
                return it.is_craft();
            } );
            for( const tripoint_bub_ms &p : here.points_in_radius( craft_center, 1 ) ) {
                std::vector<item *> crafts;
                for( item &it : here.i_at( p ) ) {
                    if( it.is_craft() ) {
                        crafts.push_back( &it );
                    }
                }
                for( item *it : crafts ) {
                    here.i_rem( p, it );
                }
            }
        }
        const recipe &r = recipe_cudgel.obj();
        u.i_add( item( itype_2x4 ) );
        std::vector<double> b1;
        std::vector<double> b20;
        std::vector<double> can20;
        for( int rep = 0; rep < 7; ++rep ) {
            u.invalidate_crafting_inventory();
            auto t0 = std::chrono::steady_clock::now();
            ( void )u.expected_time_to_craft( r, 1 );
            b1.push_back( ms_since( t0 ) );
            t0 = std::chrono::steady_clock::now();
            ( void )u.expected_time_to_craft( r, 20 );
            b20.push_back( ms_since( t0 ) );
            u.invalidate_crafting_inventory();
            t0 = std::chrono::steady_clock::now();
            ( void )u.can_start_craft( &r, recipe_filter_flags::none, 20 );
            can20.push_back( ms_since( t0 ) );
        }
        printf( "N=%-6d start craft (make_craft) %8.3f  expected_time batch1 %8.3f  batch20 %8.3f  can_start_craft batch20 (fresh inv) %8.3f ms\n",
                n, median( start_ms ), median( b1 ), median( b20 ), median( can20 ) );
        fflush( stdout );
    }
}
