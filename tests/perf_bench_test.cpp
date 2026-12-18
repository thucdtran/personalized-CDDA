// Scenes for tools/perf/bench.sh: one number per scene, in a fixed format, so
// two builds of different commits can be compared. Hidden ("[.]"):
//   ./tests/cata_test "bench_turns"   game turns: burning city, quiet town,
//                                     8 hours of waiting, pulping 200 corpses,
//                                     hungry NPCs at a 20k stockpile, city and
//                                     fight turns, armed NPC followers
//                                     fighting, followers catching up on load,
//                                     followers settling while the avatar
//                                     sleeps, auto-pickup past a stockpile,
//                                     e-devices full of files, a long craft
//                                     next to a stockpile (plain, with UPS
//                                     items on, with lifting help), waiting
//                                     with UPS items on
//   ./tests/cata_test "bench_menus"   crafting menu, AIM, examine, pickup at 16k,
//                                     inventory and examine with e-devices
//   ./tests/cata_test "bench_load"    reloading the bubble from a saved world;
//                                     loading a 10k-event stats log and the
//                                     achievement tracker
//   ./tests/cata_test "bench_noop"    nothing (bench.sh times the data load)
// CATA_BENCH_ONLY=id1,id2 runs only those scenes (ids as printed).
//
// Each result is one line:  BENCH|<id>|<value>|<unit>|<label>
// Per-turn scenes add the turn-time tail as <id>.p50, .p95, .p99, .max (ms)
// and <id>.spikes (turns slower than twice the median).
//
// This file has to compile against older commits too: bench.sh copies it and
// perf_bench_compat.h into the base tree. Use only long-standing game APIs here
// (no kill switches or helpers that the perf work added), and keep each scene's
// setup in this file.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "achievement.h"
#include "activity_actor_definitions.h"
#include "advanced_inv.h"
#include "advanced_inv_area.h"
#include "advanced_inv_pane.h"
#include "auto_pickup.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "clzones.h"
#include "coordinates.h"
#include "crafting_gui.h"
#include "crafting_gui_helpers.h"
#include "effect_on_condition.h"
#include "event.h"
#include "event_bus.h"
#include "creature_tracker.h"
#include "faction.h"
#include "field.h"
#include "game.h"
#include "avatar_action.h"
#include "inventory_ui.h"
#include "item.h"
#include "json.h"
#include "json_loader.h"
#include "item_factory.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "messages.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "npctalk.h"
#include "options_helpers.h"
#include "overmapbuffer.h"
#include "pickup.h"
#include "perf_bench_compat.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "pocket_type.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "rng.h"
#include "scent_map.h"
#include "skill.h"
#include "stats_tracker.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"
#include "weather.h"
#include "widget.h"

// The operation census (tools/perf/TURN_ANATOMY.md): census builds (make
// OP_CENSUS=1) count each scene below from its first timed turn to its report.
// Older trees have no op_census.h, and normal builds compile the hooks out.
#if __has_include("op_census.h")
#include "op_census.h"
#endif
#if defined(CATA_OP_CENSUS)
namespace
{
std::string census_pending;
} // namespace
// the scene starts after run_turns' warm-up turns, or at once with BENCH_CENSUS_NOW
#define BENCH_CENSUS_SCENE( id ) census_pending = ( id )
#define BENCH_CENSUS_NOW( id ) op_census::begin_scene( id )
#define BENCH_CENSUS_END() static_cast<void>( op_census::end_scene() )
#else
#define BENCH_CENSUS_SCENE( id ) static_cast<void>( 0 )
#define BENCH_CENSUS_NOW( id ) static_cast<void>( 0 )
#define BENCH_CENSUS_END() static_cast<void>( 0 )
#endif

// older trees (tools/perf/bench.sh builds this file into them) have no per-EOC timing
#if __has_include("eoc_profile.h")
#include "eoc_profile.h"
#define BENCH_HAS_EOC_PROFILE 1
#endif

static const efftype_id effect_lying_down( "lying_down" );
static const efftype_id effect_sleep( "sleep" );

static const faction_id faction_your_followers( "your_followers" );

static const field_type_str_id field_fd_dust( "fd_dust" );
static const field_type_str_id field_fd_fire( "fd_fire" );

static const furn_str_id furn_f_bed( "f_bed" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_UPS_off( "UPS_off" );
static const itype_id itype_angle_grinder( "angle_grinder" );
static const itype_id itype_anvil_scavenged( "anvil_scavenged" );
static const itype_id itype_ax( "ax" );
static const itype_id itype_battery( "battery" );
static const itype_id itype_battery_ups( "battery_ups" );
static const itype_id itype_blanket( "blanket" );
static const itype_id itype_engine_block_large( "engine_block_large" );
static const itype_id itype_flashlight_on( "flashlight_on" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_heavy_battery_cell( "heavy_battery_cell" );
static const itype_id itype_heavy_plus_battery_cell( "heavy_plus_battery_cell" );
static const itype_id itype_jack( "jack" );
static const itype_id itype_pillow( "pillow" );
static const itype_id itype_wearable_light_on( "wearable_light_on" );
static const itype_id itype_wrench( "wrench" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_efile_junk( "efile_junk" );
static const itype_id itype_efile_photos( "efile_photos" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_hammer_sledge( "hammer_sledge" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_laptop( "laptop" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_smart_phone( "smart_phone" );
static const itype_id itype_socks( "socks" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_usb_drive( "usb_drive" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

static const oter_str_id oter_field( "field" );
static const oter_str_id oter_open_air( "open_air" );
static const oter_str_id oter_solid_earth( "solid_earth" );

static const proficiency_id proficiency_prof_blacksmithing( "prof_blacksmithing" );
static const proficiency_id proficiency_prof_metalworking( "prof_metalworking" );

static const recipe_id recipe_anvil_scavenged( "anvil_scavenged" );
static const recipe_id recipe_cudgel( "cudgel" );

static const skill_id skill_fabrication( "fabrication" );
static const skill_id skill_melee( "melee" );
static const skill_id skill_survival( "survival" );

static const ter_str_id ter_t_brick_wall( "t_brick_wall" );
static const ter_str_id ter_t_door_c( "t_door_c" );
static const ter_str_id ter_t_door_o( "t_door_o" );
static const ter_str_id ter_t_flat_roof( "t_flat_roof" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_pavement( "t_pavement" );
static const ter_str_id ter_t_tree( "t_tree" );
static const ter_str_id ter_t_window_empty( "t_window_empty" );

static const zone_type_id zone_type_CHOP_TREES( "CHOP_TREES" );

namespace
{

using bench_clock = std::chrono::steady_clock;

double ms_since( bench_clock::time_point t0 )
{
    return std::chrono::duration<double, std::milli>( bench_clock::now() - t0 ).count();
}

double median( std::vector<double> v )
{
    if( v.empty() ) {
        return 0.0;
    }
    std::sort( v.begin(), v.end() );
    return v[v.size() / 2];
}

double mean( const std::vector<double> &v )
{
    return v.empty() ? 0.0 : std::accumulate( v.begin(), v.end(), 0.0 ) / v.size();
}

bool wanted( const char *id )
{
    const char *only = std::getenv( "CATA_BENCH_ONLY" );
    if( only == nullptr || *only == '\0' ) {
        return true;
    }
    std::stringstream ss( only );
    std::string tok;
    while( std::getline( ss, tok, ',' ) ) {
        if( tok == id ) {
            return true;
        }
    }
    return false;
}

void report( const char *id, double value, const char *unit, const std::string &label )
{
    printf( "BENCH|%s|%.4f|%s|%s\n", id, value, unit, label.c_str() );
    fflush( stdout );
}

double percentile( std::vector<double> v, double q )
{
    if( v.empty() ) {
        return 0.0;
    }
    std::sort( v.begin(), v.end() );
    const size_t i = std::min( v.size() - 1, static_cast<size_t>( q * ( v.size() - 1 ) + 0.5 ) );
    return v[i];
}

// the tail of a per-turn scene: p50, p95, p99, max, and how many turns took
// more than twice the median
void report_tail( const char *id, const std::vector<double> &ms, const std::string &label )
{
    const double p50 = percentile( ms, 0.50 );
    int spikes = 0;
    for( const double t : ms ) {
        spikes += t > 2.0 * p50 ? 1 : 0;
    }
    const std::string base( id );
    report( ( base + ".p50" ).c_str(), p50, "ms per turn", label + ": p50" );
    report( ( base + ".p95" ).c_str(), percentile( ms, 0.95 ), "ms per turn", label + ": p95" );
    report( ( base + ".p99" ).c_str(), percentile( ms, 0.99 ), "ms per turn", label + ": p99" );
    report( ( base + ".max" ).c_str(), ms.empty() ? 0.0 : *std::max_element( ms.begin(), ms.end() ),
            "ms per turn", label + ": max" );
    report( ( base + ".spikes" ).c_str(), spikes, "turns",
            label + ": turns over 2x median, of " + std::to_string( ms.size() ) );
}

// Calls fn until min_ms have passed (at least once, at most max_calls); the
// median of the calls.
double time_op( const std::function<void()> &fn, double min_ms = 200.0, int max_calls = 50 )
{
    std::vector<double> ms;
    const bench_clock::time_point begin = bench_clock::now();
    do {
        const bench_clock::time_point t0 = bench_clock::now();
        fn();
        ms.push_back( ms_since( t0 ) );
    } while( ms_since( begin ) < min_ms && static_cast<int>( ms.size() ) < max_calls );
    return median( ms );
}

// ---------------------------------------------------------------------------
// scene setup

void plain_scene( const tripoint_bub_ms &where = tripoint_bub_ms( 60, 60, 0 ) )
{
    bench_compat::ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( where );
    clear_creatures();
    clear_npcs();
    g->set_safe_mode( SAFE_MODE_OFF );
    get_map().build_map_cache( 0, true );
}

// houses x houses brick houses on a street grid around the avatar (the scene of
// tests/perf_fields_city_test.cpp). burning: fuel and fire in every house, burning
// debris and dust on the streets. Not burning: the same town, untouched.
void build_town( int houses, bool burning )
{
    bench_compat::ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -2, 3 );
    map &here = get_map();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        clear_fields( z );
    }
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    clear_npcs();
    g->set_safe_mode( SAFE_MODE_OFF );
    get_scent().reset();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    {
        // the same overmap terrain under the bubble every time (wind depends on it)
        const tripoint_abs_omt omt0 = project_to<coords::omt>( here.get_abs_sub() );
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            for( int dx = -1; dx <= MAPSIZE / 2 + 1; ++dx ) {
                for( int dy = -1; dy <= MAPSIZE / 2 + 1; ++dy ) {
                    overmap_buffer.ter_set( tripoint_abs_omt( omt0.x() + dx, omt0.y() + dy, z ),
                                            ( z == 0 ? oter_field : ( z > 0 ? oter_open_air : oter_solid_earth ) ).id() );
                }
            }
        }
    }
    weather_manager &weather = get_weather();
    weather.windspeed = 0;
    weather.winddirection = 100;

    const tripoint_bub_ms avatar_pos = get_avatar().pos_bub();
    const auto near_avatar = [&]( const tripoint_bub_ms & p ) {
        return std::abs( p.x() - avatar_pos.x() ) <= 2 && std::abs( p.y() - avatar_pos.y() ) <= 2 &&
               p.z() == avatar_pos.z();
    };
    const int pitch = 12;
    const int origin = ( MAPSIZE_X - houses * pitch ) / 2;
    for( int x = origin - 2; x < origin + houses * pitch; ++x ) {
        for( int y = origin - 2; y < origin + houses * pitch; ++y ) {
            const tripoint_bub_ms p( x, y, 0 );
            if( here.inbounds( p ) ) {
                here.ter_set( p, ter_t_pavement );
            }
        }
    }
    int n = 0;
    for( int hx = 0; hx < houses; ++hx ) {
        for( int hy = 0; hy < houses; ++hy ) {
            const int x0 = origin + hx * pitch;
            const int y0 = origin + hy * pitch;
            for( int dx = 0; dx < 10; ++dx ) {
                for( int dy = 0; dy < 10; ++dy ) {
                    const tripoint_bub_ms p( x0 + dx, y0 + dy, 0 );
                    const bool edge = dx == 0 || dy == 0 || dx == 9 || dy == 9;
                    here.ter_set( p + tripoint::above, ter_t_flat_roof );
                    if( edge ) {
                        ter_str_id t = ter_t_brick_wall;
                        if( ( dy == 0 || dy == 9 ) && ( dx == 3 || dx == 6 ) ) {
                            t = ter_t_window_empty;
                        } else if( dx == 0 && dy == 5 ) {
                            t = ter_t_door_o;
                        }
                        here.ter_set( p, t );
                        continue;
                    }
                    here.ter_set( p, ter_t_floor );
                    if( near_avatar( p ) ) {
                        continue;
                    }
                    here.add_item( p, item( itype_2x4 ) );
                    here.add_item( p, item( itype_2x4 ) );
                    if( burning ) {
                        here.add_field( p, field_fd_fire, 1 + ( dx * 7 + dy + n ) % 3 );
                    }
                }
            }
            ++n;
        }
    }
    if( burning ) {
        for( int x = origin - 2; x < origin + houses * pitch; ++x ) {
            for( int y = origin - 2; y < origin + houses * pitch; ++y ) {
                const tripoint_bub_ms p( x, y, 0 );
                if( !here.inbounds( p ) || here.ter( p ) != ter_t_pavement || near_avatar( p ) ) {
                    continue;
                }
                const int h = ( x * 31 + y * 17 ) % 12;
                if( h < 3 ) {
                    here.add_item( p, item( itype_2x4 ) );
                    here.add_field( p, field_fd_fire, 1 + h % 2 );
                } else if( h < 7 ) {
                    here.add_field( p, field_fd_dust, h == 6 ? 2 : 1 );
                }
            }
        }
    }
    here.build_map_cache( 0, true );
}

// n monsters on street tiles without fields, spread by a fixed hash (as
// tests/perf_parallel_neutral_test.cpp populate_city)
int populate( int n )
{
    map &here = get_map();
    const tripoint_bub_ms u = get_avatar().pos_bub();
    const tripoint_bub_ms door( 3, 3, 0 );
    const std::vector<std::string> kinds = { "mon_zombie", "mon_zombie", "mon_dog", "mon_zombie_fat" };
    int placed = 0;
    for( int pass = 0; pass < 4 && placed < n; ++pass ) {
        for( int x = 2; x < MAPSIZE_X - 2 && placed < n; ++x ) {
            for( int y = 2; y < MAPSIZE_Y - 2 && placed < n; ++y ) {
                if( ( x * 37 + y * 101 + pass * 13 ) % 23 != 0 ) {
                    continue;
                }
                const tripoint_bub_ms p( x, y, 0 );
                if( ( std::abs( x - u.x() ) < 6 && std::abs( y - u.y() ) < 6 ) ||
                    ( std::abs( x - door.x() ) < 3 && std::abs( y - door.y() ) < 3 ) ) {
                    continue;
                }
                if( !here.passable( p ) || here.field_at( p ).field_count() > 0 ||
                    get_creature_tracker().creature_at<Creature>( p, true ) ) {
                    continue;
                }
                spawn_test_monster( kinds[placed % kinds.size()], p );
                ++placed;
            }
        }
    }
    return placed;
}

// a closed brick room with a roof around the avatar: the town's monsters can't
// see or reach them, so waiting is not interrupted
void wall_in_avatar()
{
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( const tripoint_bub_ms &p : here.points_in_radius( c, 2 ) ) {
        here.ter_set( p + tripoint::above, ter_t_flat_roof );
        if( std::max( std::abs( p.x() - c.x() ), std::abs( p.y() - c.y() ) ) == 2 ) {
            here.ter_set( p, ter_t_brick_wall );
        } else {
            here.ter_set( p, ter_t_floor );
            here.i_clear( p );
            here.clear_fields( p );
        }
    }
    here.build_map_cache( 0, true );
}

void keep_avatar_alive()
{
    avatar &u = get_avatar();
    u.set_all_parts_hp_to_max();
    u.clear_effects();
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    u.set_stamina( u.get_stamina_max() );
    if( !u.activity ) {
        u.assign_activity( wait_activity_actor( 100_turns ) );
    }
}

// a door far from everything opens or closes every turn: in a burning town walls
// and doors change every turn (as perf_parallel_neutral_test's toggle_door)
void toggle_far_door( int t )
{
    map &here = get_map();
    const tripoint_bub_ms door( 3, 3, 0 );
    for( const tripoint_bub_ms &w : here.points_in_radius( door, 1 ) ) {
        if( w != door && here.ter( w ) != ter_t_brick_wall ) {
            here.ter_set( w, ter_t_brick_wall );
        }
    }
    here.ter_set( door, t % 2 ? ter_t_door_c : ter_t_door_o );
}

// ms of each game::do_turn after `warmup` turns
std::vector<double> run_turns( int warmup, int turns, bool door )
{
    std::vector<double> ms;
    for( int t = 0; t < warmup + turns; ++t ) {
#if defined(CATA_OP_CENSUS)
        // CATA_BENCH_CENSUS_WARMUP=1: count the warm-up turns too (to compare with
        // callgrind, which sees every do_turn)
        static const bool with_warmup = std::getenv( "CATA_BENCH_CENSUS_WARMUP" ) != nullptr;
        if( t == ( with_warmup ? 0 : warmup ) && !census_pending.empty() ) {
            op_census::begin_scene( census_pending );
            census_pending.clear();
        }
#endif
        keep_avatar_alive();
        if( door ) {
            toggle_far_door( t );
        }
        const bench_clock::time_point t0 = bench_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
            // the loop asked for input (test mode throws): the turn is over
        }
        if( t >= warmup ) {
            ms.push_back( ms_since( t0 ) );
        }
    }
    return ms;
}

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


// ---------------------------------------------------------------------------
// long activities next to a stockpile (upstream #47264, #63586)

enum class craft_kind { plain, ups, lift };

// a tool running from the UPS: the UPS conversion mod instead of a battery
item ups_powered( const itype_id &id, bool on )
{
    item it( id );
    it.put_in( item( itype_battery_ups ), pocket_type::MOD );
    if( on ) {
        it.activate();
    }
    return it;
}

// The avatar next to (in the middle of) a 20k stockpile. ups: wears a
// switched-on headlamp and carries a switched-on flashlight, both running from
// a carried UPS, and an angle grinder with the UPS mod. Otherwise the grinder
// has its own battery and nothing is switched on.
void ups_scene( bool ups )
{
    plain_scene();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub();
    stockpile( c, 20000, 6 );
    u.worn.wear_item( u, item( itype_backpack ), false, false );
    if( ups ) {
        item pack( itype_UPS_off );
        item cell( itype_heavy_plus_battery_cell );
        cell.ammo_set( itype_battery );
        pack.put_in( cell, pocket_type::MAGAZINE_WELL );
        u.i_add( pack );
        u.worn.wear_item( u, ups_powered( itype_wearable_light_on, true ), false, false );
        u.i_add( ups_powered( itype_flashlight_on, true ) );
        u.i_add( ups_powered( itype_angle_grinder, false ) );
    } else {
        item grinder( itype_angle_grinder );
        item cell( itype_heavy_battery_cell );
        cell.ammo_set( itype_battery );
        grinder.put_in( cell, pocket_type::MAGAZINE_WELL );
        u.i_add( grinder );
    }
    u.set_stored_kcal( u.get_healthy_kcal() );
}

void keep_crafter_going( avatar &u )
{
    u.set_all_parts_hp_to_max();
    u.set_stamina( u.get_stamina_max() );
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    u.set_focus( 100 );
}

// Runs the craft to the end (at most max_turns); returns 1 if it finished.
// ms: every turn from the first one of the craft.
int craft_scene( craft_kind kind, int max_turns, std::vector<double> &ms )
{
    ups_scene( kind != craft_kind::plain );
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms c = u.pos_bub();
    // the hand tools lie at the far corner of the pile; the 100 kg engine
    // block next to the avatar (crafted on the ground)
    here.add_item( c + point( 6, 6 ), item( itype_hammer ) );
    here.add_item( c + point( 6, 6 ), item( itype_wrench ) );
    here.add_item( c + point::east, item( itype_engine_block_large ) );
    u.set_skill_level( skill_fabrication, 5 );
    u.add_proficiency( proficiency_prof_metalworking, true );
    u.add_proficiency( proficiency_prof_blacksmithing, true );
    u.learn_recipe( &recipe_anvil_scavenged.obj() );
    if( kind == craft_kind::lift ) {
        // lifting help: a jack in the pile and two follower NPCs who can assist
        here.add_item( c + point( -6, 6 ), item( itype_jack ) );
        const point offs[] = { { 0, 2 }, { 0, -2 } };
        for( const point &o : offs ) {
            npc &guy = spawn_npc( ( c + o ).xy(), "test_talker" );
            clear_character( guy, false );
            guy.setpos( here, c + o );
            guy.set_fac( faction_your_followers );
            guy.set_attitude( NPCATT_FOLLOW );
            guy.set_mission( NPC_MISSION_NULL );
            guy.set_skill_level( skill_fabrication, 5 );
        }
    }
    here.build_map_cache( 0, true );
    u.make_craft( recipe_anvil_scavenged, 1 );
    if( std::getenv( "CATA_BENCH_DEBUG" ) ) {
        printf( "craft: activity %s, can_make %d, ups %d kJ\n", u.activity.id().c_str(),
                u.can_make( &recipe_anvil_scavenged.obj(), 1 ) ? 1 : 0,
                static_cast<int>( units::to_kilojoule( u.available_ups() ) ) );
        for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 20 ) ) {
            printf( "  msg: %s\n", m.second.c_str() );
        }
    }
    for( int t = 0; t < max_turns && u.activity; ++t ) {
        keep_crafter_going( u );
        const bench_clock::time_point t0 = bench_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        ms.push_back( ms_since( t0 ) );
    }
    if( std::getenv( "CATA_BENCH_DEBUG" ) ) {
        printf( "end: activity %s, turn %d\n", u.activity.id().c_str(),
                to_turn<int>( calendar::turn ) );
        for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 20 ) ) {
            printf( "  msg: %s\n", m.second.c_str() );
        }
    }
    int done = u.has_amount( itype_anvil_scavenged, 1 ) ? 1 : 0;
    for( const tripoint_bub_ms &p : here.points_in_radius( c, 1 ) ) {
        for( const item &it : here.i_at( p ) ) {
            done += it.typeId() == itype_anvil_scavenged ? 1 : 0;
        }
    }
    return done;
}

// ---------------------------------------------------------------------------
// menus

enum class pile { kinds10, identical, distinct };

item pile_item( pile k, int i )
{
    static const itype_id kinds[] = { itype_2x4, itype_rock, itype_crowbar, itype_jeans, itype_tshirt,
                                      itype_socks, itype_can_beans, itype_scrap, itype_glass_shard,
                                      itype_bottle_plastic
                                    };
    if( k == pile::kinds10 ) {
        return item( kinds[i % 10] );
    }
    item it( itype_welding_rod_steel );
    if( k == pile::distinct ) {
        // a label keeps items from stacking, and names them
        it.set_var( "item_label", "rod " + std::to_string( i ) );
    }
    return it;
}

const std::map<aim_location, std::string> &aim_actions()
{
    static const std::map<aim_location, std::string> m {
        {aim_location::AIM_INVENTORY, "ITEMS_INVENTORY"},
        {aim_location::AIM_WEST, "ITEMS_W"},
        {aim_location::AIM_CENTER, "ITEMS_CE"},
        {aim_location::AIM_EAST, "ITEMS_E"},
        {aim_location::AIM_ALL, "ITEMS_AROUND"},
    };
    return m;
}

// source pane shows sloc, the other dloc (as advanced_inventory_test.cpp)
void init_panes( advanced_inventory &advinv, aim_location sloc, aim_location dloc )
{
    advanced_inventory::side src = advinv.get_src();
    if( advinv.get_pane( src ).get_area() != dloc ) {
        advinv.process_action( aim_actions().at( dloc ) );
    }
    advinv.process_action( "TOGGLE_TAB" );
    src = advinv.get_src();
    if( advinv.get_pane( src ).get_area() != sloc ) {
        advinv.process_action( aim_actions().at( sloc ) );
    }
    advinv.recalc_pane( advanced_inventory::side::left );
    advinv.recalc_pane( advanced_inventory::side::right );
}

// ---------------------------------------------------------------------------
// e-devices with many files (upstream #86566, #89211, #87780)

// A browsed e-device holding `books` e-books (every book type in turn, by id)
// and, if photos > 0, one photo gallery of that many photos.
item efile_device( const itype_id &dev, int books, int photos )
{
    static std::vector<const itype *> kinds;
    if( kinds.empty() ) {
        for( const itype *t : item_controller->all() ) {
            if( t->book ) {
                kinds.push_back( t );
            }
        }
        std::sort( kinds.begin(), kinds.end(), []( const itype * a, const itype * b ) {
            return a->get_id().str() < b->get_id().str();
        } );
    }
    item d( dev, calendar::turn_zero );
    d.set_var( "browsed", "true" );
    int stored = 0;
    for( int i = 0; i < books; ++i ) {
        stored += d.put_in( item( kinds[i % kinds.size()], calendar::turn_zero ),
                            pocket_type::E_FILE_STORAGE ).success() ? 1 : 0;
    }
    REQUIRE( stored == books );
    if( photos > 0 ) {
        item gallery( itype_efile_photos, calendar::turn_zero );
        std::vector<item::extended_photo_def> v( photos );
        for( int i = 0; i < photos; ++i ) {
            v[i].quality = i % 5;
            v[i].name = "photo #" + std::to_string( i );
            v[i].description = "A blurry photo of a street corner, a zombie in the middle "
                               "distance and a burnt-out car. Taken on day " + std::to_string( i % 90 ) + ".";
        }
        gallery.write_extended_photos( v, "CAMERA_EXTENDED_PHOTOS" );
        REQUIRE( d.put_in( gallery, pocket_type::E_FILE_STORAGE ).success() );
    }
    return d;
}

// The avatar wields a laptop with `scale` x 5000 e-books and carries, in a
// backpack, a phone (500 e-books, 20000 photos) and a USB drive (2000 e-books).
// scale 0: the same devices, empty.
void efile_scene( int scale )
{
    plain_scene();
    avatar &u = get_avatar();
    u.wear_item( item( itype_backpack ), false );
    item laptop = efile_device( itype_laptop, 5000 * scale, 0 );
    u.wield( laptop );
    u.i_add( efile_device( itype_smart_phone, 500 * scale, 20000 * scale ) );
    u.i_add( efile_device( itype_usb_drive, 2000 * scale, 0 ) );
    get_map().build_map_cache( 0, true );
}

std::vector<item_location> efile_devices( avatar &u )
{
    std::vector<item_location> res;
    u.visit_items( [&res]( const item_location & loc ) {
        if( loc->is_estorage() ) {
            res.push_back( loc );
        }
        return VisitResponse::NEXT;
    } );
    return res;
}

void learn_all_recipes( avatar &u )
{
    for( const auto &entry : recipe_dict ) {
        u.learn_recipe( &entry.second, true );
    }
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), 10 );
    }
}

// one crafting-menu session (select_crafter_and_crafting_recipe): one query
// cache scope and availability cache, the list rebuilt per tab / keypress
struct crafting_menu_model {
    avatar &u;
    temp_crafting_inventory::query_cache_scope scope;
    std::map<const recipe *, availability> cache;
    // what crafting_ui_impl keeps for the session (filter answers, sort context, the
    // info panel's estimates); every part has a CATA_NO_* switch
    crafting_session_caches session;
    const recipe_subset *available = nullptr;
    recipe_list_data list;

    explicit crafting_menu_model( avatar &who ) : u( who ) {
        u.invalidate_crafting_inventory();
        available = &u.get_group_available_recipes();
    }
    void show( std::vector<const recipe *> picking ) {
        list = build_recipe_list( std::move( picking ), false, false, u, false, nullptr, false, false,
                                  cache, *available, &session );
    }
    void tab( const char *category ) {
        show( recipes_from_cat( *available, crafting_category_id( category ), "CSC_ALL" ).first );
    }
    void filter( const std::string &qry ) {
        const recipe_subset found = session.filter_memo.filter( *available, qry, u, {} );
        show( std::vector<const recipe *>( found.begin(), found.end() ) );
    }
    void frame() {
        if( list.entries.empty() ) {
            return;
        }
        const recipe &r = *list.entries.front();
        if( !r.is_nested() ) {
            ( void )session.expected_time_to_craft( u, r, 1 );
            ( void )session.recipe_success_chance( u, r );
        }
    }
};

} // namespace

TEST_CASE( "bench_noop", "[.][bench]" )
{
    // bench.sh times this whole process: that is the game data load
    SUCCEED();
}

TEST_CASE( "bench_turns", "[.][bench]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const char *turns_env = std::getenv( "CATA_BENCH_TURNS" );
    const int turns = turns_env ? std::max( 1, std::atoi( turns_env ) ) : 60;

    if( wanted( "burning_city_turn" ) ) {
        build_town( 8, true );
        BENCH_CENSUS_SCENE( "burning_city_turn" );
        const std::vector<double> ms = run_turns( 3, turns, true );
        BENCH_CENSUS_END();
        report( "burning_city_turn", median( ms ), "ms per turn",
                "burning town, 8x8 houses, no monsters" );
        report_tail( "burning_city_turn", ms, "burning town" );
    }
    if( wanted( "city_turn" ) ) {
        // perf_parallel_city_turn
        build_town( 8, true );
        rng_set_engine_seed( 4242 );
        const int placed = populate( 200 );
        BENCH_CENSUS_SCENE( "city_turn" );
        const std::vector<double> ms = run_turns( 3, turns, true );
        BENCH_CENSUS_END();
        report( "city_turn", median( ms ), "ms per turn",
                "burning town + " + std::to_string( placed ) + " monsters" );
        report_tail( "city_turn", ms, "burning town + monsters" );
    }
    if( wanted( "fight_turn" ) ) {
        // perf_parallel_fight_turn, without the animation frame count
        override_option anim( "ANIMATIONS", "true" );
        override_option delay( "ANIMATION_DELAY", "0" );
        plain_scene();
        rng_set_engine_seed( 4242 );
        map &here = get_map();
        const tripoint_bub_ms c = get_avatar().pos_bub();
        const std::vector<std::string> kinds = { "mon_zombie", "mon_dog", "mon_zombie_fat" };
        int placed = 0;
        for( int i = 0; placed < 60 && i < 4000; ++i ) {
            const int dx = ( i * 37 ) % 81 - 40;
            const int dy = ( i * 53 ) % 81 - 40;
            if( std::max( std::abs( dx ), std::abs( dy ) ) < 15 ) {
                continue;
            }
            const tripoint_bub_ms p = c + point( dx, dy );
            if( !here.passable( p ) || get_creature_tracker().creature_at<Creature>( p, true ) ) {
                continue;
            }
            spawn_test_monster( kinds[placed % kinds.size()], p );
            ++placed;
        }
        for( const tripoint_bub_ms &p : here.points_in_radius( c, 1 ) ) {
            if( p != c && !get_creature_tracker().creature_at<Creature>( p, true ) ) {
                spawn_test_monster( "mon_zombie", p );
            }
        }
        BENCH_CENSUS_SCENE( "fight_turn" );
        const std::vector<double> ms = run_turns( 2, turns, true );
        BENCH_CENSUS_END();
        report( "fight_turn", median( ms ), "ms per turn",
                "avatar surrounded by 8 zombies, 60 more around" );
        report_tail( "fight_turn", ms, "fight" );
    }
    if( wanted( "quiet_town_turn" ) || wanted( "wait_8h_wall" ) ) {
        build_town( 8, false );
        rng_set_engine_seed( 4242 );
        const int placed = populate( 150 );
        wall_in_avatar();
        if( wanted( "quiet_town_turn" ) ) {
            BENCH_CENSUS_SCENE( "quiet_town_turn" );
            const std::vector<double> ms = run_turns( 5, std::max( 40, turns ), false );
            BENCH_CENSUS_END();
            report( "quiet_town_turn", median( ms ), "ms per turn",
                    "quiet town, " + std::to_string( placed ) + " monsters" );
            report_tail( "quiet_town_turn", ms, "quiet town" );
        }
        if( wanted( "wait_8h_wall" ) ) {
            const char *h_env = std::getenv( "CATA_BENCH_WAIT_HOURS" );
            const int hours = h_env ? std::max( 1, std::atoi( h_env ) ) : 8;
            avatar &u = get_avatar();
            u.cancel_activity();
            u.assign_activity( wait_activity_actor( time_duration::from_hours( hours ) ) );
            const time_point start_turn = calendar::turn;
            const time_point end_turn = start_turn + time_duration::from_hours( hours );
            int n = 0;
            std::vector<double> turn_ms;
            turn_ms.reserve( hours * 3600 + 600 );
            BENCH_CENSUS_NOW( "wait_8h" );
            const bench_clock::time_point t0 = bench_clock::now();
            while( calendar::turn < end_turn && n < hours * 3600 + 600 ) {
                // keep the needs flat, but don't restart a finished wait
                u.set_all_parts_hp_to_max();
                u.set_stored_kcal( u.get_healthy_kcal() );
                u.set_thirst( 0 );
                u.set_sleepiness( 0 );
                if( !u.activity ) {
                    u.assign_activity( wait_activity_actor( end_turn - calendar::turn ) );
                }
                const bench_clock::time_point tt = bench_clock::now();
                try {
                    g->do_turn();
                } catch( const std::runtime_error & ) {
                }
                turn_ms.push_back( ms_since( tt ) );
                ++n;
            }
            const double wall = ms_since( t0 );
            BENCH_CENSUS_END();
            report( "wait_8h_wall", wall / 1000.0, "s", std::to_string( hours ) +
                    " hours of waiting in the quiet town (wall time)" );
            report( "wait_8h_turn", wall / std::max( 1, n ), "ms per turn",
                    std::to_string( hours ) + " hours of waiting: mean per turn" );
            report_tail( "wait_8h_turn", turn_ms, std::to_string( hours ) + " hours of waiting" );
        }
    }
    if( wanted( "pulp_200_wall" ) ) {
        plain_scene();
        avatar &u = get_avatar();
        u.set_wielded_item( item( itype_hammer_sledge ) );
        u.set_skill_level( skill_survival, 4 );
        u.set_stored_kcal( 120000 );
        map &here = get_map();
        const tripoint_bub_ms pile_pos = u.pos_bub() + tripoint::east;
        for( int i = 0; i < 200; ++i ) {
            monster &zed = spawn_test_monster( "mon_zombie", pile_pos, true );
            zed.die( &here, nullptr );
            g->cleanup_dead();
        }
        u.assign_activity( pulp_activity_actor( here.get_abs( pile_pos ) ) );
        int n = 0;
        std::vector<double> turn_ms;
        BENCH_CENSUS_NOW( "pulp_200" );
        const bench_clock::time_point t0 = bench_clock::now();
        while( u.activity && n < 50000 ) {
            u.set_stamina( u.get_stamina_max() );
            u.set_stored_kcal( 120000 );
            u.set_thirst( 0 );
            u.set_sleepiness( 0 );
            ++n;
            const bench_clock::time_point tt = bench_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
                turn_ms.push_back( ms_since( tt ) );
                break;
            }
            turn_ms.push_back( ms_since( tt ) );
        }
        const double wall = ms_since( t0 );
        BENCH_CENSUS_END();
        int left = 0;
        for( const item &it : here.i_at( pile_pos ) ) {
            left += it.is_corpse() && it.can_revive() ? 1 : 0;
        }
        report( "pulp_200_wall", wall / 1000.0, "s", "pulp a pile of 200 killed zombies, start to finish" );
        report( "pulp_200_turns", n, "turns", "pulp 200 corpses: game turns taken" );
        report_tail( "pulp_200_turn", turn_ms, "pulp 200 corpses" );
        CHECK( left == 0 );
    }
    if( wanted( "npc_hungry_20k_turn" ) ) {
        plain_scene();
        map &here = get_map();
        const tripoint_bub_ms c = get_avatar().pos_bub();
        stockpile( c, 20000, 6 );
        const point offs[] = { { 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 }, { 2, 2 }, { -2, -2 }, { 2, -2 }, { -2, 2 } };
        std::vector<npc *> crafters;
        for( const point &o : offs ) {
            const tripoint_bub_ms spot = c + o;
            npc &guy = spawn_npc( spot.xy(), "test_talker" );
            // empty stomach: hungry, so the NPC looks over the stockpile for food
            clear_character( guy, true );
            guy.setpos( here, spot );
            guy.set_fac( faction_your_followers );
            guy.set_attitude( NPCATT_FOLLOW );
            guy.set_mission( NPC_MISSION_NULL );
            guy.set_skill_level( skill_fabrication, 4 );
            guy.set_skill_level( skill_melee, 2 );
            guy.learn_recipe( &recipe_cudgel.obj() );
            guy.worn.wear_item( guy, item( itype_backpack ), false, false );
            guy.i_add( item( itype_2x4 ) );
            here.add_item( spot + point::north, item( itype_knife_hunting ) );
            crafters.push_back( &guy );
        }
        here.build_map_cache( 0, true );
        for( npc *guy : crafters ) {
            guy->make_craft( recipe_cudgel, 1 );
        }
        avatar &u = get_avatar();
        u.assign_activity( wait_activity_actor( 1_hours ) );
        std::vector<double> ms;
        for( int t = 0; t < std::max( 60, turns ); ++t ) {
            if( !u.activity ) {
                u.assign_activity( wait_activity_actor( 1_hours ) );
            }
            const bench_clock::time_point t0 = bench_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            ms.push_back( ms_since( t0 ) );
        }
        report( "npc_hungry_20k_turn", mean( ms ), "ms per turn",
                "8 hungry NPCs crafting next to a 20k stockpile (mean)" );
        report_tail( "npc_hungry_20k_turn", ms, "8 hungry NPCs at 20k" );
    }
    if( wanted( "npc_fight_turn" ) ) {
        // upstream #85552 (armed followers in combat), #77406 (npc::move ->
        // regen_ai_cache): 6 armed followers, 40 zombies closing in
        plain_scene();
        map &here = get_map();
        const tripoint_bub_ms c = get_avatar().pos_bub();
        const point offs[] = { { 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 }, { 2, 2 }, { -2, -2 } };
        for( const point &o : offs ) {
            const tripoint_bub_ms spot = c + o;
            npc &guy = spawn_npc( spot.xy(), "test_talker" );
            clear_character( guy, true );
            guy.setpos( here, spot );
            guy.set_fac( faction_your_followers );
            guy.set_attitude( NPCATT_FOLLOW );
            guy.set_mission( NPC_MISSION_NULL );
            guy.set_skill_level( skill_melee, 4 );
            guy.worn.wear_item( guy, item( itype_backpack ), false, false );
            guy.set_wielded_item( item( itype_crowbar ) );
            guy.i_add( item( itype_knife_hunting ) );
            guy.i_add( item( itype_hammer_sledge ) );
        }
        rng_set_engine_seed( 4242 );
        int placed = 0;
        for( int i = 0; placed < 40 && i < 4000; ++i ) {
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
        std::vector<double> ms;
        BENCH_CENSUS_NOW( "npc_fight_turn" );
        // the melee is in full swing only after ~100 turns: time 300 at least
        for( int t = 0; t < 3 + std::max( 300, turns ); ++t ) {
            keep_avatar_alive();
            // look them up every turn: one can still die within a turn
            for( npc &guy : g->all_npcs() ) {
                guy.set_all_parts_hp_to_max();
                guy.set_stamina( guy.get_stamina_max() );
            }
            const bench_clock::time_point t0 = bench_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            if( t >= 3 ) {
                ms.push_back( ms_since( t0 ) );
            }
        }
        int left = 0;
        for( monster &m : g->all_monsters() ) {
            left += m.is_dead() ? 0 : 1;
        }
        BENCH_CENSUS_END();
        int alive = 0;
        for( npc &guy : g->all_npcs() ) {
            alive += guy.is_dead() ? 0 : 1;
        }
        report( "npc_fight_npcs_left", alive, "NPCs",
                "armed followers fighting: followers alive at the end, of 6" );
        report( "npc_fight_zombies_left", left, "monsters",
                "armed followers fighting: zombies still alive after the timed turns" );
        report( "npc_fight_turn", median( ms ), "ms per turn",
                "6 armed follower NPCs, " + std::to_string( placed ) + " zombies closing in" );
        report_tail( "npc_fight_turn", ms, "armed followers fighting" );
    }
    if( wanted( "npc_catchup_load" ) ) {
        // upstream #77406 (npc::move -> regen_ai_cache thousands of times when
        // NPCs load after a long absence), #67505, #88869: 6 followers told to
        // chop 120 trees (a zone job, so on_load grants them the missed moves),
        // unloaded, 12 hours pass, loaded back. Times the load and the first 20
        // turns after it; the first turn spends the pile. (After 2 days or more
        // they load exhausted and fall asleep at once: no pile is spent.)
        plain_scene();
        map &here = get_map();
        avatar &u = get_avatar();
        const tripoint_bub_ms c = u.pos_bub();
        zone_manager &mgr = zone_manager::get_manager();
        for( int i = 0; i < 120; ++i ) {
            const tripoint_bub_ms p = c + point( 6 + 2 * ( i % 12 ), -15 + 3 * ( i / 12 ) );
            here.ter_set( p, ter_t_tree );
            mgr.add( "chop", zone_type_CHOP_TREES, faction_your_followers, false, true,
                     here.get_abs( p ), here.get_abs( p ), nullptr, true );
        }
        mgr.cache_data();
        std::vector<npc *> crew;
        for( int i = 0; i < 6; ++i ) {
            const tripoint_bub_ms spot = c + point( 3 + i, 1 );
            npc &guy = spawn_npc( spot.xy(), "test_talker" );
            clear_character( guy, true );
            guy.setpos( here, spot );
            guy.set_fac( faction_your_followers );
            guy.set_attitude( NPCATT_FOLLOW );
            guy.set_mission( NPC_MISSION_NULL );
            guy.set_hunger( 0 );
            guy.set_thirst( 0 );
            guy.set_stored_kcal( guy.get_healthy_kcal() );
            guy.worn.wear_item( guy, item( itype_backpack ), false, false );
            guy.set_skill_level( skill_fabrication, 4 );
            guy.i_add( item( itype_ax ) );
            guy.i_add( item( itype_can_beans ) );
            guy.i_add( item( itype_bottle_plastic ) );
            crew.push_back( &guy );
        }
        here.build_map_cache( 0, true );
        rng_set_engine_seed( 4242 );
        for( npc *guy : crew ) {
            talk_function::do_chop_trees( *guy );
        }
        // a few turns on the job, then everyone leaves the bubble for 12 hours
        for( int t = 0; t < 5; ++t ) {
            keep_avatar_alive();
            g->do_turn();
        }
        bench_compat::unload_npcs();
        calendar::turn += 12_hours;
        keep_avatar_alive();
        std::vector<double> ms;
        const bench_clock::time_point t_load = bench_clock::now();
        g->load_npcs();
        const double load_ms = ms_since( t_load );
        // rested and fed, as a camp crew back from a meal: they spend the pile
        // on the job instead of going to sleep
        for( npc &guy : g->all_npcs() ) {
            guy.set_hunger( 0 );
            guy.set_thirst( 0 );
            guy.set_sleepiness( 0 );
            guy.set_stored_kcal( guy.get_healthy_kcal() );
        }
        for( int t = 0; t < 20; ++t ) {
            keep_avatar_alive();
            const bench_clock::time_point t0 = bench_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            ms.push_back( ms_since( t0 ) );
        }
        int chopped = 0;
        for( int i = 0; i < 120; ++i ) {
            const tripoint_bub_ms p = c + point( 6 + 2 * ( i % 12 ), -15 + 3 * ( i / 12 ) );
            chopped += here.ter( p ) == ter_t_tree ? 0 : 1;
        }
        report( "npc_catchup_trees", chopped, "trees",
                "catch-up: trees chopped (of 120) once the followers have caught up" );
        report( "npc_catchup_onload", load_ms, "ms",
                "catch-up: game::load_npcs() for 6 followers 12 hours later (on_load)" );
        report( "npc_catchup_load", load_ms + std::accumulate( ms.begin(), ms.end(), 0.0 ), "ms",
                "6 tree-chopping followers loaded 12 hours later: load + first 20 turns" );
        ms.insert( ms.begin(), load_ms );
        report_tail( "npc_catchup_load", ms, "catch-up load and first 20 turns" );
        clear_npcs();
        mgr.clear();
    }
    if( wanted( "npc_sleep_turn" ) ) {
        // upstream #85342: sleeping near busy followers. 6 tired followers,
        // allowed to sleep, a few beds and a 5k mixed stockpile in reach;
        // the avatar falls asleep. 600 turns (10 minutes) timed.
        plain_scene();
        map &here = get_map();
        avatar &u = get_avatar();
        const tripoint_bub_ms c = u.pos_bub();
        for( int i = 0; i < 3; ++i ) {
            here.furn_set( c + point( -6 + 3 * i, 6 ), furn_f_bed );
        }
        stockpile( c + point( 8, -8 ), 5000, 4 );
        here.add_item( c + point( 4, 6 ), item( itype_pillow ) );
        here.add_item( c + point( 5, 6 ), item( itype_blanket ) );
        for( int i = 0; i < 6; ++i ) {
            const tripoint_bub_ms spot = c + point( -3 + i, 2 );
            npc &guy = spawn_npc( spot.xy(), "test_talker" );
            clear_character( guy, true );
            guy.setpos( here, spot );
            guy.set_fac( faction_your_followers );
            guy.set_attitude( NPCATT_FOLLOW );
            guy.set_mission( NPC_MISSION_NULL );
            guy.rules.set_flag( ally_rule::allow_sleep );
            guy.set_hunger( 0 );
            guy.set_thirst( 0 );
            guy.set_stored_kcal( guy.get_healthy_kcal() );
            guy.set_sleepiness( 350 + 20 * i );
            guy.worn.wear_item( guy, item( itype_backpack ), false, false );
            guy.i_add( item( itype_can_beans ) );
        }
        here.build_map_cache( 0, true );
        rng_set_engine_seed( 4242 );
        std::vector<double> ms;
        u.add_effect( effect_lying_down, 1_hours );
        u.add_effect( effect_sleep, 1_hours );
        for( int t = 0; t < 600; ++t ) {
            u.set_all_parts_hp_to_max();
            u.set_stored_kcal( u.get_healthy_kcal() );
            u.set_thirst( 0 );
            if( !u.has_effect( effect_sleep ) ) {
                u.add_effect( effect_lying_down, 1_hours );
                u.add_effect( effect_sleep, 1_hours );
            }
            const bench_clock::time_point t0 = bench_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            ms.push_back( ms_since( t0 ) );
        }
        int asleep = 0;
        for( npc &guy : g->all_npcs() ) {
            asleep += guy.has_effect( effect_sleep ) ? 1 : 0;
        }
        u.remove_effect( effect_sleep );
        u.remove_effect( effect_lying_down );
        report( "npc_sleep_asleep", asleep, "NPCs",
                "sleeping followers: followers asleep after 10 minutes, of 6" );
        report( "npc_sleep_turn", median( ms ), "ms per turn",
                "6 tired followers settling while the avatar sleeps; beds, 5k stockpile" );
        report_tail( "npc_sleep_turn", ms, "sleeping followers" );
        clear_npcs();
    }
    for( const int scale : {
             1, 0
         } ) {
        const char *id = scale ? "efile_turn" : "efile_turn_empty";
        if( !wanted( id ) ) {
            continue;
        }
        // upstream #86566: devices full of e-books and photos make every turn
        // slow; the sidebar rebuilds the wielded item's name each turn. One
        // game turn plus the sidebar's "wielding" line, as a real turn draws it.
        // efile_turn_empty: the same devices with no files.
        efile_scene( scale );
        avatar &u = get_avatar();
        widget wielding = widget_id( "wielding_desc" ).obj();
        std::vector<double> ms;
        std::string line;
        for( int t = 0; t < 3 + turns; ++t ) {
            keep_avatar_alive();
            const bench_clock::time_point t0 = bench_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            line = wielding.layout( u, 60 );
            if( t >= 3 ) {
                ms.push_back( ms_since( t0 ) );
            }
        }
        report( id, median( ms ), "ms per turn", scale ?
                "turn + sidebar, laptop (5k e-books) wielded, phone (20k photos) and USB drive carried" :
                "turn + sidebar, the same devices empty" );
        report_tail( id, ms, scale ? "e-devices with files" : "empty e-devices" );
    }
    if( wanted( "efile_copy_turn" ) || wanted( "efile_copy_start" ) ) {
        // upstream #87780, #89211: copying 5k e-books from the laptop to the
        // USB drive. efile_copy_start: assigning and starting the activity
        // (it sums every file's transfer time); efile_copy_turn: game turns
        // while the copy runs.
        efile_scene( 1 );
        avatar &u = get_avatar();
        item_location laptop = u.get_wielded_item();
        item_location usb;
        for( const item_location &d : efile_devices( u ) ) {
            if( d->typeId() == itype_usb_drive ) {
                usb = d;
            }
        }
        REQUIRE( usb );
        std::vector<item_location> files;
        for( item *f : laptop->efiles() ) {
            files.emplace_back( laptop, f );
        }
        laptop->ammo_set( itype_battery, 200 );
        const bench_clock::time_point t0 = bench_clock::now();
        u.assign_activity( efile_activity_actor( laptop, { usb }, files, EF_COPY_FROM_THIS,
                           COMBO_NONE ) );
        const double start_ms = ms_since( t0 );
        if( wanted( "efile_copy_start" ) ) {
            report( "efile_copy_start", start_ms, "ms", "start copying 5k e-books, laptop to USB drive" );
        }
        if( wanted( "efile_copy_turn" ) ) {
            std::vector<double> ms;
            for( int t = 0; t < 3 + turns * 4 && u.activity; ++t ) {
                keep_avatar_alive();
                laptop->ammo_set( itype_battery, 200 );
                const bench_clock::time_point t1 = bench_clock::now();
                try {
                    g->do_turn();
                } catch( const std::runtime_error & ) {
                }
                if( t >= 3 ) {
                    ms.push_back( ms_since( t1 ) );
                }
            }
            REQUIRE( ms.size() > 10 );
            report( "efile_copy_turn", median( ms ), "ms per turn",
                    "turn while copying 5k e-books, laptop to USB drive" );
            report_tail( "efile_copy_turn", ms, "copying e-files" );
        }
        u.cancel_activity();
    }
    for( const bool bags : {
             false, true
         } ) {
        if( !wanted( bags ? "autopickup_step_bags" : "autopickup_step" ) ) {
            continue;
        }
        // upstream #38340, #84569, #78922: autopickup when walking past piles.
        // A 20k mixed stockpile (about 118 items a tile), auto-pickup and
        // adjacent pickup on, one rule that matches nothing in the pile, so
        // every item is checked and nothing is picked up. Times
        // Pickup::autopickup() as game::walk_move calls it after a step.
        override_option ap( "AUTO_PICKUP", "true" );
        override_option ap_adj( "AUTO_PICKUP_ADJACENT", "true" );
        override_option ap_safe( "AUTO_PICKUP_SAFEMODE", "false" );
        plain_scene();
        avatar &u = get_avatar();
        const tripoint_bub_ms c = u.pos_bub();
        if( bags ) {
            // the same 20k items, packed five to a backpack (4k backpacks):
            // auto-pickup opens every non-empty container
            const itype_id kinds[] = { itype_rock, itype_socks, itype_can_beans, itype_tshirt,
                                       itype_scrap
                                     };
            for( int i = 0; i < 4000; ++i ) {
                item bag( itype_backpack );
                for( int k = 0; k < 5; ++k ) {
                    bag.put_in( item( kinds[( i + k ) % 5] ), pocket_type::CONTAINER );
                }
                get_map().add_item( c + tripoint( i % 13 - 6, ( i / 13 ) % 13 - 6, 0 ), bag );
            }
        } else {
            stockpile( c, 20000, 6 );
        }
        const item rule_item( itype_knife_hunting );
        get_auto_pickup().clear_character_rules();
        get_auto_pickup().add_rule( &rule_item, true );
        get_map().build_map_cache( 0, true );
        std::vector<double> ms;
        // walk the avatar along the middle row of the pile, edge to edge
        for( int rep = 0; rep < 4; ++rep ) {
            for( int dx = -6; dx <= 6; ++dx ) {
                u.setpos( get_map(), c + point( dx, 0 ) );
                const bench_clock::time_point t0 = bench_clock::now();
                Pickup::autopickup( u.pos_bub() );
                ms.push_back( ms_since( t0 ) );
                u.cancel_activity();
            }
        }
        u.setpos( get_map(), c );
        get_auto_pickup().clear_character_rules();
        const char *id = bags ? "autopickup_step_bags" : "autopickup_step";
        report( id, median( ms ), "ms per step", bags ?
                "auto-pickup check per step, 20k items packed in 4k backpacks (3x3 tiles)" :
                "auto-pickup check per step through a 20k mixed stockpile (3x3 tiles)" );
        report_tail( id, ms, "auto-pickup per step" );
    }
    // upstream #47264, #63586: a long craft next to a 20k stockpile, plain;
    // with switched-on UPS-powered items; and heavy with lifting help
    const struct {
        const char *id;
        craft_kind kind;
        const char *label;
    } crafts[] = {
        { "craft_20k_turn", craft_kind::plain, "crafting a scavenged anvil next to a 20k stockpile" },
        { "craft_ups_20k_turn", craft_kind::ups, "the same craft, UPS carried, headlamp and flashlight on from it, grinder on the UPS" },
        { "craft_lift_20k_turn", craft_kind::lift, "the same with UPS items, a jack in the pile and 2 assisting NPCs" },
    };
    for( const auto &cs : crafts ) {
        if( !wanted( cs.id ) ) {
            continue;
        }
        std::vector<double> ms;
        const int done = craft_scene( cs.kind, 60000, ms );
        const std::string base( cs.id );
        const std::string wall = base.substr( 0, base.size() - 5 ) + "_wall";
        report( wall.c_str(), std::accumulate( ms.begin(), ms.end(), 0.0 ) / 1000.0, "s",
                std::string( cs.label ) + ": the whole craft (wall time)" );
        report( ( base + "s" ).c_str(), ms.size(), "turns", "game turns the craft took" );
        report( cs.id, mean( ms ), "ms per turn", std::string( cs.label ) + " (mean)" );
        report_tail( cs.id, ms, cs.label );
        CHECK( done == 1 );
    }
    if( wanted( "wait_ups_20k_turn" ) ) {
        // upstream #47264: waiting (reading, sleeping) with switched-on UPS items
        ups_scene( true );
        avatar &u = get_avatar();
        u.assign_activity( wait_activity_actor( 2_hours ) );
        std::vector<double> ms;
        for( int t = 0; t < 3 + std::max( 300, turns ); ++t ) {
            keep_crafter_going( u );
            if( !u.activity ) {
                u.assign_activity( wait_activity_actor( 2_hours ) );
            }
            const bench_clock::time_point t0 = bench_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            if( t >= 3 ) {
                ms.push_back( ms_since( t0 ) );
            }
        }
        report( "wait_ups_20k_turn", median( ms ), "ms per turn",
                "waiting next to a 20k stockpile, headlamp and flashlight on from a UPS" );
        report_tail( "wait_ups_20k_turn", ms, "waiting with UPS items on" );
    }
}

TEST_CASE( "bench_menus", "[.][bench]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int n = 16000;
    if( wanted( "craft_menu_open" ) || wanted( "craft_menu_tab" ) ||
        wanted( "craft_menu_filter_key" ) ) {
        plain_scene();
        avatar &u = get_avatar();
        learn_all_recipes( u );
        // salt spread over the 3x3 tiles around the avatar (issue #87034)
        map &here = get_map();
        for( int i = 0; i < n; ++i ) {
            here.add_item( u.pos_bub() + tripoint( i % 3 - 1, ( i / 3 ) % 3 - 1, 0 ),
                           item( itype_seasoning_salt ) );
        }
        here.build_map_cache( 0, true );
        if( wanted( "craft_menu_open" ) ) {
            report( "craft_menu_open", time_op( [&]() {
                crafting_menu_model m( u );
                m.tab( "CC_FOOD" );
                m.frame();
            }, 500.0, 5 ), "ms", "crafting menu open (FOOD tab), 16k salt nearby" );
        }
        crafting_menu_model m( u );
        m.tab( "CC_FOOD" );
        if( wanted( "craft_menu_tab" ) ) {
            int i = 0;
            report( "craft_menu_tab", time_op( [&]() {
                m.tab( ( i++ % 2 ) ? "CC_FOOD" : "CC_ARMOR" );
                m.frame();
            }, 500.0, 10 ), "ms", "crafting menu tab switch, 16k salt nearby" );
        }
        if( wanted( "craft_menu_filter_key" ) ) {
            const char *keys[] = { "s", "sa", "sal", "salt" };
            int i = 0;
            report( "craft_menu_filter_key", time_op( [&]() {
                m.filter( keys[i++ % 4] );
                m.frame();
            }, 500.0, 12 ), "ms", "crafting menu filter, one keypress, 16k salt nearby" );
        }
    }
    if( wanted( "efile_inventory_open" ) || wanted( "efile_read_list" ) ||
        wanted( "efile_examine" ) || wanted( "efile_names" ) || wanted( "efile_info" ) ||
        wanted( "efile_info_known" ) || wanted( "efile_crafting_inv" ) ||
        wanted( "efile_craft_menu_open" ) ) {
        // upstream #86566, #89211: menus with e-devices holding many files
        efile_scene( 1 );
        avatar &u = get_avatar();
        if( wanted( "efile_inventory_open" ) ) {
            report( "efile_inventory_open", time_op( [&]() {
                inventory_pick_selector inv_s( u, inventory_selector_preset() );
                inv_s.add_character_items( u );
                inv_s.add_nearby_items( 1 );
            } ), "ms", "inventory list build, 3 e-devices with 7.5k e-books and 20k photos" );
        }
        if( wanted( "efile_read_list" ) ) {
            report( "efile_read_list", time_op( [&]() {
                inventory_pick_selector inv_s( u, inventory_selector_preset() );
                inv_s.add_character_items( u, true );
                inv_s.add_nearby_items( 1, true );
            } ), "ms", "inventory list build with the e-files listed (read menu), 7.5k e-books" );
        }
        if( wanted( "efile_examine" ) ) {
            item_location laptop = u.get_wielded_item();
            report( "efile_examine", time_op( [&]() {
                inventory_examiner ex( u, laptop );
                ex.add_contained_items( laptop );
            } ), "ms", "examine a laptop holding 5k e-books" );
        }
        if( wanted( "efile_info" ) || wanted( "efile_info_known" ) ) {
            // the item info screen of the laptop (examine, inventory preview)
            item_location laptop = u.get_wielded_item();
            if( wanted( "efile_info" ) ) {
                report( "efile_info", time_op( [&]() {
                    std::vector<iteminfo> info;
                    static_cast<void>( laptop->info( true, info ) );
                }, 200.0, 20 ), "ms", "item info of a laptop holding 5k e-books, no recipes known" );
            }
            if( wanted( "efile_info_known" ) ) {
                learn_all_recipes( u );
                report( "efile_info_known", time_op( [&]() {
                    std::vector<iteminfo> info;
                    static_cast<void>( laptop->info( true, info ) );
                }, 200.0, 20 ), "ms", "item info of a laptop holding 5k e-books, all recipes known" );
            }
        }
        if( wanted( "efile_crafting_inv" ) ) {
            // the crafting inventory copies each carried item that holds nothing
            // in a container pocket, e-devices with all their files included
            report( "efile_crafting_inv", time_op( [&]() {
                u.invalidate_crafting_inventory();
                static_cast<void>( u.crafting_inventory() );
            } ), "ms", "crafting inventory rebuild, 3 e-devices with 7.5k e-books and 20k photos" );
        }
        if( wanted( "efile_craft_menu_open" ) ) {
            report( "efile_craft_menu_open", time_op( [&]() {
                u.invalidate_crafting_inventory();
                crafting_menu_model m( u );
                m.tab( "CC_FOOD" );
                m.frame();
            }, 500.0, 5 ), "ms", "crafting menu open (FOOD tab), 3 e-devices with 7.5k e-books" );
        }
        if( wanted( "efile_names" ) ) {
            const std::vector<item_location> devs = efile_devices( u );
            REQUIRE( devs.size() == 3 );
            report( "efile_names", time_op( [&]() {
                for( const item_location &d : devs ) {
                    static_cast<void>( d->tname() );
                    static_cast<void>( d->display_name() );
                }
            }, 200.0, 200 ), "ms", "tname + display_name of the 3 e-devices" );
        }
    }
    if( wanted( "efile_name_mixed" ) ) {
        // a laptop that collected files from many found devices: 2500 e-books and
        // 2500 junk files, no kind in the majority
        item laptop = efile_device( itype_laptop, 2500, 0 );
        for( int i = 0; i < 2500; ++i ) {
            REQUIRE( laptop.put_in( item( itype_efile_junk ), pocket_type::E_FILE_STORAGE ).success() );
        }
        report( "efile_name_mixed", time_op( [&]() {
            static_cast<void>( laptop.tname() );
        }, 200.0, 200 ), "ms", "tname of a laptop with 2.5k e-books and 2.5k junk files" );
    }
    if( wanted( "aim_tile_16k" ) || wanted( "aim_sort_16k" ) ) {
        plain_scene();
        map &here = get_map();
        for( int i = 0; i < n; ++i ) {
            here.add_item( get_avatar().pos_bub() + tripoint::east, pile_item( pile::kinds10, i ) );
        }
        advanced_inventory advinv;
        advinv.init();
        init_panes( advinv, AIM_EAST, AIM_WEST );
        advanced_inventory_pane &spane = advinv.get_pane( advinv.get_src() );
        if( wanted( "aim_tile_16k" ) ) {
            report( "aim_tile_16k", time_op( [&]() {
                advinv.recalc_pane( advinv.get_src() );
            } ), "ms", "AIM open one tile, 16k items of 10 kinds" );
        }
        if( wanted( "aim_sort_16k" ) ) {
            report( "aim_sort_16k", time_op( [&]() {
                spane.sortby = SORTBY_NAME;
                advinv.recalc_pane( advinv.get_src() );
                spane.sortby = SORTBY_NONE;
            } ), "ms", "AIM 's' sort by name, 16k items of 10 kinds" );
        }
    }
    if( wanted( "aim_9tiles_16k" ) ) {
        plain_scene();
        map &here = get_map();
        const tripoint_bub_ms c = get_avatar().pos_bub();
        for( int i = 0; i < n; ++i ) {
            here.add_item( c + tripoint( i % 3 - 1, ( i / 3 ) % 3 - 1, 0 ), pile_item( pile::kinds10, i ) );
        }
        advanced_inventory advinv;
        advinv.init();
        init_panes( advinv, AIM_ALL, AIM_INVENTORY );
        report( "aim_9tiles_16k", time_op( [&]() {
            advinv.recalc_pane( advinv.get_src() );
        } ), "ms", "AIM open all 9 tiles, 16k items of 10 kinds" );
    }
    if( wanted( "examine_16k" ) ) {
        plain_scene();
        map &here = get_map();
        const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
        item &bag = here.add_item( p, item( itype_debug_backpack ) );
        int stored = 0;
        for( int i = 0; i < n; ++i ) {
            stored += bag.put_in( pile_item( pile::identical, i ), pocket_type::CONTAINER ).success() ? 1 : 0;
        }
        REQUIRE( stored == n );
        item_location loc( map_cursor( here.get_abs( p ) ), &bag );
        report( "examine_16k", time_op( [&]() {
            inventory_examiner ex( get_avatar(), loc );
            ex.add_contained_items( loc );
        } ), "ms", "examine a container holding 16k identical items" );
    }
    for( const pile k : {
             pile::identical, pile::distinct
         } ) {
        const char *id = k == pile::identical ? "pickup_16k_identical" : "pickup_16k_distinct";
        if( !wanted( id ) ) {
            continue;
        }
        plain_scene();
        map &here = get_map();
        const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
        for( int i = 0; i < n; ++i ) {
            here.add_item( p, pile_item( k, i ) );
        }
        report( id, time_op( [&]() {
            pickup_selector ps( get_avatar() );
            ps.add_map_items( p );
        } ), "ms", std::string( "pickup menu, 16k " ) +
        ( k == pile::identical ? "identical" : "distinct" ) + " items on one tile" );
    }
}

// The save's stats and achievement trackers (upstream #46782: the achievement
// tracker's deserialize was 40% of a 13 s load). A long-played character's
// event log is simulated: 10k recorded events (OMTs entered all over a 160x160
// area, moves over varied terrain, kills of varied monsters); the log is saved
// and then loaded back the way game::unserialize does (stats tracker, then
// achievements tracker).
namespace
{
std::string bench_achievements_saved( std::string &achievements_json )
{
    event_bus b;
    stats_tracker s;
    b.subscribe( &s );
    achievements_tracker a( s, []( const achievement *, bool ) {}, []( const achievement *, bool ) {},
                            true );
    b.subscribe( &a );
    const character_id u_id = get_player_character().getID();
    const time_point turn_before = calendar::turn;
    calendar::turn = calendar::start_of_game;
    b.send<event_type::game_start>( "bench" );
    b.send<event_type::game_avatar_new>( true, false, u_id, "Bench", "CUSTOM_PROFESSION" );

    std::vector<oter_id> oters;
    for( const char *o : { "field", "forest", "forest_thick", "forest_water", "road_ns",
                           "road_ew", "house_01_north", "s_gas_north", "lake_surface" } ) {
        if( oter_str_id( o ).is_valid() ) {
            oters.emplace_back( o );
        }
    }
    std::vector<ter_id> ters;
    for( const char *t : { "t_grass", "t_dirt", "t_pavement", "t_floor", "t_grass_long",
                           "t_shrub", "t_sidewalk", "t_carpet_red", "t_water_sh", "t_dirtfloor",
                           "t_grass_dead", "t_concrete", "t_thconc_floor", "t_underbrush" } ) {
        if( ter_str_id( t ).is_valid() ) {
            ters.emplace_back( t );
        }
    }
    std::vector<mtype_id> mons;
    for( const char *m : { "mon_zombie", "mon_zombie_fat", "mon_zombie_cop", "mon_zombie_dog",
                           "mon_zombie_brute", "mon_zombie_soldier", "mon_zombie_tough",
                           "mon_zombie_child", "mon_zombie_runner", "mon_dog", "mon_zombie_hulk",
                           "mon_zombie_fireman", "mon_zombie_hazmat", "mon_zombie_rot",
                           "mon_zombie_crawler", "mon_zombie_smoker", "mon_zombie_screecher",
                           "mon_zombie_electric", "mon_zombie_acidic", "mon_boomer" } ) {
        if( mtype_id( m ).is_valid() ) {
            mons.emplace_back( m );
        }
    }
    const move_mode_id walk( "walk" );
    const move_mode_id run( "run" );
    const mtype_id no_mount;
    std::mt19937 rng( 1234 );
    // The first OMT is never entered again, so "return to your roots"
    // (achievement_return_to_first_omt, #46782) is still pending and its
    // watchers are built on every load.
    b.send<event_type::avatar_enters_omt>( tripoint( 500, 500, 0 ), oters[0] );
    tripoint omt( 0, 0, 0 );
    for( int i = 0; i < 10000; ++i ) {
        calendar::turn += 30_minutes;
        switch( i % 3 ) {
            case 0: {
                omt.x = std::clamp( omt.x + static_cast<int>( rng() % 9 ) - 4, -80, 80 );
                omt.y = std::clamp( omt.y + static_cast<int>( rng() % 9 ) - 4, -80, 80 );
                b.send<event_type::avatar_enters_omt>( omt, oters[rng() % oters.size()] );
                break;
            }
            case 1:
                b.send<event_type::avatar_moves>( no_mount, ters[rng() % ters.size()],
                                                  rng() % 4 == 0 ? run : walk, false,
                                                  static_cast<int>( rng() % 3 ) - 1 );
                break;
            default:
                b.send<event_type::character_kills_monster>( u_id, mons[rng() % mons.size()],
                        static_cast<int>( rng() % 20 ) );
                break;
        }
    }
    calendar::turn = turn_before;
    std::ostringstream ach;
    JsonOut ja( ach );
    a.serialize( ja );
    achievements_json = ach.str();
    std::ostringstream st;
    JsonOut js( st );
    s.serialize( js );
    return st.str();
}

void bench_achievements_load()
{
    std::string ach_json;
    const std::string stats_json = bench_achievements_saved( ach_json );
    std::vector<double> stats_ms;
    std::vector<double> ach_ms;
    std::vector<double> total_ms;
    for( int i = 0; i < 21; ++i ) {
        stats_tracker s;
        achievements_tracker a( s, []( const achievement *, bool ) {},
        []( const achievement *, bool ) {}, true );
        const bench_clock::time_point t0 = bench_clock::now();
        s.deserialize( json_loader::from_string( stats_json ).get_object() );
        const double t_stats = ms_since( t0 );
        const bench_clock::time_point t1 = bench_clock::now();
        a.deserialize( json_loader::from_string( ach_json ).get_object() );
        const double t_ach = ms_since( t1 );
        stats_ms.push_back( t_stats );
        ach_ms.push_back( t_ach );
        total_ms.push_back( t_stats + t_ach );
    }
    const std::string label = "load a 10k-event stats log and the achievement tracker";
    report( "achievements_load", median( total_ms ), "ms", label );
    report( "achievements_load.stats", median( stats_ms ), "ms",
            "  of which: stats_tracker::deserialize" );
    report( "achievements_load.tracker", median( ach_ms ), "ms",
            "  of which: achievements_tracker::deserialize" );
    report( "achievements_load.p50", percentile( total_ms, 0.50 ), "ms per load", label + ": p50" );
    report( "achievements_load.p95", percentile( total_ms, 0.95 ), "ms per load", label + ": p95" );
    report( "achievements_load.p99", percentile( total_ms, 0.99 ), "ms per load", label + ": p99" );
    report( "achievements_load.max", *std::max_element( total_ms.begin(), total_ms.end() ),
            "ms per load", label + ": max" );
}
} // namespace

TEST_CASE( "bench_load", "[.][bench]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    if( wanted( "world_load" ) ) {
        // A town with items and monsters, saved; then the reality bubble's
        // submaps are dropped from memory and loaded back from the save.
        build_town( 8, false );
        rng_set_engine_seed( 4242 );
        populate( 150 );
        map &here = get_map();
        stockpile( get_avatar().pos_bub() + tripoint( 20, 0, 0 ), 20000, 6 );
        REQUIRE( g->save() );
        const tripoint_abs_sm origin = here.get_abs_sub();
        std::vector<double> ms;
        for( int i = 0; i < 3; ++i ) {
            const bench_clock::time_point t0 = bench_clock::now();
            MAPBUFFER.clear();
            here.load( origin, true );
            ms.push_back( ms_since( t0 ) );
        }
        report( "world_load", median( ms ), "ms",
                "reload the bubble's submaps from a saved world (town, 20k items)" );
    }
    if( wanted( "achievements_load" ) ) {
        bench_achievements_load();
    }
}

// Effect-on-condition (EOC) cost. Run with and without mods, e.g.
//   ./tests/cata_test bench_eoc
//   ./tests/cata_test --mods=magiclysm,mindovermatter,xedra_evolved bench_eoc
// (tools/perf/EOC.md). The test harness never queues the avatar's recurring EOCs
// (a new game does, in game::start_game), so every scene queues them first.
namespace
{
void queue_recurring_eocs()
{
    avatar &u = get_avatar();
    effect_on_conditions::clear( u );
    effect_on_conditions::load_new_character( u );
}

// CATA_EOC_PROFILE=1: the per-EOC table of the scene just run
void print_eoc_profile( const char *scene )
{
#ifdef BENCH_HAS_EOC_PROFILE
    if( effect_on_conditions::profile_enabled() ) {
        printf( "\nEOC profile, %s:\n%s\n", scene, effect_on_conditions::profile_report().c_str() );
        effect_on_conditions::profile_reset();
    }
#else
    ( void )scene;
#endif
}

void reset_eoc_profile()
{
#ifdef BENCH_HAS_EOC_PROFILE
    if( effect_on_conditions::profile_enabled() ) {
        effect_on_conditions::profile_reset();
    }
#endif
}

int queued_eoc_count()
{
    return static_cast<int>( get_avatar().queued_effect_on_conditions.list.size() +
                             g->queued_global_effect_on_conditions.list.size() );
}
} // namespace

TEST_CASE( "bench_eoc", "[.][bench]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const char *turns_env = std::getenv( "CATA_BENCH_TURNS" );
    const int turns = turns_env ? std::max( 1, std::atoi( turns_env ) ) : 60;
    if( wanted( "eoc_quiet_turn" ) || wanted( "eoc_wait_8h_wall" ) ) {
        build_town( 8, false );
        rng_set_engine_seed( 4242 );
        const int placed = populate( 150 );
        wall_in_avatar();
        queue_recurring_eocs();
        reset_eoc_profile();
        const std::string label = std::to_string( placed ) + " monsters, " +
                                  std::to_string( queued_eoc_count() ) + " queued EOCs";
        if( wanted( "eoc_quiet_turn" ) ) {
            const std::vector<double> ms = run_turns( 5, std::max( 40, turns ), false );
            report( "eoc_quiet_turn", median( ms ), "ms per turn", "quiet town, " + label );
            report_tail( "eoc_quiet_turn", ms, "quiet town with EOCs" );
            print_eoc_profile( "eoc_quiet_turn" );
        }
        if( wanted( "eoc_wait_8h_wall" ) ) {
            const char *h_env = std::getenv( "CATA_BENCH_WAIT_HOURS" );
            const int hours = h_env ? std::max( 1, std::atoi( h_env ) ) : 8;
            avatar &u = get_avatar();
            u.cancel_activity();
            u.assign_activity( wait_activity_actor( time_duration::from_hours( hours ) ) );
            const time_point end_turn = calendar::turn + time_duration::from_hours( hours );
            int n = 0;
            std::vector<double> turn_ms;
            turn_ms.reserve( hours * 3600 + 600 );
            const bench_clock::time_point t0 = bench_clock::now();
            while( calendar::turn < end_turn && n < hours * 3600 + 600 ) {
                u.set_all_parts_hp_to_max();
                u.set_stored_kcal( u.get_healthy_kcal() );
                u.set_thirst( 0 );
                u.set_sleepiness( 0 );
                if( !u.activity ) {
                    u.assign_activity( wait_activity_actor( end_turn - calendar::turn ) );
                }
                const bench_clock::time_point tt = bench_clock::now();
                try {
                    g->do_turn();
                } catch( const std::runtime_error & ) {
                }
                turn_ms.push_back( ms_since( tt ) );
                ++n;
            }
            const double wall = ms_since( t0 );
            report( "eoc_wait_8h_wall", wall / 1000.0, "s", std::to_string( hours ) +
                    " hours of waiting in the quiet town, " + label );
            report( "eoc_wait_8h_turn", wall / std::max( 1, n ), "ms per turn",
                    std::to_string( hours ) + " hours of waiting: mean per turn" );
            report_tail( "eoc_wait_8h_turn", turn_ms, std::to_string( hours ) + " hours of waiting" );
            print_eoc_profile( "eoc_wait_8h_wall" );
        }
    }
    if( wanted( "eoc_walk_step" ) ) {
        // walk east over open fields: every step sends avatar_moves, every 24
        // steps avatar_enters_omt, every 12 a map shift (and mapgen of new ground)
        const char *s_env = std::getenv( "CATA_BENCH_WALK_STEPS" );
        const int steps = s_env ? std::max( 1, std::atoi( s_env ) ) : 240;
        plain_scene();
        rng_set_engine_seed( 4242 );
        avatar &u = get_avatar();
        map &here = get_map();
        {
            // open fields all along the route (no river or lake to stop the walk)
            const tripoint_abs_omt omt0 = u.pos_abs_omt();
            for( int dx = -MAPSIZE; dx <= steps / SEEX / 2 + MAPSIZE; ++dx ) {
                for( int dy = -MAPSIZE; dy <= MAPSIZE; ++dy ) {
                    overmap_buffer.ter_set( tripoint_abs_omt( omt0.x() + dx, omt0.y() + dy, 0 ), oter_field.id() );
                }
            }
        }
        queue_recurring_eocs();
        std::vector<double> ms;
        std::vector<double> shift_ms;
        const int start_omt_x = u.pos_abs_omt().x();
        const bench_clock::time_point t0 = bench_clock::now();
        for( int i = 0; i < steps; ++i ) {
            keep_avatar_alive();
            u.cancel_activity();
            u.set_moves( u.get_speed() );
            const tripoint_abs_sm sm_before = here.get_abs_sub();
            // nothing in the way: mapgen puts trees and shrubs in fields, and
            // wildlife spawns
            const tripoint_bub_ms dest = u.pos_bub( here ) + tripoint_rel_ms::east;
            if( here.has_furn( dest ) ) {
                here.furn_set( dest, furn_str_id::NULL_ID() );
            }
            if( !here.passable( dest ) ) {
                here.ter_set( dest, ter_t_pavement );
            }
            if( Creature *c = get_creature_tracker().creature_at<Creature>( dest, true ) ) {
                if( monster *m = c->as_monster() ) {
                    g->remove_zombie( *m );
                }
            }
            const bench_clock::time_point tt = bench_clock::now();
            avatar_action::move( u, here, tripoint_rel_ms::east );
            // never the input loop (a TILES build has no tile context in tests)
            u.set_moves( 0 );
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            const double dt = ms_since( tt );
            ( here.get_abs_sub() != sm_before ? shift_ms : ms ).push_back( dt );
        }
        const double wall = ms_since( t0 );
        CHECK( u.pos_abs_omt().x() - start_omt_x >= steps / SEEX / 2 - 1 );
        report( "eoc_walk_wall", wall / 1000.0, "s", std::to_string( steps ) +
                " steps east over fields (walk + turn)" );
        report( "eoc_walk_step", median( ms ), "ms per step", "steps without a map shift" );
        report_tail( "eoc_walk_step", ms, "walk, no shift" );
        report( "eoc_walk_shift_step", median( shift_ms ), "ms per step",
                "steps with a map shift (new ground)" );
        report_tail( "eoc_walk_shift_step", shift_ms, "walk, map shift" );
        print_eoc_profile( "eoc_walk_step" );
    }
}

// A digest of the quiet-town wait after CATA_BENCH_DIGEST_HOURS (default 2) hours
// with a fixed seed: every monster's type, position, hp and moves, the
// avatar's needs, the turn and the next random number. Two builds that
// simulate the world identically print the same digest (tools/perf/PERF_WAIT.md).
TEST_CASE( "bench_wait_digest", "[.][bench]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const char *h_env = std::getenv( "CATA_BENCH_DIGEST_HOURS" );
    const int hours = h_env ? std::max( 1, std::atoi( h_env ) ) : 2;
    build_town( 8, false );
    rng_set_engine_seed( 4242 );
    populate( 150 );
    wall_in_avatar();
    avatar &u = get_avatar();
    const time_point end_turn = calendar::turn + time_duration::from_hours( hours );
    u.assign_activity( wait_activity_actor( time_duration::from_hours( hours ) ) );
    while( calendar::turn < end_turn ) {
        u.set_all_parts_hp_to_max();
        u.set_stored_kcal( u.get_healthy_kcal() );
        u.set_thirst( 0 );
        u.set_sleepiness( 0 );
        if( !u.activity ) {
            u.assign_activity( wait_activity_actor( end_turn - calendar::turn ) );
        }
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
    }
    uint64_t h = 1469598103934665603ULL;
    const auto mix = [&h]( uint64_t v ) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    int monsters = 0;
    for( const monster &m : g->all_monsters() ) {
        ++monsters;
        mix( std::hash<std::string>()( m.type->id.str() ) );
        mix( static_cast<uint64_t>( m.pos_abs().x() ) * 1000003ULL + m.pos_abs().y() );
        mix( static_cast<uint64_t>( m.get_hp() ) );
        mix( static_cast<uint64_t>( m.get_moves() + 100000 ) );
    }
    mix( static_cast<uint64_t>( u.get_stamina() ) );
    mix( static_cast<uint64_t>( u.get_hunger() + 1000 ) );
    mix( static_cast<uint64_t>( to_turns<int>( calendar::turn - calendar::turn_zero ) ) );
    mix( static_cast<uint64_t>( rng( 0, 1000000 ) ) );
    printf( "BENCH|wait_digest_%dh|%d|monsters|digest %016llx after %d hours\n", hours, monsters,
            static_cast<unsigned long long>( h ), hours );
    fflush( stdout );
}

#if defined(CATA_OP_CENSUS)
// ---------------------------------------------------------------------------
// Operation census of single player commands (tools/perf/TURN_ANATOMY.md).
// Census builds only. Each command runs in a census command scope: its immediate
// work (the action, a menu) is the "command" stage, then the game runs turns until
// the avatar would be asked for input again; those turns count to the command too.
//   CATA_CENSUS_OUT=dir ./tests/cata_test "census_commands"
//   CATA_CENSUS_COMMANDS=walk_1_step,melee  only those commands
//   CATA_CENSUS_SKIP_8H=1                   leave out the 8-hour wait and the sleep
// Two backdrops: "commands_plain" (an empty field: the command alone) and
// "commands_town" (the quiet town with 150 monsters, the avatar walled into a 3x3
// room as in quiet_town_turn: the command plus a living world).

namespace
{

static const itype_id itype_glock_19( "glock_19" );
static const itype_id itype_novel_western( "novel_western" );
static const efftype_id effect_sleep_census( "sleep" );

bool census_command_wanted( const char *id )
{
    const char *only = std::getenv( "CATA_CENSUS_COMMANDS" );
    if( only == nullptr || *only == '\0' ) {
        return true;
    }
    const std::string list = std::string( "," ) + only + ",";
    return list.find( std::string( "," ) + id + "," ) != std::string::npos;
}

void census_flat_needs()
{
    avatar &u = get_avatar();
    u.set_all_parts_hp_to_max();
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_stamina( u.get_stamina_max() );
}

// Game turns until the avatar would be asked for input again.
int census_until_input( int max_turns, bool sleeping = false )
{
    avatar &u = get_avatar();
    int n = 0;
    while( n < max_turns && ( u.get_moves() <= 0 || u.activity ||
                              ( sleeping && u.has_effect( effect_sleep_census ) ) ) ) {
        census_flat_needs();
        if( !sleeping ) {
            u.set_sleepiness( 0 );
        }
        // the player answers "ignore" to every distraction (a monster in view, noise):
        // in a test the query would cancel the activity
        if( u.activity ) {
            for( int d = 0; d < static_cast<int>( distraction_type::last ); ++d ) {
                u.activity.ignore_distraction( static_cast<distraction_type>( d ) );
            }
        }
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
            // the input loop was reached: the command is over
        }
        ++n;
    }
    return n;
}

// The avatar at full moves, nothing going on, the tiles around clear.
void census_ready( const tripoint_bub_ms &home )
{
    avatar &u = get_avatar();
    map &here = get_map();
    u.cancel_activity();
    // grabs, stuns and downs from the backdrop's monsters would change the command
    u.clear_effects();
    // daylight for every command (crafting and reading need light): forward to
    // the next 9:00 when it's dark
    const time_duration since_midnight = time_past_midnight( calendar::turn );
    if( since_midnight < 8_hours || since_midnight > 16_hours ) {
        set_time( calendar::turn - since_midnight + ( since_midnight < 8_hours ? 0_hours : 24_hours ) +
                  9_hours );
    }
    if( u.pos_bub() != home ) {
        u.setpos( here, home );
    }
    for( const tripoint_bub_ms &p : here.points_in_radius( home, 1 ) ) {
        if( p == home ) {
            continue;
        }
        if( monster *m = get_creature_tracker().creature_at<monster>( p, true ) ) {
            m->die( &here, nullptr );
        }
        here.i_clear( p );
        if( !here.passable( p ) ) {
            here.ter_set( p, ter_t_pavement );
            here.furn_set( p, furn_str_id::NULL_ID() );
        }
    }
    g->cleanup_dead();
    for( const tripoint_bub_ms &p : here.points_in_radius( home, 1 ) ) {
        here.i_clear( p );
    }
    census_flat_needs();
    u.set_sleepiness( 0 );
    u.set_moves( u.get_speed() );
    here.build_map_cache( home.z(), true );
}

// setup runs before the command scope (not counted to the command), action inside it
template<typename Setup, typename Action>
void census_command( const char *id, const tripoint_bub_ms &home, int max_turns, Setup &&setup,
                     Action &&action, bool sleeping = false )
{
    if( !census_command_wanted( id ) ) {
        return;
    }
    census_ready( home );
    setup();
    // let the setup's cache invalidations (spawned monsters, new terrain) settle
    // outside the command: one map cache build, as the previous turn would do
    get_map().build_map_cache( home.z(), true );
    get_avatar().set_moves( get_avatar().get_speed() );
    op_census::begin_command( id );
    action();
    const int turns = census_until_input( max_turns, sleeping );
    op_census::end_command();
    std::printf( "CENSUS|command|%s|%d turns\n", id, turns );
}

void census_run_commands( const std::string &scene, bool town )
{
    avatar &u = get_avatar();
    if( town ) {
        // the quiet town scene: monsters roam, the avatar is walled in (a 3x3 room)
        build_town( 8, false );
        rng_set_engine_seed( 4242 );
        populate( 150 );
        wall_in_avatar();
        // the room is roofed: a headlamp, so crafting and reading have light
        u.worn.wear_item( u, ups_powered( itype_wearable_light_on, true ), false, false );
    } else {
        plain_scene();
        rng_set_engine_seed( 4242 );
    }
    map &here = get_map();
    const tripoint_bub_ms home = u.pos_bub();
    const tripoint_bub_ms east = home + tripoint::east;
    u.set_skill_level( skill_survival, 4 );
    u.set_skill_level( skill_fabrication, 4 );
    u.set_skill_level( skill_melee, 4 );
    u.worn.wear_item( u, item( itype_backpack ), false, false );
    // a few turns so the scene's caches settle
    census_ready( home );
    for( int i = 0; i < 3; ++i ) {
        u.assign_activity( wait_activity_actor( 1_turns ) );
        census_until_input( 5 );
    }

    op_census::begin_scene( scene );

    const auto nothing = []() {};
    census_command( "walk_1_step", home, 50, nothing, [&]() {
        avatar_action::move( u, here, tripoint_rel_ms( 1, 0, 0 ) );
    } );
    census_command( "wait_1_turn", home, 50, nothing, [&]() {
        u.pause();
    } );
    census_command( "wait_1_hour", home, 4000, nothing, [&]() {
        u.assign_activity( wait_activity_actor( 1_hours ) );
    } );
    if( std::getenv( "CATA_CENSUS_SKIP_8H" ) == nullptr ) {
        census_command( "wait_8_hours", home, 30000, nothing, [&]() {
            u.assign_activity( wait_activity_actor( 8_hours ) );
        } );
    }
    census_command( "pulp_1_corpse", home, 2000, [&]() {
        u.set_wielded_item( item( itype_hammer_sledge ) );
        monster &zed = spawn_test_monster( "mon_zombie", east, true );
        zed.die( &here, nullptr );
        g->cleanup_dead();
    }, [&]() {
        u.assign_activity( pulp_activity_actor( here.get_abs( east ) ) );
    } );
    census_command( "melee_attack", home, 50, [&]() {
        u.set_wielded_item( item( itype_crowbar ) );
        spawn_test_monster( "mon_zombie", east, true );
    }, [&]() {
        if( monster *zed = get_creature_tracker().creature_at<monster>( east, true ) ) {
            u.melee_attack( *zed, true );
        }
    } );
    // in the town room the target stands next to the avatar
    const tripoint_bub_ms target = home + tripoint( town ? 1 : 5, 0, 0 );
    census_command( "fire_gun", home, 50, [&]() {
        arm_shooter( u, itype_glock_19 );
        if( !get_creature_tracker().creature_at<monster>( target, true ) && here.passable( target ) ) {
            spawn_test_monster( "mon_zombie", target, true );
        }
    }, [&]() {
        u.fire_gun( target, 1 );
    } );
    // after the gun: remove the target if it lived
    if( monster *m = get_creature_tracker().creature_at<monster>( target, true ) ) {
        m->die( &here, nullptr );
        g->cleanup_dead();
    }
    census_command( "open_door", home, 50, [&]() {
        here.ter_set( east, ter_t_door_c );
    }, [&]() {
        avatar_action::move( u, here, tripoint_rel_ms( 1, 0, 0 ) );
    } );
    census_command( "close_door", home, 50, [&]() {
        here.ter_set( east, ter_t_door_o );
    }, [&]() {
        u.assign_activity( close_tile_activity_actor( east ) );
    } );
    here.ter_set( east, ter_t_pavement );
    const auto pile_4000 = [&]() {
        for( int i = 0; i < 4000; ++i ) {
            here.add_item( east, pile_item( pile::kinds10, i ) );
        }
    };
    census_command( "pickup_from_4000_pile", home, 200, pile_4000, [&]() {
        // the menu as the pickup key builds it, then one item picked up
        pickup_selector ps( u );
        ps.add_map_items( east );
        std::vector<item_location> targets;
        for( item &it : here.i_at( east ) ) {
            targets.emplace_back( map_cursor( here.get_abs( east ) ), &it );
            break;
        }
        u.assign_activity( pickup_activity_actor( targets, { 1 }, u.pos_bub(), false ) );
    } );
    census_command( "open_aim_4000_pile", home, 1, pile_4000, [&]() {
        advanced_inventory advinv;
        advinv.init();
        init_panes( advinv, AIM_EAST, AIM_WEST );
        advinv.recalc_pane( advinv.get_src() );
    } );
    census_command( "open_crafting_menu", home, 1, nothing, [&]() {
        crafting_menu_model m( u );
        m.tab( "CC_WEAPON" );
        m.frame();
    } );
    bool can_craft = false;
    census_command( "craft_cudgel", home, 20000, [&]() {
        u.learn_recipe( &recipe_cudgel.obj() );
        u.remove_weapon();
        u.i_add( item( itype_2x4 ) );
        u.i_add( item( itype_knife_hunting ) );
        u.invalidate_crafting_inventory();
        can_craft = u.can_make( &recipe_cudgel.obj(), 1 );
        if( !can_craft ) {
            std::printf( "CENSUS|command|craft_cudgel|can't make\n" );
        }
    }, [&]() {
        if( can_craft ) {
            u.make_craft( recipe_cudgel, 1 );
        }
    } );
    item_location book;
    census_command( "read_book", home, 20000, [&]() {
        book = u.i_add( item( itype_novel_western ) );
    }, [&]() {
        item_location no_reader;
        u.assign_activity( read_activity_actor( u.time_to_read( *book, u ), book, no_reader, false ) );
    } );
    census_command( "butcher_quick", home, 30000, [&]() {
        u.i_add( item( itype_knife_hunting ) );
        monster &deer = spawn_test_monster( "mon_deer", east, true );
        deer.die( &here, nullptr );
        g->cleanup_dead();
    }, [&]() {
        for( item &it : here.i_at( east ) ) {
            if( it.is_corpse() ) {
                item_location loc( map_cursor( here.get_abs( east ) ), &it );
                butchery_data bd( loc, butcher_type::QUICK );
                u.assign_activity( butchery_activity_actor( bd ) );
                break;
            }
        }
    } );
    if( std::getenv( "CATA_CENSUS_SKIP_8H" ) == nullptr ) {
        census_command( "sleep_8_hours", home, 30000, [&]() {
            u.set_sleepiness( 500 );
        }, [&]() {
            u.fall_asleep( 8_hours );
        }, true );
    }
    op_census::end_scene();
}

} // namespace

TEST_CASE( "census_commands", "[.][census]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    if( std::getenv( "CATA_CENSUS_TOWN_ONLY" ) == nullptr ) {
        census_run_commands( "commands_plain", false );
    }
    if( std::getenv( "CATA_CENSUS_PLAIN_ONLY" ) == nullptr ) {
        census_run_commands( "commands_town", true );
    }
}
#endif // CATA_OP_CENSUS
