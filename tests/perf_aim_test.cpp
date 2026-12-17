// Performance probes for the advanced inventory manager (AIM), the container
// examine menu, the "V" surroundings list and the pickup menu listing, with
// big piles. Hidden from normal runs ("[.]"); run explicitly:
//   ./tests/cata_test "perf_aim_scaling"
// Each probe times one operation at several item counts N and fits the
// exponent k in time ~ N^k (k ~ 1 linear, k ~ 2 quadratic).
// CATA_PERF_AIM_NS="1000,4000" overrides the item counts.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "advanced_inv.h"
#include "advanced_inv_area.h"
#include "advanced_inv_listitem.h"
#include "advanced_inv_pane.h"
#include "avatar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "display_stack_key.h"
#include "game.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "surroundings_menu.h"
#include "type_id.h"
#include "veh_type.h"
#include "vehicle.h"
#include "vpart_position.h"

static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );
static const itype_id itype_2x4( "2x4" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_socks( "socks" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );

static const vproto_id vehicle_prototype_car( "car" );

namespace
{

double ms_since( std::chrono::steady_clock::time_point start )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

// Run fn repeatedly until at least min_ms has elapsed; return ms per call.
double time_per_call( const std::function<void()> &fn, double min_ms = 30.0, int max_reps = 1000 )
{
    int reps = 0;
    const auto start = std::chrono::steady_clock::now();
    double elapsed = 0;
    do {
        fn();
        ++reps;
        elapsed = ms_since( start );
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
    printf( "%-62s", p.name.c_str() );
    for( const auto &[n, ms] : p.points ) {
        printf( "  N=%-6.0f %10.3f ms", n, ms );
    }
    printf( "   k = %.2f\n", fit_exponent( p.points ) );
    fflush( stdout );
}

std::vector<int> probe_sizes()
{
    std::vector<int> ns = { 1000, 4000, 16000 };
    if( const char *v = std::getenv( "CATA_PERF_AIM_NS" ) ) {
        ns.clear();
        std::stringstream ss( v );
        std::string tok;
        while( std::getline( ss, tok, ',' ) ) {
            ns.push_back( std::max( 1, std::atoi( tok.c_str() ) ) );
        }
    }
    return ns;
}

const std::map<aim_location, std::string> loc_action {
    {aim_location::AIM_INVENTORY, "ITEMS_INVENTORY"},
    {aim_location::AIM_SOUTHWEST, "ITEMS_SW"},
    {aim_location::AIM_SOUTH, "ITEMS_S"},
    {aim_location::AIM_SOUTHEAST, "ITEMS_SE"},
    {aim_location::AIM_WEST, "ITEMS_W"},
    {aim_location::AIM_CENTER, "ITEMS_CE"},
    {aim_location::AIM_EAST, "ITEMS_E"},
    {aim_location::AIM_NORTHWEST, "ITEMS_NW"},
    {aim_location::AIM_NORTH, "ITEMS_N"},
    {aim_location::AIM_NORTHEAST, "ITEMS_NE"},
    {aim_location::AIM_ALL, "ITEMS_AROUND"},
};

void recalc_panes( advanced_inventory &advinv )
{
    advinv.recalc_pane( advanced_inventory::side::left );
    advinv.recalc_pane( advanced_inventory::side::right );
}

// Mirrors advanced_inventory_test.cpp: source pane shows sloc, the other dloc.
void init_panes( advanced_inventory &advinv, aim_location sloc, aim_location dloc )
{
    advanced_inventory::side src = advinv.get_src();
    if( advinv.get_pane( src ).get_area() != dloc ) {
        advinv.process_action( loc_action.at( dloc ) );
    }
    advinv.process_action( "TOGGLE_TAB" );
    src = advinv.get_src();
    if( advinv.get_pane( src ).get_area() != sloc ) {
        advinv.process_action( loc_action.at( sloc ) );
    }
    recalc_panes( advinv );
}

enum class pile_kind {
    rods,       // N identical rods: one display stack
    kinds10,    // 10 item types, N/10 each: 10 display stacks
    distinct,   // N labelled rods that don't stack with each other: N rows, N names
    pairs,      // N rods in two variants, interleaved: 2 rows
};

const char *kind_name( pile_kind k )
{
    switch( k ) {
        case pile_kind::rods:
            return "identical rods";
        case pile_kind::kinds10:
            return "10 kinds";
        case pile_kind::distinct:
            return "distinct (labelled) rods";
        case pile_kind::pairs:
            return "2 rod variants interleaved";
    }
    return "";
}

item make_pile_item( pile_kind k, int i )
{
    static const itype_id kinds[] = { itype_2x4, itype_rock, itype_crowbar, itype_jeans, itype_tshirt,
                                      itype_socks, itype_can_beans, itype_scrap, itype_glass_shard,
                                      itype_bottle_plastic
                                    };
    if( k == pile_kind::kinds10 ) {
        return item( kinds[i % 10] );
    }
    item it( itype_welding_rod_steel );
    // a label (a string var) keeps items from stacking, and names them
    if( k == pile_kind::distinct ) {
        it.set_var( "item_label", "rod " + std::to_string( i ) );
    } else if( k == pile_kind::pairs ) {
        it.set_var( "perf_id", std::to_string( i % 2 ) );
    }
    return it;
}

void setup_world()
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    get_map().build_map_cache( 0, true );
}

void fill_tile( const tripoint_bub_ms &p, pile_kind k, int n )
{
    map &here = get_map();
    for( int i = 0; i < n; ++i ) {
        here.add_item( p, make_pile_item( k, i ) );
    }
}

// n items spread over the 3x3 tiles around (and under) the avatar
void fill_around( pile_kind k, int n )
{
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( int i = 0; i < n; ++i ) {
        here.add_item( c + tripoint( i % 3 - 1, ( i / 3 ) % 3 - 1, 0 ), make_pile_item( k, i ) );
    }
}

// A debug backpack holding n items, lying east of the avatar.
item_location container_on_ground( pile_kind k, int n )
{
    map &here = get_map();
    const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
    item &bag = here.add_item( p, item( itype_debug_backpack ) );
    int stored = 0;
    for( int i = 0; i < n; ++i ) {
        if( bag.put_in( make_pile_item( k, i ), pocket_type::CONTAINER ).success() ) {
            ++stored;
        }
    }
    REQUIRE( stored == n );
    return item_location( map_cursor( here.get_abs( p ) ), &bag );
}

// Car with n items in its biggest cargo part; the avatar stands on that part.
vehicle *car_with_cargo( pile_kind k, int n )
{
    map &here = get_map();
    vehicle *veh = here.add_vehicle( vehicle_prototype_car, tripoint_bub_ms( 50, 50, 0 ), 0_degrees, 0,
                                     veh_spawn_status::UNDAMAGED );
    REQUIRE( veh != nullptr );
    int cargo_idx = -1;
    units::volume best = 0_ml;
    for( const vpart_reference &vpr : veh->get_all_parts() ) {
        if( vpr.has_feature( "CARGO" ) && vpr.info().size > best ) {
            best = vpr.info().size;
            cargo_idx = vpr.part_index();
        }
    }
    REQUIRE( cargo_idx >= 0 );
    vehicle_stack cargo = veh->get_items( veh->part( cargo_idx ) );
    while( !cargo.empty() ) {
        cargo.erase( cargo.begin() );
    }
    int stored = 0;
    for( int i = 0; i < n; ++i ) {
        if( veh->add_item( here, veh->part( cargo_idx ), make_pile_item( k, i ) ) ) {
            ++stored;
        }
    }
    REQUIRE( stored == n );
    g->place_player( veh->bub_part_pos( here, cargo_idx ) );
    here.build_map_cache( 0, true );
    return veh;
}

} // namespace

TEST_CASE( "perf_aim_scaling", "[.][perf][aim]" )
{
    const std::vector<int> ns = probe_sizes();
    // CATA_PERF_AIM_REFERENCE=1 times the original code paths (kill switches off)
    const bool reference = std::getenv( "CATA_PERF_AIM_REFERENCE" ) != nullptr;
    display_stacking::use_keys = !reference;
    item_tab_data::use_name_index = !reference;
    printf( "\nAIM / examine / V-list probes (k = fitted exponent)%s\n",
            reference ? " -- REFERENCE (original) code paths" : "" );

    // CATA_PERF_AIM_SECTION=1|2|3 runs one section only
    const char *only = std::getenv( "CATA_PERF_AIM_SECTION" );
    const auto run_section = [only]( int s ) {
        return only == nullptr || std::atoi( only ) == s;
    };
    // CATA_PERF_AIM_SKIP_DISTINCT=1 skips the distinct piles (slow on the reference paths)
    const bool skip_distinct = std::getenv( "CATA_PERF_AIM_SKIP_DISTINCT" ) != nullptr;

    // 1. AIM: one tile with N items; open, sort, filter, move one item.
    for( pile_kind k : {
             pile_kind::rods, pile_kind::kinds10, pile_kind::distinct, pile_kind::pairs
         } ) {
        probe open{ string_format( "AIM open tile, %s", kind_name( k ) ), {} };
        probe sort{ string_format( "AIM re-sort by name, %s", kind_name( k ) ), {} };
        probe filt{ string_format( "AIM filter \"rod\", %s", kind_name( k ) ), {} };
        probe move{ string_format( "AIM move 1 item + refresh, %s", kind_name( k ) ), {} };
        if( !run_section( 1 ) ) {
            break;
        }
        if( skip_distinct && k == pile_kind::distinct ) {
            continue;
        }
        for( int n : ns ) {
            setup_world();
            fill_tile( get_avatar().pos_bub() + tripoint::east, k, n );
            advanced_inventory advinv;
            advinv.init();
            init_panes( advinv, AIM_EAST, AIM_WEST );
            advanced_inventory_pane &spane = advinv.get_pane( advinv.get_src() );
            REQUIRE( !spane.items.empty() );
            open.points.emplace_back( n, time_per_call( [&]() {
                advinv.recalc_pane( advinv.get_src() );
            }, 30.0, 20 ) );
            sort.points.emplace_back( n, time_per_call( [&]() {
                spane.sortby = SORTBY_NAME;
                advinv.recalc_pane( advinv.get_src() );
                spane.sortby = SORTBY_NONE;
            }, 30.0, 20 ) );
            filt.points.emplace_back( n, time_per_call( [&]() {
                spane.set_filter( "rod" );
                advinv.recalc_pane( advinv.get_src() );
                spane.set_filter( "" );
            }, 30.0, 20 ) );
            advinv.recalc_pane( advinv.get_src() );
            spane.index = 0;
            const auto start = std::chrono::steady_clock::now();
            advinv.process_action( "MOVE_SINGLE_ITEM" );
            process_activity( get_avatar() );
            recalc_panes( advinv );
            move.points.emplace_back( n, ms_since( start ) );
        }
        for( const probe *p : {
                 &open, &sort, &filt, &move
             } ) {
            print_probe( *p );
        }
    }

    // 2. AIM over all 9 tiles, a container, and vehicle cargo.
    if( run_section( 2 ) ) {
        probe all{ "AIM open all 9 tiles, identical rods", {} };
        probe all_d{ "AIM open all 9 tiles, distinct rods", {} };
        probe cont{ "AIM open container, identical rods", {} };
        probe cont_d{ "AIM open container, distinct rods", {} };
        probe veh{ "AIM open vehicle cargo, identical rods", {} };
        probe veh_d{ "AIM open vehicle cargo, distinct rods", {} };
        for( int n : ns ) {
            for( pile_kind k : {
                     pile_kind::rods, pile_kind::distinct
                 } ) {
                const bool d = k == pile_kind::distinct;
                if( skip_distinct && d ) {
                    continue;
                }
                {
                    setup_world();
                    fill_around( k, n );
                    advanced_inventory advinv;
                    advinv.init();
                    init_panes( advinv, AIM_ALL, AIM_INVENTORY );
                    ( d ? all_d : all ).points.emplace_back( n, time_per_call( [&]() {
                        advinv.recalc_pane( advinv.get_src() );
                    }, 30.0, 20 ) );
                }
                {
                    setup_world();
                    item_location bag = container_on_ground( k, n );
                    advanced_inventory advinv;
                    advinv.init();
                    init_panes( advinv, AIM_EAST, AIM_WEST );
                    advanced_inventory_pane &spane = advinv.get_pane( advinv.get_src() );
                    spane.container = bag;
                    spane.container_base_loc = AIM_EAST;
                    spane.set_area( advinv.get_one_square( AIM_CONTAINER ) );
                    advinv.recalc_pane( advinv.get_src() );
                    REQUIRE( !spane.items.empty() );
                    ( d ? cont_d : cont ).points.emplace_back( n, time_per_call( [&]() {
                        advinv.recalc_pane( advinv.get_src() );
                    }, 30.0, 20 ) );
                }
                // a vehicle part holds at most 4096 items
                if( n <= 4096 ) {
                    setup_world();
                    car_with_cargo( k, n );
                    advanced_inventory advinv;
                    advinv.init();
                    init_panes( advinv, AIM_CENTER, AIM_WEST );
                    advanced_inventory_pane &spane = advinv.get_pane( advinv.get_src() );
                    spane.set_area( advinv.get_one_square( AIM_CENTER ), true );
                    advinv.recalc_pane( advinv.get_src() );
                    REQUIRE( !spane.items.empty() );
                    ( d ? veh_d : veh ).points.emplace_back( n, time_per_call( [&]() {
                        advinv.recalc_pane( advinv.get_src() );
                    }, 30.0, 20 ) );
                }
            }
        }
        for( const probe *p : {
                 &all, &all_d, &cont, &cont_d, &veh, &veh_d
             } ) {
            print_probe( *p );
        }
    }

    // 3. Container examine, V list, pickup menu listing.
    if( run_section( 3 ) ) {
        probe exam{ "examine container: add_contained_items, identical", {} };
        probe exam_d{ "examine container: add_contained_items, distinct", {} };
        probe vlist{ "V list: item_tab_data::init, identical on 9 tiles", {} };
        probe vlist_d{ "V list: item_tab_data::init, distinct on 9 tiles", {} };
        probe vlist_k{ "V list: item_tab_data::init, 10 kinds on 9 tiles", {} };
        probe pick{ "pickup menu: add_map_items, identical on 1 tile", {} };
        probe pick_d{ "pickup menu: add_map_items, distinct on 1 tile", {} };
        for( int n : ns ) {
            for( pile_kind k : {
                     pile_kind::rods, pile_kind::distinct
                 } ) {
                const bool d = k == pile_kind::distinct;
                if( skip_distinct && d ) {
                    continue;
                }
                setup_world();
                item_location bag = container_on_ground( k, n );
                ( d ? exam_d : exam ).points.emplace_back( n, time_per_call( [&]() {
                    inventory_examiner ex( get_avatar(), bag );
                    ex.add_contained_items( bag );
                }, 30.0, 20 ) );

                setup_world();
                fill_tile( get_avatar().pos_bub() + tripoint::east, k, n );
                ( d ? pick_d : pick ).points.emplace_back( n, time_per_call( [&]() {
                    pickup_selector ps( get_avatar() );
                    ps.add_map_items( get_avatar().pos_bub() + tripoint::east );
                }, 30.0, 20 ) );
            }
            for( pile_kind k : {
                     pile_kind::rods, pile_kind::distinct, pile_kind::kinds10
                 } ) {
                if( skip_distinct && k == pile_kind::distinct ) {
                    continue;
                }
                setup_world();
                fill_around( k, n );
                probe &p = k == pile_kind::rods ? vlist : k == pile_kind::distinct ? vlist_d : vlist_k;
                {
                    item_tab_data t;
                    t.init( get_avatar(), get_map() );
                    REQUIRE( !t.item_list.empty() );
                }
                p.points.emplace_back( n, time_per_call( [&]() {
                    item_tab_data t;
                    t.init( get_avatar(), get_map() );
                }, 30.0, 20 ) );
            }
        }
        for( const probe *p : {
                 &exam, &exam_d, &vlist, &vlist_d, &vlist_k, &pick, &pick_d
             } ) {
            print_probe( *p );
        }
    }
    display_stacking::use_keys = true;
    item_tab_data::use_name_index = true;
}
