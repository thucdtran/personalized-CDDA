// Per-turn item processing probes (hidden: "[.]"). Run explicitly:
//   ./tests/cata_test "perf_item_processing_scaling"
// Each probe times map::process_items() (or Character::process_items()) per
// game turn, averaged over a full 10-minute processing cycle, for N perishable
// items / corpses laid out in different ways, and fits time ~ N^k.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "options_helpers.h"
#include "perf.h"
#include "monster.h"
#include "rng.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "player_helpers.h"
#include "point.h"
#include "type_id.h"
#include "units.h"
#include "veh_appliance.h"
#include "veh_type.h"
#include "vehicle.h"
#include "vpart_position.h"
#include "weather.h"
#include "string_formatter.h"

static const itype_id itype_apple( "apple" );
static const itype_id itype_bag_plastic( "bag_plastic" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const mtype_id mon_zombie( "mon_zombie" );
static const furn_str_id furn_f_fireplace( "f_fireplace" );
static const field_type_str_id field_fd_fire( "fd_fire" );
static const itype_id itype_2x4( "2x4" );
static const vpart_id vpart_ap_minifridge( "ap_minifridge" );
static const vpart_id vpart_ap_standing_lamp( "ap_standing_lamp" );
static const vproto_id vehicle_prototype_cube_van( "cube_van" );

namespace
{

struct pi_probe {
    std::string name;
    std::vector<std::pair<double, double>> points;
};

double pi_fit_exponent( const std::vector<std::pair<double, double>> &pts )
{
    double sx = 0;
    double sy = 0;
    double sxx = 0;
    double sxy = 0;
    int n = 0;
    for( const auto &[x, y] : pts ) {
        if( x <= 0 || y <= 0 ) {
            continue;
        }
        sx += std::log( x );
        sy += std::log( y );
        sxx += std::log( x ) * std::log( x );
        sxy += std::log( x ) * std::log( y );
        ++n;
    }
    const double denom = n * sxx - sx * sx;
    return n < 2 || denom == 0 ? 0 : ( n * sxy - sx * sy ) / denom;
}

void pi_print( const pi_probe &p )
{
    printf( "%-50s", p.name.c_str() );
    for( const auto &[n, ms] : p.points ) {
        printf( "  N=%-6.0f %8.4f ms", n, ms );
    }
    printf( "   k = %.2f\n", pi_fit_exponent( p.points ) );
    fflush( stdout );
}

void pi_setup()
{
    // As in a running game: get_temperature() ignores heat sources while a
    // new game is being set up.
    g->new_game = false;
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
}

// Tiles spread across several submaps around the player.
tripoint_bub_ms pi_tile( int i )
{
    const int side = 40;
    return tripoint_bub_ms( 40 + i % side, 40 + ( i / side ) % side, 0 );
}

// Mean ms per turn of fn() over `turns` turns, advancing calendar::turn.
double pi_time_turns( const std::function<void()> &fn, int turns, bool advance = true )
{
    // Warm up one full cycle so newly placed items get their first temperature.
    for( int i = 0; i < 600; ++i ) {
        if( advance ) {
            calendar::turn += 1_turns;
        }
        fn();
    }
    const auto start = std::chrono::steady_clock::now();
    for( int i = 0; i < turns; ++i ) {
        if( advance ) {
            calendar::turn += 1_turns;
        }
        fn();
    }
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - start ).count()
           / turns;
}

// n zombies killed the way the game does it, so corpses carry their gear,
// spread one per tile over the area (several submaps).
void pi_killed_corpses( int n )
{
    map &here = get_map();
    for( int i = 0; i < n; ++i ) {
        const tripoint_bub_ms p( 48 + ( i * 7 ) % 25, 48 + ( i * 11 ) % 25, 0 );
        monster &zed = spawn_test_monster( "mon_zombie", p, true );
        zed.die( &here, nullptr );
        g->cleanup_dead();
    }
}

void pi_fires( int n )
{
    map &here = get_map();
    for( int i = 0; i < n; ++i ) {
        const tripoint_bub_ms p( 50 + ( i * 5 ) % 20, 52 + ( i * 3 ) % 18, 0 );
        here.furn_set( p, furn_f_fireplace );
        for( int j = 0; j < 10; ++j ) {
            here.add_item( p, item( itype_2x4 ) );
        }
        here.add_field( p, field_fd_fire, 3 );
    }
}

} // namespace

TEST_CASE( "perf_item_processing_corpses_fire", "[.][perf][items][processing]" )
{
    const int turns = 1200;
    printf( "\nKilled-zombie corpses (ms per map::process_items, mean over %d turns)\n", turns );
    for( int fires : { 0, 4 } ) {
        pi_probe p{ string_format( "N killed corpses, %d fires", fires ), {} };
        for( int n : { 25, 100, 400 } ) {
            pi_setup();
            rng_set_engine_seed( 1234 );
            pi_killed_corpses( n );
            pi_fires( fires );
            map &here = get_map();
            p.points.emplace_back( n, pi_time_turns( [&]() {
                get_weather().temperature_cache.clear();
                here.process_items();
            }, turns ) );
        }
        pi_print( p );
    }
}

// A base-like bubble: `food` perishables in stashes of 50 per tile spread
// over the whole map, `corpses` killed zombies spread over the map, `fires`
// hearths near the player with food lying around them.
TEST_CASE( "perf_item_processing_base", "[.][perf][items][processing]" )
{
    const int turns = 1200;
    printf( "\nBase-like bubble (ms per map::process_items, mean over %d turns)\n", turns );
    struct scene {
        int food;
        int corpses;
        int fires;
    };
    for( const scene &sc : {
             scene{ 20000, 0, 0 }, scene{ 0, 300, 0 }, scene{ 0, 300, 6 }, scene{ 20000, 300, 6 }
         } ) {
        pi_setup();
        rng_set_engine_seed( 1234 );
        map &here = get_map();
        const itype_id foods[] = { itype_apple, itype_apple, itype_bag_plastic };
        for( int i = 0; i < sc.food; ++i ) {
            const int tile = i / 50;
            const tripoint_bub_ms p( 4 + ( tile * 37 ) % ( MAPSIZE_X - 8 ), 4 + ( tile * 53 ) % ( MAPSIZE_Y - 8 ),
                                     0 );
            here.add_item( p, item( foods[i % 2], calendar::turn ) );
        }
        for( int i = 0; i < sc.corpses; ++i ) {
            const tripoint_bub_ms p( 4 + ( i * 29 + 7 ) % ( MAPSIZE_X - 8 ), 4 + ( i * 41 + 13 ) % ( MAPSIZE_Y - 8 ),
                                     0 );
            monster &zed = spawn_test_monster( "mon_zombie", p, true );
            zed.die( &here, nullptr );
            g->cleanup_dead();
        }
        pi_fires( sc.fires );
        for( int i = 0; i < sc.fires * 20; ++i ) {
            here.add_item( tripoint_bub_ms( 50 + i % 20, 50 + ( i / 20 ) % 20, 0 ), item( itype_apple,
                           calendar::turn ) );
        }
        const double ms = pi_time_turns( [&]() {
            get_weather().temperature_cache.clear();
            here.process_items();
        }, turns );
        printf( "food %6d corpses %4d fires %2d: %8.4f ms\n", sc.food, sc.corpses, sc.fires, ms );
        fflush( stdout );
    }
}

TEST_CASE( "perf_item_processing_carried", "[.][perf][items][processing]" )
{
    pi_probe carried{ "Character::process_items, N apples carried", {} };
    for( int n : { 1000, 4000, 16000 } ) {
        pi_setup();
        avatar &u = get_avatar();
        map &here = get_map();
        u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
        for( int i = 0; i < n; ++i ) {
            u.i_add( item( itype_apple, calendar::turn ) );
        }
        carried.points.emplace_back( n, pi_time_turns( [&]() {
            u.process_items( &here );
        }, 600 ) );
    }
    pi_print( carried );
}

// Each appliance is its own vehicle. N fridges holding 20 apples each, plus N
// lamps (no cargo), spread over the map.
TEST_CASE( "perf_item_processing_appliances", "[.][perf][items][processing]" )
{
    pi_probe p{ "map::process_items, N fridges x 20 apples + N lamps", {} };
    for( int n : { 25, 100, 400 } ) {
        pi_setup();
        map &here = get_map();
        avatar &u = get_avatar();
        int placed = 0;
        for( int i = 0; placed < n; ++i ) {
            const tripoint_bub_ms f( 4 + ( i * 2 ) % ( MAPSIZE_X - 8 ), 4 + 3 * ( ( i * 2 ) / ( MAPSIZE_X - 8 ) ), 0 );
            if( !place_appliance( here, f, vpart_ap_minifridge, u ) ||
                !place_appliance( here, f + tripoint::east, vpart_ap_standing_lamp, u ) ) {
                continue;
            }
            const optional_vpart_position vp = here.veh_at( f );
            REQUIRE( vp );
            const std::optional<vpart_reference> cargo = vp.cargo();
            REQUIRE( cargo );
            for( int j = 0; j < 20; ++j ) {
                vp->vehicle().add_item( here, cargo->part(), item( itype_apple, calendar::turn ) );
            }
            ++placed;
        }
        p.points.emplace_back( n, pi_time_turns( [&]() {
            get_weather().temperature_cache.clear();
            here.process_items();
        }, 1200 ) );
    }
    pi_print( p );
}

TEST_CASE( "perf_heat_radiation_cost", "[.][perf][items][processing]" )
{
    pi_setup();
    pi_fires( 6 );
    const auto per_call = [&]( const tripoint_bub_ms & p ) {
        const int reps = 200000;
        double sink = 0;
        const auto start = std::chrono::steady_clock::now();
        for( int i = 0; i < reps; ++i ) {
            sink += units::to_kelvin_delta( get_heat_radiation( p ) );
        }
        const double us = std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() -
                          start ).count() / reps;
        printf( "get_heat_radiation at %s: %.3f us/call (sum %.1f)\n", p.to_string().c_str(), us, sink );
    };
    per_call( tripoint_bub_ms( 20, 20, 0 ) );
    per_call( tripoint_bub_ms( 100, 100, 0 ) );
    per_call( tripoint_bub_ms( 52, 54, 0 ) );
    per_call( tripoint_bub_ms( 58, 58, 0 ) );
}

// The user's case: a burning block (20x20 tiles alight) with food lying on and
// around it, and a van with food parked next to it; real game turns (fields
// spread and change, so scene caches are rebuilt every turn).
// CATA_PERF_FOOD_PER_TILE (default 5) sets the food per tile.
TEST_CASE( "perf_item_processing_burning_block", "[.][perf][items][processing][fire]" )
{
    const int per_tile = std::getenv( "CATA_PERF_FOOD_PER_TILE" ) ?
                         std::max( 1, std::atoi( std::getenv( "CATA_PERF_FOOD_PER_TILE" ) ) ) : 5;
    const int turns = std::getenv( "CATA_PERF_FIRE_TURNS" ) ? std::atoi( std::getenv( "CATA_PERF_FIRE_TURNS" ) ) : 150;
    // CATA_PERF_FIRE_SIDE (default 20): side of the burning square.
    const int side = std::getenv( "CATA_PERF_FIRE_SIDE" ) ? std::atoi( std::getenv( "CATA_PERF_FIRE_SIDE" ) ) : 20;
    override_option no_autosave( "AUTOSAVE", "false" );
    pi_setup();
    g->ensure_gamemode();
    g->set_safe_mode( SAFE_MODE_OFF );
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms block = u.pos_bub() + tripoint( 12, -side / 2, 0 );
    for( int dx = -4; dx < side + 4; ++dx ) {
        for( int dy = -4; dy < side + 4; ++dy ) {
            const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
            for( int i = 0; i < per_tile; ++i ) {
                here.add_item( p, item( i % 2 ? itype_apple : itype_2x4, calendar::turn ) );
            }
            if( dx >= 0 && dx < side && dy >= 0 && dy < side ) {
                here.add_field( p, field_fd_fire, 2 );
            }
        }
    }
    vehicle *v = here.add_vehicle( vehicle_prototype_cube_van, block + tripoint( -8, 4, 0 ), 0_degrees, -1,
                                   veh_spawn_status::PRISTINE );
    REQUIRE( v != nullptr );
    for( const vpart_reference &vp : v->get_any_parts( VPFLAG_CARGO ) ) {
        for( int i = 0; i < 20; ++i ) {
            v->add_item( here, vp.part(), item( itype_apple, calendar::turn ) );
        }
    }
    here.build_map_cache( 0, true );
    cata_timer::reset_stats();
    double total = 0;
    for( int t = 0; t < turns; ++t ) {
        u.set_moves( 0 );
        const auto start = std::chrono::steady_clock::now();
        g->do_turn();
        total += std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - start ).count();
    }
    printf( "\nburning block %dx%d, %d food+wood per tile: %.3f ms/turn over %d turns\n%s\n", side, side, per_tile, total / turns,
            turns, cata_timer::stats_report( 0.0 ).c_str() );
}

TEST_CASE( "perf_item_processing_scaling", "[.][perf][items][processing]" )
{
    const int turns = 1200;
    const std::vector<int> ns = { 1000, 4000, 16000 };
    printf( "\nItem processing probes (ms per turn, mean over %d turns; k: time ~ N^k)\n", turns );

    pi_probe loose{ "map::process_items, N apples loose", {} };
    pi_probe corpses{ "map::process_items, N/10 corpses", {} };
    pi_probe bagged{ "map::process_items, N apples in bags of 10", {} };
    pi_probe veh{ "map::process_items, N apples in van cargo", {} };
    pi_probe carried{ "Character::process_items, N apples carried", {} };
    pi_probe turn{ "game::do_turn, N apples loose", {} };

    for( int n : ns ) {
        {
            pi_setup();
            map &here = get_map();
            for( int i = 0; i < n; ++i ) {
                here.add_item( pi_tile( i ), item( itype_apple, calendar::turn ) );
            }
            loose.points.emplace_back( n, pi_time_turns( [&]() {
                here.process_items();
            }, turns ) );
        }
        {
            pi_setup();
            map &here = get_map();
            for( int i = 0; i < n / 10; ++i ) {
                here.add_item( pi_tile( i ), item::make_corpse( mon_zombie, calendar::turn ) );
            }
            corpses.points.emplace_back( n / 10, pi_time_turns( [&]() {
                here.process_items();
            }, turns ) );
        }
        {
            pi_setup();
            map &here = get_map();
            for( int i = 0; i < n / 10; ++i ) {
                item bag( itype_bag_plastic, calendar::turn );
                for( int j = 0; j < 10; ++j ) {
                    bag.put_in( item( itype_apple, calendar::turn ), pocket_type::CONTAINER );
                }
                here.add_item( pi_tile( i ), bag );
            }
            bagged.points.emplace_back( n, pi_time_turns( [&]() {
                here.process_items();
            }, turns ) );
        }
        {
            pi_setup();
            map &here = get_map();
            vehicle *v = here.add_vehicle( vehicle_prototype_cube_van, tripoint_bub_ms( 70, 70, 0 ),
                                           0_degrees, -1, veh_spawn_status::PRISTINE );
            REQUIRE( v != nullptr );
            std::vector<vehicle_part *> cargo;
            for( const vpart_reference &vp : v->get_any_parts( VPFLAG_CARGO ) ) {
                cargo.push_back( &vp.part() );
            }
            REQUIRE( !cargo.empty() );
            for( int i = 0; i < n; ++i ) {
                v->add_item( here, *cargo[i % cargo.size()], item( itype_apple, calendar::turn ) );
            }
            veh.points.emplace_back( n, pi_time_turns( [&]() {
                here.process_items();
            }, turns ) );
        }
        {
            pi_setup();
            avatar &u = get_avatar();
            map &here = get_map();
            u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
            for( int i = 0; i < n; ++i ) {
                u.i_add( item( itype_apple, calendar::turn ) );
            }
            carried.points.emplace_back( n, pi_time_turns( [&]() {
                u.process_items( &here );
            }, turns / 4 ) );
        }
        {
            pi_setup();
            g->ensure_gamemode();
            g->set_safe_mode( SAFE_MODE_OFF );
            map &here = get_map();
            for( int i = 0; i < n; ++i ) {
                here.add_item( pi_tile( i ), item( itype_apple, calendar::turn ) );
            }
            avatar &u = get_avatar();
            const auto one_turn = [&]() {
                u.set_moves( 0 );
                g->do_turn();
            };
            turn.points.emplace_back( n, pi_time_turns( one_turn, 120, false ) );
        }
    }
    pi_print( loose );
    pi_print( corpses );
    pi_print( bagged );
    pi_print( veh );
    pi_print( carried );
    pi_print( turn );
}
