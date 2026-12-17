// Fetch planning (fetch_required_activity_actor::requirements_map) with the npc_craft_cache fast
// path against the original code: the same plan for the same scene, and whole runs of NPCs
// fetching a tool from a loot zone and crafting end in the same state with the same messages and
// the same next random number.

#include <climits>
#include <cstdlib>
#include <list>
#include <string>
#include <tuple>
#include <vector>

#include "activity_actor_definitions.h"
#include "activity_item_handling.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "clzones.h"
#include "coordinates.h"
#include "faction.h"
#include "game.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "messages.h"
#include "npc.h"
#include "npc_craft_cache.h"
#include "npc_craft_fixture.h"
#include "options_helpers.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "recipe.h"
#include "requirements.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "string_formatter.h"
#include "type_id.h"
#include "visitable.h"
#include "weather.h"

static const faction_id faction_your_followers( "your_followers" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_knife_small( "knife_small" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_soldering_iron( "soldering_iron" );
static const itype_id itype_stick( "stick" );
static const itype_id itype_water_clean( "water_clean" );

static const quality_id qual_CUT( "CUT" );
static const quality_id qual_HAMMER( "HAMMER" );
static const quality_id qual_SAW_W( "SAW_W" );

static const recipe_id recipe_cudgel( "cudgel" );

static const skill_id skill_fabrication( "fabrication" );
static const skill_id skill_melee( "melee" );

static const zone_type_id zone_type_LOOT_UNSORTED( "LOOT_UNSORTED" );

namespace
{

struct switch_guard {
    bool saved = npc_craft_cache::enabled;
    ~switch_guard() {
        npc_craft_cache::enabled = saved;
    }
};

const tripoint_bub_ms craft_center( 60, 60, 0 );
const tripoint_bub_ms loot_center = craft_center + point( 12, 0 );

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
    Messages::clear_messages();
}

// a 7x7 loot zone: filler, knives loose and inside backpacks, bottles of water, a hammer and a
// saw-less stick pile; a hammer lies next to the work spot too
void stock_loot_zone( int n )
{
    map &here = get_map();
    const std::vector<itype_id> filler = { itype_rock, itype_scrap, itype_stick, itype_2x4 };
    int i = 0;
    for( int k = 0; k < n; ++k ) {
        const tripoint_bub_ms p = loot_center + point( k % 7 - 3, ( k / 7 ) % 7 - 3 );
        here.add_item( p, item( filler[k % filler.size()], calendar::turn ) );
        if( k % 97 == 0 ) {
            item bottle( itype_bottle_plastic, calendar::turn );
            bottle.put_in( item( itype_water_clean, calendar::turn, 2 ), pocket_type::CONTAINER );
            here.add_item( p, bottle );
        }
        if( k % 131 == 0 ) {
            item pack( itype_backpack, calendar::turn );
            pack.put_in( item( i++ % 2 ? itype_knife_small : itype_soldering_iron, calendar::turn ),
                         pocket_type::CONTAINER );
            here.add_item( p, pack );
        }
    }
    here.add_item( loot_center + point( 3, 3 ), item( itype_knife_hunting, calendar::turn ) );
    here.add_item( loot_center + point( -3, 2 ), item( itype_hammer, calendar::turn ) );
    here.add_item( craft_center + point( 1, 1 ), item( itype_hammer, calendar::turn ) );
    zone_manager::get_manager().add( "stockpile", zone_type_LOOT_UNSORTED, faction_your_followers,
                                     false, true, here.get_abs( loot_center + point( -3, -3 ) ),
                                     here.get_abs( loot_center + point( 3, 3 ) ) );
}

npc &spawn_crafter( const tripoint_bub_ms &pos )
{
    map &here = get_map();
    npc &guy = spawn_npc( pos.xy(), "test_talker" );
    clear_character( guy );
    guy.setpos( here, pos );
    guy.set_fac( faction_your_followers );
    guy.set_attitude( NPCATT_FOLLOW );
    guy.set_mission( NPC_MISSION_NULL );
    guy.set_skill_level( skill_fabrication, 4 );
    guy.set_skill_level( skill_melee, 2 );
    guy.learn_recipe( &recipe_cudgel.obj() );
    guy.worn.wear_item( guy, item( itype_backpack ), false, false );
    return guy;
}

std::string describe_plan( const std::vector<std::tuple<tripoint_bub_ms, itype_id, int>> &plan,
                           const fetch_required_activity_actor &fetch )
{
    std::string out = string_format( "plan %d:", static_cast<int>( fetch.last_plan ) );
    for( const std::tuple<tripoint_bub_ms, itype_id, int> &step : plan ) {
        out += string_format( " %s/%s/%d", std::get<0>( step ).to_string(), std::get<1>( step ).str(),
                              std::get<2>( step ) );
    }
    return out;
}

} // namespace

TEST_CASE( "fetch_plan_matches_original", "[npc][activities][npc_craft_cache]" )
{
    switch_guard guard;
    override_option no_autosave( "AUTOSAVE", "false" );
    npc_craft_fixture::stable_conditions conditions;
    setup_scene();
    stock_loot_zone( 900 );
    map &here = get_map();
    npc &fetcher = spawn_crafter( craft_center + point( 2, 0 ) );
    fetcher.backlog.emplace_front( multi_craft_activity_actor() );
    here.build_map_cache( 0, true );

    using comps = std::vector<std::vector<item_comp>>;
    using quals = std::vector<std::vector<quality_requirement>>;
    using tools = std::vector<std::vector<tool_comp>>;
    struct need {
        const char *name;
        comps c;
        quals q;
        tools t;
    };
    const std::vector<need> needs = {
        { "cudgel tools", {}, recipe_cudgel->simple_requirements().get_qualities(), recipe_cudgel->simple_requirements().get_tools() },
        { "CUT and HAMMER", {}, { { quality_requirement( qual_CUT, 1, 1 ) }, { quality_requirement( qual_HAMMER, 1, 1 ) } }, {} },
        { "three CUT", {}, { { quality_requirement( qual_CUT, 3, 1 ) } }, {} },
        { "a saw nobody has", {}, { { quality_requirement( qual_SAW_W, 1, 1 ) } }, {} },
        { "components", { { item_comp( itype_2x4, 5 ) }, { item_comp( itype_stick, 3 ), item_comp( itype_scrap, 2 ) } }, {}, {} },
        { "soldering iron", {}, {}, { { tool_comp( itype_soldering_iron, 1 ) } } },
        { "everything", { { item_comp( itype_2x4, 2 ) } }, { { quality_requirement( qual_CUT, 1, 1 ) } }, { { tool_comp( itype_soldering_iron, 1 ) } } },
    };
    int non_empty = 0;
    for( const need &n : needs ) {
        const requirement_id id = multi_activity_actor::synthesize_requirements( n.c, n.q, n.t );
        const auto plan_with = [&]( const bool fast ) {
            npc_craft_cache::enabled = fast;
            rng_set_engine_seed( 31337 );
            fetch_required_activity_actor fetch( id, do_activity_reason::NEEDS_CRAFT,
                                                 here.get_abs( fetcher.pos_bub() ), here.get_abs( fetcher.pos_bub() ) );
            const std::string plan = describe_plan( fetch.requirements_map( fetcher ), fetch );
            return plan + string_format( " next %d", rng( 0, INT_MAX - 1 ) );
        };
        const std::string reference = plan_with( false );
        const std::string fast = plan_with( true );
        CAPTURE( n.name, reference );
        CHECK( fast == reference );
        non_empty += reference.find( " (" ) != std::string::npos ? 1 : 0;
    }
    // most of the requirement sets must produce a real plan
    CHECK( non_empty >= 4 );
}

namespace
{

struct run_trace {
    std::string state;
    int next_roll = 0;
};

run_trace fetch_run( const bool fast, const int npcs, const int turns )
{
    npc_craft_cache::enabled = fast;
    // the harness of determinism_test.cpp: seed, reset what outlives a scene, seed again
    rng_set_engine_seed( 2718 );
    setup_scene();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    rng_set_engine_seed( 2718 );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    stock_loot_zone( 600 );
    map &here = get_map();
    std::vector<npc *> crafters;
    for( int i = 0; i < npcs; ++i ) {
        npc &guy = spawn_crafter( craft_center + point( i % 2 ? -2 : 2, 2 * ( i / 2 ) ) );
        guy.i_add( item( itype_2x4 ) );
        guy.i_add( item( itype_knife_hunting ) );
        crafters.push_back( &guy );
    }
    here.build_map_cache( 0, true );
    for( npc *guy : crafters ) {
        guy->make_craft( recipe_cudgel, 1 );
        REQUIRE( guy->get_item_to_craft() );
    }
    // the knives go back to the loot zone: continuing needs a fetch
    for( int i = 0; i < npcs; ++i ) {
        std::list<item> taken = crafters[i]->remove_items_with( []( const item & it ) {
            return it.typeId() == itype_knife_hunting;
        } );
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
        for( item &it : taken ) {
            here.add_item( loot_center + point( i % 7 - 3, 0 ), it );
        }
        crafters[i]->invalidate_crafting_inventory();
    }
    avatar &u = get_avatar();
    u.assign_activity( wait_activity_actor( time_duration::from_turns( turns + 10 ) ) );
    rng_set_engine_seed( 2718 );
    run_trace r;
    for( int t = 0; t < turns && u.activity; ++t ) {
        u.set_stamina( u.get_stamina_max() );
        g->do_turn();
        if( t % 20 == 19 ) {
            for( npc *guy : crafters ) {
                const item_location craft = guy->get_item_to_craft();
                r.state += string_format( "t%d %s act=%s dest=%s pos=%s backlog=%zu progress=%d knife=%d\n", t,
                                          guy->get_name(), guy->activity.id().str(), guy->get_destination_activity().id().str(),
                                          guy->pos_bub().to_string(), guy->backlog.size(), craft ? craft->item_counter : -1,
                                          guy->has_amount( itype_knife_hunting, 1 ) ? 1 : 0 );
            }
        }
    }
    for( const tripoint_bub_ms &p : here.points_in_radius( loot_center, 3 ) ) {
        r.state += p.to_string() + string_format( " %d items\n", static_cast<int>( here.i_at( p ).size() ) );
    }
    for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 0 ) ) {
        r.state += "msg " + m.second + "\n";
    }
    r.next_roll = rng( 0, INT_MAX - 1 );
    return r;
}

} // namespace

TEST_CASE( "npc_fetch_and_craft_matches_original", "[npc][activities][npc_craft_cache]" )
{
    switch_guard guard;
    override_option no_autosave( "AUTOSAVE", "false" );
    npc_craft_fixture::stable_conditions conditions;
    const bool det = std::getenv( "CATA_FETCH_DET" ) != nullptr;
    // warm-up: state a test process carries between scenes that no harness resets (timed
    // events at absolute turns, lazily built caches); afterwards both runs start alike
    fetch_run( false, 2, 100 );
    const run_trace reference = fetch_run( false, 2, 100 );
    const run_trace fast = fetch_run( !det, 2, 100 );
    CAPTURE( reference.state );
    // the NPCs really fetch: someone holds a knife at some point
    CHECK( reference.state.find( "knife=1" ) != std::string::npos );
    CHECK( fast.state == reference.state );
    CHECK( fast.next_roll == reference.next_roll );
}
