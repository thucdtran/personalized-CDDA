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
#include "crafting_gui_helpers.h"
#include "game.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_location.h"
#include "item_wakeup.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "perf.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "skill.h"
#include "temp_crafting_inventory.h"
#include "point.h"
#include "type_id.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_sledge( "sledge" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_box_medium_wood( "box_medium_wood" );

static const mtype_id mon_zombie( "mon_zombie" );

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
    const std::string report = cata_timer::stats_report( 1.0 );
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

void setup_world()
{
    clear_map_without_vision();
    clear_avatar();
    set_time_to_day();
    get_avatar().setpos( get_map(), tripoint_bub_ms( 60, 60, 0 ) );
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

void place_corpses( const tripoint_bub_ms &pos, int count )
{
    map &here = get_map();
    for( int i = 0; i < count; ++i ) {
        here.add_item( pos, item::make_corpse( mon_zombie, calendar::turn ) );
    }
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
                     int clutter_items, int max_turns )
{
    setup_world();
    arm_avatar( weapon );
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms pile = u.pos_bub() + tripoint::east;
    place_corpses( pile, corpses );
    if( clutter_items > 0 ) {
        place_clutter( u.pos_bub(), clutter_items, 6 );
    }
    u.assign_activity( pulp_activity_actor( here.get_abs( pile ) ) );

    cata_timer::reset_stats();
    bool finished = false;
    const std::vector<double> ms = run_game_turns_until_idle( max_turns, finished );
    write_timer_report( label );
    return summarize( label, ms, finished );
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
        print_row( run_pulp( string_format( "pulp %d zombie corpses (sledge)", n ), n, itype_sledge, 0,
                             max_turns ) );
    }
    for( int n : { 1, 20 } ) {
        print_row( run_pulp( string_format( "pulp %d zombie corpses (unarmed)", n ), n,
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
