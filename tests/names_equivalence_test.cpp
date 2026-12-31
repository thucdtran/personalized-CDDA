// The name fast paths (src/name_perf.h) must not change any string or any
// filter answer.  Each check builds the same results with
// name_fastpath::enabled off (the original code) and on, and compares them.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "advanced_inv.h"
#include "advanced_inv_listitem.h"
#include "advanced_inv_pane.h"
#include "auto_pickup.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_utility.h"
#include "crafting_gui_helpers.h"
#include "flag.h"
#include "game.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_location.h"
#include "item_factory.h"
#include "item_search.h"
#include "item_tname.h"
#include "itype.h"
#include "map.h"
#include "map_entity_stack.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "name_perf.h"
#include "options_helpers.h"
#include "pocket_type.h"
#include "player_helpers.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "rng.h"
#include "skill.h"
#include "surroundings_menu.h"
#include "uistate.h"

std::vector<item> perf_names_corpus( int n );

namespace
{
struct fastpath_switch {
    bool was;
    explicit fastpath_switch( bool on ) : was( name_fastpath::enabled ) {
        name_fastpath::enabled = on;
    }
    ~fastpath_switch() {
        name_fastpath::enabled = was;
    }
    fastpath_switch( const fastpath_switch & ) = delete;
    fastpath_switch &operator=( const fastpath_switch & ) = delete;
};

std::vector<std::string> sample_strings()
{
    std::vector<std::string> out = {
        "", "a", "A", "rod", "ROD", "Steel Welding Rod", "welding rod (steel)", "2x4", "x",
        "can of beans (sealed)", "|. jeans (filthy)", "<color_red>red</color>", "tab\there",
        "Bō staff", "BÖ", "crème brûlée", "Ёлка", "ёлка", "Яблоко", "苹果", "ﬁ ligature", "ß",
        "ẞIG", "naïve café", "\xff\xfe broken utf8", "half \xe2\x82", std::string( "nul\0in", 6 ),
        "aaaaab", "abababac", "MiXeD CaSe 123 !@#"
    };
    for( const itype *t : item_controller->all() ) {
        out.push_back( t->nname( 1 ) );
        out.push_back( t->nname( 2 ) );
    }
    return out;
}

std::vector<std::string> sample_queries()
{
    return {
        "", "a", "A", "rod", "ROD", "Rod", "steel", "ste", "l", "z", "(", " ", "2x", "o", "bo",
        "Bō", "bö", "brûlée", "brulee", "cafe", "ёл", "Ёл", "е", "яб", "苹", "ß", "ẞ", "\xff",
        std::string( "\0", 1 ), "ab", "abac", "aaaab", "rod (", "x y", "beans (sealed)",
        "welding rod (steel)!"
    };
}
} // namespace

TEST_CASE( "lcmatch_ascii_fastpath_same_answers", "[names][item]" )
{
    const std::vector<std::string> strs = sample_strings();
    const std::vector<std::string> qrys = sample_queries();
    size_t checked = 0;
    size_t matched = 0;
    for( const std::string &q : qrys ) {
        for( const std::string &s : strs ) {
            bool orig;
            bool fast;
            {
                fastpath_switch off( false );
                orig = lcmatch( s, q );
            }
            {
                fastpath_switch on( true );
                fast = lcmatch( s, q );
            }
            if( orig != fast ) {
                CAPTURE( s, q, orig, fast );
                FAIL_CHECK( "lcmatch differs" );
            }
            matched += orig ? 1 : 0;
            ++checked;
        }
    }
    // random ASCII strings and queries, biased toward letters so there are matches
    for( int i = 0; i < 20000; ++i ) {
        const auto rand_ascii = []( int len ) {
            std::string r;
            for( int k = 0; k < len; ++k ) {
                const int pick = rng( 0, 9 );
                r += pick < 4 ? static_cast<char>( rng( 'a', 'd' ) ) : pick < 8 ?
                     static_cast<char>( rng( 'A', 'D' ) ) : static_cast<char>( rng( 0, 127 ) );
            }
            return r;
        };
        const std::string s = rand_ascii( rng( 0, 12 ) );
        const std::string q = rand_ascii( rng( 0, 4 ) );
        bool orig;
        bool fast;
        {
            fastpath_switch off( false );
            orig = lcmatch( s, q );
        }
        {
            fastpath_switch on( true );
            fast = lcmatch( s, q );
        }
        if( orig != fast ) {
            CAPTURE( s, q, orig, fast );
            FAIL_CHECK( "lcmatch differs (random)" );
        }
        matched += orig ? 1 : 0;
        ++checked;
    }
    CHECK( checked > 10000 );
    CHECK( matched > 1000 );
}

TEST_CASE( "item_filter_compiled_once_same_answers", "[names][item][advanced_inv][inventory]" )
{
    clear_avatar();
    clear_map_without_vision();
    const std::vector<item> corpus = perf_names_corpus( 200 );
    for( const char *q : {
             "rod", "-rod", "rod,-steel", "-rod,-jeans", "b:rod;steel", "b:jean;-filthy", "-b:rod;steel",
             "-c:food", "-c:food,-m:cotton", "-m:steel", "-q:hammer", "--rod", "-", "-,rod", "-d:steel",
             "-n:lucky", "-f:FILTHY", "-v:legs", "-e:outer", "-V:250ml", "-L:10cm", "-M:1kg", "{-rod}",
             "b:c:food;-m:veggy", "-s:gun", "jeans,-b:jean;filthy", "-Rod"
         } ) {
        std::vector<bool> orig;
        std::vector<bool> fast;
        {
            fastpath_switch off( false );
            const auto fn = item_filter_from_string( q );
            for( const item &it : corpus ) {
                orig.push_back( fn( it ) );
            }
        }
        {
            fastpath_switch on( true );
            const auto fn = item_filter_from_string( q );
            for( const item &it : corpus ) {
                fast.push_back( fn( it ) );
            }
        }
        CAPTURE( q );
        CHECK( orig == fast );
    }
}

TEST_CASE( "recipe_result_name_memo_same_names", "[names][crafting]" )
{
    clear_avatar();
    // favourite a few recipes so the decorated form is checked both ways
    int fav = 0;
    for( const auto &[id, rec] : recipe_dict ) {
        if( fav++ % 7 == 0 ) {
            uistate.favorite_recipes.insert( id );
        }
    }
    const auto all_names = []( bool decorated ) {
        std::vector<std::string> out;
        for( const auto &[id, rec] : recipe_dict ) {
            out.push_back( rec.result_name( decorated ) );
        }
        for( const recipe *r : recipe_dict.all_blueprints() ) {
            out.push_back( r->result_name( decorated ) );
        }
        return out;
    };
    std::vector<std::string> orig;
    std::vector<std::string> orig_dec;
    {
        fastpath_switch off( false );
        orig = all_names( false );
        orig_dec = all_names( true );
    }
    REQUIRE( orig.size() > 1000 );
    fastpath_switch on( true );
    clear_recipe_name_cache();
    // first pass fills the cache, the second reads it
    CHECK( all_names( false ) == orig );
    CHECK( all_names( false ) == orig );
    CHECK( all_names( true ) == orig_dec );
    // names don't depend on the time of day or date
    calendar::turn += 3_days + 7_hours;
    CHECK( all_names( false ) == orig );
    {
        fastpath_switch off( false );
        CHECK( all_names( false ) == orig );
    }
    // the uncraft recipes go through the same code
    for( const auto &[id, rec] : recipe_dict ) {
        const recipe &un = recipe_dictionary::get_uncraft( rec.result() );
        if( !un ) {
            continue;
        }
        std::string a;
        {
            fastpath_switch off( false );
            a = un.result_name( true );
        }
        CHECK( un.result_name( true ) == a );
    }
    uistate.favorite_recipes.clear();
}

TEST_CASE( "type_tname_memo_same_names", "[names][item]" )
{
    const std::vector<tname::segment_bitset> seg_sets = {
        tname::base_item_name,
        tname::segment_bitset( 1ULL << static_cast<size_t>( tname::segments::TYPE ) ),
        tname::segment_bitset( 1ULL << static_cast<size_t>( tname::segments::CUSTOM_ITEM_PREFIX ) |
                               1ULL << static_cast<size_t>( tname::segments::TYPE ) ),
    };
    const auto all_names = [&]() {
        std::vector<std::string> out;
        for( const itype *t : item_controller->all() ) {
            for( const unsigned int q : {
                     1u, 2u, 5u
                 } ) {
                for( const tname::segment_bitset &segs : seg_sets ) {
                    out.push_back( item::tname( t->get_id(), q, segs ) );
                }
            }
        }
        return out;
    };
    std::vector<std::string> orig;
    {
        fastpath_switch off( false );
        orig = all_names();
    }
    REQUIRE( orig.size() > 10000 );
    fastpath_switch on( true );
    clear_type_tname_cache();
    CHECK( all_names() == orig );
    CHECK( all_names() == orig );
    calendar::turn += 11_days + 5_hours;
    CHECK( all_names() == orig );
    // segments outside base_item_name are not remembered, and still agree
    std::vector<std::string> full_orig;
    std::vector<std::string> full_fast;
    int i = 0;
    for( const itype *t : item_controller->all() ) {
        if( i++ % 10 != 0 ) {
            continue;
        }
        if( !t->variants.empty() ) {
            continue; // a random variant is picked for each temporary item
        }
        if( t->has_flag( flag_NANOFAB_TEMPLATE ) ) {
            continue; // each temporary item picks a random target from its group
        }
        {
            fastpath_switch off( false );
            full_orig.push_back( item::tname( t->get_id(), 1, tname::default_tname ) );
        }
        full_fast.push_back( item::tname( t->get_id(), 1, tname::default_tname ) );
    }
    CHECK( full_orig == full_fast );
}

TEST_CASE( "crafting_list_sort_same_order", "[names][crafting]" )
{
    avatar &u = get_avatar();
    clear_avatar();
    clear_map_without_vision();
    int k = 0;
    for( const auto &[id, rec] : recipe_dict ) {
        u.learn_recipe( &rec, true );
        if( k++ % 11 == 0 ) {
            uistate.read_recipes.insert( id );
        }
    }
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), k % 3 == 0 ? 2 : 6 );
    }
    const recipe_subset &available = u.get_group_available_recipes();
    std::map<const recipe *, availability> cache;
    const auto list_of = [&]( const std::string & qry, bool unread_first ) {
        recipe_subset filtered = qry.empty() ? available : filter_recipes( available, qry, u, {} );
        std::vector<const recipe *> picking( filtered.begin(), filtered.end() );
        recipe_list_data d = build_recipe_list( std::move( picking ), false, false, u, false, nullptr,
                                                unread_first, unread_first, cache, available );
        std::vector<std::string> out;
        for( size_t i = 0; i < d.entries.size(); ++i ) {
            out.push_back( d.entries[i]->ident().str() + "|" + std::to_string( d.indent[i] ) + "|" +
                           d.entries[i]->result_name( true ) + "|" +
                           std::to_string( d.available[i].can_craft_recipe ) );
        }
        return out;
    };
    for( const std::string qry : {
             "", "rod", "steel", "-rod", "c:plank", "t:hammer", "s:tailor", "a", "rod,steel", "rod,-steel",
             "m:yes", "m:no", "r:bone", "l:1~3", "x:unknown", "q:cut", "Q:hammer", "p:tailor", "-", "rod,"
         } ) {
        for( const bool unread_first : {
                 false, true
             } ) {
            std::vector<std::string> orig;
            {
                fastpath_switch off( false );
                orig = list_of( qry, unread_first );
            }
            const std::vector<std::string> fast = list_of( qry, unread_first );
            CAPTURE( qry, unread_first );
            CHECK( orig.size() == fast.size() );
            CHECK( orig == fast );
        }
    }
    uistate.read_recipes.clear();
}

namespace
{
// Every item type made fresh, plus damaged, burnt, filled and modded variants and the perf corpus.
std::vector<item> tname_corpus()
{
    std::vector<item> out = perf_names_corpus( 60 );
    int i = 0;
    for( const itype *t : item_controller->all() ) {
        // Other tests add runtime item types and leave them registered (e.g.
        // multimag_matrix_capacity_mods_scale_integral_pockets). They skip the
        // loader's finalize step, so they have no materials or no default
        // material, and naming them logs "invalid material id" errors. Every
        // loaded item type has both.
        if( t->materials.empty() || !t->default_mat.is_valid() ) {
            continue;
        }
        if( t->variants.empty() ) {
            out.emplace_back( t );
        } else {
            item it( t );
            it.set_itype_variant( t->variants.front().id );
            out.push_back( it );
        }
        item &it = out.back();
        switch( i++ % 6 ) {
            case 0:
                it.set_damage( it.max_damage() / 2 );
                break;
            case 1:
                it.burnt = 1 + i % 40;
                break;
            case 2:
                it.burnt = -1;
                break;
            case 3:
                it.set_degradation( it.max_damage() / 4 + 1 );
                break;
            default:
                break;
        }
    }
    // containers holding things, and with only non-container pockets filled
    for( const itype *t : item_controller->all() ) {
        if( i++ % 9 != 0 ) {
            continue;
        }
        item host( t );
        const item rock( itype_id( i % 2 ? "rock" : "apple" ) );
        if( host.is_container() && host.can_contain( rock ).success() &&
            host.put_in( rock, pocket_type::CONTAINER ).success() ) {
            if( host.can_contain( rock ).success() ) {
                host.put_in( rock, pocket_type::CONTAINER );
            }
            out.push_back( host );
        }
    }
    return out;
}

std::vector<std::string> names_of( const std::vector<item> &corpus )
{
    std::vector<std::string> out;
    for( const item &it : corpus ) {
        out.push_back( it.tname() );
        out.push_back( it.tname( 3 ) );
        out.push_back( it.tname( 1, false ) );
        out.push_back( it.display_name() );
        out.push_back( it.display_name( 2, true ) );
        {
            tname_colors_stripped stripped;
            out.push_back( remove_color_tags( it.tname() ) );
            out.push_back( remove_color_tags( it.tname( 2 ) ) );
        }
        tname::segment_bitset no_full = tname::default_tname;
        no_full.set( tname::segments::CONTENTS_FULL, false );
        out.push_back( it.tname( 1, no_full ) );
    }
    return out;
}
} // namespace

TEST_CASE( "tname_segment_fastpaths_same_names", "[names][item]" )
{
    clear_avatar();
    clear_map_without_vision();
    const std::vector<item> corpus = tname_corpus();
    REQUIRE( corpus.size() > 5000 );
    for( const char *health : {
             "bars", "descriptions", "both"
         } ) {
        override_option opt( "ITEM_HEALTH", health );
        std::vector<std::string> orig;
        {
            fastpath_switch off( false );
            orig = names_of( corpus );
        }
        const std::vector<std::string> fast = names_of( corpus );
        REQUIRE( orig.size() == fast.size() );
        size_t diffs = 0;
        for( size_t i = 0; i < orig.size(); ++i ) {
            if( orig[i] != fast[i] ) {
                if( diffs++ < 10 ) {
                    CAPTURE( health, i, orig[i], fast[i] );
                    FAIL_CHECK( "tname differs" );
                }
            }
        }
        CHECK( diffs == 0 );
    }
}

TEST_CASE( "autopickup_has_rule_same_answers", "[names][advanced_inv]" )
{
    clear_avatar();
    clear_map_without_vision();
    override_option ap( "AUTO_PICKUP", "true" );
    const std::vector<item> corpus = perf_names_corpus( 60 );
    auto_pickup::player_settings &settings = get_auto_pickup();
    settings.clear_character_rules();
    const auto answers = [&]() {
        std::vector<bool> out;
        for( const item &it : corpus ) {
            out.push_back( settings.has_rule( &it ) );
        }
        return out;
    };
    for( int rules = 0; rules < 3; ++rules ) {
        if( rules > 0 ) {
            settings.add_rule( &corpus[rules * 7], true );
        }
        std::vector<bool> orig;
        {
            fastpath_switch off( false );
            orig = answers();
        }
        CAPTURE( rules );
        CHECK( answers() == orig );
        CHECK( ( std::count( orig.begin(), orig.end(), true ) > 0 ) == ( rules > 0 ) );
    }
    settings.clear_character_rules();
}

namespace
{
class names_test_selector : public inventory_selector
{
    public:
        using inventory_selector::inventory_selector;
        using inventory_selector::get_all_columns;
};
class names_test_pickup : public pickup_selector
{
    public:
        using pickup_selector::pickup_selector;
        using inventory_selector::get_all_columns;
};

template<typename Sel>
std::vector<std::string> menu_rows( Sel &sel, const std::string &filter )
{
    if( !filter.empty() ) {
        sel.set_filter( filter );
    }
    std::vector<std::string> out;
    for( inventory_column *col : sel.get_all_columns() ) {
        col->prepare_paging( filter );
        for( inventory_entry *e : col->get_entries( []( const inventory_entry & ) {
        return true;
    }, false ) ) {
            std::string row = e->is_item() ? e->any_item()->tname( e->get_stack_size() ) : "-";
            for( const item_location &loc : e->locations ) {
                row += "|" + std::to_string( reinterpret_cast<uintptr_t>( loc.get_item() ) );
            }
            out.push_back( row );
        }
    }
    return out;
}

template<typename Build>
void compare_both_ways( const Build &build, size_t min_rows )
{
    std::vector<std::string> orig;
    {
        fastpath_switch off( false );
        orig = build();
    }
    const std::vector<std::string> fast = build();
    CHECK( orig.size() >= min_rows );
    CHECK( orig.size() == fast.size() );
    for( size_t i = 0; i < std::min( orig.size(), fast.size() ); ++i ) {
        if( orig[i] != fast[i] ) {
            CAPTURE( i, orig[i], fast[i] );
            FAIL_CHECK( "row differs" );
            break;
        }
    }
}

// as perf_aim_test.cpp's init_panes: the source pane shows the east tile, the other the west
void advinv_show( advanced_inventory &advinv, const std::string &src_action,
                  const std::string &dst_action )
{
    if( advinv.get_pane( advinv.get_src() ).get_area() != AIM_WEST ) {
        advinv.process_action( dst_action );
    }
    advinv.process_action( "TOGGLE_TAB" );
    if( advinv.get_pane( advinv.get_src() ).get_area() != AIM_EAST ) {
        advinv.process_action( src_action );
    }
    advinv.recalc_pane( advanced_inventory::side::left );
    advinv.recalc_pane( advanced_inventory::side::right );
}
} // namespace

TEST_CASE( "item_menus_same_with_and_without_name_fastpaths", "[names][inventory][advanced_inv]" )
{
    clear_avatar();
    clear_map_without_vision();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    map &here = get_map();
    here.build_map_cache( 0, true );
    const tripoint_bub_ms east = get_avatar().pos_bub() + tripoint::east;
    for( const item &it : perf_names_corpus( 200 ) ) {
        here.add_item( east, it );
    }
    here.add_item( get_avatar().pos_bub() + tripoint::west, item( itype_id( "welding_rod_steel" ) ) );
    for( const std::string filter : {
             "", "rod", "-rod", "c:food", "water", "b:a;e"
         } ) {
        CAPTURE( filter );
        compare_both_ways( [&]() {
            names_test_pickup ps( get_avatar() );
            ps.add_map_items( east );
            return menu_rows( ps, filter );
        }, filter.empty() ? 20 : 1 );
        compare_both_ways( [&]() {
            names_test_selector sel( get_avatar() );
            sel.add_nearby_items( 1 );
            return menu_rows( sel, filter );
        }, filter.empty() ? 20 : 1 );
        compare_both_ways( [&]() {
            advanced_inventory advinv;
            advinv.init();
            advinv_show( advinv, "ITEMS_E", "ITEMS_W" );
            advanced_inventory_pane &pane = advinv.get_pane( advinv.get_src() );
            pane.sortby = SORTBY_NAME;
            pane.set_filter( filter );
            advinv.recalc_pane( advinv.get_src() );
            std::vector<std::string> rows;
            for( const advanced_inv_listitem &li : pane.items ) {
                rows.push_back( li.name + "|" + li.name_without_prefix + "|" + std::to_string( li.stacks ) + "|" +
                                std::to_string( li.autopickup ) );
            }
            return rows;
        }, filter.empty() ? 20 : 1 );
        compare_both_ways( [&]() {
            uistate.list_item_filter = filter;
            uistate.list_item_filter_active = !filter.empty();
            item_tab_data t;
            t.init( get_avatar(), here );
            std::vector<std::string> rows;
            for( map_entity_stack<item> *st : t.filtered_list ) {
                rows.push_back( st->get_selected_entity()->tname() + "|" + std::to_string( st->totalcount ) );
            }
            uistate.list_item_filter.clear();
            uistate.list_item_filter_active = false;
            return rows;
        }, filter.empty() ? 20 : 1 );
    }
}
