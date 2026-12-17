// Equivalence tests for the item-list grouping speedups (see
// src/display_stack_key.h): AIM stacking, the "V" surroundings list, and the
// container examine / inventory menu. Each test builds the same list with the
// original code path (kill switch off) and the new one, and requires identical
// output: same rows, same order, same names, counts, volumes and items.

#include <algorithm>
#include <cstddef>
#include <list>
#include <string>
#include <vector>

#include "advanced_inv.h"
#include "advanced_inv_area.h"
#include "advanced_inv_listitem.h"
#include "advanced_inv_pane.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "display_stack_key.h"
#include "flag.h"
#include "game.h"
#include "inventory_listing_fastpath.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_category.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_selector.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "surroundings_menu.h"
#include "type_id.h"
#include "units.h"
#include "veh_type.h"
#include "vehicle.h"
#include "vpart_position.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_apple( "apple" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_knife_combat( "knife_combat" );
static const itype_id itype_test_9mm_ammo( "test_9mm_ammo" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

static const mtype_id mon_zombie( "mon_zombie" );
static const mtype_id mon_zombie_dog( "mon_zombie_dog" );

static const vproto_id vehicle_prototype_car( "car" );

namespace
{

// A deterministic mix of items that do and don't display-stack: identical
// copies, damage levels, favourites, burn, tags, string/number/ignored vars,
// corpses, rot states, charge-counted ammo, and containers with contents.
// Variant v of index i; copies of the same (i % period) are meant to collide.
item corpus_item( int i )
{
    const int v = i % 23;
    switch( v ) {
        case 0:
        case 1:
            return item( itype_welding_rod_steel );
        case 2: {
            item it( itype_welding_rod_steel );
            it.set_var( "label", std::string( "box " ) + std::to_string( i % 3 ) );
            return it;
        }
        case 3: {
            item it( itype_welding_rod_steel );
            it.set_var( "perf_number", i % 4 );
            return it;
        }
        case 4: {
            item it( itype_welding_rod_steel );
            // ignored by stacking
            it.set_var( "dirt", i % 5 );
            it.set_var( "shot_counter", i % 3 );
            return it;
        }
        case 5: {
            item it( itype_jeans );
            it.set_damage( ( i % 5 ) * 1000 );
            return it;
        }
        case 6: {
            item it( itype_jeans );
            it.set_favorite( i % 2 == 0 );
            return it;
        }
        case 7: {
            item it( itype_jeans );
            if( i % 3 == 0 ) {
                it.set_flag( flag_FILTHY );
            }
            return it;
        }
        case 8: {
            item it( itype_tshirt );
            it.burnt = i % 3;
            return it;
        }
        case 9: {
            item it( itype_tshirt );
            it.wetness = ( i % 3 ) * 50;
            return it;
        }
        case 10: {
            item it = item::make_corpse( mon_zombie, calendar::turn );
            it.set_rot( ( i % 3 ) * 2_days );
            return it;
        }
        case 11:
            return item::make_corpse( i % 2 ? mon_zombie : mon_zombie_dog, calendar::turn );
        case 12:
            return item::make_corpse( mon_zombie, calendar::turn, i % 2 ? "Alice" : "Bob" );
        case 13: {
            item it( itype_apple );
            it.set_rot( ( i % 4 ) * 1_days );
            return it;
        }
        case 14:
            return item( itype_apple );
        case 15:
            return item( itype_test_9mm_ammo, calendar::turn, 5 );
        case 16: {
            item it( itype_2x4 );
            it.set_degradation( ( i % 3 ) * 500 );
            return it;
        }
        case 17: {
            item bag( itype_debug_backpack );
            if( i % 2 ) {
                bag.put_in( item( itype_welding_rod_steel ), pocket_type::CONTAINER );
            }
            return bag;
        }
        case 18: {
            item bag( itype_debug_backpack );
            bag.put_in( item( i % 3 ? itype_jeans : itype_tshirt ), pocket_type::CONTAINER );
            return bag;
        }
        case 19: {
            item it( itype_knife_combat );
            it.active = i % 2 == 0;
            return it;
        }
        case 20: {
            item it( itype_knife_combat );
            it.set_var( "label", i % 2 ? std::string( "a" ) : std::string( "b" ) );
            it.set_var( "perf_number", 7 );
            return it;
        }
        case 21: {
            item it( itype_2x4 );
            it.set_var( "nested", diag_value( diag_array{ diag_value( 1.0 ), diag_value( std::string( i % 2 ? "x" : "y" ) ) } ) );
            return it;
        }
        default:
            return item( itype_2x4 );
    }
}

// runs == false: interleaved, so equal items are rarely adjacent.
// runs == true: grouped by variant, so equal items come in runs that end and
// resume (the grouping code takes runs of matching neighbours first).
std::vector<item> corpus( int n, bool runs = false )
{
    std::vector<int> order;
    order.reserve( n );
    for( int i = 0; i < n; ++i ) {
        order.push_back( ( i * 7 ) % n );
    }
    if( runs ) {
        std::stable_sort( order.begin(), order.end(), []( int a, int b ) {
            return a % 23 < b % 23;
        } );
    }
    std::vector<item> ret;
    ret.reserve( n );
    for( const int i : order ) {
        ret.push_back( corpus_item( i ) );
    }
    return ret;
}

struct row {
    std::string name;
    std::string name_without_prefix;
    int stacks;
    int idx;
    unsigned int contents_count;
    bool autopickup;
    bool from_vehicle;
    aim_location area;
    units::volume volume;
    units::mass weight;
    const item_category *cat;
    std::vector<const item *> items;

    bool operator==( const row &o ) const {
        return name == o.name && name_without_prefix == o.name_without_prefix && stacks == o.stacks &&
               idx == o.idx && contents_count == o.contents_count && autopickup == o.autopickup &&
               from_vehicle == o.from_vehicle && area == o.area && volume == o.volume &&
               weight == o.weight && cat == o.cat && items == o.items;
    }
};

std::vector<row> rows_of( const advanced_inventory_pane &pane )
{
    std::vector<row> ret;
    for( const advanced_inv_listitem &it : pane.items ) {
        row r{ it.name, it.name_without_prefix, it.stacks, it.idx, it.contents_count, it.autopickup,
               it.from_vehicle, it.area, it.volume, it.weight, it.cat, {} };
        for( const item_location &loc : it.items ) {
            r.items.push_back( loc.get_item() );
        }
        ret.push_back( r );
    }
    return ret;
}

// The pane rows with the original grouping and with the keyed one.
void compare_pane( advanced_inventory &advinv, advanced_inventory::side side, size_t min_rows )
{
    display_stacking::use_keys = false;
    advinv.recalc_pane( side );
    const std::vector<row> before = rows_of( advinv.get_pane( side ) );
    display_stacking::use_keys = true;
    advinv.recalc_pane( side );
    const std::vector<row> after = rows_of( advinv.get_pane( side ) );
    INFO( "rows before " << before.size() << ", after " << after.size() );
    CHECK( before.size() >= min_rows );
    REQUIRE( before.size() == after.size() );
    for( size_t i = 0; i < before.size(); ++i ) {
        INFO( "row " << i << ": " << before[i].name << " x" << before[i].stacks << " vs " <<
              after[i].name << " x" << after[i].stacks );
        CHECK( before[i] == after[i] );
    }
}

void reset_world()
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    get_map().build_map_cache( 0, true );
}

} // namespace

TEST_CASE( "display_stack_key_is_shared_by_items_that_display_stack", "[item][advanced_inv]" )
{
    const std::vector<item> items = corpus( 23 * 6 );
    int stacking_pairs = 0;
    int key_differs = 0;
    for( const item &a : items ) {
        for( const item &b : items ) {
            const bool stacks = a.display_stacked_with( b );
            const bool same_key = a.display_stack_key() == b.display_stack_key();
            if( stacks ) {
                ++stacking_pairs;
                INFO( a.tname() << " / " << b.tname() );
                CHECK( same_key );
            }
            if( !same_key ) {
                ++key_differs;
            }
        }
    }
    // the corpus exercises both outcomes
    CHECK( stacking_pairs > static_cast<int>( items.size() ) );
    CHECK( key_differs > 0 );
}

TEST_CASE( "aim_i_stacked_matches_reference", "[advanced_inv]" )
{
    const bool runs = GENERATE( false, true );
    INFO( ( runs ? "runs" : "interleaved" ) );
    reset_world();
    map &here = get_map();
    const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
    for( item &it : corpus( 23 * 9, runs ) ) {
        here.add_item( p, it );
    }
    advanced_inventory advinv;
    advinv.init();
    advanced_inv_area &square = advinv.get_one_square( AIM_EAST );
    const advanced_inv_area::itemstack ref = advanced_inv_area::i_stacked_reference( here.i_at( p ) );
    const advanced_inv_area::itemstack keyed = square.i_stacked( here.i_at( p ) );
    CHECK( ref.size() > 10 );
    CHECK( ref == keyed );
}

TEST_CASE( "aim_item_list_to_stack_matches_reference", "[advanced_inv]" )
{
    const bool runs = GENERATE( false, true );
    INFO( ( runs ? "runs" : "interleaved" ) );
    reset_world();
    map &here = get_map();
    const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
    item &bag = here.add_item( p, item( itype_debug_backpack ) );
    for( item &it : corpus( 23 * 9, runs ) ) {
        REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
    }
    const item_location parent( map_cursor( here.get_abs( p ) ), &bag );
    const std::list<item *> top = bag.all_items_top();
    const std::vector<std::vector<item_location>> ref = item_list_to_stack_reference( parent, top );
    const std::vector<std::vector<item_location>> keyed = item_list_to_stack( parent, top );
    CHECK( ref.size() > 10 );
    REQUIRE( ref.size() == keyed.size() );
    for( size_t i = 0; i < ref.size(); ++i ) {
        REQUIRE( ref[i].size() == keyed[i].size() );
        for( size_t j = 0; j < ref[i].size(); ++j ) {
            CHECK( ref[i][j].get_item() == keyed[i][j].get_item() );
            CHECK( ref[i][j].parent_item() == keyed[i][j].parent_item() );
        }
    }
}

TEST_CASE( "aim_listing_same_with_and_without_stack_keys", "[advanced_inv]" )
{
    const bool runs = GENERATE( false, true );
    INFO( ( runs ? "runs" : "interleaved" ) );
    const int n = 23 * 8;
    SECTION( "one tile" ) {
        reset_world();
        map &here = get_map();
        for( item &it : corpus( n, runs ) ) {
            here.add_item( get_avatar().pos_bub() + tripoint::east, it );
        }
        advanced_inventory advinv;
        advinv.init();
        advinv.process_action( "ITEMS_E" );
        compare_pane( advinv, advinv.get_src(), 10 );
        advanced_inventory_pane &pane = advinv.get_pane( advinv.get_src() );
        for( advanced_inv_sortby s : {
                 SORTBY_NAME, SORTBY_WEIGHT, SORTBY_VOLUME, SORTBY_CATEGORY, SORTBY_DAMAGE, SORTBY_SPOILAGE,
                 SORTBY_STACKS
             } ) {
            pane.sortby = s;
            compare_pane( advinv, advinv.get_src(), 10 );
        }
        pane.sortby = SORTBY_NONE;
        pane.set_filter( "jeans" );
        compare_pane( advinv, advinv.get_src(), 2 );
        pane.set_filter( "" );
    }
    SECTION( "all nine tiles" ) {
        reset_world();
        map &here = get_map();
        int i = 0;
        for( item &it : corpus( n, runs ) ) {
            here.add_item( get_avatar().pos_bub() + tripoint( i % 3 - 1, ( i / 3 ) % 3 - 1, 0 ), it );
            ++i;
        }
        advanced_inventory advinv;
        advinv.init();
        advinv.process_action( "ITEMS_AROUND" );
        compare_pane( advinv, advinv.get_src(), 30 );
    }
    SECTION( "container" ) {
        reset_world();
        map &here = get_map();
        const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
        item &bag = here.add_item( p, item( itype_debug_backpack ) );
        for( item &it : corpus( n, runs ) ) {
            REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
        }
        advanced_inventory advinv;
        advinv.init();
        advanced_inventory_pane &pane = advinv.get_pane( advinv.get_src() );
        pane.container = item_location( map_cursor( here.get_abs( p ) ), &bag );
        pane.container_base_loc = AIM_EAST;
        pane.set_area( advinv.get_one_square( AIM_CONTAINER ) );
        compare_pane( advinv, advinv.get_src(), 10 );
    }
    SECTION( "carried" ) {
        reset_world();
        avatar &u = get_avatar();
        u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
        for( item &it : corpus( n, runs ) ) {
            u.i_add( it );
        }
        advanced_inventory advinv;
        advinv.init();
        advinv.process_action( "ITEMS_INVENTORY" );
        compare_pane( advinv, advinv.get_src(), 10 );
    }
    SECTION( "vehicle cargo" ) {
        reset_world();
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
        for( item &it : corpus( n, runs ) ) {
            veh->add_item( here, veh->part( cargo_idx ), it );
        }
        g->place_player( veh->bub_part_pos( here, cargo_idx ) );
        here.build_map_cache( 0, true );
        advanced_inventory advinv;
        advinv.init();
        advanced_inventory_pane &pane = advinv.get_pane( advinv.get_src() );
        pane.set_area( advinv.get_one_square( AIM_CENTER ), true );
        compare_pane( advinv, advinv.get_src(), 10 );
    }
    display_stacking::use_keys = true;
}

TEST_CASE( "surroundings_item_list_same_with_and_without_name_index", "[advanced_inv][ui]" )
{
    const bool runs = GENERATE( false, true );
    INFO( ( runs ? "runs" : "interleaved" ) );
    reset_world();
    map &here = get_map();
    int i = 0;
    for( item &it : corpus( 23 * 12, runs ) ) {
        here.add_item( get_avatar().pos_bub() + tripoint( i % 7 - 3, ( i / 7 ) % 7 - 3, 0 ), it );
        ++i;
    }
    struct entry {
        std::string name;
        int total;
        std::vector<std::tuple<tripoint_rel_ms, int, const item *>> groups;
        bool operator==( const entry &o ) const {
            return name == o.name && total == o.total && groups == o.groups;
        }
    };
    const auto collect = []() {
        item_tab_data t;
        t.init( get_avatar(), get_map() );
        std::vector<entry> ret;
        for( map_entity_stack<item> *s : t.item_list ) {
            entry e{ s->get_selected_name(), s->totalcount, {} };
            for( const auto &g : s->entities ) {
                e.groups.emplace_back( g.pos, g.count, g.entity );
            }
            ret.push_back( e );
        }
        return ret;
    };
    item_tab_data::use_name_index = false;
    const std::vector<entry> before = collect();
    item_tab_data::use_name_index = true;
    const std::vector<entry> after = collect();
    CHECK( before.size() > 10 );
    REQUIRE( before.size() == after.size() );
    for( size_t k = 0; k < before.size(); ++k ) {
        INFO( before[k].name << " vs " << after[k].name );
        CHECK( before[k] == after[k] );
    }
}

namespace
{

class key_test_selector : public inventory_selector
{
    public:
        using inventory_selector::inventory_selector;
        using inventory_selector::get_all_columns;
};

class key_test_pickup : public pickup_selector
{
    public:
        using pickup_selector::pickup_selector;
        using inventory_selector::get_all_columns;
};

class key_test_examiner : public inventory_examiner
{
    public:
        using inventory_examiner::inventory_examiner;
        using inventory_selector::get_all_columns;
};

struct entry_sig {
    const item_category *cat;
    std::vector<const item *> items;
    int indent;
    bool chevron;
    bool collapsed;
    bool collated;
    std::string name;
    bool operator==( const entry_sig &o ) const {
        return cat == o.cat && items == o.items && indent == o.indent && chevron == o.chevron &&
               collapsed == o.collapsed && collated == o.collated && name == o.name;
    }
};

template<typename Sel>
std::vector<std::vector<entry_sig>> entries_of( const Sel &sel )
{
    std::vector<std::vector<entry_sig>> ret;
    for( const inventory_column *col : sel.get_all_columns() ) {
        std::vector<entry_sig> c;
        for( inventory_entry *e : col->get_entries( []( const inventory_entry & ) {
        return true;
    }, true ) ) {
            entry_sig s{ e->get_category_ptr(), {}, e->indent, e->chevron, e->collapsed, e->is_collated(),
                         e->is_item() ? e->any_item()->tname( e->get_stack_size() ) : std::string() };
            for( const item_location &loc : e->locations ) {
                s.items.push_back( loc.get_item() );
            }
            c.push_back( s );
        }
        ret.push_back( c );
    }
    return ret;
}

template<typename Build>
void compare_menus( const Build &build, size_t min_entries )
{
    display_stacking::use_keys = false;
    const std::vector<std::vector<entry_sig>> before = build();
    display_stacking::use_keys = true;
    const std::vector<std::vector<entry_sig>> after = build();
    size_t total = 0;
    REQUIRE( before.size() == after.size() );
    for( size_t c = 0; c < before.size(); ++c ) {
        REQUIRE( before[c].size() == after[c].size() );
        for( size_t i = 0; i < before[c].size(); ++i ) {
            INFO( "column " << c << " entry " << i << ": " << before[c][i].name << " vs " <<
                  after[c][i].name );
            CHECK( before[c][i] == after[c][i] );
        }
        total += before[c].size();
    }
    CHECK( total >= min_entries );
}

} // namespace

TEST_CASE( "inventory_menus_same_with_and_without_stack_keys", "[inventory][advanced_inv]" )
{
    const bool runs = GENERATE( false, true );
    INFO( ( runs ? "runs" : "interleaved" ) );
    const int n = 23 * 8;
    SECTION( "examine a container" ) {
        reset_world();
        map &here = get_map();
        const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
        item &bag = here.add_item( p, item( itype_debug_backpack ) );
        for( item &it : corpus( n, runs ) ) {
            REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
        }
        item_location loc( map_cursor( here.get_abs( p ) ), &bag );
        compare_menus( [&]() {
            key_test_examiner ex( get_avatar(), loc );
            ex.add_contained_items( loc );
            return entries_of( ex );
        }, 20 );
    }
    SECTION( "pickup menu, one tile and all around" ) {
        reset_world();
        map &here = get_map();
        int i = 0;
        for( item &it : corpus( n, runs ) ) {
            here.add_item( get_avatar().pos_bub() + tripoint( i % 3 - 1, ( i / 3 ) % 3 - 1, 0 ), it );
            ++i;
        }
        compare_menus( [&]() {
            key_test_pickup ps( get_avatar() );
            ps.add_map_items( get_avatar().pos_bub() + tripoint::east );
            return entries_of( ps );
        }, 10 );
        compare_menus( [&]() {
            key_test_selector sel( get_avatar() );
            sel.add_nearby_items( 1 );
            return entries_of( sel );
        }, 40 );
    }
    SECTION( "carried items" ) {
        reset_world();
        avatar &u = get_avatar();
        u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
        for( item &it : corpus( n, runs ) ) {
            u.i_add( it );
        }
        compare_menus( [&]() {
            key_test_selector sel( u );
            sel.add_character_items( u );
            return entries_of( sel );
        }, 20 );
    }
    display_stacking::use_keys = true;
}

namespace
{
// compare_menus(), toggling the childless-item skip (inventory_listing_fastpath.h)
template<typename Build>
void compare_menus_leaf_skip( const Build &build, size_t min_entries )
{
    inventory_listing::skip_childless = false;
    const std::vector<std::vector<entry_sig>> before = build();
    inventory_listing::skip_childless = true;
    const std::vector<std::vector<entry_sig>> after = build();
    size_t total = 0;
    REQUIRE( before.size() == after.size() );
    for( size_t c = 0; c < before.size(); ++c ) {
        REQUIRE( before[c].size() == after[c].size() );
        for( size_t i = 0; i < before[c].size(); ++i ) {
            INFO( "column " << c << " entry " << i << ": " << before[c][i].name << " vs " <<
                  after[c][i].name );
            CHECK( before[c][i] == after[c][i] );
        }
        total += before[c].size();
    }
    CHECK( total >= min_entries );
}
} // namespace

TEST_CASE( "inventory_menus_same_with_and_without_childless_skip", "[inventory][advanced_inv]" )
{
    const bool runs = GENERATE( false, true );
    INFO( ( runs ? "runs" : "interleaved" ) );
    const int n = 23 * 8;
    SECTION( "examine a container" ) {
        reset_world();
        map &here = get_map();
        const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
        item &bag = here.add_item( p, item( itype_debug_backpack ) );
        for( item &it : corpus( n, runs ) ) {
            REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
        }
        item_location loc( map_cursor( here.get_abs( p ) ), &bag );
        compare_menus_leaf_skip( [&]() {
            key_test_examiner ex( get_avatar(), loc );
            ex.add_contained_items( loc );
            return entries_of( ex );
        }, 20 );
    }
    SECTION( "pickup menu, one tile and all around" ) {
        reset_world();
        map &here = get_map();
        int i = 0;
        for( item &it : corpus( n, runs ) ) {
            here.add_item( get_avatar().pos_bub() + tripoint( i % 3 - 1, ( i / 3 ) % 3 - 1, 0 ), it );
            ++i;
        }
        compare_menus_leaf_skip( [&]() {
            key_test_pickup ps( get_avatar() );
            ps.add_map_items( get_avatar().pos_bub() + tripoint::east );
            return entries_of( ps );
        }, 10 );
        compare_menus_leaf_skip( [&]() {
            key_test_selector sel( get_avatar() );
            sel.add_nearby_items( 1 );
            return entries_of( sel );
        }, 40 );
    }
    SECTION( "carried items" ) {
        reset_world();
        avatar &u = get_avatar();
        u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
        for( item &it : corpus( n, runs ) ) {
            u.i_add( it );
        }
        compare_menus_leaf_skip( [&]() {
            key_test_selector sel( u );
            sel.add_character_items( u );
            return entries_of( sel );
        }, 20 );
    }
    SECTION( "identical items" ) {
        reset_world();
        map &here = get_map();
        const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
        item &bag = here.add_item( p, item( itype_debug_backpack ) );
        for( int k = 0; k < 300; ++k ) {
            REQUIRE( bag.put_in( item( itype_welding_rod_steel ), pocket_type::CONTAINER ).success() );
            here.add_item( p, item( itype_welding_rod_steel ) );
        }
        item_location loc( map_cursor( here.get_abs( p ) ), &bag );
        compare_menus_leaf_skip( [&]() {
            key_test_examiner ex( get_avatar(), loc );
            ex.add_contained_items( loc );
            return entries_of( ex );
        }, 1 );
        compare_menus_leaf_skip( [&]() {
            key_test_pickup ps( get_avatar() );
            ps.add_map_items( p );
            return entries_of( ps );
        }, 2 );
    }
    inventory_listing::skip_childless = true;
}
