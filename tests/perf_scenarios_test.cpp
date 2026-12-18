// Performance scenarios. Hidden from normal test runs ("[.]"); run explicitly, e.g.
//   ./tests/cata_test "[perf]" -d yes
//   ./tests/cata_test "perf_pulp_pile_scaling"
// Each scenario sets up a world state, starts a real activity and then drives the
// real game loop (game::do_turn) so the full per-turn world simulation is measured,
// not just the activity in isolation. Results go to stdout; set CATA_PERF_REPORT_DIR
// to also write the cata_timer breakdown of each scenario to a file there.
//
// Run the binary under `perf record -g` (see tools/perf/) to get function-level data.

#include <algorithm>
#include <cmath>
#include <chrono>
#include <map>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <numeric>
#include <set>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "crafting_gui.h"
#include "crafting_gui_helpers.h"
#include "field.h"
#include "fire.h"
#include "game.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_location.h"
#include "item_lookup_reference.h"
#include "item_pocket.h"
#include "item_wakeup.h"
#include "map.h"
#include "map_helpers.h"
#include "mapbuffer.h"
#include "npc_vision_memo.h"
#include "npc_vision_scene.h"
#include "map_helpers_tests.h"
#include "options_helpers.h"
#include "perf.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "rng.h"
#include "save_accel.h"
#include "skill.h"
#include "temp_crafting_inventory.h"
#include "point.h"
#include "type_id.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_sledge( "hammer_sledge" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_box_medium_wood( "box_medium_wood" );

static const mtype_id mon_zombie( "mon_zombie" );

static const itype_id itype_material_sand( "material_sand" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_socks( "socks" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );

static const ter_str_id ter_t_wall( "t_wall" );
static const furn_str_id furn_f_fireplace( "f_fireplace" );
static const field_type_str_id field_fd_fire( "fd_fire" );

namespace
{

struct turn_stats {
    std::string label;
    int turns = 0;
    bool finished = false;
    double total_ms = 0;
    double mean_ms = 0;
    double p50_ms = 0;
    double p99_ms = 0;
    double max_ms = 0;
    double first_decile_ms = 0;
    double last_decile_ms = 0;
};

double mean_of( std::vector<double>::const_iterator b, std::vector<double>::const_iterator e )
{
    if( b == e ) {
        return 0;
    }
    return std::accumulate( b, e, 0.0 ) / static_cast<double>( e - b );
}

turn_stats summarize( const std::string &label, const std::vector<double> &ms, bool finished )
{
    turn_stats s;
    s.label = label;
    s.turns = static_cast<int>( ms.size() );
    s.finished = finished;
    if( ms.empty() ) {
        return s;
    }
    s.total_ms = std::accumulate( ms.begin(), ms.end(), 0.0 );
    s.mean_ms = s.total_ms / static_cast<double>( ms.size() );
    const size_t decile = std::max<size_t>( 1, ms.size() / 10 );
    s.first_decile_ms = mean_of( ms.begin(), ms.begin() + decile );
    s.last_decile_ms = mean_of( ms.end() - decile, ms.end() );
    std::vector<double> sorted = ms;
    std::sort( sorted.begin(), sorted.end() );
    s.p50_ms = sorted[sorted.size() / 2];
    s.p99_ms = sorted[std::min( sorted.size() - 1, sorted.size() * 99 / 100 )];
    s.max_ms = sorted.back();
    return s;
}

void print_header()
{
    printf( "\n%-44s %6s %4s %10s %8s %8s %8s %8s %9s %9s\n", "scenario", "turns", "done",
            "total ms", "mean", "p50", "p99", "max", "1st 10%", "last 10%" );
}

void print_row( const turn_stats &s )
{
    printf( "%-44s %6d %4s %10.1f %8.3f %8.3f %8.3f %8.3f %9.3f %9.3f\n", s.label.c_str(), s.turns,
            s.finished ? "yes" : "NO", s.total_ms, s.mean_ms, s.p50_ms, s.p99_ms, s.max_ms,
            s.first_decile_ms, s.last_decile_ms );
    fflush( stdout );
}

void write_timer_report( const std::string &label )
{
    const char *pct = std::getenv( "CATA_PERF_MIN_PCT" );
    const std::string report = cata_timer::stats_report( pct ? std::atof( pct ) : 1.0 );
    if( const char *dir = std::getenv( "CATA_PERF_REPORT_DIR" ) ) {
        std::string fname = label;
        std::replace_if( fname.begin(), fname.end(), []( char c ) {
            return !( std::isalnum( static_cast<unsigned char>( c ) ) || c == '-' || c == '_' );
        }, '_' );
        std::ofstream out( std::string( dir ) + "/" + fname + ".txt" );
        out << label << "\n\n" << report;
    }
    if( std::getenv( "CATA_PERF_VERBOSE" ) ) {
        printf( "--- cata_timer breakdown: %s ---\n%s\n", label.c_str(), report.c_str() );
    }
}

// Drive the real game loop until the avatar's activity ends (or max_turns).
// Returns one wall-clock duration (ms) per game::do_turn call.
std::vector<double> run_game_turns_until_idle( int max_turns, bool &finished )
{
    avatar &u = get_avatar();
    std::vector<double> ms;
    ms.reserve( max_turns );
    finished = false;
    while( static_cast<int>( ms.size() ) < max_turns ) {
        if( !u.activity ) {
            finished = true;
            break;
        }
        // Long pulps drain stamina, and the "You struggle to continue" uilist
        // can't run in test mode. Keep stamina full: it skips that prompt and
        // the wait_stamina breaks, but not the per-turn world work we time.
        u.set_stamina( u.get_stamina_max() );
        const auto start = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
            // The activity ended mid-turn and the loop asked for player input,
            // which throws in test mode. That's the end of the scenario.
            ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                          start ).count() );
            finished = !u.activity;
            break;
        }
        ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                      start ).count() );
    }
    return ms;
}

// Follows the suite's scene setup (see vision_benchmark_test.cpp), plus the
// gamemode that game::start_game() would create: game::do_turn() calls
// gamemode->per_turn() and the test harness never starts a game.
void setup_world()
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    // placing the avatar can load monsters, and safe mode would stop activities
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    get_map().build_map_cache( 0, true );
}

void arm_avatar( const itype_id &weapon )
{
    avatar &u = get_avatar();
    if( !weapon.is_null() ) {
        u.set_wielded_item( item( weapon ) );
    }
    u.set_skill_level( skill_id( "survival" ), 4 );
    u.set_stored_kcal( 120000 );
}

// Items on a tile, counting everything nested inside (corpse contents, pockets).
int count_items_deep( const tripoint_bub_ms &pos )
{
    int n = 0;
    for( item &it : get_map().i_at( pos ) ) {
        n += 1 + static_cast<int>( it.all_items_ptr().size() );
    }
    return n;
}

// killed = false: bare corpses from item::make_corpse (nothing inside).
// killed = true: spawn a real zombie on the tile and kill it, the way the game
// does (monster::die), so the corpse carries its clothing, the gear nested in
// that clothing, and its dissectables, and splatter lands around it.
// Returns the number of items on the tile, nested ones included.
int place_corpses( const tripoint_bub_ms &pos, int count, bool killed = true )
{
    map &here = get_map();
    for( int i = 0; i < count; ++i ) {
        if( killed ) {
            monster &zed = spawn_test_monster( "mon_zombie", pos, true );
            zed.die( &here, nullptr );
            g->cleanup_dead();
        } else {
            here.add_item( pos, item::make_corpse( mon_zombie, calendar::turn ) );
        }
    }
    return count_items_deep( pos );
}

// Scatter `count` mundane items over the tiles around `center` (radius r).
void place_clutter( const tripoint_bub_ms &center, int count, int r )
{
    map &here = get_map();
    const itype_id kinds[] = { itype_2x4, itype_rock, itype_crowbar };
    int placed = 0;
    for( int i = 0; placed < count; ++i ) {
        const tripoint_bub_ms p = center + tripoint( ( i % ( 2 * r + 1 ) ) - r,
                                  ( ( i / ( 2 * r + 1 ) ) % ( 2 * r + 1 ) ) - r, 0 );
        if( p == center || p == get_avatar().pos_bub() ) {
            continue;
        }
        here.add_item( p, item( kinds[placed % 3] ) );
        ++placed;
    }
}

turn_stats run_pulp( const std::string &label, int corpses, const itype_id &weapon,
                     int clutter_items, int max_turns, bool killed = true )
{
    setup_world();
    arm_avatar( weapon );
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms pile = u.pos_bub() + tripoint::east;
    const int pile_items = place_corpses( pile, corpses, killed );
    if( clutter_items > 0 ) {
        place_clutter( u.pos_bub(), clutter_items, 6 );
    }
    u.assign_activity( pulp_activity_actor( here.get_abs( pile ) ) );

    const std::string full_label = string_format( "%s [%d on pile]", label, pile_items );
    cata_timer::reset_stats();
    bool finished = false;
    const std::vector<double> ms = run_game_turns_until_idle( max_turns, finished );
    write_timer_report( full_label );
    return summarize( full_label, ms, finished );
}

int max_turns_from_env( int fallback )
{
    if( const char *v = std::getenv( "CATA_PERF_MAX_TURNS" ) ) {
        return std::max( 1, std::atoi( v ) );
    }
    return fallback;
}

} // namespace

// How does the cost of one game turn change with the size of the corpse pile
// being pulped? If per-turn cost grows with N, something scales badly with the pile.
TEST_CASE( "perf_pulp_pile_scaling", "[.][perf][pulp]" )
{
    const int max_turns = max_turns_from_env( 20000 );
    print_header();
    for( int n : { 1, 5, 20, 50 } ) {
        print_row( run_pulp( string_format( "pulp %d bare corpses (sledge)", n ), n, itype_sledge, 0,
                             max_turns, false ) );
        print_row( run_pulp( string_format( "pulp %d killed zeds (sledge)", n ), n, itype_sledge, 0,
                             max_turns, true ) );
    }
    for( int n : { 1, 20 } ) {
        print_row( run_pulp( string_format( "pulp %d killed zeds (unarmed)", n ), n,
                             itype_id::NULL_ID(), 0, max_turns ) );
    }
}

// Same pulp job, but with increasing numbers of unrelated items lying around.
// Per-turn cost should not depend on clutter that nobody touches.
TEST_CASE( "perf_pulp_with_clutter", "[.][perf][pulp]" )
{
    const int max_turns = max_turns_from_env( 20000 );
    print_header();
    for( int clutter : { 0, 500, 2000 } ) {
        print_row( run_pulp( string_format( "pulp 10 corpses, %d items nearby", clutter ), 10,
                             itype_sledge, clutter, max_turns ) );
    }
}

// Baseline: cost of a game turn while the avatar just waits, with and without
// a pile of (unpulped) corpses next to them. Isolates per-turn world cost of
// the corpses themselves from the cost of the pulp activity.
TEST_CASE( "perf_idle_turn_baseline", "[.][perf]" )
{
    const int turns = max_turns_from_env( 600 );
    print_header();
    for( int n : { 0, 20, 100 } ) {
        setup_world();
        avatar &u = get_avatar();
        place_corpses( u.pos_bub() + tripoint::east, n );
        u.assign_activity( wait_activity_actor( time_duration::from_turns( turns ) ) );
        cata_timer::reset_stats();
        bool finished = false;
        const std::string label = string_format( "wait %d turns next to %d corpses", turns, n );
        const std::vector<double> ms = run_game_turns_until_idle( turns + 5, finished );
        write_timer_report( label );
        print_row( summarize( label, ms, finished ) );
    }
}

// ---------------------------------------------------------------------------
// Complexity probes. Each probe times one operation at several item counts N
// and fits the exponent k in time ~ N^k (least squares on log-log):
//   k ~ 0: constant / logarithmic,  k ~ 1: linear,  k ~ 2: quadratic.
// Items are de-charged welding rods (1 ml each), as found in real stockpiles.
// ---------------------------------------------------------------------------
namespace
{

// Run fn repeatedly until at least min_ms has elapsed; return ms per call.
double time_per_call( const std::function<void()> &fn, double min_ms = 30.0, int max_reps = 100000 )
{
    int reps = 0;
    const auto start = std::chrono::steady_clock::now();
    double elapsed = 0;
    do {
        fn();
        ++reps;
        elapsed = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - start ).count();
    } while( elapsed < min_ms && reps < max_reps );
    return elapsed / reps;
}

double fit_exponent( const std::vector<std::pair<double, double>> &pts )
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
        const double lx = std::log( x );
        const double ly = std::log( y );
        sx += lx;
        sy += ly;
        sxx += lx * lx;
        sxy += lx * ly;
        ++n;
    }
    const double denom = n * sxx - sx * sx;
    return n < 2 || denom == 0 ? 0 : ( n * sxy - sx * sy ) / denom;
}

struct probe {
    std::string name;
    std::vector<std::pair<double, double>> points; // (N, ms)
};

void print_probe( const probe &p )
{
    printf( "%-58s", p.name.c_str() );
    for( const auto &[n, ms] : p.points ) {
        printf( "  N=%-6.0f %9.4f ms", n, ms );
    }
    printf( "   k = %.2f\n", fit_exponent( p.points ) );
    fflush( stdout );
}

// Spread n rods over the tiles around center (radius r), up to MAX per tile.
void spread_rods( const tripoint_bub_ms &center, int n, int r )
{
    map &here = get_map();
    int placed = 0;
    const int side = 2 * r + 1;
    for( int i = 0; placed < n; ++i ) {
        const tripoint_bub_ms p = center + tripoint( ( i % side ) - r, ( ( i / side ) % side ) - r, 0 );
        if( p == center ) {
            continue;
        }
        here.add_item( p, item( itype_welding_rod_steel ) );
        ++placed;
    }
}

} // namespace

TEST_CASE( "perf_item_scaling", "[.][perf][items]" )
{
    printf( "\nComplexity probes (k = fitted exponent, time ~ N^k)\n" );
    const tripoint_bub_ms center( 60, 60, 0 );
    const tripoint_bub_ms pile = center + tripoint::east;

    // 1. Dropping N discrete items onto a single tile, one at a time.
    {
        probe p{ "insert N rods onto one tile (add_item_or_charges), total", {} };
        for( int n : { 256, 512, 1024, 2048, 4000 } ) {
            setup_world();
            const auto start = std::chrono::steady_clock::now();
            for( int i = 0; i < n; ++i ) {
                get_map().add_item_or_charges( pile, item( itype_welding_rod_steel ) );
            }
            p.points.emplace_back( n, std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - start ).count() );
        }
        print_probe( p );
    }

    // 2. Resolving one item by uid on a tile holding N items (hint hit), and with
    //    a wrong hint (the scan-everything fallback used by item wakeups).
    {
        probe hit{ "find_item_by_uid, hinted tile holds N items", {} };
        probe miss{ "find_item_by_uid, stale hint, N items nearby", {} };
        for( int n : { 256, 1024, 4000 } ) {
            setup_world();
            map &here = get_map();
            for( int i = 0; i < n; ++i ) {
                here.add_item( pile, item( itype_welding_rod_steel ) );
            }
            const int64_t uid = here.i_at( pile ).rbegin()->uid().get_value();
            item_locator_hint good;
            good.where = item_locator_hint::place::map;
            good.location = here.get_abs( pile );
            item_locator_hint stale;
            stale.where = item_locator_hint::place::map;
            stale.location = here.get_abs( center + tripoint::west );
            hit.points.emplace_back( n, time_per_call( [&]() {
                CHECK( find_item_by_uid( uid, good ) );
            } ) );
            miss.points.emplace_back( n, time_per_call( [&]() {
                CHECK( find_item_by_uid( uid, stale ) );
            } ) );
        }
        print_probe( hit );
        print_probe( miss );
    }

    // 3. Crafting inventory with N rods spread around the player.
    {
        probe build{ "crafting_inventory() rebuild, N rods within reach", {} };
        probe query{ "crafting_inventory().amount_of(rod), N rods", {} };
        for( int n : { 1000, 4000, 16000 } ) {
            setup_world();
            spread_rods( center, n, 6 );
            avatar &u = get_avatar();
            build.points.emplace_back( n, time_per_call( [&]() {
                u.invalidate_crafting_inventory();
                ( void )u.crafting_inventory();
            } ) );
            const temp_crafting_inventory &inv = u.crafting_inventory();
            query.points.emplace_back( n, time_per_call( [&]() {
                ( void )inv.amount_of( itype_welding_rod_steel );
            } ) );
        }
        print_probe( build );
        print_probe( query );
    }

    // 4. Carrying N rods in a backpack.
    {
        probe add{ "i_add N rods into a worn backpack, total", {} };
        probe visit{ "Character::visit_items over N carried rods", {} };
        for( int n : { 256, 1024, 4000 } ) {
            setup_world();
            avatar &u = get_avatar();
            u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
            const auto start = std::chrono::steady_clock::now();
            for( int i = 0; i < n; ++i ) {
                u.i_add( item( itype_welding_rod_steel ) );
            }
            add.points.emplace_back( n, std::chrono::duration<double, std::milli>(
                                         std::chrono::steady_clock::now() - start ).count() );
            visit.points.emplace_back( n, time_per_call( [&]() {
                int count = 0;
                u.visit_items( [&count]( const item_location & ) {
                    ++count;
                    return VisitResponse::NEXT;
                } );
                CHECK( count > n );
            } ) );
        }
        print_probe( add );
        print_probe( visit );
    }

    // 5. One world turn while waiting, with N inert rods nearby or carried.
    //    Nothing touches these items, so ideally k ~ 0.
    {
        probe nearby{ "game turn (waiting), N rods lying nearby", {} };
        probe carried{ "game turn (waiting), N rods carried", {} };
        for( int n : { 0, 1000, 4000, 16000 } ) {
            for( bool carry : { false, true } ) {
                setup_world();
                avatar &u = get_avatar();
                if( carry ) {
                    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
                    for( int i = 0; i < n; ++i ) {
                        u.i_add( item( itype_welding_rod_steel ) );
                    }
                } else {
                    spread_rods( center, n, 6 );
                }
                u.assign_activity( wait_activity_actor( 60_turns ) );
                bool finished = false;
                const std::vector<double> ms = run_game_turns_until_idle( 60, finished );
                const double mean = ms.empty() ? 0 : std::accumulate( ms.begin(), ms.end(), 0.0 ) / ms.size();
                ( carry ? carried : nearby ).points.emplace_back( std::max( n, 1 ), mean );
            }
        }
        print_probe( nearby );
        print_probe( carried );
    }
}

// ---------------------------------------------------------------------------
// Upstream issue reproductions (see tools/perf/UPSTREAM_PERF_TIMELINE.md).
// ---------------------------------------------------------------------------
namespace
{

class probe_selector : public inventory_selector
{
    public:
        using inventory_selector::inventory_selector;
};

void learn_all_recipes( avatar &u )
{
    for( const auto &[id, rec] : recipe_dict ) {
        u.learn_recipe( &rec, true );
    }
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), 10 );
    }
}

// CATA_PERF_NO_QUALITY_INDEX=1 measures the crafting probes the old way (every tool-quality
// question walks all items) for before/after numbers from one binary.
void apply_crafting_switches()
{
    const char *v = std::getenv( "CATA_PERF_NO_QUALITY_INDEX" );
    temp_crafting_inventory::quality_index_enabled() = !( v && *v && *v != '0' );
}

// What the crafting menu computes when switching to a tab.
double crafting_tab_ms( avatar &u, const char *category )
{
    const auto start = std::chrono::steady_clock::now();
    temp_crafting_inventory::query_cache_scope scope;
    u.invalidate_crafting_inventory();
    const recipe_subset &available = u.get_group_available_recipes();
    int craftable = 0;
    for( const recipe *r : available.in_category( crafting_category_id( category ) ) ) {
        const availability a( u, r );
        craftable += a.can_craft_recipe ? 1 : 0;
    }
    ( void )craftable;
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

void carry_items( avatar &u, const itype_id &type, int n )
{
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
    for( int i = 0; i < n; ++i ) {
        u.i_add( item( type ) );
    }
}

void spread_items( const tripoint_bub_ms &center, const itype_id &type, int n, int r )
{
    map &here = get_map();
    int placed = 0;
    const int side = 2 * r + 1;
    for( int i = 0; placed < n; ++i ) {
        const tripoint_bub_ms p = center + tripoint( ( i % side ) - r, ( ( i / side ) % side ) - r, 0 );
        here.add_item( p, item( type ) );
        ++placed;
    }
}

// Pack n items into wooden boxes spread around center; returns boxes used.
int box_items( const tripoint_bub_ms &center, const itype_id &type, int n, int r )
{
    map &here = get_map();
    const int side = 2 * r + 1;
    int placed = 0;
    int boxes = 0;
    while( placed < n ) {
        item box( itype_box_medium_wood );
        while( placed < n && box.put_in( item( type ), pocket_type::CONTAINER ).success() ) {
            ++placed;
        }
        if( box.empty_container() ) {
            break; // item doesn't fit at all
        }
        const tripoint_bub_ms p = center + tripoint( ( boxes % side ) - r, ( ( boxes / side ) % side ) - r,
                                  0 );
        here.add_item( p, box );
        ++boxes;
    }
    return boxes;
}

} // namespace

// #87034: many discrete (de-charged) items carried and nearby.
// Reported on a 200k seasoning-salt save: inventory 16 s, V menu 3 s,
// crafting Food tab 9 s, Armor tab 15 s.
TEST_CASE( "perf_issue_87034_salt", "[.][perf][items][issue]" )
{
    apply_crafting_switches();
    printf( "\n#87034: N seasoning salt (k = fitted exponent)\n" );
    const tripoint_bub_ms center( 60, 60, 0 );
    probe inv{ "inventory menu: add_character_items, N carried", {} };
    probe near{ "nearby list: add_nearby_items(1), N on 9 tiles", {} };
    probe info{ "item::info() of one carried item, N carried", {} };
    probe food{ "crafting tab switch FOOD, N carried", {} };
    probe armor{ "crafting tab switch ARMOR, N carried", {} };
    probe food_near{ "crafting tab switch FOOD, N nearby", {} };
    for( int n : { 1000, 4000, 16000 } ) {
        setup_world();
        avatar &u = get_avatar();
        learn_all_recipes( u );
        carry_items( u, itype_seasoning_salt, n );
        inv.points.emplace_back( n, time_per_call( [&]() {
            probe_selector sel( u );
            sel.add_character_items( u );
        }, 1 ) );
        const item *one = nullptr;
        u.visit_items( [&one]( const item_location & loc ) {
            if( loc->typeId() == itype_seasoning_salt ) {
                one = loc.get_item();
                return VisitResponse::ABORT;
            }
            return VisitResponse::NEXT;
        } );
        REQUIRE( one != nullptr );
        info.points.emplace_back( n, time_per_call( [&]() {
            ( void )one->info( true );
        }, 1 ) );
        food.points.emplace_back( n, crafting_tab_ms( u, "CC_FOOD" ) );
        armor.points.emplace_back( n, crafting_tab_ms( u, "CC_ARMOR" ) );

        setup_world();
        avatar &u2 = get_avatar();
        learn_all_recipes( u2 );
        spread_items( center, itype_seasoning_salt, n, 1 );
        near.points.emplace_back( n, time_per_call( [&]() {
            probe_selector sel( u2 );
            sel.add_nearby_items( 1 );
        }, 1 ) );
        food_near.points.emplace_back( n, crafting_tab_ms( u2, "CC_FOOD" ) );
    }
    for( const probe *p : {
             &inv, &near, &info, &food, &armor, &food_near
         } ) {
        print_probe( *p );
    }
}

// #89633: the crafting menu got slow once items were organized into wooden boxes.
// Same N items loose vs boxed; the container case should not cost much more.
TEST_CASE( "perf_issue_89633_boxes", "[.][perf][items][issue]" )
{
    apply_crafting_switches();
    printf( "\n#89633: N welding rods loose vs in wooden boxes (k = fitted exponent)\n" );
    const tripoint_bub_ms center( 60, 60, 0 );
    probe loose{ "crafting tab switch ARMOR, N rods loose nearby", {} };
    probe boxed{ "crafting tab switch ARMOR, N rods in wooden boxes", {} };
    probe rebuild{ "crafting_inventory() rebuild, N rods boxed", {} };
    for( int n : { 1000, 4000, 16000 } ) {
        for( bool in_boxes : { false, true } ) {
            setup_world();
            avatar &u = get_avatar();
            learn_all_recipes( u );
            if( in_boxes ) {
                const int boxes = box_items( center, itype_welding_rod_steel, n, 6 );
                INFO( boxes );
                CHECK( boxes > 0 );
                rebuild.points.emplace_back( n, time_per_call( [&]() {
                    u.invalidate_crafting_inventory();
                    ( void )u.crafting_inventory();
                }, 1 ) );
            } else {
                spread_rods( center, n, 6 );
            }
            ( in_boxes ? boxed : loose ).points.emplace_back( n, crafting_tab_ms( u, "CC_ARMOR" ) );
        }
    }
    print_probe( loose );
    print_probe( boxed );
    print_probe( rebuild );
}

namespace
{

constexpr int base_radius = 10; // walls at this Chebyshev distance from the avatar

struct base_scene {
    std::string label;
    int base_items = 0;      // clutter spread over the base floor
    bool killed = true;      // pile/scatter corpses from real zombie deaths (with gear)
    int scattered = 0;       // extra corpses lying around the base
    bool fire = false;       // a lit fireplace with fuel, 4 tiles west
    int zombies_outside = 0; // live zombies beyond the walls
    bool night = false;
    int remote_corpses = 0;  // corpses spread over the whole loaded map
    int stashes = 0;         // item stashes in other areas of the map
    int stash_items = 0;     // items per stash
};

// deterministic scatter over the loaded map (MAPSIZE_X == 132), avoiding the base
tripoint_bub_ms remote_spot( const tripoint_bub_ms &c, int i )
{
    for( int k = 0; ; ++k ) {
        const int x = 4 + ( ( i + k ) * 37 + 11 ) % ( MAPSIZE_X - 8 );
        const int y = 4 + ( ( i + k ) * 53 + 29 ) % ( MAPSIZE_Y - 8 );
        const tripoint_bub_ms p( x, y, c.z() );
        if( std::max( std::abs( p.x() - c.x() ), std::abs( p.y() - c.y() ) ) > base_radius + 1 ) {
            return p;
        }
    }
}


// The user's case: a walled base full of stuff, a pile of ~10 corpses next to
// the avatar plus more scattered, a fire nearby and a few zombies around, then
// pulp the pile. Each factor can be switched off to see which ones (and which
// pairs) make the turn expensive.
turn_stats run_base_scene( const base_scene &sc, int max_turns )
{
    setup_world();
    arm_avatar( itype_sledge );
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms c = u.pos_bub();
    const tripoint_bub_ms pile = c + tripoint::east;
    const tripoint_bub_ms hearth = c + tripoint( -4, 0, 0 );

    for( int dx = -base_radius; dx <= base_radius; ++dx ) {
        for( int dy = -base_radius; dy <= base_radius; ++dy ) {
            if( std::max( std::abs( dx ), std::abs( dy ) ) == base_radius ) {
                here.ter_set( c + tripoint( dx, dy, 0 ), ter_t_wall );
            }
        }
    }

    // base clutter over the interior, never on the avatar, pile or hearth
    const itype_id kinds[] = { itype_2x4, itype_rock, itype_crowbar, itype_jeans, itype_tshirt,
                               itype_socks, itype_can_beans, itype_scrap, itype_glass_shard,
                               itype_bottle_plastic
                             };
    const int r = base_radius - 1;
    const int side = 2 * r + 1;
    int placed = 0;
    for( int i = 0; placed < sc.base_items; ++i ) {
        const tripoint_bub_ms p = c + tripoint( ( i % side ) - r, ( ( i / side ) % side ) - r, 0 );
        if( p == c || p == pile || p == hearth ) {
            continue;
        }
        here.add_item( p, item( kinds[placed % 10] ) );
        ++placed;
    }

    const int pile_items = place_corpses( pile, 10, sc.killed );
    for( int i = 0; i < sc.scattered; ++i ) {
        // deterministic spots spread over the floor, away from the pile
        const tripoint_bub_ms p = c + tripoint( ( i * 7 ) % side - r, ( i * 5 + 3 ) % side - r, 0 );
        if( p == c || p == pile || p == hearth ) {
            continue;
        }
        place_corpses( p, 1, sc.killed );
    }

    if( sc.fire ) {
        here.furn_set( hearth, furn_f_fireplace );
        for( int i = 0; i < 10; ++i ) {
            here.add_item( hearth, item( itype_2x4 ) );
        }
        here.add_field( hearth, field_fd_fire, 2 );
    }

    for( int i = 0; i < sc.remote_corpses; ++i ) {
        place_corpses( remote_spot( c, i ), 1, sc.killed );
    }
    // stashes: 7x7 storage areas in other parts of the map (other buildings,
    // a vehicle dump, a farm shed...), centred on fixed spots
    const point stash_centres[] = { { 20, 20 }, { 110, 22 }, { 22, 108 }, { 108, 110 }, { 64, 118 }, { 118, 64 }, { 14, 64 }, { 64, 14 } };
    for( int k = 0; k < sc.stashes; ++k ) {
        const tripoint_bub_ms sc_c( stash_centres[k % 8].x, stash_centres[k % 8].y, c.z() );
        for( int i = 0; i < sc.stash_items; ++i ) {
            const tripoint_bub_ms p = sc_c + tripoint( i % 7 - 3, ( i / 7 ) % 7 - 3, 0 );
            here.add_item( p, item( kinds[( i + k ) % 10] ) );
        }
    }

    const tripoint offsets[] = { { 14, 3, 0 }, { -14, -2, 0 }, { 2, 14, 0 }, { -3, -14, 0 } };
    for( int i = 0; i < sc.zombies_outside; ++i ) {
        spawn_test_monster( "mon_zombie", c + offsets[i % 4] + tripoint( 0, i / 4, 0 ), true );
    }

    if( sc.night ) {
        calendar::turn = calendar::turn_zero + 1_days + 22_hours;
        g->reset_light_level();
    }
    here.build_map_cache( 0, true );

    u.assign_activity( pulp_activity_actor( here.get_abs( pile ) ) );
    const std::string label = string_format( "%s [%d on pile]", sc.label, pile_items );
    cata_timer::reset_stats();
    bool finished = false;
    const std::vector<double> ms = run_game_turns_until_idle( max_turns, finished );
    write_timer_report( label );
    return summarize( label, ms, finished );
}

} // namespace

// Ablation of the user's stutter case. Columns are per game turn while pulping
// a 10-corpse pile; "done" is whether the pile was finished within max_turns.
TEST_CASE( "perf_base_pulp_composite", "[.][perf][pulp][base]" )
{
    const int max_turns = max_turns_from_env( 1500 );
    const int items = 20000;
    std::vector<base_scene> scenes = {
        { "pile only, bare corpses", 0, false, 0, false, 0, false },
        { "pile only, killed zeds", 0, true, 0, false, 0, false },
        { "+ 20k base items", items, true, 0, false, 0, false },
        { "+ 15 scattered corpses", 0, true, 15, false, 0, false },
        { "+ fire", 0, true, 0, true, 0, false },
        { "+ 4 zeds outside", 0, true, 0, false, 4, false },
        { "items + fire", items, true, 0, true, 0, false },
        { "items + corpses", items, true, 15, false, 0, false },
        { "everything (day)", items, true, 15, true, 4, false },
        { "everything (night)", items, true, 15, true, 4, true },
        { "distributed: 100 corpses over map", 0, true, 0, false, 0, false, 100, 0, 0 },
        { "distributed: 8 stashes x 5k items", 0, true, 0, false, 0, false, 0, 8, 5000 },
        { "distributed: corpses + stashes", 0, true, 0, false, 0, false, 100, 8, 5000 },
        { "distributed + everything (day)", items, true, 15, true, 4, false, 100, 8, 5000 },
        { "distributed + everything (night)", items, true, 15, true, 4, true, 100, 8, 5000 },
    };
    // Autosave is a separate, real-time-gated hitch (see perf_save_cost); keep
    // it out of the per-turn numbers unless asked for.
    const bool autosave = std::getenv( "CATA_PERF_AUTOSAVE" ) != nullptr;
    override_option no_autosave( "AUTOSAVE", autosave ? "true" : "false" );
    if( const char *only = std::getenv( "CATA_PERF_SCENE" ) ) {
        scenes.erase( std::remove_if( scenes.begin(), scenes.end(), [only]( const base_scene & sc ) {
            return sc.label.find( only ) == std::string::npos;
        } ), scenes.end() );
    }
    print_header();
    for( const base_scene &sc : scenes ) {
        print_row( run_base_scene( sc, max_turns ) );
    }
}

// Autosave runs at most every AUTOSAVE_MINUTES real minutes (default 5) and
// stalls the game while it writes. How does one save scale with stuff around?
TEST_CASE( "perf_save_cost", "[.][perf][save]" )
{
    printf( "\n%-44s %10s %10s %10s\n", "scene", "save 1 ms", "save 2 ms", "save 3 ms" );
    for( int items : { 0, 20000, 60000 } ) {
        base_scene sc;
        sc.label = string_format( "%d items over base + stashes", items );
        sc.base_items = items / 2;
        sc.stashes = 8;
        sc.stash_items = items / 16;
        sc.scattered = 15;
        sc.remote_corpses = 100;
        override_option no_autosave( "AUTOSAVE", "false" );
        run_base_scene( sc, 1 );
        double t[3];
        for( double &v : t ) {
            const auto start = std::chrono::steady_clock::now();
            g->save();
            v = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - start ).count();
        }
        printf( "%-44s %10.1f %10.1f %10.1f\n", sc.label.c_str(), t[0], t[1], t[2] );
        fflush( stdout );
    }
}

// The autosave case: game turns pass between saves, so every submap in the
// reality bubble really changed (turn_last_touched at least) and must be
// written. Reports the accelerated save (save_accel.h) against the reference
// path (both kill switches off) on the same scene, plus how many files the
// accelerated save skipped as unchanged.
TEST_CASE( "perf_save_cycle", "[.][perf][save]" )
{
    printf( "\n%-34s %8s %11s %11s %9s %13s %13s\n", "scene", "items", "ref ms", "accel ms",
            "speedup", "quads w/skip", "omaps w/skip" );
    std::vector<int> totals = { 0, 20000, 60000, 120000 };
    if( const char *v = std::getenv( "CATA_PERF_SAVE_TOTALS" ) ) {
        totals = { std::max( 0, std::atoi( v ) ) };
    }
    std::vector<std::pair<double, double>> ref_pts;
    std::vector<std::pair<double, double>> acc_pts;
    for( int items : totals ) {
        base_scene sc;
        sc.label = "base + stashes";
        sc.base_items = items / 2;
        sc.stashes = 8;
        sc.stash_items = items / 16;
        sc.scattered = 15;
        sc.remote_corpses = 100;
        override_option no_autosave( "AUTOSAVE", "false" );
        run_base_scene( sc, 1 );
        g->save(); // settle: first save writes everything once
        auto cycle = [&]( bool accel ) {
            save_accel::set_skip_unchanged( accel );
            save_accel::set_parallel_compress( accel );
            double total = 0;
            const int reps = 3;
            for( int i = 0; i < reps; ++i ) {
                bool finished = false;
                get_avatar().assign_activity( wait_activity_actor( 5_turns ) );
                run_game_turns_until_idle( 10, finished );
                save_accel::reset_counters();
                const auto start = std::chrono::steady_clock::now();
                g->save();
                total += std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                         start ).count();
            }
            return total / reps;
        };
        const double ref = cycle( false );
        const double acc = cycle( true );
        const save_accel::counters q = save_accel::quad_counters();
        const save_accel::counters o = save_accel::overmap_counters();
        save_accel::set_skip_unchanged( true );
        save_accel::set_parallel_compress( true );
        printf( "%-34s %8d %11.1f %11.1f %8.2fx %6d/%-6d %6d/%-6d  cache entries %zu\n",
                sc.label.c_str(), items, ref, acc, ref / std::max( acc, 0.001 ), q.written, q.skipped,
                o.written, o.skipped, MAPBUFFER.save_cache_size() );
        fflush( stdout );
        if( items > 0 ) {
            ref_pts.emplace_back( items, ref );
            acc_pts.emplace_back( items, acc );
        }
    }
    if( ref_pts.size() >= 2 ) {
        printf( "fitted k (time ~ N^k, N>0): reference %.2f, accelerated %.2f\n",
                fit_exponent( ref_pts ), fit_exponent( acc_pts ) );
    }
}

// Same number of items, laid out differently: does the cost follow the item
// count, the per-tile count, or the number of tiles? And how do the per-turn
// systems that walk tile items (fire, here) react to each layout?
TEST_CASE( "perf_item_layout_matrix", "[.][perf][items][layout]" )
{
    struct layout {
        std::string name;
        int tiles;       // tiles used (around the avatar, within pickup range)
        bool mixed;      // 10 item kinds instead of sand only
        bool boxed;      // packed into wooden boxes
    };
    const std::vector<layout> layouts = {
        { "sand, 1 tile", 1, false, false },
        { "sand, 10 tiles", 10, false, false },
        { "sand, 100 tiles", 100, false, false },
        { "10 kinds mixed, 10 tiles", 10, true, false },
        { "sand in boxes, ~9 tiles", 9, false, true },
    };
    const itype_id kinds[] = { itype_2x4, itype_rock, itype_crowbar, itype_jeans, itype_tshirt,
                               itype_socks, itype_can_beans, itype_scrap, itype_glass_shard,
                               itype_bottle_plastic
                             };
    std::vector<int> totals = { 10000, 100000 };
    if( const char *v = std::getenv( "CATA_PERF_LAYOUT_TOTALS" ) ) {
        totals = { std::max( 1, std::atoi( v ) ) };
    }
    override_option no_autosave( "AUTOSAVE", "false" );
    printf( "\n%-30s %7s %10s %10s %10s %10s %11s %9s\n", "layout", "items", "idle ms",
            "idle max", "fire ms", "fire max", "craftinv ms", "save ms" );
    for( const int total : totals ) {
        for( const layout &l : layouts ) {
            setup_world();
            avatar &u = get_avatar();
            map &here = get_map();
            const tripoint_bub_ms c = u.pos_bub();
            // tiles in rings around the avatar, never its own tile
            std::vector<tripoint_bub_ms> spots;
            for( int r = 1; static_cast<int>( spots.size() ) < l.tiles; ++r ) {
                for( int dx = -r; dx <= r && static_cast<int>( spots.size() ) < l.tiles; ++dx ) {
                    for( int dy = -r; dy <= r && static_cast<int>( spots.size() ) < l.tiles; ++dy ) {
                        if( std::max( std::abs( dx ), std::abs( dy ) ) == r ) {
                            spots.push_back( c + tripoint( dx, dy, 0 ) );
                        }
                    }
                }
            }
            if( l.boxed ) {
                box_items( c + tripoint( 2, 0, 0 ), itype_material_sand, total, 1 );
            } else {
                for( int i = 0; i < total; ++i ) {
                    here.add_item( spots[i % spots.size()], item( l.mixed ? kinds[i % 10] :
                                   itype_material_sand ) );
                }
            }
            here.build_map_cache( 0, true );

            auto run_turns = [&]( int turns, double & mean, double & mx ) {
                u.assign_activity( wait_activity_actor( time_duration::from_turns( turns ) ) );
                bool finished = false;
                const std::vector<double> ms = run_game_turns_until_idle( turns + 5, finished );
                mean = ms.empty() ? 0.0 : std::accumulate( ms.begin(), ms.end(), 0.0 ) / ms.size();
                mx = ms.empty() ? 0.0 : *std::max_element( ms.begin(), ms.end() );
            };
            double idle_mean = 0;
            double idle_max = 0;
            run_turns( 30, idle_mean, idle_max );

            const double craftinv = time_per_call( [&]() {
                u.invalidate_crafting_inventory();
                ( void )u.crafting_inventory();
            }, 30.0, 50 );

            const auto t0 = std::chrono::steady_clock::now();
            g->save();
            const double save_ms = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - t0 ).count();

            // a small fire on the first (fullest) item tile; sand doesn't burn,
            // so this is the cost of fire looking at what's in it
            const tripoint_bub_ms fire_at = l.boxed ? c + tripoint( 1, -1, 0 ) : spots[0];
            here.add_field( fire_at, field_fd_fire, 1 );
            double fire_mean = 0;
            double fire_max = 0;
            run_turns( 10, fire_mean, fire_max );

            printf( "%-30s %7d %10.3f %10.3f %10.3f %10.3f %11.3f %9.1f\n", l.name.c_str(), total,
                    idle_mean, idle_max, fire_mean, fire_max, craftinv, save_ms );
            fflush( stdout );
        }
    }
}

// Fire over many item tiles, like a burning town block. Two measurements:
// full game turns (timing), and map::process_fields() alone from a fixed date
// and seed, with a digest of the resulting items and fields, so a change to
// field processing can be checked to leave the simulation unchanged.
TEST_CASE( "perf_fire_over_items", "[.][perf][fire]" )
{
    const itype_id kinds[] = { itype_2x4, itype_rock, itype_crowbar, itype_jeans, itype_tshirt,
                               itype_socks, itype_can_beans, itype_scrap, itype_glass_shard,
                               itype_bottle_plastic
                             };
    override_option no_autosave( "AUTOSAVE", "false" );
    std::vector<int> per_tiles = { 10, 50 };
    if( std::getenv( "CATA_PERF_REPEAT" ) ) {
        per_tiles = { 10, 10 };
    }
    if( const char *v = std::getenv( "CATA_PERF_FIRE_PER_TILE" ) ) {
        // one scene per process: state carried between scenes in one process
        // (not field code) makes a second scene's digest vary
        per_tiles = { std::max( 1, std::atoi( v ) ) };
    }
    printf( "\n%-30s %10s %10s %12s %12s %18s\n", "scene", "turn ms", "turn max", "fields ms",
            "fields max", "fields digest" );
    for( const int per_tile : per_tiles ) {
        double turn_mean = 0;
        double turn_max = 0;
        double fields_mean = 0;
        double fields_max = 0;
        uint64_t h = 1469598103934665603ULL;
        std::vector<bool> phases = { true, false };
        if( std::getenv( "CATA_PERF_FIELDS_ONLY" ) ) {
            phases = { false };
        }
        const int turns = std::getenv( "CATA_PERF_FIRE_TURNS" ) ? std::atoi( std::getenv( "CATA_PERF_FIRE_TURNS" ) ) : 100;
        for( const bool full_turns : phases ) {
            setup_world();
            calendar::turn = calendar::turn_zero + 2_days + 12_hours;
            avatar &u = get_avatar();
            map &here = get_map();
            const tripoint_bub_ms c = u.pos_bub();
            // a 20x20 block of item tiles, 15 tiles east, every tile alight
            const tripoint_bub_ms block = c + tripoint( 15, -10, 0 );
            int n = 0;
            for( int dx = 0; dx < 20; ++dx ) {
                for( int dy = 0; dy < 20; ++dy ) {
                    const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
                    for( int i = 0; i < per_tile; ++i ) {
                        here.add_item( p, item( kinds[n++ % 10] ) );
                    }
                    here.add_field( p, field_fd_fire, 2 );
                }
            }
            here.build_map_cache( 0, true );
            std::vector<double> ms;
            if( full_turns ) {
                u.assign_activity( wait_activity_actor( time_duration::from_turns( turns ) ) );
                bool finished = false;
                ms = run_game_turns_until_idle( turns + 5, finished );
            } else {
                rng_set_engine_seed( 12345 );
                for( int t = 0; t < turns; ++t ) {
                    const auto t0 = std::chrono::steady_clock::now();
                    here.process_fields();
                    ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                                  t0 ).count() );
                    calendar::turn += 1_turns;
                }
                const auto mix = [&h]( uint64_t v ) {
                    h ^= v;
                    h *= 1099511628211ULL;
                };
                std::ofstream dump;
                if( const char *dp = std::getenv( "CATA_PERF_FIRE_DUMP" ) ) {
                    dump.open( dp );
                }
                for( const tripoint_bub_ms &p : here.points_in_radius( block + tripoint( 10, 10, 0 ), 30 ) ) {
                    if( dump.is_open() ) {
                        dump << p.x() << "," << p.y() << ":";
                        for( const item &it : here.i_at( p ) ) {
                            dump << " " << it.typeId().str() << "/" << it.charges << "/" << it.burnt;
                        }
                        for( const auto &fe : here.field_at( p ) ) {
                            dump << " F" << fe.first.id().str() << "/" << fe.second.get_field_intensity() << "/" <<
                                 to_turns<int>( fe.second.get_field_age() );
                        }
                        dump << "\n";
                    }
                    for( const item &it : here.i_at( p ) ) {
                        mix( std::hash<std::string>()( it.typeId().str() ) );
                        mix( static_cast<uint64_t>( it.charges ) );
                        mix( static_cast<uint64_t>( it.burnt ) );
                        mix( static_cast<uint64_t>( it.all_items_ptr().size() ) );
                    }
                    for( const auto &fe : here.field_at( p ) ) {
                        mix( static_cast<uint64_t>( fe.first.to_i() ) );
                        mix( static_cast<uint64_t>( fe.second.get_field_intensity() ) );
                        mix( static_cast<uint64_t>( to_turns<int>( fe.second.get_field_age() ) ) );
                    }
                }
            }
            const double mean = ms.empty() ? 0.0 : std::accumulate( ms.begin(), ms.end(), 0.0 ) / ms.size();
            const double mx = ms.empty() ? 0.0 : *std::max_element( ms.begin(), ms.end() );
            ( full_turns ? turn_mean : fields_mean ) = mean;
            ( full_turns ? turn_max : fields_max ) = mx;
        }
        const std::string label = string_format( "400 burning tiles x %d items", per_tile );
        printf( "%-30s %10.3f %10.3f %12.3f %12.3f %18llx\n", label.c_str(), turn_mean, turn_max,
                fields_mean, fields_max, static_cast<unsigned long long>( h ) );
        fflush( stdout );
    }
}

namespace
{

// A model of one crafting-menu session (select_crafter_and_crafting_recipe):
// one query_cache_scope and one availability cache for the whole session, the
// recipe list rebuilt per tab / per filter keystroke (recalculate_recipes), and
// the per-frame work of the recipe info panel for the selected line.
struct crafting_menu_model {
    avatar &u;
    temp_crafting_inventory::query_cache_scope scope;
    std::map<const recipe *, availability> cache;
    crafting_session_caches session;
    const recipe_subset *available = nullptr;
    recipe_list_data list;

    // invalidate: the player acted since the last open (the game rebuilds the crafting
    // inventory when the turn or moves change); without it, a reopen in the same turn
    explicit crafting_menu_model( avatar &who, bool invalidate = true ) : u( who ) {
        if( invalidate ) {
            u.invalidate_crafting_inventory();
        }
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
    // what draw_recipe_info_panel asks the game for on every frame
    void frame( size_t line ) const {
        if( list.entries.empty() ) {
            return;
        }
        line = std::min( line, list.entries.size() - 1 );
        const recipe &r = *list.entries[line];
        if( !r.is_nested() ) {
            ( void )u.expected_time_to_craft( r, 1 );
            ( void )u.recipe_success_chance( r );
        }
        if( !u.knows_recipe( &r ) ) {
            ( void )u.get_books_for_recipe( u.crafting_inventory(), &r );
        }
    }
};

double ms_since( std::chrono::steady_clock::time_point start )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

// best of `reps` single shots; each shot gets a fresh menu session from make()
double best_of( int reps, const std::function<double()> &shot )
{
    double best = 1e300;
    for( int i = 0; i < reps; ++i ) {
        best = std::min( best, shot() );
    }
    return best;
}

} // namespace

// The crafting menu, operation by operation, against N items carried, loose
// nearby, or boxed nearby: open (inventory + recipe set + first tab), switch
// tab, one frame of the info panel (every cursor move redraws it), and typing a
// search filter one letter at a time.
TEST_CASE( "perf_crafting_menu_ops", "[.][perf][items][crafting]" )
{
    apply_crafting_switches();
    printf( "\ncrafting menu operations (k = fitted exponent)\n" );
    const tripoint_bub_ms center( 60, 60, 0 );
    struct layout {
        const char *name;
        std::function<void( avatar &, int )> place;
    };
    const std::vector<layout> layouts = {
        { "salt carried", []( avatar & u, int n ) { carry_items( u, itype_seasoning_salt, n ); } },
        { "salt nearby", [&]( avatar &, int n ) { spread_items( center, itype_seasoning_salt, n, 1 ); } },
        { "rods boxed", [&]( avatar &, int n ) { box_items( center, itype_welding_rod_steel, n, 6 ); } },
    };
    std::vector<int> ns = { 1000, 4000, 16000 };
    if( const char *v = std::getenv( "CATA_PERF_MENU_N" ) ) {
        ns = { std::max( 1, std::atoi( v ) ) };
    }
    for( const layout &l : layouts ) {
        probe open{ std::string( "open (FOOD tab), " ) + l.name, {} };
        probe tab{ std::string( "tab switch FOOD->ARMOR, " ) + l.name, {} };
        probe frame{ std::string( "info panel frame, " ) + l.name, {} };
        probe search{ std::string( "type filter \"salt\" (4 keys), " ) + l.name, {} };
        for( int n : ns ) {
            setup_world();
            avatar &u = get_avatar();
            learn_all_recipes( u );
            l.place( u, n );
            get_map().build_map_cache( 0, true );
            open.points.emplace_back( n, best_of( 3, [&]() {
                const auto t0 = std::chrono::steady_clock::now();
                crafting_menu_model m( u );
                m.tab( "CC_FOOD" );
                m.frame( 0 );
                return ms_since( t0 );
            } ) );
            tab.points.emplace_back( n, best_of( 3, [&]() {
                crafting_menu_model m( u );
                m.tab( "CC_FOOD" );
                m.frame( 0 );
                const auto t0 = std::chrono::steady_clock::now();
                m.tab( "CC_ARMOR" );
                m.frame( 0 );
                return ms_since( t0 );
            } ) );
            {
                crafting_menu_model m( u );
                m.tab( "CC_FOOD" );
                size_t line = 0;
                frame.points.emplace_back( n, time_per_call( [&]() {
                    m.frame( line++ % 16 );
                } ) );
            }
            search.points.emplace_back( n, best_of( 3, [&]() {
                crafting_menu_model m( u );
                m.tab( "CC_FOOD" );
                m.frame( 0 );
                const auto t0 = std::chrono::steady_clock::now();
                for( const char *q : { "s", "sa", "sal", "salt" } ) {
                    m.filter( q );
                    m.frame( 0 );
                }
                return ms_since( t0 );
            } ) );
            // one menu session, every keystroke timed on its own (best of 3 sessions)
            if( n == ns.back() ) {
                const std::vector<std::pair<std::string, std::function<void( crafting_menu_model & )>>>
                keys = {
                    { "open FOOD", []( crafting_menu_model & m ) { m.tab( "CC_FOOD" ); } },
                    { "tab ARMOR", []( crafting_menu_model & m ) { m.tab( "CC_ARMOR" ); } },
                    { "tab FOOD", []( crafting_menu_model & m ) { m.tab( "CC_FOOD" ); } },
                    { "key 's'", []( crafting_menu_model & m ) { m.filter( "s" ); } },
                    { "key 'a'", []( crafting_menu_model & m ) { m.filter( "sa" ); } },
                    { "key 'l'", []( crafting_menu_model & m ) { m.filter( "sal" ); } },
                    { "key 't'", []( crafting_menu_model & m ) { m.filter( "salt" ); } },
                    { "backspace", []( crafting_menu_model & m ) { m.filter( "sal" ); } },
                    { "clear", []( crafting_menu_model & m ) { m.tab( "CC_FOOD" ); } },
                    { "key 'c:'", []( crafting_menu_model & m ) { m.filter( "c:" ); } },
                    { "key 'c:s'", []( crafting_menu_model & m ) { m.filter( "c:s" ); } },
                    { "key 'c:sa'", []( crafting_menu_model & m ) { m.filter( "c:sa" ); } },
                    { "tab TOOLS", []( crafting_menu_model & m ) { m.tab( "CC_TOOLS" ); } },
                };
                std::vector<double> best( keys.size(), 1e300 );
                for( int rep = 0; rep < 3; ++rep ) {
                    const auto t_open = std::chrono::steady_clock::now();
                    crafting_menu_model m( u );
                    for( size_t k = 0; k < keys.size(); ++k ) {
                        const auto t0 = k == 0 ? t_open : std::chrono::steady_clock::now();
                        keys[k].second( m );
                        m.frame( 0 );
                        best[k] = std::min( best[k], ms_since( t0 ) );
                    }
                }
                // what opening the menu costs before any list: the crafting inventory, then
                // the recipe set built from it (books nearby, learned recipes, nested groups)
                double inv_ms = 1e300;
                double set_ms = 1e300;
                for( int rep = 0; rep < 3; ++rep ) {
                    temp_crafting_inventory::query_cache_scope scope;
                    u.invalidate_crafting_inventory();
                    auto t0 = std::chrono::steady_clock::now();
                    ( void )u.crafting_inventory();
                    inv_ms = std::min( inv_ms, ms_since( t0 ) );
                    t0 = std::chrono::steady_clock::now();
                    ( void )u.get_group_available_recipes();
                    set_ms = std::min( set_ms, ms_since( t0 ) );
                }
                printf( "  open parts, %s, N=%d (ms): crafting_inventory=%.1f recipe_set=%.1f\n",
                        l.name, n, inv_ms, set_ms );
                // reopen with nothing changed (same turn: the crafting inventory is reused;
                // the recipe set is rebuilt here because test mode skips its per-turn cache),
                // and the first open after an item was added
                double reopen_ms = 1e300;
                double changed_ms = 1e300;
                for( int rep = 0; rep < 3; ++rep ) {
                    {
                        crafting_menu_model warm( u );
                        warm.tab( "CC_FOOD" );
                    }
                    auto t0 = std::chrono::steady_clock::now();
                    {
                        crafting_menu_model m( u, false );
                        m.tab( "CC_FOOD" );
                        m.frame( 0 );
                    }
                    reopen_ms = std::min( reopen_ms, ms_since( t0 ) );
                    u.i_add( item( itype_seasoning_salt ) );
                    t0 = std::chrono::steady_clock::now();
                    {
                        crafting_menu_model m( u );
                        m.tab( "CC_FOOD" );
                        m.frame( 0 );
                    }
                    changed_ms = std::min( changed_ms, ms_since( t0 ) );
                }
                printf( "  reopen, %s, N=%d (ms): nothing changed=%.1f after adding an item=%.1f\n",
                        l.name, n, reopen_ms, changed_ms );
                printf( "  per keypress, %s, N=%d (ms):", l.name, n );
                for( size_t k = 0; k < keys.size(); ++k ) {
                    printf( " %s=%.1f", keys[k].first.c_str(), best[k] );
                }
                printf( "\n" );
            }
        }
        for( const probe *p : {
                 &open, &tab, &frame, &search
             } ) {
            print_probe( *p );
        }
    }
}

// Gas and hot-air field processing at scale: a square block of burning tiles
// (fuel on every tile) under a blanket of smoke, the way a burning city block
// looks. Times map::process_fields only (the field update the game runs each
// turn) for a fixed number of turns, and fits time ~ N^k over block sizes.
// CATA_PERF_GAS_SIDES="20,40,60" picks block sides, CATA_PERF_FIRE_TURNS the
// number of turns, CATA_PERF_GAS_INDOOR=1 puts the block under a roof,
// CATA_PERF_GAS_ONLY=1 replaces the fire with hot air (gas spread alone),
// CATA_PERF_FIELD_REFERENCE=1 times the original field code (kill switch),
// CATA_PERF_FIELD_ALTERNATE=1 alternates original and fast turn by turn.
TEST_CASE( "perf_gas_spread", "[.][perf][fire][gas]" )
{
    static const field_type_str_id field_fd_smoke( "fd_smoke" );
    static const ter_str_id ter_t_floor( "t_floor" );
    static const ter_str_id ter_t_concrete_roof( "t_concrete_roof" );
    override_option no_autosave( "AUTOSAVE", "false" );
    std::vector<int> sides = { 20, 40, 60, 80 };
    if( const char *v = std::getenv( "CATA_PERF_GAS_SIDES" ) ) {
        sides.clear();
        std::string s( v );
        size_t pos = 0;
        while( pos < s.size() ) {
            const size_t comma = s.find( ',', pos );
            sides.push_back( std::atoi( s.substr( pos, comma - pos ).c_str() ) );
            pos = comma == std::string::npos ? s.size() : comma + 1;
        }
    }
    const bool indoor = std::getenv( "CATA_PERF_GAS_INDOOR" ) != nullptr;
    // CATA_PERF_GAS_ONLY=1: no fire, hot air and smoke on every tile instead
    const bool gas_only = std::getenv( "CATA_PERF_GAS_ONLY" ) != nullptr;
    // CATA_PERF_FIELD_REFERENCE=1: run the original (pre-fast-path) field code
    set_field_fast_paths_enabled( std::getenv( "CATA_PERF_FIELD_REFERENCE" ) == nullptr );
    static const field_type_str_id field_fd_hot_air3( "fd_hot_air3" );
    const int turns = std::getenv( "CATA_PERF_FIRE_TURNS" ) ?
                      std::atoi( std::getenv( "CATA_PERF_FIRE_TURNS" ) ) : 50;
    printf( "\n%-34s %10s %10s %10s %10s %18s\n", "scene", "field tiles", "fields ms", "fields max",
            "ms/ktile", "digest" );
    std::vector<std::pair<double, double>> fit;
    for( const int side : sides ) {
        setup_world();
        calendar::turn = calendar::turn_zero + 2_days + 12_hours;
        avatar &u = get_avatar();
        map &here = get_map();
        const tripoint_bub_ms c = u.pos_bub();
        const tripoint_bub_ms block = c + tripoint( -side / 2, -side / 2, 0 );
        for( int dx = -4; dx < side + 4; ++dx ) {
            for( int dy = -4; dy < side + 4; ++dy ) {
                const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
                if( !here.inbounds( p ) || p == c ) {
                    continue;
                }
                if( indoor ) {
                    here.ter_set( p, ter_t_floor );
                    here.ter_set( p + tripoint::above, ter_t_concrete_roof );
                }
                here.add_field( p, field_fd_smoke, 3 );
                if( gas_only ) {
                    here.add_field( p, field_fd_hot_air3, 3 );
                    here.add_field( p + tripoint::above, field_fd_hot_air3, 3 );
                } else if( dx >= 0 && dy >= 0 && dx < side && dy < side ) {
                    here.add_item( p, item( itype_2x4 ) );
                    here.add_item( p, item( itype_2x4 ) );
                    here.add_field( p, field_fd_fire, 2 );
                }
            }
        }
        here.build_map_cache( 0, true );
        rng_set_engine_seed( 4242 );
        std::vector<double> ms;
        // CATA_PERF_FIELD_ALTERNATE=1: odd turns on the original code, even
        // turns on the fast path, over the same scene (both give the same
        // fields), so load on the machine hits both alike
        // (=2: fast on odd turns instead, to check the split has no bias)
        const bool alternate = std::getenv( "CATA_PERF_FIELD_ALTERNATE" ) != nullptr;
        const int fast_parity = alternate &&
                                std::atoi( std::getenv( "CATA_PERF_FIELD_ALTERNATE" ) ) == 2 ? 1 : 0;
        std::vector<double> ms_ref;
        std::vector<double> ms_fast;
        for( int t = 0; t < turns; ++t ) {
            if( alternate ) {
                set_field_fast_paths_enabled( t % 2 == fast_parity );
            }
            const auto t0 = std::chrono::steady_clock::now();
            here.process_fields();
            ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                          t0 ).count() );
            if( t >= 6 ) {
                ( t % 2 == fast_parity ? ms_fast : ms_ref ).push_back( ms.back() );
            }
            calendar::turn += 1_turns;
        }
        if( alternate ) {
            const double ref_sum = std::accumulate( ms_ref.begin(), ms_ref.end(), 0.0 );
            const double fast_sum = std::accumulate( ms_fast.begin(), ms_fast.end(), 0.0 );
            printf( "  alternating turns: reference %.3f ms, fast %.3f ms, fast/reference %.3f\n",
                    ref_sum / ms_ref.size(), fast_sum / ms_fast.size(), fast_sum / ref_sum );
            set_field_fast_paths_enabled( true );
        }
        uint64_t h = 1469598103934665603ULL;
        const auto mix = [&h]( uint64_t v ) {
            h ^= v;
            h *= 1099511628211ULL;
        };
        int field_tiles = 0;
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
                bool any = false;
                for( const auto &fe : here.field_at( p ) ) {
                    any = true;
                    mix( static_cast<uint64_t>( p.x() * 1000 + p.y() * 10 + z ) );
                    mix( static_cast<uint64_t>( fe.first.to_i() ) );
                    mix( static_cast<uint64_t>( fe.second.get_field_intensity() ) );
                    mix( static_cast<uint64_t>( to_turns<int>( fe.second.get_field_age() ) ) );
                }
                field_tiles += any;
            }
        }
        mix( static_cast<uint64_t>( rng( 0, 1 << 30 ) ) );
        // skip the first turns: newborn fields are not processed yet
        const size_t skip = std::min<size_t>( 5, ms.size() / 2 );
        const double mean = std::accumulate( ms.begin() + skip, ms.end(), 0.0 ) / ( ms.size() - skip );
        const double mx = *std::max_element( ms.begin(), ms.end() );
        fit.emplace_back( std::log( static_cast<double>( side * side ) ), std::log( mean ) );
        const std::string label = string_format( "%s %s %dx%d + smoke", indoor ? "indoor" : "outdoor",
                                  gas_only ? "hot air" : "fire", side, side );
        printf( "%-34s %10d %10.3f %10.3f %10.3f %18llx\n", label.c_str(), field_tiles, mean, mx,
                mean * 1000.0 / std::max( 1, field_tiles ), static_cast<unsigned long long>( h ) );
        fflush( stdout );
    }
    if( fit.size() >= 2 ) {
        double mx = 0;
        double my = 0;
        for( const auto &p : fit ) {
            mx += p.first;
            my += p.second;
        }
        mx /= fit.size();
        my /= fit.size();
        double sxy = 0;
        double sxx = 0;
        for( const auto &p : fit ) {
            sxy += ( p.first - mx ) * ( p.second - my );
            sxx += ( p.first - mx ) * ( p.first - mx );
        }
        printf( "fitted exponent k (fields ms ~ burning tiles^k): %.2f\n", sxy / sxx );
    }
    set_field_fast_paths_enabled( true );
}

namespace
{

const itype_id itype_backpack_lk( "backpack" );
const itype_id itype_shotgun_d_lk( "shotgun_d" );
const itype_id itype_barrel_small_lk( "barrel_small" );
const itype_id itype_stock_none_lk( "stock_none" );
const itype_id itype_belt223_lk( "belt223" );
const itype_id itype_water_clean_lk( "water_clean" );

// One item of a burning base, cycling through the shapes that make weight()
// and the other per-item lookups take their different paths.
item base_item( int n )
{
    const itype_id loose[] = { itype_2x4, itype_rock, itype_crowbar, itype_jeans, itype_tshirt,
                               itype_socks, itype_can_beans, itype_scrap, itype_glass_shard
                             };
    switch( n % 6 ) {
        case 0: {
            // a packed backpack: nested containers, a sealed liquid
            item pack( itype_backpack_lk );
            pack.put_in( item( itype_jeans ), pocket_type::CONTAINER );
            pack.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
            item bottle( itype_bottle_plastic );
            bottle.put_in( item( itype_water_clean_lk, calendar::turn, 2 ), pocket_type::CONTAINER );
            pack.put_in( bottle, pocket_type::CONTAINER );
            return pack;
        }
        case 1: {
            item gun( itype_shotgun_d_lk );
            if( n % 12 == 1 ) {
                gun.put_in( item( itype_stock_none_lk ), pocket_type::MOD );
                gun.put_in( item( itype_barrel_small_lk ), pocket_type::MOD );
            }
            return gun;
        }
        case 2: {
            item belt( itype_belt223_lk );
            belt.ammo_set( belt.ammo_default() );
            return belt;
        }
        default:
            return item( loose[n % 9] );
    }
}

void place_base( const tripoint_bub_ms &corner, int w, int h, int per_tile, bool burning,
                 int corpse_every )
{
    map &here = get_map();
    int n = 0;
    for( int dx = 0; dx < w; ++dx ) {
        for( int dy = 0; dy < h; ++dy ) {
            const tripoint_bub_ms p = corner + tripoint( dx, dy, 0 );
            for( int i = 0; i < per_tile; ++i ) {
                here.add_item( p, base_item( n++ ) );
            }
            if( corpse_every > 0 && ( dx * h + dy ) % corpse_every == 0 ) {
                place_corpses( p, 1, true );
            }
            if( burning ) {
                here.add_field( p, field_fd_fire, 2 );
            }
        }
    }
}

} // namespace

// A burning base: a 20x20 block alight over packed backpacks, guns (some
// sawn-off), full ammo belts, loose clutter and zombie corpses, next to an
// unburnt 20x20 stockpile of the same. Reports full-turn cost while waiting,
// and the cost of the repeated per-item lookups this profile is about.
// CATA_PERF_BASE_PER_TILE (default 6) items per tile, CATA_PERF_BASE_TURNS (50).
TEST_CASE( "perf_burning_base_lookups", "[.][perf][fire][lookups]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int per_tile = std::getenv( "CATA_PERF_BASE_PER_TILE" ) ?
                         std::max( 1, std::atoi( std::getenv( "CATA_PERF_BASE_PER_TILE" ) ) ) : 6;
    const int turns = std::getenv( "CATA_PERF_BASE_TURNS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_BASE_TURNS" ) ) ) : 50;
    setup_world();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms c = u.pos_bub();
    const tripoint_bub_ms fire_corner = c + tripoint( 12, -10, 0 );
    const tripoint_bub_ms stock_corner = c + tripoint( -32, -10, 0 );
    place_base( fire_corner, 20, 20, per_tile, true, 4 );
    place_base( stock_corner, 20, 20, per_tile, false, 4 );
    here.build_map_cache( 0, true );

    // lookup microbenchmarks over every top-level item of both blocks
    std::vector<item *> all;
    for( const tripoint_bub_ms &corner : { fire_corner, stock_corner } ) {
        for( int dx = 0; dx < 20; ++dx ) {
            for( int dy = 0; dy < 20; ++dy ) {
                for( item &it : here.i_at( corner + tripoint( dx, dy, 0 ) ) ) {
                    all.push_back( &it );
                }
            }
        }
    }
    // Each lookup timed on the reference (original) and fast paths in the same
    // process over the same items, interleaved, best of 7 rounds of 10 passes.
    const auto time_pass = [&]( const std::function<int64_t( const item & )> &f, int64_t &sink ) {
        const auto t0 = std::chrono::steady_clock::now();
        for( int r = 0; r < 10; ++r ) {
            for( const item *it : all ) {
                sink += f( *it );
            }
        }
        return std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() -
                t0 ).count() / 10;
    };
    const auto bench = [&]( const char *name, const std::function<int64_t( const item & )> &f ) {
        double best[2] = { 1e300, 1e300 };
        int64_t sums[2] = { 0, 0 };
        for( int round = 0; round < 7; ++round ) {
            for( int mode = 0; mode < 2; ++mode ) {
                item_lookup_reference::scope sc( mode == 0 );
                int64_t sink = 0;
                best[mode] = std::min( best[mode], time_pass( f, sink ) );
                sums[mode] = sink;
            }
        }
        printf( "%-20s ref %9.1f us/pass %7.1f ns/item | fast %9.1f us/pass %7.1f ns/item | x%.2f %s\n",
                name, best[0], best[0] * 1000.0 / all.size(), best[1], best[1] * 1000.0 / all.size(),
                best[0] / best[1], sums[0] == sums[1] ? "same" : "DIFFERENT" );
    };
    printf( "\n%zu top-level items, %d per tile\n", all.size(), per_tile );
    bench( "weight(true)", []( const item & it ) {
        return static_cast<int64_t>( to_milligram( it.weight() ) );
    } );
    bench( "weight(false)", []( const item & it ) {
        return static_cast<int64_t>( to_milligram( it.weight( false ) ) );
    } );
    bench( "get_var(gun_heat)", []( const item & it ) {
        return static_cast<int64_t>( it.get_var( "gun_heat", 0.0 ) );
    } );
    bench( "processing_speed", []( const item & it ) {
        return static_cast<int64_t>( it.processing_speed() );
    } );
    bench( "has_temperature", []( const item & it ) {
        return static_cast<int64_t>( it.has_temperature() );
    } );

    // burn_amount + apply_burn (burn path per item per turn) on copies of the
    // items, grouped by whether the item's type can hold container items
    {
        std::vector<item> copies[2];
        for( const item *it : all ) {
            copies[0].push_back( *it );
            copies[1].push_back( *it );
        }
        double best[2] = { 1e300, 1e300 };
        for( int round = 0; round < 7; ++round ) {
            for( int mode = 0; mode < 2; ++mode ) {
                item_lookup_reference::scope sc( mode == 0 );
                rng_set_engine_seed( 99 );
                const auto t0 = std::chrono::steady_clock::now();
                for( item &it : copies[mode] ) {
                    fire_data frd( 2, false );
                    if( it.burn_amount( frd ) > 0 ) {
                        // a tiny burn: heats contents, almost never adds burnt
                        it.apply_burn( 0.0001f );
                    }
                }
                best[mode] = std::min( best[mode], std::chrono::duration<double, std::micro>(
                                           std::chrono::steady_clock::now() - t0 ).count() );
            }
        }
        printf( "%-20s ref %9.1f us/pass %7.1f ns/item | fast %9.1f us/pass %7.1f ns/item | x%.2f\n",
                "burn_amount+apply", best[0], best[0] * 1000.0 / all.size(), best[1],
                best[1] * 1000.0 / all.size(), best[0] / best[1] );
    }

    // effect flag queries (Creature::has_effect_with_flag -> effect_type lookup)
    // on an avatar carrying a dozen effects
    {
        const char *effs[] = { "bleed", "debugged", "intensified", "max_effected", "drunk", "high",
                               "pkill1", "took_prozac", "cold", "hot", "wet", "bandaged"
                             };
        for( const char *e : effs ) {
            const efftype_id id( e );
            if( id.is_valid() ) {
                u.add_effect( id, 1_hours );
            }
        }
        const flag_id flags[] = { flag_id( "GRAB" ), flag_id( "GRAB_FILTER" ), flag_id( "LEVITATION" ),
                                  flag_id( "INVISIBLE" ), flag_id( "BLIND" ), flag_id( "CANNOT_MOVE" )
                                };
        double best[2] = { 1e300, 1e300 };
        int hits[2] = { 0, 0 };
        const int calls = 200000;
        for( int round = 0; round < 7; ++round ) {
            for( int mode = 0; mode < 2; ++mode ) {
                item_lookup_reference::scope sc( mode == 0 );
                int hit = 0;
                const auto t0 = std::chrono::steady_clock::now();
                for( int i = 0; i < calls; ++i ) {
                    hit += u.has_effect_with_flag( flags[i % 6] ) ? 1 : 0;
                }
                best[mode] = std::min( best[mode], std::chrono::duration<double, std::nano>(
                                           std::chrono::steady_clock::now() - t0 ).count() / calls );
                hits[mode] = hit;
            }
        }
        printf( "has_effect_with_flag (%zu effects) ref %.1f ns/call | fast %.1f ns/call | x%.2f %s\n",
                u.get_effects().size(), best[0], best[1], best[0] / best[1],
                hits[0] == hits[1] ? "same" : "DIFFERENT" );
        u.clear_effects();
    }

    // CATA_PERF_LOOKUP_REFERENCE=1 runs the turns on the reference paths
    item_lookup_reference::scope turns_mode( std::getenv( "CATA_PERF_LOOKUP_REFERENCE" ) != nullptr );
    u.assign_activity( wait_activity_actor( time_duration::from_turns( turns ) ) );
    bool finished = false;
    const std::vector<double> ms = run_game_turns_until_idle( turns + 5, finished );
    const turn_stats s = summarize( "burning base", ms, finished );
    printf( "burning base (%d/tile, %s paths): turns %d mean %.3f ms p50 %.3f max %.3f\n", per_tile,
            item_lookup_reference::use_reference ? "reference" : "fast", s.turns, s.mean_ms, s.p50_ms,
            s.max_ms );
    fflush( stdout );
}


// process_fields() over the burning base on the reference and the fast lookup
// paths, alternating, each from a freshly built scene with the same RNG seed.
// Prints best-of-3 mean ms per process_fields() call for each path. (The end
// state is not compared here: scenes built in one process are not identical,
// see perf_fire_over_items. Exactness is covered by the [lookup] tests.)
// CATA_PERF_BASE_PER_TILE (default 20), CATA_PERF_BASE_TURNS (default 60).
TEST_CASE( "perf_burning_base_fields_ab", "[.][perf][fire][lookups]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int per_tile = std::getenv( "CATA_PERF_BASE_PER_TILE" ) ?
                         std::max( 1, std::atoi( std::getenv( "CATA_PERF_BASE_PER_TILE" ) ) ) : 20;
    const int turns = std::getenv( "CATA_PERF_BASE_TURNS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_BASE_TURNS" ) ) ) : 60;
    double best[2] = { 1e300, 1e300 };
    // CATA_PERF_AB_FAST_FIRST=1 runs the fast path first in each round
    const bool fast_first = std::getenv( "CATA_PERF_AB_FAST_FIRST" ) != nullptr;
    for( int round = 0; round < 3; ++round ) {
        for( int step = 0; step < 2; ++step ) {
            const int mode = fast_first ? 1 - step : step;
            item_lookup_reference::scope sc( mode == 0 );
            rng_set_engine_seed( 777 );
            setup_world();
            calendar::turn = calendar::turn_zero + 2_days + 12_hours;
            map &here = get_map();
            const tripoint_bub_ms fire_corner = get_avatar().pos_bub() + tripoint( 12, -10, 0 );
            place_base( fire_corner, 20, 20, per_tile, true, 4 );
            here.build_map_cache( 0, true );
            rng_set_engine_seed( 12345 );
            double total = 0;
            for( int t = 0; t < turns; ++t ) {
                const auto t0 = std::chrono::steady_clock::now();
                here.process_fields();
                total += std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                         t0 ).count();
                calendar::turn += 1_turns;
            }
            best[mode] = std::min( best[mode], total / turns );
            printf( "round %d %-9s %8.3f ms/process_fields\n", round, mode == 0 ? "reference" : "fast",
                    total / turns );
            fflush( stdout );
        }
    }
    printf( "process_fields, burning base %d/tile: reference %.3f ms, fast %.3f ms, x%.2f\n",
            per_tile, best[0], best[1], best[0] / best[1] );
}

// The NPC vision memo (src/npc_vision_memo.h) in a refugee-center-like hall: 30
// idle NPCs inside brick walls, ~40 zombies wandering outside, the avatar
// waiting (as while reading). Every NPC assesses danger every turn and asks
// whether it sees each monster. Memo off and on, interleaved (the order swaps
// every rep), same seed; per turn p50/p95/p99/max.
//   CATA_PERF_REPS=n (default 3), CATA_PERF_MAX_TURNS=n (default 300),
//   CATA_PERF_NPC_HOUR=h (default 23: night; 12 for day)
TEST_CASE( "perf_npc_refugee_hall", "[.][perf][npc_vision_bench]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = max_turns_from_env( 300 );
    const char *reps_env = std::getenv( "CATA_PERF_REPS" );
    const int reps = reps_env ? std::max( 1, std::atoi( reps_env ) ) : 3;
    const char *hour_env = std::getenv( "CATA_PERF_NPC_HOUR" );
    const int hour = hour_env ? std::atoi( hour_env ) : 23;
    const bool old = npc_vision_memo::enabled;
    std::vector<double> all_ms[2];
    const auto pct = []( std::vector<double> v, double p ) {
        std::sort( v.begin(), v.end() );
        return v[std::min( v.size() - 1, static_cast<size_t>( p * v.size() ) )];
    };
    const auto run = [&]( bool memo ) {
        npc_vision_memo::enabled = memo;
        rng_set_engine_seed( 4711 );
        set_time( calendar::turn_zero + 3_days + time_duration::from_hours( hour ) );
        npc_vision_scene::options o;
        npc_vision_scene::build( o );
        rng_set_engine_seed( 4711 );
        std::vector<double> ms;
        for( int t = 0; t < turns; ++t ) {
            npc_vision_scene::keep_avatar();
            const auto start = std::chrono::steady_clock::now();
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                          start ).count() );
        }
        clear_creatures();
        clear_npcs();
        return ms;
    };
    // warm-up
    run( true );
    printf( "\nperf_npc_refugee_hall: %d NPCs, %d monsters, hour %d, %d turns per run\n", 30, 40, hour,
            turns );
    printf( "%-4s %-5s %8s %8s %8s %8s %8s\n", "rep", "memo", "mean", "p50", "p95", "p99", "max" );
    for( int rep = 0; rep < reps; ++rep ) {
        for( int step = 0; step < 2; ++step ) {
            const bool memo = ( rep % 2 == 0 ) ? step == 1 : step == 0;
            const std::vector<double> ms = run( memo );
            all_ms[memo ? 1 : 0].insert( all_ms[memo ? 1 : 0].end(), ms.begin(), ms.end() );
            printf( "%-4d %-5s %8.3f %8.3f %8.3f %8.3f %8.3f\n", rep, memo ? "on" : "off",
                    std::accumulate( ms.begin(), ms.end(), 0.0 ) / ms.size(), pct( ms, 0.5 ), pct( ms, 0.95 ),
                    pct( ms, 0.99 ), pct( ms, 1.0 ) );
            fflush( stdout );
        }
    }
    for( int m = 0; m < 2; ++m ) {
        const std::vector<double> &ms = all_ms[m];
        printf( "all  %-5s %8.3f %8.3f %8.3f %8.3f %8.3f\n", m ? "on" : "off",
                std::accumulate( ms.begin(), ms.end(), 0.0 ) / ms.size(), pct( ms, 0.5 ), pct( ms, 0.95 ),
                pct( ms, 0.99 ), pct( ms, 1.0 ) );
    }
    fflush( stdout );
    npc_vision_memo::enabled = old;
}
