// The crafting inventory's per-scope quality index must not change any answer.
// Each check runs the same questions with the index switched off (every
// has_provider_quality miss walks all items, as before the index existed) and on,
// and compares the results exactly: single quality questions, and what the
// crafting menu shows (recipes listed, their order, craftable / uncraftable state
// and colors, and the tool and component availability lists).

#include <algorithm>
#include <climits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "color.h"
#include "coordinates.h"
#include "crafting_gui.h"
#include "crafting_gui_helpers.h"
#include "item.h"
#include "item_factory.h"
#include "itype.h"
#include "map.h"
#include "map_helpers.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "point.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "requirements.h"
#include "skill.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"
#include "visitable.h"

static const ammotype ammo_battery( "battery" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_angle_grinder( "angle_grinder" );
static const itype_id itype_battery( "battery" );
static const itype_id itype_box_medium_wood( "box_medium_wood" );
static const itype_id itype_cordless_drill( "cordless_drill" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_heavy_battery_cell( "heavy_battery_cell" );
static const itype_id itype_oxy_torch( "oxy_torch" );
static const itype_id itype_pot( "pot" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_screwdriver( "screwdriver" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_soldering_iron( "soldering_iron" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

namespace
{

struct quality_index_switch {
    bool was;
    explicit quality_index_switch( bool on ) : was( temp_crafting_inventory::quality_index_enabled() ) {
        temp_crafting_inventory::quality_index_enabled() = on;
    }
    ~quality_index_switch() {
        temp_crafting_inventory::quality_index_enabled() = was;
    }
    quality_index_switch( const quality_index_switch & ) = delete;
    quality_index_switch &operator=( const quality_index_switch & ) = delete;
};

// tools that do and don't supply their qualities (charged, uncharged, BOIL in a full pot),
// tools packed in a box, and plenty of plain items carried and nearby
void build_scene( avatar &u, int bulk )
{
    clear_avatar();
    clear_map();
    map &here = get_map();
    const tripoint_bub_ms c( 60, 60, 0 );
    u.setpos( here, c );
    for( const auto &[id, rec] : recipe_dict ) {
        u.learn_recipe( &rec, true );
    }
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), 4 );
    }
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );

    item cell( itype_heavy_battery_cell );
    cell.ammo_set( itype_battery, cell.ammo_capacity( ammo_battery ) );
    item grinder( itype_angle_grinder );
    REQUIRE( grinder.put_in( cell, pocket_type::MAGAZINE_WELL ).success() );
    REQUIRE( grinder.ammo_remaining( nullptr ) > 0 );
    u.i_add( grinder );
    u.i_add( item( itype_cordless_drill ) ); // no battery: DRILL not supplied
    u.i_add( item( itype_oxy_torch ) );      // empty: WELD not supplied
    u.i_add( item( itype_screwdriver ) );
    item full_pot( itype_pot );
    full_pot.put_in( item( itype_rock ), pocket_type::CONTAINER ); // BOIL only while empty
    u.i_add( full_pot );
    for( int i = 0; i < bulk; ++i ) {
        u.i_add( item( itype_seasoning_salt ) );
    }

    item box( itype_box_medium_wood );
    box.put_in( item( itype_hammer ), pocket_type::CONTAINER );
    box.put_in( item( itype_soldering_iron ), pocket_type::CONTAINER );
    box.put_in( item( itype_pot ), pocket_type::CONTAINER );
    here.add_item( c + tripoint::east, box );
    for( int i = 0; i < bulk; ++i ) {
        here.add_item( c + tripoint::south, item( i % 3 == 0 ? itype_2x4 : i % 3 == 1 ? itype_scrap :
                                               itype_welding_rod_steel ) );
    }
    here.add_item( c + tripoint::west, item( itype_screwdriver ) );
    here.add_item( c + tripoint::west, item( itype_hammer ) );
    u.invalidate_crafting_inventory();
}

std::set<quality_id> all_qualities()
{
    std::set<quality_id> quals;
    for( const itype *t : item_controller->all() ) {
        for( const auto &q : t->qualities ) {
            quals.insert( q.first );
        }
        for( const auto &q : t->charged_qualities ) {
            quals.insert( q.first );
        }
    }
    for( const auto &[id, rec] : recipe_dict ) {
        for( const auto &group : rec.simple_requirements().get_qualities() ) {
            for( const quality_requirement &q : group ) {
                quals.insert( q.type );
            }
        }
    }
    return quals;
}

using quality_answers = std::map<std::tuple<quality_id, int, int, int, int>, bool>;

quality_answers ask_qualities( const avatar &u, const std::set<quality_id> &quals, bool index_on )
{
    quality_index_switch sw( index_on );
    temp_crafting_inventory::query_cache_scope scope;
    const temp_crafting_inventory &inv = u.crafting_inventory();
    quality_answers out;
    for( const quality_id &q : quals ) {
        for( int level : { INT_MIN, -1, 0, 1, 2, 3, 5 } ) {
            for( int qty : { -1, 0, 1, 2, 3, 1000 } ) {
                for( int mode = 0; mode < 2; ++mode ) {
                    for( int who = 0; who < 2; ++who ) {
                        out[ { q, level, qty, mode, who }] = inv.has_provider_quality( q, level, qty,
                                                             who ? &u : nullptr, mode ? quality_count::units : quality_count::providers );
                    }
                }
            }
        }
    }
    return out;
}

struct listed_recipe {
    std::string id;
    int indent;
    std::vector<int> state;
    std::vector<std::string> tools;
    std::vector<std::string> components;
    bool operator==( const listed_recipe &o ) const {
        return std::tie( id, indent, state, tools, components ) ==
               std::tie( o.id, o.indent, o.state, o.tools, o.components );
    }
};

std::vector<int> state_of( const availability &a )
{
    return { a.can_craft_recipe, a.crafter_has_primary_skill, a.would_use_rotten(),
             a.would_use_favorite(), a.useless_practice, a.apparently_craftable(), a.has_proficiencies,
             a.has_all_skills, a.is_nested_category, static_cast<int>( a.color() ),
             static_cast<int>( a.selected_color() )
           };
}

// One crafting-menu session: each view is a tab ("CC_...") or a typed filter.
std::vector<std::vector<listed_recipe>> menu_views( avatar &u,
                                     const std::vector<std::string> &views, bool index_on )
{
    quality_index_switch sw( index_on );
    temp_crafting_inventory::query_cache_scope scope;
    u.invalidate_crafting_inventory();
    const recipe_subset &available = u.get_group_available_recipes();
    std::map<const recipe *, availability> cache;
    std::vector<std::vector<listed_recipe>> out;
    for( const std::string &view : views ) {
        std::vector<const recipe *> picking;
        if( view.rfind( "CC_", 0 ) == 0 ) {
            picking = recipes_from_cat( available, crafting_category_id( view ), "CSC_ALL" ).first;
        } else {
            const recipe_subset found = filter_recipes( available, view, u, {} );
            picking.assign( found.begin(), found.end() );
        }
        const recipe_list_data list = build_recipe_list( picking, false, false, u, false, nullptr,
                                      false, false, cache, available );
        std::vector<listed_recipe> shown;
        const temp_crafting_inventory &inv = u.crafting_inventory();
        for( size_t i = 0; i < list.entries.size(); ++i ) {
            const recipe &r = *list.entries[i];
            listed_recipe lr{ r.ident().str(), list.indent[i], state_of( list.available[i] ), {}, {} };
            if( !r.is_nested() ) {
                const requirement_data &req = r.simple_requirements();
                lr.tools = req.get_folded_tools_list( &u, 80, c_white, inv, 1 );
                lr.components = req.get_folded_components_list( &u, 80, c_white, inv,
                                r.get_component_filter( recipe_filter_flags::none ), 1 );
            }
            shown.push_back( std::move( lr ) );
        }
        out.push_back( std::move( shown ) );
    }
    return out;
}

std::vector<std::string> all_tabs()
{
    std::set<std::string> cats;
    for( const auto &[id, rec] : recipe_dict ) {
        if( rec.category.is_valid() ) {
            cats.insert( rec.category.str() );
        }
    }
    return std::vector<std::string>( cats.begin(), cats.end() );
}

} // namespace

TEST_CASE( "quality_index_gives_the_same_quality_answers", "[crafting][inventory]" )
{
    avatar &u = get_avatar();
    build_scene( u, 200 );
    const std::set<quality_id> quals = all_qualities();
    REQUIRE( quals.size() > 20 );
    const quality_answers walked = ask_qualities( u, quals, false );
    const quality_answers indexed = ask_qualities( u, quals, true );
    REQUIRE( walked.size() == indexed.size() );
    int differ = 0;
    int supplied = 0;
    for( const auto &[key, answer] : walked ) {
        const bool other = indexed.at( key );
        if( answer != other ) {
            ++differ;
            CAPTURE( std::get<0>( key ).str(), std::get<1>( key ), std::get<2>( key ),
                     std::get<3>( key ), std::get<4>( key ), answer );
            CHECK( answer == other );
        }
        supplied += answer ? 1 : 0;
    }
    CHECK( differ == 0 );
    // the scene must hold both answers for the comparison to mean something
    CHECK( supplied > 100 );
    CHECK( supplied < static_cast<int>( walked.size() ) - 100 );
}

TEST_CASE( "quality_index_keeps_the_crafting_menu_listing", "[crafting][inventory]" )
{
    avatar &u = get_avatar();
    build_scene( u, 300 );
    std::vector<std::string> views = all_tabs();
    REQUIRE( views.size() > 5 );
    for( const char *typed : {
             "s", "sa", "salt", "c:steel", "t:hammer", "Q:hammering", "q:cutting", "-a", "p:fabrication"
         } ) {
        views.emplace_back( typed );
    }
    const std::vector<std::vector<listed_recipe>> walked = menu_views( u, views, false );
    const std::vector<std::vector<listed_recipe>> indexed = menu_views( u, views, true );
    REQUIRE( walked.size() == views.size() );
    REQUIRE( indexed.size() == views.size() );
    size_t rows = 0;
    size_t craftable = 0;
    for( size_t v = 0; v < views.size(); ++v ) {
        CAPTURE( views[v] );
        REQUIRE( walked[v].size() == indexed[v].size() );
        for( size_t i = 0; i < walked[v].size(); ++i ) {
            CAPTURE( i, walked[v][i].id, indexed[v][i].id );
            CHECK( walked[v][i] == indexed[v][i] );
            craftable += walked[v][i].state[0];
        }
        rows += walked[v].size();
    }
    // both craftable and uncraftable recipes are compared
    CHECK( rows > 1000 );
    CHECK( craftable > 50 );
    CHECK( craftable < rows - 50 );
}
