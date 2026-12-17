// Stockpile item processing scenes (hidden: "[.]"). Run explicitly:
//   ./tests/cata_test "perf_stockpile_items"
// Env:
//   CATA_PERF_STOCKPILE_SCENE  substring of a scene label to run only that scene
//   CATA_PERF_STOCKPILE_ITEMS  items in the stockpile (default 20000)
//   CATA_PERF_WAIT_HOURS       hours of waiting to time (default 8; 0 skips it)
//   CATA_PERF_VERBOSE          print the per-phase cata_timer breakdowns
// Per scene it prints: map::process_items() ms per turn on its own, game turn
// ms while waiting, and wall time for waiting N hours, split by phase.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "messages.h"
#include "options_helpers.h"
#include "perf.h"
#include "player_helpers.h"
#include "point.h"
#include "string_formatter.h"
#include "type_id.h"
#include "veh_appliance.h"
#include "vehicle.h"
#include "vpart_position.h"
#include "weather.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const furn_str_id furn_f_fireplace( "f_fireplace" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_apple( "apple" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_bread( "bread" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_carrot( "carrot" );
static const itype_id itype_cheese( "cheese" );
static const itype_id itype_egg_chicken( "egg_chicken" );
static const itype_id itype_flour( "flour" );
static const itype_id itype_jar_glass_sealed( "jar_glass_sealed" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_meat( "meat" );
static const itype_id itype_meat_cooked( "meat_cooked" );
static const itype_id itype_milk( "milk" );
static const itype_id itype_nail( "nail" );
static const itype_id itype_pipe( "pipe" );
static const itype_id itype_potato( "potato" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_test_storage_battery( "test_storage_battery" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );

static const vpart_id vpart_ap_apartment_freezer( "ap_apartment_freezer" );
static const vpart_id vpart_ap_apartment_fridge( "ap_apartment_fridge" );
static const vpart_id vpart_ap_test_storage_battery( "ap_test_storage_battery" );

namespace
{

enum class scene_kind {
    stockpile,
    fridges,
    cooking_fire
};

struct scene {
    std::string label;
    scene_kind kind;
};

int env_int( const char *name, int fallback )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : fallback;
}

// One stockpile item; about 60% of them perishable food (some in sealed or
// open containers), the rest mundane goods.
item stockpile_item( int i )
{
    const itype_id food[] = { itype_apple, itype_meat, itype_bread, itype_cheese, itype_egg_chicken,
                              itype_potato, itype_carrot, itype_meat_cooked, itype_can_beans, itype_flour
                            };
    const itype_id goods[] = { itype_2x4, itype_rock, itype_jeans, itype_tshirt, itype_scrap,
                               itype_nail, itype_pipe
                             };
    const int r = i % 20;
    if( r < 11 ) {
        return item( food[i % 10], calendar::turn );
    }
    if( r == 11 ) {
        item jar( itype_jar_glass_sealed, calendar::turn );
        jar.put_in( item( itype_meat_cooked, calendar::turn ), pocket_type::CONTAINER );
        return jar;
    }
    if( r == 12 ) {
        item bottle( itype_bottle_plastic, calendar::turn );
        bottle.fill_with( item( i % 40 < 20 ? itype_milk : itype_water_clean, calendar::turn ) );
        return bottle;
    }
    return item( goods[i % 7], calendar::turn );
}

// A storage room: a square of tiles next to the player, ~50 items per tile.
void place_stockpile( const tripoint_bub_ms &corner, int items )
{
    map &here = get_map();
    const int tiles = std::max( 1, items / 50 );
    int side = 1;
    while( side * side < tiles ) {
        ++side;
    }
    for( int i = 0; i < items; ++i ) {
        const int t = i % tiles;
        here.add_item( corner + tripoint( t % side, t / side, 0 ), stockpile_item( i ) );
    }
}

// Fridges and freezers in a row, powered by a storage battery, the food split
// between them; the rest of the stockpile on the floor.
void place_fridges( const tripoint_bub_ms &corner, int items )
{
    map &here = get_map();
    avatar &u = get_avatar();
    const std::optional<item> battery = item( itype_test_storage_battery );
    REQUIRE( place_appliance( here, corner, vpart_ap_test_storage_battery, u, battery ) );
    // Placing an appliance next to others connects them, which can move
    // vehicles around: look each box up again when filling it.
    std::vector<tripoint_bub_ms> boxes;
    for( int i = 0; i < 8; ++i ) {
        const tripoint_bub_ms p = corner + tripoint( 1 + i, 0, 0 );
        REQUIRE( place_appliance( here, p, i % 2 ? vpart_ap_apartment_freezer : vpart_ap_apartment_fridge,
                                  u ) );
        boxes.push_back( p );
    }
    for( const tripoint_bub_ms &p : boxes ) {
        const optional_vpart_position vp = here.veh_at( p );
        REQUIRE( vp );
        const std::optional<vpart_reference> cargo = vp.cargo();
        REQUIRE( cargo );
        cargo->part().enabled = true;
    }
    // a quarter of the food goes into the fridges and freezers
    int in_boxes = 0;
    for( int i = 0; in_boxes < items / 4; ++i ) {
        item it = stockpile_item( i );
        if( !it.is_food() ) {
            continue;
        }
        const optional_vpart_position vp = here.veh_at( boxes[in_boxes % boxes.size()] );
        const std::optional<vpart_reference> cargo = vp.cargo();
        vp->vehicle().add_item( here, cargo->part(), it );
        ++in_boxes;
    }
    place_stockpile( corner + tripoint( 0, 2, 0 ), items - in_boxes );
}

void build_scene( const scene &sc, int items )
{
    g->new_game = false;
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    const tripoint_bub_ms corner( 62, 50, 0 );
    map &here = get_map();
    switch( sc.kind ) {
        case scene_kind::stockpile:
            place_stockpile( corner, items );
            break;
        case scene_kind::fridges:
            place_fridges( corner, items );
            break;
        case scene_kind::cooking_fire: {
            place_stockpile( corner, items );
            const tripoint_bub_ms hearth = corner + tripoint( -2, 3, 0 );
            here.furn_set( hearth, furn_f_fireplace );
            for( int i = 0; i < 40; ++i ) {
                here.add_item( hearth, item( itype_2x4 ) );
            }
            here.add_field( hearth, field_fd_fire, 2 );
            // food cooking on and next to the fire
            for( int i = 0; i < 20; ++i ) {
                here.add_item( hearth + tripoint( i % 3 - 1, 1, 0 ), item( itype_meat, calendar::turn ) );
            }
            break;
        }
    }
    here.build_map_cache( 0, true );
}

// Wall-clock ms of each game::do_turn while waiting.
std::vector<double> wait_turns( const time_duration &how_long )
{
    avatar &u = get_avatar();
    u.assign_activity( wait_activity_actor( how_long ) );
    std::vector<double> ms;
    const int max_turns = to_turns<int>( how_long ) + 10;
    while( u.activity && static_cast<int>( ms.size() ) < max_turns ) {
        u.set_stamina( u.get_stamina_max() );
        u.set_hunger( 0 );
        u.set_thirst( 0 );
        u.set_sleepiness( 0 );
        // Keep the scene stable: no wandering monster may join or hurt the
        // player (both outside the timed region).
        if( ms.size() % 60 == 0 ) {
            clear_creatures();
            u.set_all_parts_hp_to_max();
        }
        const auto start = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
            ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                          start ).count() );
            break;
        }
        ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                      start ).count() );
    }
    if( std::getenv( "CATA_PERF_DEBUG_WAIT" ) ) {
        printf( "wait: %zu turns, activity left: %d, last msgs: %s\n", ms.size(), u.activity ? 1 : 0,
                Messages::recent_messages( 5 ).empty() ? "" : Messages::recent_messages( 5 ).back().second.c_str() );
    }
    return ms;
}

double sum( const std::vector<double> &v )
{
    double s = 0;
    for( double x : v ) {
        s += x;
    }
    return s;
}

} // namespace

TEST_CASE( "perf_stockpile_items", "[.][perf][items][stockpile]" )
{
    const int items = env_int( "CATA_PERF_STOCKPILE_ITEMS", 20000 );
    const int hours = env_int( "CATA_PERF_WAIT_HOURS", 8 );
    const bool verbose = std::getenv( "CATA_PERF_VERBOSE" ) != nullptr;
    override_option no_autosave( "AUTOSAVE", "false" );
    std::vector<scene> scenes = {
        { "stockpile", scene_kind::stockpile },
        { "fridges+freezers", scene_kind::fridges },
        { "cooking fire by stockpile", scene_kind::cooking_fire },
    };
    if( const char *only = std::getenv( "CATA_PERF_STOCKPILE_SCENE" ) ) {
        scenes.erase( std::remove_if( scenes.begin(), scenes.end(), [only]( const scene & s ) {
            return s.label.find( only ) == std::string::npos;
        } ), scenes.end() );
    }
    printf( "\n%-28s %7s %14s %14s %12s %14s\n", "scene", "items", "proc_items ms", "turn ms (wait)",
            "wait hours", "wait wall s" );
    for( const scene &sc : scenes ) {
        // 1. map::process_items() alone, two full 10-minute cycles after one
        //    warm-up cycle (first temperature of every new item).
        build_scene( sc, items );
        map &here = get_map();
        for( int t = 0; t < 600; ++t ) {
            calendar::turn += 1_turns;
            get_weather().temperature_cache.clear();
            here.process_items();
        }
        const int pi_turns = 1200;
        const auto pi_start = std::chrono::steady_clock::now();
        for( int t = 0; t < pi_turns; ++t ) {
            calendar::turn += 1_turns;
            get_weather().temperature_cache.clear();
            here.process_items();
        }
        const double pi_ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                             pi_start ).count() / pi_turns;

        // 2. game turns while waiting: 10 minutes warm-up, 30 minutes timed.
        build_scene( sc, items );
        wait_turns( 10_minutes );
        cata_timer::reset_stats();
        const std::vector<double> turn_ms = wait_turns( 30_minutes );
        const double mean_turn = turn_ms.empty() ? 0 : sum( turn_ms ) / turn_ms.size();
        if( verbose ) {
            printf( "--- %s: 30 min of waiting ---\n%s\n", sc.label.c_str(),
                    cata_timer::stats_report( 0.5 ).c_str() );
        }

        // 3. wall time for waiting `hours` hours from a fresh scene.
        double wall_s = 0;
        if( hours > 0 ) {
            build_scene( sc, items );
            cata_timer::reset_stats();
            const auto w_start = std::chrono::steady_clock::now();
            wait_turns( time_duration::from_hours( hours ) );
            wall_s = std::chrono::duration<double>( std::chrono::steady_clock::now() - w_start ).count();
            printf( "--- %s: %d h of waiting, by phase ---\n%s\n", sc.label.c_str(), hours,
                    cata_timer::stats_report( 0.5 ).c_str() );
        }
        printf( "%-28s %7d %14.4f %14.4f %12d %14.2f\n", sc.label.c_str(), items, pi_ms, mean_turn, hours,
                wall_s );
        fflush( stdout );
    }
}
